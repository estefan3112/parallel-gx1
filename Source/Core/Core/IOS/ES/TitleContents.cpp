// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/ES/ES.h"

#include <cinttypes>

#include "Common/Logging/Log.h"
#include "Core/HW/Memmap.h"
#include "Core/IOS/ES/Formats.h"
#include "Core/IOS/Uids.h"
#include "Core/System.h"

namespace IOS::HLE
{
s32 ESCore::OpenContent(const ES::TMDReader& tmd, u16 content_index, u32 uid, Ticks ticks)
{
  const u64 title_id = tmd.GetTitleId();

  es_content_t content;
  if (!tmd.GetContent(content_index, &content))
    return ES_EINVAL;

  for (size_t i = 0; i < NUM_CONTENT_SLOTS; ++i)
  {
    OpenedContent& entry = m_content_table[i];
    if (entry.m_opened)
      continue;

    // A shared content missing from the map opens "", which fails as before.
    char path[64];
    if (!GetContentPath(title_id, content, path, sizeof(path), ticks))
      path[0] = '\0';
    const s64 fd =
        fs_core_open(m_ios.GetFSCore(), PID_KERNEL, PID_KERNEL, path, NAND_FS_READ, ticks.Get());
    if (fd < 0)
      return static_cast<s32>(fd);

    entry.m_opened = true;
    entry.m_fd = fd;
    entry.m_content = content;
    entry.m_title_id = title_id;
    entry.m_uid = uid;
    INFO_LOG(IOS_ES,
             "OpenContent: title ID %016" PRIx64
             ", UID %#x, content %08x (index %u) -> CFD %" PRIu64,
             (u64)title_id, uid, content.id, (unsigned)content_index, (u64)i);
    return static_cast<s32>(i);
  }

  return FS_EFDEXHAUSTED;
}

IPCReply ESDevice::OpenContent(u32 uid, const IOCtlVRequest& request)
{
  return MakeIPCReply(IPC_OVERHEAD_TICKS, [&](Ticks ticks) -> s32 {
    if (!request.HasNumberOfValidVectors(3, 0) || request.in_vectors[0].size != sizeof(u64) ||
        request.in_vectors[1].size != sizeof(es_ticket_view_t) ||
        request.in_vectors[2].size != sizeof(u32))
    {
      return ES_EINVAL;
    }

    auto& system = GetSystem();
    auto& memory = system.GetMemory();
    const u64 title_id = mem_read_u64(&memory, request.in_vectors[0].address);
    const u32 content_index = mem_read_u32(&memory, request.in_vectors[2].address);
    // TODO: check the ticket view, check permissions.

    const auto tmd = m_core.FindInstalledTMD(title_id, ticks);
    if (!tmd.IsValid())
      return FS_ENOENT;

    return m_core.OpenContent(tmd, content_index, uid, ticks);
  });
}

IPCReply ESDevice::OpenActiveTitleContent(u32 caller_uid, const IOCtlVRequest& request)
{
  return MakeIPCReply(IPC_OVERHEAD_TICKS, [&](Ticks ticks) -> s32 {
    if (!request.HasNumberOfValidVectors(1, 0) || request.in_vectors[0].size != sizeof(u32))
      return ES_EINVAL;

    auto& system = GetSystem();
    auto& memory = system.GetMemory();
    const u32 content_index = mem_read_u32(&memory, request.in_vectors[0].address);

    if (!m_core.m_title_context.active)
      return ES_EINVAL;

    es_uid_map_t uid_map;
    es_uid_map_load(&uid_map, m_ios.GetFSCore(), ticks.Get());
    const u32 uid =
        es_uid_map_get(&uid_map, m_ios.GetFS(), m_core.m_title_context.tmd.GetTitleId());
    es_uid_map_free(&uid_map);
    if (caller_uid != 0 && caller_uid != uid)
      return ES_EACCES;

    return m_core.OpenContent(m_core.m_title_context.tmd, content_index, caller_uid, ticks);
  });
}

s32 ESCore::ReadContent(u32 cfd, u8* buffer, u32 size, u32 uid, Ticks ticks)
{
  if (cfd >= NUM_CONTENT_SLOTS)
    return ES_EINVAL;
  OpenedContent& entry = m_content_table[cfd];

  if (entry.m_uid != uid)
    return ES_EACCES;
  if (!entry.m_opened)
    return IPC_EINVAL;

  return fs_core_read(m_ios.GetFSCore(), entry.m_fd, buffer, size, ticks.Get());
}

IPCReply ESDevice::ReadContent(u32 uid, const IOCtlVRequest& request)
{
  return MakeIPCReply(IPC_OVERHEAD_TICKS, [&](Ticks ticks) -> s32 {
    if (!request.HasNumberOfValidVectors(1, 1) || request.in_vectors[0].size != sizeof(u32))
      return ES_EINVAL;

    auto& system = GetSystem();
    auto& memory = system.GetMemory();
    const u32 cfd = mem_read_u32(&memory, request.in_vectors[0].address);
    const u32 size = request.io_vectors[0].size;
    const u32 addr = request.io_vectors[0].address;

    INFO_LOG(IOS_ES, "ReadContent(uid=%#x, cfd=%u, size=%u, addr=%08x)", uid, cfd, size, addr);
    return m_core.ReadContent(cfd, mem_get_pointer_for_range(&memory, addr, size), size, uid,
                              ticks);
  });
}

s32 ESCore::CloseContent(u32 cfd, u32 uid, Ticks ticks)
{
  if (cfd >= NUM_CONTENT_SLOTS)
    return ES_EINVAL;

  OpenedContent& entry = m_content_table[cfd];
  if (entry.m_uid != uid)
    return ES_EACCES;
  if (!entry.m_opened)
    return IPC_EINVAL;

  fs_core_close(m_ios.GetFSCore(), entry.m_fd, ticks.Get());
  entry = {};
  INFO_LOG(IOS_ES, "CloseContent: CFD %u", cfd);
  return IPC_SUCCESS;
}

IPCReply ESDevice::CloseContent(u32 uid, const IOCtlVRequest& request)
{
  return MakeIPCReply(IPC_OVERHEAD_TICKS, [&](Ticks ticks) -> s32 {
    if (!request.HasNumberOfValidVectors(1, 0) || request.in_vectors[0].size != sizeof(u32))
      return ES_EINVAL;

    auto& system = GetSystem();
    auto& memory = system.GetMemory();
    const u32 cfd = mem_read_u32(&memory, request.in_vectors[0].address);
    return m_core.CloseContent(cfd, uid, ticks);
  });
}

s32 ESCore::SeekContent(u32 cfd, u32 offset, SeekMode mode, u32 uid, Ticks ticks)
{
  if (cfd >= NUM_CONTENT_SLOTS)
    return ES_EINVAL;

  OpenedContent& entry = m_content_table[cfd];
  if (entry.m_uid != uid)
    return ES_EACCES;
  if (!entry.m_opened)
    return IPC_EINVAL;

  return fs_core_seek(m_ios.GetFSCore(), entry.m_fd, offset, static_cast<u32>(mode), ticks.Get());
}

IPCReply ESDevice::SeekContent(u32 uid, const IOCtlVRequest& request)
{
  return MakeIPCReply(IPC_OVERHEAD_TICKS, [&](Ticks ticks) -> s32 {
    if (!request.HasNumberOfValidVectors(3, 0))
      return ES_EINVAL;

    auto& system = GetSystem();
    auto& memory = system.GetMemory();
    const u32 cfd = mem_read_u32(&memory, request.in_vectors[0].address);
    const u32 offset = mem_read_u32(&memory, request.in_vectors[1].address);
    const auto mode = static_cast<SeekMode>(mem_read_u32(&memory, request.in_vectors[2].address));

    return m_core.SeekContent(cfd, offset, mode, uid, ticks);
  });
}
}  // namespace IOS::HLE
