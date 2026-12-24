// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/ES/ES.h"

#include <cinttypes>
#include <cstdio>

#include "Common/Logging/Log.h"
#include "Core/HW/Memmap.h"
#include "Core/IOS/ES/Formats.h"
#include "Core/System.h"

namespace IOS::HLE
{
// Used by the GetStoredContents ioctlvs. This assumes that the first output vector
// is used for the content count (u32).
IPCReply ESDevice::GetStoredContentsCount(const ES::TMDReader& tmd, const IOCtlVRequest& request)
{
  if (request.io_vectors[0].size != sizeof(u32) || !tmd.IsValid())
    return IPCReply(ES_EINVAL);

  const u16 num_contents = m_core.GetStoredContentsCount(tmd);
  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  mem_write_u32(&memory, num_contents, request.io_vectors[0].address);

  INFO_LOG(IOS_ES, "GetStoredContentsCount (%#x):  %u content(s) for %016" PRIx64, request.request,
           (unsigned)num_contents, (u64)tmd.GetTitleId());
  return IPCReply(IPC_SUCCESS);
}

// Used by the GetStoredContents ioctlvs. This assumes that the second input vector is used
// for the content count and the output vector is used to store a list of content IDs (u32s).
IPCReply ESDevice::GetStoredContents(const ES::TMDReader& tmd, const IOCtlVRequest& request)
{
  if (!tmd.IsValid())
    return IPCReply(ES_EINVAL);

  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  if (request.in_vectors[1].size != sizeof(u32) ||
      request.io_vectors[0].size !=
          mem_read_u32(&memory, request.in_vectors[1].address) * sizeof(u32))
  {
    return IPCReply(ES_EINVAL);
  }

  const u32 max_content_count = mem_read_u32(&memory, request.in_vectors[1].address);
  u32 count = 0;
  for (u16 i = 0; i < tmd.GetNumContents() && count < max_content_count; ++i)
  {
    es_content_t content;
    if (!tmd.GetContent(i, &content) || !m_core.IsContentStored(tmd, content))
      continue;
    mem_write_u32(&memory, content.id, request.io_vectors[0].address + count * sizeof(u32));
    ++count;
  }

  return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::GetStoredContentsCount(const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(1, 1) || request.in_vectors[0].size != sizeof(u64))
    return IPCReply(ES_EINVAL);

  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  const u64 title_id = mem_read_u64(&memory, request.in_vectors[0].address);
  const ES::TMDReader tmd = m_core.FindInstalledTMD(title_id);
  if (!tmd.IsValid())
    return IPCReply(FS_ENOENT);
  return GetStoredContentsCount(tmd, request);
}

IPCReply ESDevice::GetStoredContents(const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(2, 1) || request.in_vectors[0].size != sizeof(u64))
    return IPCReply(ES_EINVAL);

  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  const u64 title_id = mem_read_u64(&memory, request.in_vectors[0].address);
  const ES::TMDReader tmd = m_core.FindInstalledTMD(title_id);
  if (!tmd.IsValid())
    return IPCReply(FS_ENOENT);
  return GetStoredContents(tmd, request);
}

IPCReply ESDevice::GetTMDStoredContentsCount(const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(1, 1))
    return IPCReply(ES_EINVAL);

  // read into the reader straight from guest memory
  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  ES::TMDReader tmd;
  u8* const bytes = tmd.ResizeBytes(request.in_vectors[0].size);
  if (bytes)
    mem_copy_from_emu(&memory, bytes, request.in_vectors[0].address, request.in_vectors[0].size);
  return GetStoredContentsCount(tmd, request);
}

IPCReply ESDevice::GetTMDStoredContents(const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(2, 1))
    return IPCReply(ES_EINVAL);

  // read into the reader straight from guest memory
  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  ES::TMDReader tmd;
  u8* const tmd_bytes = tmd.ResizeBytes(request.in_vectors[0].size);
  if (tmd_bytes)
    mem_copy_from_emu(&memory, tmd_bytes, request.in_vectors[0].address,
                      request.in_vectors[0].size);
  if (!tmd.IsValid())
    return IPCReply(ES_EINVAL);

  u8* cert_store;
  size_t cert_store_size;
  ReturnCode ret = m_core.ReadCertStore(&cert_store, &cert_store_size);
  if (ret != IPC_SUCCESS)
    return IPCReply(ret);

  ret = m_core.VerifyContainer(ESCore::VerifyContainerType::TMD,
                               ESCore::VerifyMode::UpdateCertStore, tmd, cert_store,
                               cert_store_size);
  std::free(cert_store);
  if (ret != IPC_SUCCESS)
    return IPCReply(ret);

  return GetStoredContents(tmd, request);
}

IPCReply ESDevice::GetTitleCount(size_t title_count, const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(0, 1) || request.io_vectors[0].size != 4)
    return IPCReply(ES_EINVAL);

  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  mem_write_u32(&memory, static_cast<u32>(title_count), request.io_vectors[0].address);

  return IPCReply(IPC_SUCCESS);
}

