// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/WFS/WFSI.h"

#include <cinttypes>
#include <string>
#include <utility>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <retro_miscellaneous.h>

#include "Common/CommonTypes.h"
#include "Common/FileUtil.h"
#include "Common/Logging/Log.h"
#include "Common/RFile.h"
#include "Common/StringUtil.h"
#include "Core/HW/Memmap.h"
#include "Core/IOS/ES/ES.h"
#include "Core/IOS/ES/Formats.h"
#include "Core/IOS/IOS.h"
#include "Core/IOS/WFS/WFSSRV.h"
#include "Core/System.h"

namespace
{
// Room for a WFS path: longer ones are cut
enum
{
  WFS_PATH_SIZE = 512
};

std::string TitleIdStr(u64 tid)
{
  const char id[4] = {static_cast<char>(tid >> 24), static_cast<char>(tid >> 16),
                      static_cast<char>(tid >> 8), static_cast<char>(tid)};
  return std::string(id, sizeof(id));
}

std::string GroupIdStr(u16 gid)
{
  const char id[2] = {static_cast<char>(gid >> 8), static_cast<char>(gid & 0xFF)};
  return std::string(id, sizeof(id));
}
}  // namespace

namespace IOS::HLE
{
ARCUnpacker::~ARCUnpacker()
{
  std::free(m_whole_file);
}

void ARCUnpacker::Reset()
{
  m_size = 0;
}

u8* ARCUnpacker::Append(size_t size)
{
  if (size > m_capacity - m_size)
  {
    size_t capacity = m_capacity ? m_capacity : 4096;
    while (capacity - m_size < size)
      capacity *= 2;
    u8* const grown = static_cast<u8*>(std::realloc(m_whole_file, capacity));
    if (!grown)
      return nullptr;
    m_whole_file = grown;
    m_capacity = capacity;
  }
  u8* const appended = m_whole_file + m_size;
  std::memset(appended, 0, size);
  m_size += size;
  return appended;
}

void ARCUnpacker::Extract(WriteCallback callback, void* user)
{
  // The header and the root node
  if (m_size < 0x20 + 0xC)
  {
    ERROR_LOG(IOS_WFS, "ARCUnpacker: archive is too small (%zu bytes)", m_size);
    return;
  }
  const u32 fourcc = common_read_be32(m_whole_file);
  if (fourcc != 0x55AA382D)
  {
    ERROR_LOG(IOS_WFS, "ARCUnpacker: invalid fourcc (%08x)", fourcc);
    return;
  }

  // Read the root node to get the number of nodes.
  u8* nodes_directory = m_whole_file + 0x20;
  u32 nodes_count = common_read_be32(nodes_directory + 8);
  constexpr u32 NODE_SIZE = 0xC;
  char* string_table = reinterpret_cast<char*>(nodes_directory + nodes_count * NODE_SIZE);

  // The open directories: the node index each ends at, and the length of its path in path
  struct Directory
  {
    u32 end;
    size_t path_length;
  };
  constexpr u32 MAX_DEPTH = 32;
  Directory directories[MAX_DEPTH];
  u32 depth = 1;
  directories[0].end = nodes_count;
  directories[0].path_length = 0;
  char path[PATH_MAX_LENGTH];

  for (u32 i = 1; i < nodes_count; ++i)
  {
    while (depth > 1 && i >= directories[depth - 1].end)
      depth--;
    const size_t directory_length = directories[depth - 1].path_length;
    u8* node = nodes_directory + i * NODE_SIZE;
    u32 name_offset = (node[1] << 16) | common_read_be16(node + 2);
    u32 data_offset = common_read_be32(node + 4);
    u32 size = common_read_be32(node + 8);
    const char* const basename = string_table + name_offset;
    if (directory_length == 0)
      std::snprintf(path, sizeof(path), "%s", basename);
    else
      std::snprintf(path + directory_length, sizeof(path) - directory_length, "/%s", basename);

    u8 flags = *node;
    if (flags == 1)
    {
      if (depth == MAX_DEPTH)
      {
        ERROR_LOG(IOS_WFS, "ARCUnpacker: directories nested too deep");
        return;
      }
      directories[depth].end = size;
      directories[depth].path_length = std::strlen(path);
      depth++;
    }
    else
    {
      callback(user, path, m_whole_file + data_offset, size);
    }
  }
}

void WFSIDevice::ExtractFile(void* user, const char* filename, const u8* bytes, size_t size)
{
  WFSIDevice* const device = static_cast<WFSIDevice*>(user);
  INFO_LOG(IOS_WFS, "Extract: %s (%" PRIu64 " bytes)", filename, (u64)size);

  const std::string path = WFS::NativePath(device->m_base_extract_path + '/' + filename);
  common_file_create_full_path(path.c_str());
  RFILE* const f = rfile_open(path.c_str(), "wb");
  if (!f)
  {
    ERROR_LOG(IOS_WFS, "Could not extract %s to %s", filename, path.c_str());
    return;
  }
  rfile_write(f, bytes, size);
  rfile_close(f);
}

WFSIDevice::WFSIDevice(EmulationKernel& ios, const char* device_name)
    : EmulationDevice(ios, device_name)
{
}

void WFSIDevice::SetCurrentTitleIdAndGroupId(u64 tid, u16 gid)
{
  m_current_title_id = tid;
  m_current_group_id = gid;

  m_current_title_id_str = TitleIdStr(tid);
  m_current_group_id_str = GroupIdStr(gid);
}

void WFSIDevice::SetImportTitleIdAndGroupId(u64 tid, u16 gid)
{
  m_import_title_id = tid;
  m_import_group_id = gid;

  m_import_title_id_str = TitleIdStr(tid);
  m_import_group_id_str = GroupIdStr(gid);
}

void WFSIDevice::FinalizePatchInstall()
{
  char wfs_path[WFS_PATH_SIZE];
  snprintf(wfs_path, sizeof(wfs_path), "/vol/%s/title/%s/%s", m_device_name.c_str(),
           m_current_group_id_str.c_str(), m_current_title_id_str.c_str());
  const std::string current_title_dir = wfs_path;
  const std::string patch_dir = current_title_dir + "/_patch";
  common_file_move_with_overwrite(WFS::NativePath(patch_dir).c_str(),
                                  WFS::NativePath(current_title_dir).c_str());
}

IPCReply WFSIDevice::IOCtl(const IOCtlRequest& request)
{
  char wfs_path[WFS_PATH_SIZE];
  s32 return_error_code = IPC_SUCCESS;

  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  switch (request.request)
  {
  case IOCTL_WFSI_IMPORT_TITLE_INIT:
  {
    const u32 tmd_addr = mem_read_u32(&memory, request.buffer_in);
    const u32 tmd_size = mem_read_u32(&memory, request.buffer_in + 4);

    m_patch_type = static_cast<PatchType>(mem_read_u32(&memory, request.buffer_in + 32));
    m_continue_install = mem_read_u32(&memory, request.buffer_in + 36);

    INFO_LOG(IOS_WFS, "IOCTL_WFSI_IMPORT_TITLE_INIT: patch type %u, continue install: %s",
             std::to_underlying(m_patch_type), m_continue_install ? "true" : "false");

    if (m_patch_type == PatchType::PATCH_TYPE_2)
    {
      snprintf(wfs_path, sizeof(wfs_path), "/vol/%s/title/%s/%s/content", m_device_name.c_str(),
               m_current_group_id_str.c_str(), m_current_title_id_str.c_str());
      const std::string content_dir = wfs_path;

      common_file_rename(WFS::NativePath(content_dir + "/default.dol").c_str(),
                         WFS::NativePath(content_dir + "/_default.dol").c_str());
    }

    if (!es_tmd_is_valid_size(tmd_size))
    {
      ERROR_LOG(IOS_WFS, "IOCTL_WFSI_IMPORT_TITLE_INIT: TMD size invalid (%u)", tmd_size);
      return_error_code = IPC_EINVAL;
      break;
    }
    // read into the reader straight from guest memory
    u8* const tmd_bytes = m_tmd.ResizeBytes(tmd_size);
    if (tmd_bytes)
      mem_copy_from_emu(&memory, tmd_bytes, tmd_addr, tmd_size);

    ES::TicketReader ticket;
    es_find_ticket(m_ios.GetES(), m_tmd.GetTitleId(), ES_ANY_TICKET_VERSION, ticket.GetBlob());
    if (!ticket.IsValid())
    {
      return_error_code = -11028;
      break;
    }

    u8 title_key[16];
    ticket.GetTitleKey(m_ios.GetIOSC()->is_devkit, title_key);
    aes_init(&m_aes_ctx, title_key, 16);

    SetImportTitleIdAndGroupId(m_tmd.GetTitleId(), m_tmd.GetGroupId());

    if (m_patch_type == PatchType::PATCH_TYPE_1)
      CancelPatchImport(m_continue_install);
    else if (m_patch_type == PatchType::NOT_A_PATCH)
      CancelTitleImport(m_continue_install);

    break;
  }

  case IOCTL_WFSI_PREPARE_PROFILE:
    snprintf(wfs_path, sizeof(wfs_path), "/vol/%s/tmp/", m_device_name.c_str());
    m_base_extract_path = wfs_path;
    [[fallthrough]];

  case IOCTL_WFSI_PREPARE_CONTENT:
  {
    const char* ioctl_name = request.request == IOCTL_WFSI_PREPARE_PROFILE ?
                                 "IOCTL_WFSI_PREPARE_PROFILE" :
                                 "IOCTL_WFSI_PREPARE_CONTENT";

    // Initializes the IV from the index of the content in the TMD contents.
    const u32 content_id = mem_read_u32(&memory, request.buffer_in + 8);
    es_content_t content_info;
    if (!m_tmd.FindContentById(content_id, &content_info))
    {
      WARN_LOG(IOS_WFS, "%s: Content id %08x not found", ioctl_name, content_id);
      return_error_code = -10003;
      break;
    }

    memset(m_aes_iv, 0, sizeof(m_aes_iv));
    m_aes_iv[0] = content_info.index >> 8;
    m_aes_iv[1] = content_info.index & 0xFF;
    INFO_LOG(IOS_WFS, "%s: Content id %08x found at index %u", ioctl_name, content_id,
             (unsigned)content_info.index);

    m_arc_unpacker.Reset();
    break;
  }

  case IOCTL_WFSI_IMPORT_PROFILE:
  case IOCTL_WFSI_IMPORT_CONTENT:
  {
    const char* ioctl_name = request.request == IOCTL_WFSI_IMPORT_PROFILE ?
                                 "IOCTL_WFSI_IMPORT_PROFILE" :
                                 "IOCTL_WFSI_IMPORT_CONTENT";

    const u32 content_id = mem_read_u32(&memory, request.buffer_in + 0xC);
    const u32 input_ptr = mem_read_u32(&memory, request.buffer_in + 0x10);
    const u32 input_size = mem_read_u32(&memory, request.buffer_in + 0x14);
    INFO_LOG(IOS_WFS, "%s: %08x bytes of data at %08x from content id %u", ioctl_name, input_size,
             input_ptr, content_id);

    const u8* const input = mem_get_pointer_for_range(&memory, input_ptr, input_size);
    // data that is not in emulated memory is not imported
    if (!input && input_size != 0)
    {
      return_error_code = WFS_EINVAL;
      break;
    }
    // Decrypted straight onto the end of the archive; a ragged size is left zeroed
    u8* const decrypted = m_arc_unpacker.Append(input_size);
    if (!decrypted)
    {
      return_error_code = WFS_EINVAL;
      break;
    }
    if (input_size % AES_BLOCK_SIZE == 0)
      aes_cbc_decrypt(&m_aes_ctx, m_aes_iv, input, decrypted, input_size);
    break;
  }

  case IOCTL_WFSI_IMPORT_CONTENT_END:
  case IOCTL_WFSI_IMPORT_PROFILE_END:
  {
    const char* ioctl_name = request.request == IOCTL_WFSI_IMPORT_PROFILE_END ?
                                 "IOCTL_WFSI_IMPORT_PROFILE_END" :
                                 "IOCTL_WFSI_IMPORT_CONTENT_END";
    INFO_LOG(IOS_WFS, "%s", ioctl_name);

    m_arc_unpacker.Extract(ExtractFile, this);

    // Technically not needed, but let's not keep large buffers in RAM for no
    // reason if we can avoid it.
    m_arc_unpacker.Reset();
    break;
  }

  case IOCTL_WFSI_FINALIZE_TITLE_INSTALL:
  {
    std::string tmd_path;

    switch (m_patch_type)
    {
    case PATCH_TYPE_2:
    {
      // Delete content's default.dol
      snprintf(wfs_path, sizeof(wfs_path), "/vol/%s/title/%s/%s/content/", m_device_name.c_str(),
               m_current_group_id_str.c_str(), m_current_title_id_str.c_str());
      const std::string title_content_dir = wfs_path;
      common_file_delete(WFS::NativePath(title_content_dir + "default.dol").c_str());

      // Copy content's _default.dol to patch's directory
      snprintf(wfs_path, sizeof(wfs_path), "/vol/%s/title/%s/%s/_patch/", m_device_name.c_str(),
               m_current_group_id_str.c_str(), m_current_title_id_str.c_str());
      const std::string patch_dir = wfs_path;
      const std::string patch_content_dir = patch_dir + "content/";
      common_file_create_dir(WFS::NativePath(patch_dir).c_str());
      common_file_create_dir(WFS::NativePath(patch_content_dir).c_str());
      common_file_rename(WFS::NativePath(title_content_dir + "_default.dol").c_str(),
                         WFS::NativePath(patch_content_dir + "default.dol").c_str());

      FinalizePatchInstall();
      [[fallthrough]];
    }
    case PATCH_TYPE_1:
    {
      snprintf(wfs_path, sizeof(wfs_path), "/vol/%s/title/%s/%s/_patch", m_device_name.c_str(),
               m_current_group_id_str.c_str(), m_current_title_id_str.c_str());
      const std::string patch_dir = wfs_path;
      common_file_delete_dir_recursively(WFS::NativePath(patch_dir).c_str());

      snprintf(wfs_path, sizeof(wfs_path), "/vol/%s/title/%s/%s/meta/%016" PRIx64 ".tmd",
               m_device_name.c_str(), m_current_group_id_str.c_str(),
               m_current_title_id_str.c_str(), (u64)m_import_title_id);
      tmd_path = wfs_path;
      break;
    }
    case NOT_A_PATCH:
    {
      snprintf(wfs_path, sizeof(wfs_path), "/vol/%s/_install/%s", m_device_name.c_str(),
               m_import_title_id_str.c_str());
      const std::string title_install_dir = wfs_path;
      snprintf(wfs_path, sizeof(wfs_path), "/vol/%s/title/%s/%s", m_device_name.c_str(),
               m_import_group_id_str.c_str(), m_import_title_id_str.c_str());
      const std::string title_final_dir = wfs_path;
      common_file_rename(WFS::NativePath(title_install_dir).c_str(),
                         WFS::NativePath(title_final_dir).c_str());

      snprintf(wfs_path, sizeof(wfs_path), "/vol/%s/title/%s/%s/meta/%016" PRIx64 ".tmd",
               m_device_name.c_str(), m_import_group_id_str.c_str(), m_import_title_id_str.c_str(),
               (u64)m_import_title_id);
      tmd_path = wfs_path;
      break;
    }
    }

    size_t tmd_size;
    const u8* const tmd_bytes = m_tmd.GetBytes(&tmd_size);
    filestream_write_file(WFS::NativePath(tmd_path).c_str(), tmd_bytes, s64(tmd_size));
    break;
  }

  case IOCTL_WFSI_FINALIZE_PATCH_INSTALL:
  {
    INFO_LOG(IOS_WFS, "IOCTL_WFSI_FINALIZE_PATCH_INSTALL");
    if (m_patch_type != NOT_A_PATCH)
      FinalizePatchInstall();
    break;
  }

  case IOCTL_WFSI_DELETE_TITLE:
    // Bytes 0-4: ??
    // Bytes 4-8: game id
    // Bytes 1c-1e: title id?
    WARN_LOG(IOS_WFS, "IOCTL_WFSI_DELETE_TITLE: unimplemented");
    break;

  case IOCTL_WFSI_CHANGE_TITLE:
  {
    const u64 title_id = mem_read_u64(&memory, request.buffer_in);
    const u16 group_id = mem_read_u16(&memory, request.buffer_in + 0x1C);

    // TODO: Handle permissions
    SetCurrentTitleIdAndGroupId(title_id, group_id);

    // Change home directory
    snprintf(wfs_path, sizeof(wfs_path), "/vol/%s/title/%s/%s/", m_device_name.c_str(),
             m_current_group_id_str.c_str(), m_current_title_id_str.c_str());
    const std::string homedir_path = wfs_path;
    const u16 homedir_path_len = static_cast<u16>(homedir_path.size());
    INFO_LOG(IOS_WFS, "IOCTL_WFSI_CHANGE_TITLE: %s (path_len: %#x)", homedir_path.c_str(),
             (unsigned)homedir_path_len);

    return_error_code = -3;
    if (homedir_path_len > 0x1FD)
      break;
    auto device = GetEmulationKernel().GetDeviceByName("/dev/usb/wfssrv");
    if (!device)
      break;
    static_cast<WFSSRVDevice*>(device)->SetHomeDir(homedir_path);
    return_error_code = IPC_SUCCESS;
    break;
  }

  case IOCTL_WFSI_GET_VERSION:
    INFO_LOG(IOS_WFS, "IOCTL_WFSI_GET_VERSION");
    mem_write_u32(&memory, 0x20, request.buffer_out);
    break;

  case IOCTL_WFSI_IMPORT_TITLE_CANCEL:
  {
    INFO_LOG(IOS_WFS, "IOCTL_WFSI_IMPORT_TITLE_CANCEL");

    const bool continue_install = mem_read_u32(&memory, request.buffer_in) != 0;
    if (m_patch_type == PatchType::NOT_A_PATCH)
      return_error_code = CancelTitleImport(continue_install);
    else if (m_patch_type == PatchType::PATCH_TYPE_1 || m_patch_type == PatchType::PATCH_TYPE_2)
      return_error_code = CancelPatchImport(continue_install);
    else
      return_error_code = WFS_EINVAL;

    m_tmd = {};
    break;
  }

  case IOCTL_WFSI_INIT:
  {
    INFO_LOG(IOS_WFS, "IOCTL_WFSI_INIT");
    if (!m_ios.GetES()->active)
    {
      ERROR_LOG(IOS_WFS, "IOCTL_WFSI_INIT: Could not get title id.");
      return_error_code = IPC_EINVAL;
      break;
    }

    ES::TMDReader tmd;
    es_find_tmd(m_ios.GetES(), es_active_title_id(m_ios.GetES()), tmd.GetBlob(), nullptr);
    if (!tmd.IsValid())
    {
      ERROR_LOG(IOS_WFS, "IOCTL_WFSI_INIT: The title is not installed.");
      return_error_code = IPC_EINVAL;
      break;
    }
    SetCurrentTitleIdAndGroupId(tmd.GetTitleId(), tmd.GetGroupId());
    break;
  }

  case IOCTL_WFSI_SET_DEVICE_NAME:
    INFO_LOG(IOS_WFS, "IOCTL_WFSI_SET_DEVICE_NAME");
    m_device_name = mem_get_string(&memory, request.buffer_in, 0);
    break;

  case IOCTL_WFSI_APPLY_TITLE_PROFILE:
  {
    INFO_LOG(IOS_WFS, "IOCTL_WFSI_APPLY_TITLE_PROFILE");

    if (m_patch_type == NOT_A_PATCH)
    {
      snprintf(wfs_path, sizeof(wfs_path), "/vol/%s/_install", m_device_name.c_str());
      const std::string install_directory = wfs_path;
      if (!m_continue_install &&
          common_file_is_directory(WFS::NativePath(install_directory).c_str()))
      {
        common_file_delete_dir_recursively(WFS::NativePath(install_directory).c_str());
      }

      snprintf(wfs_path, sizeof(wfs_path), "%s/%s/content", install_directory.c_str(),
               m_import_title_id_str.c_str());
      m_base_extract_path = wfs_path;
      common_file_create_full_path(WFS::NativePath(m_base_extract_path).c_str());
      common_file_create_dir(WFS::NativePath(m_base_extract_path).c_str());

      for (const auto dir : {"work", "meta", "save"})
      {
        snprintf(wfs_path, sizeof(wfs_path), "%s/%s/%s", install_directory.c_str(),
                 m_import_title_id_str.c_str(), dir);
        const std::string path = wfs_path;
        common_file_create_dir(WFS::NativePath(path).c_str());
      }

      snprintf(wfs_path, sizeof(wfs_path), "/vol/%s/title/%s", m_device_name.c_str(),
               m_import_group_id_str.c_str());
      const std::string group_path = wfs_path;
      common_file_create_full_path(WFS::NativePath(group_path).c_str());
      common_file_create_dir(WFS::NativePath(group_path).c_str());
    }
    else
    {
      snprintf(wfs_path, sizeof(wfs_path), "/vol/%s/title/%s/%s/_patch/content",
               m_device_name.c_str(), m_current_group_id_str.c_str(),
               m_current_title_id_str.c_str());
      m_base_extract_path = wfs_path;
      common_file_create_full_path(WFS::NativePath(m_base_extract_path).c_str());
      common_file_create_dir(WFS::NativePath(m_base_extract_path).c_str());
    }

    break;
  }

  case IOCTL_WFSI_GET_TMD:
  {
    const u64 subtitle_id = mem_read_u64(&memory, request.buffer_in);
    const u32 address = mem_read_u32(&memory, request.buffer_in + 24);
    INFO_LOG(IOS_WFS, "IOCTL_WFSI_GET_TMD: subtitle ID %016" PRIx64, (u64)subtitle_id);

    u32 tmd_size;
    return_error_code =
        GetTmd(m_current_group_id, m_current_title_id, subtitle_id, address, &tmd_size);
    mem_write_u32(&memory, tmd_size, request.buffer_out);
    break;
  }

  case IOCTL_WFSI_GET_TMD_ABSOLUTE:
  {
    const u64 subtitle_id = mem_read_u64(&memory, request.buffer_in);
    const u32 address = mem_read_u32(&memory, request.buffer_in + 24);
    const u16 group_id = mem_read_u16(&memory, request.buffer_in + 36);
    const u32 title_id = mem_read_u32(&memory, request.buffer_in + 32);
    INFO_LOG(IOS_WFS, "IOCTL_WFSI_GET_TMD_ABSOLUTE: tid %08x, gid %04x, subtitle ID %016" PRIx64,
             title_id, (unsigned)group_id, (u64)subtitle_id);

    u32 tmd_size;
    return_error_code = GetTmd(group_id, title_id, subtitle_id, address, &tmd_size);
    mem_write_u32(&memory, tmd_size, request.buffer_out);
    break;
  }

  case IOCTL_WFSI_SET_FST_BUFFER:
  {
    INFO_LOG(IOS_WFS, "IOCTL_WFSI_SET_FST_BUFFER: address %08x, size %08x", request.buffer_in,
             request.buffer_in_size);
    break;
  }

  case IOCTL_WFSI_NOOP:
    break;

  case IOCTL_WFSI_LOAD_DOL:
  {
    snprintf(wfs_path, sizeof(wfs_path), "/vol/%s/title/%s/%s/content", m_device_name.c_str(),
             m_current_group_id_str.c_str(), m_current_title_id_str.c_str());
    std::string path = wfs_path;

    const u32 dol_addr = mem_read_u32(&memory, request.buffer_in + 0x18);
    const u32 max_dol_size = mem_read_u32(&memory, request.buffer_in + 0x14);
    const u16 dol_extension_id = mem_read_u16(&memory, request.buffer_in + 0x1e);

    if (dol_extension_id == 0)
    {
      path += "/default.dol";
    }
    else
    {
      snprintf(wfs_path, sizeof(wfs_path), "/extension%u.dol", (unsigned)dol_extension_id);
      path += wfs_path;
    }

    INFO_LOG(IOS_WFS, "IOCTL_WFSI_LOAD_DOL: loading %s at address %08x (size %u)", path.c_str(),
             dol_addr, max_dol_size);

    RFILE* const fp = rfile_open(WFS::NativePath(path).c_str(), "rb");
    if (!fp)
    {
      WARN_LOG(IOS_WFS, "IOCTL_WFSI_LOAD_DOL: no such file or directory: %s", path.c_str());
      return_error_code = WFS_ENOENT;
      break;
    }

    const auto real_dol_size = static_cast<u32>(rfile_size(fp));
    if (dol_addr == 0)
    {
      // Write the expected size to the size parameter, in the input.
      mem_write_u32(&memory, real_dol_size, request.buffer_in + 0x14);
    }
    else
    {
      u8* const dol = mem_get_pointer_for_range(&memory, dol_addr, max_dol_size);
      // the DOL is read into emulated memory, or not at all
      if (!dol)
      {
        rfile_close(fp);
        return_error_code = WFS_EINVAL;
        break;
      }
      filestream_read(fp, dol, max_dol_size);
    }
    rfile_close(fp);
    mem_write_u32(&memory, real_dol_size, request.buffer_out);
    break;
  }

  case IOCTL_WFSI_CHECK_HAS_SPACE:
    WARN_LOG(IOS_WFS, "IOCTL_WFSI_CHECK_HAS_SPACE: returning true");

    // TODO(wfs): implement this properly.
    //       1 is returned if there is free space, 0 otherwise.
    //
    // WFSI builds a path depending on the import state
    //   /vol/VOLUME_ID/title/GROUP_ID/GAME_ID
    //   /vol/VOLUME_ID/_install/GAME_ID
    // then removes everything after the last path separator ('/')
    // it then calls WFSISrvGetFreeBlkNum (ioctl 0x5a, aliased to 0x5b) with that path.
    // If the ioctl fails, WFSI returns 0.
    // If the ioctl succeeds, WFSI returns 0 or 1 depending on the three u32s in the input buffer
    // and the three u32s returned by WFSSRV (TODO: figure out what it does)
    return_error_code = 1;
    break;

  default:
    // TODO(wfs): Should be returning an error. However until we have
    // everything properly stubbed it's easier to simulate the methods
    // succeeding.
    request.DumpUnknown(system, GetDeviceName(), COMMON_LOG_IOS_WFS, COMMON_LOG_LWARNING);
    mem_memset(&memory, request.buffer_out, 0, request.buffer_out_size);
    break;
  }

  return IPCReply(return_error_code);
}

u32 WFSIDevice::GetTmd(u16 group_id, u32 title_id, u64 subtitle_id, u32 address, u32* size) const
{
  char wfs_path[WFS_PATH_SIZE];
  snprintf(wfs_path, sizeof(wfs_path), "/vol/%s/title/%s/%s/meta/%016" PRIx64 ".tmd",
           m_device_name.c_str(), GroupIdStr(group_id).c_str(), TitleIdStr(title_id).c_str(),
           (u64)subtitle_id);
  const std::string path = wfs_path;
  RFILE* const fp = rfile_open(WFS::NativePath(path).c_str(), "rb");
  if (!fp)
  {
    WARN_LOG(IOS_WFS, "GetTmd: no such file or directory: %s", path.c_str());
    return WFS_ENOENT;
  }
  *size = static_cast<u32>(rfile_size(fp));
  u32 result = IPC_SUCCESS;
  if (address)
  {
    auto& system = GetSystem();
    auto& memory = system.GetMemory();
    u8* const tmd = mem_get_pointer_for_range(&memory, address, *size);
    // the TMD is read into emulated memory, or not at all
    if (!tmd)
      result = WFS_EINVAL;
    else
      rfile_read(fp, tmd, *size);
  }
  rfile_close(fp);
  return result;
}

static s32 DeleteTemporaryFiles(const char* device_name, u64 title_id)
{
  char wfs_path[WFS_PATH_SIZE];
  snprintf(wfs_path, sizeof(wfs_path), "/vol/%s/tmp/%016" PRIx64 ".ini", device_name,
           (u64)title_id);
  common_file_delete(WFS::NativePath(wfs_path).c_str());
  snprintf(wfs_path, sizeof(wfs_path), "/vol/%s/tmp/%016" PRIx64 ".ppcini", device_name,
           (u64)title_id);
  common_file_delete(WFS::NativePath(wfs_path).c_str());
  return IPC_SUCCESS;
}

s32 WFSIDevice::CancelTitleImport(bool continue_install)
{
  char wfs_path[WFS_PATH_SIZE];
  m_arc_unpacker.Reset();

  if (!continue_install)
  {
    snprintf(wfs_path, sizeof(wfs_path), "/vol/%s/_install", m_device_name.c_str());
    common_file_delete_dir_recursively(WFS::NativePath(wfs_path).c_str());
  }

  DeleteTemporaryFiles(m_device_name.c_str(), m_import_title_id);

  return IPC_SUCCESS;
}

s32 WFSIDevice::CancelPatchImport(bool continue_install)
{
  char wfs_path[WFS_PATH_SIZE];
  m_arc_unpacker.Reset();

  if (!continue_install)
  {
    snprintf(wfs_path, sizeof(wfs_path), "/vol/%s/title/%s/%s/_patch", m_device_name.c_str(),
             m_current_group_id_str.c_str(), m_current_title_id_str.c_str());
    common_file_delete_dir_recursively(WFS::NativePath(wfs_path).c_str());

    if (m_patch_type == PatchType::PATCH_TYPE_2)
    {
      // Move back _default.dol to default.dol.
      snprintf(wfs_path, sizeof(wfs_path), "/vol/%s/title/%s/%s/content", m_device_name.c_str(),
               m_current_group_id_str.c_str(), m_current_title_id_str.c_str());
      const std::string content_dir = wfs_path;
      common_file_rename(WFS::NativePath(content_dir + "/_default.dol").c_str(),
                         WFS::NativePath(content_dir + "/default.dol").c_str());
    }
  }

  DeleteTemporaryFiles(m_device_name.c_str(), m_current_title_id);

  return IPC_SUCCESS;
}
}  // namespace IOS::HLE