namespace
{
// Writes title IDs to the guest's list until it is full
struct TitleListWriter
{
  memory_manager_t* memory;
  u32 address;
  u32 max_count;
  u32 count;
};

bool WriteTitle(u64 title_id, void* context)
{
  TitleListWriter* const writer = static_cast<TitleListWriter*>(context);
  if (writer->count >= writer->max_count)
    return false;
  mem_write_u64(writer->memory, title_id, writer->address + writer->count * sizeof(u64));
  INFO_LOG(IOS_ES, "     title %016" PRIx64, (u64)title_id);
  writer->count++;
  return true;
}

// Writes 20 byte hashes to the guest's list until it is full
struct HashListWriter
{
  memory_manager_t* memory;
  u32 address;
  u32 max_count;
  u32 count;
};

bool WriteHash(const u8* sha1, void* context)
{
  HashListWriter* const writer = static_cast<HashListWriter*>(context);
  if (writer->count >= writer->max_count)
    return false;
  mem_copy_to_emu(writer->memory, writer->address + writer->count * 20, sha1, 20);
  writer->count++;
  return true;
}
}  // namespace

IPCReply ESDevice::GetTitleCount(const IOCtlVRequest& request)
{
  const u32 count = m_core.GetInstalledTitleCount();
  INFO_LOG(IOS_ES, "GetTitleCount: %u titles", count);
  return GetTitleCount(count, request);
}

IPCReply ESDevice::GetTitles(const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(1, 1))
    return IPCReply(ES_EINVAL);

  auto& memory = GetSystem().GetMemory();
  TitleListWriter writer = {&memory, request.io_vectors[0].address,
                            mem_read_u32(&memory, request.in_vectors[0].address), 0};
  if (writer.max_count)
    m_core.ForEachInstalledTitle(WriteTitle, &writer);
  return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::GetStoredTMDSize(const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(1, 1))
    return IPCReply(ES_EINVAL);

  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  const u64 title_id = mem_read_u64(&memory, request.in_vectors[0].address);
  const ES::TMDReader tmd = m_core.FindInstalledTMD(title_id);
  if (!tmd.IsValid())
    return IPCReply(FS_ENOENT);

  size_t raw_tmd_size;
  tmd.GetBytes(&raw_tmd_size);
  const u32 tmd_size = static_cast<u32>(raw_tmd_size);
  mem_write_u32(&memory, tmd_size, request.io_vectors[0].address);

  INFO_LOG(IOS_ES, "GetStoredTMDSize: %u bytes  for %016" PRIx64, tmd_size, (u64)title_id);

  return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::GetStoredTMD(const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(2, 1))
    return IPCReply(ES_EINVAL);

  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  const u64 title_id = mem_read_u64(&memory, request.in_vectors[0].address);
  const ES::TMDReader tmd = m_core.FindInstalledTMD(title_id);
  if (!tmd.IsValid())
    return IPCReply(FS_ENOENT);

  // TODO: actually use this param in when writing to the outbuffer :/
  const u32 MaxCount = mem_read_u32(&memory, request.in_vectors[1].address);

  size_t raw_tmd_size;
  const u8* const raw_tmd = tmd.GetBytes(&raw_tmd_size);
  if (raw_tmd_size != request.io_vectors[0].size)
    return IPCReply(ES_EINVAL);

  mem_copy_to_emu(&memory, request.io_vectors[0].address, raw_tmd, raw_tmd_size);

  INFO_LOG(IOS_ES, "GetStoredTMD: title %016" PRIx64 " (buffer size: %u)", (u64)title_id, MaxCount);
  return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::GetOwnedTitleCount(const IOCtlVRequest& request)
{
  const u32 count = m_core.GetTitleWithTicketCount();
  INFO_LOG(IOS_ES, "GetOwnedTitleCount: %u titles", count);
  return GetTitleCount(count, request);
}

IPCReply ESDevice::GetOwnedTitles(const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(1, 1))
    return IPCReply(ES_EINVAL);

  auto& memory = GetSystem().GetMemory();
  TitleListWriter writer = {&memory, request.io_vectors[0].address,
                            mem_read_u32(&memory, request.in_vectors[0].address), 0};
  if (writer.max_count)
    m_core.ForEachTitleWithTicket(WriteTitle, &writer);
  return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::GetBoot2Version(const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(0, 1))
    return IPCReply(ES_EINVAL);

  INFO_LOG(IOS_ES, "IOCTL_ES_GETBOOT2VERSION");

  // as of 26/02/2012, this was latest bootmii version
  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  mem_write_u32(&memory, 4, request.io_vectors[0].address);
  return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::GetSharedContentsCount(const IOCtlVRequest& request) const
{
  if (!request.HasNumberOfValidVectors(0, 1) || request.io_vectors[0].size != sizeof(u32))
    return IPCReply(ES_EINVAL);

  const u32 count = m_core.GetSharedContentsCount();
  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  mem_write_u32(&memory, count, request.io_vectors[0].address);

  INFO_LOG(IOS_ES, "GetSharedContentsCount: %u contents", count);
  return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::GetSharedContents(const IOCtlVRequest& request) const
{
  if (!request.HasNumberOfValidVectors(1, 1) || request.in_vectors[0].size != sizeof(u32))
    return IPCReply(ES_EINVAL);

  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  const u32 max_count = mem_read_u32(&memory, request.in_vectors[0].address);
  if (request.io_vectors[0].size != 20 * max_count)
    return IPCReply(ES_EINVAL);

  HashListWriter writer = {&memory, request.io_vectors[0].address, max_count, 0};
  if (max_count)
    m_core.ForEachSharedContent(WriteHash, &writer);

  INFO_LOG(IOS_ES, "GetSharedContents: %u contents (%u requested)", writer.count, max_count);
  return IPCReply(IPC_SUCCESS);
}
}  // namespace IOS::HLE
