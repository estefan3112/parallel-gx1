// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>
#include <memory>
#include <string>

#include <crypto/crypto.h>

#include "Common/CommonTypes.h"
#include "Core/IOS/Device.h"
#include "Core/IOS/ES/Formats.h"
#include "Core/IOS/IosKernel.h"

namespace IOS::HLE
{
class ARCUnpacker
{
public:
  ARCUnpacker() = default;
  ~ARCUnpacker();
  ARCUnpacker(const ARCUnpacker&) = delete;
  ARCUnpacker& operator=(const ARCUnpacker&) = delete;
  void Reset();

  // size zeroed bytes at the end of the archive, or nullptr when out of memory
  u8* Append(size_t size);

  // Hands each file to callback: its path and its octets, which stay valid until it returns
  typedef void (*WriteCallback)(void* user, const char* filename, const u8* bytes, size_t size);
  void Extract(WriteCallback callback, void* user);

private:
  // Grown by doubling and kept across Reset
  u8* m_whole_file = nullptr;
  size_t m_size = 0;
  size_t m_capacity = 0;
};

class WFSIDevice : public Device
{
public:
  WFSIDevice(ios_kernel_t* ios, const char* device_name);

  IPCReply IOCtl(const IOCtlRequest& request);

private:
  u32 GetTmd(u16 group_id, u32 title_id, u64 subtitle_id, u32 address, u32* size) const;

  void SetCurrentTitleIdAndGroupId(u64 tid, u16 gid);
  void SetImportTitleIdAndGroupId(u64 tid, u16 gid);
  void FinalizePatchInstall();

  s32 CancelTitleImport(bool continue_install);
  s32 CancelPatchImport(bool continue_install);

  std::string m_device_name;

  struct aes_ctx m_aes_ctx
  {
  };
  u8 m_aes_iv[0x10] = {};

  ES::TMDReader m_tmd;
  std::string m_base_extract_path;
  static void ExtractFile(void* user, const char* filename, const u8* bytes, size_t size);

  u64 m_current_title_id = 0;
  std::string m_current_title_id_str;
  u16 m_current_group_id = 0;
  std::string m_current_group_id_str;
  u64 m_import_title_id = 0;
  std::string m_import_title_id_str;
  u16 m_import_group_id = 0;
  std::string m_import_group_id_str;

  // Set on IMPORT_TITLE_INIT when the next profile application should not delete
  // temporary install files.
  bool m_continue_install = false;

  // Set on IMPORT_TITLE_INIT to indicate that the install is a patch and not a
  // standalone title.
  enum PatchType
  {
    NOT_A_PATCH,
    PATCH_TYPE_1,
    PATCH_TYPE_2,
  };
  PatchType m_patch_type = NOT_A_PATCH;

  ARCUnpacker m_arc_unpacker;

  enum
  {
    IOCTL_WFSI_IMPORT_TITLE_INIT = 0x02,

    IOCTL_WFSI_PREPARE_CONTENT = 0x03,
    IOCTL_WFSI_IMPORT_CONTENT = 0x04,
    IOCTL_WFSI_IMPORT_CONTENT_END = 0x05,

    IOCTL_WFSI_FINALIZE_TITLE_INSTALL = 0x06,

    IOCTL_WFSI_DELETE_TITLE = 0x17,
    IOCTL_WFSI_CHANGE_TITLE = 0x18,

    IOCTL_WFSI_GET_VERSION = 0x1b,

    IOCTL_WFSI_IMPORT_TITLE_CANCEL = 0x2f,

    IOCTL_WFSI_INIT = 0x81,
    IOCTL_WFSI_SET_DEVICE_NAME = 0x82,

    IOCTL_WFSI_PREPARE_PROFILE = 0x86,
    IOCTL_WFSI_IMPORT_PROFILE = 0x87,
    IOCTL_WFSI_IMPORT_PROFILE_END = 0x88,

    IOCTL_WFSI_APPLY_TITLE_PROFILE = 0x89,

    IOCTL_WFSI_GET_TMD = 0x8a,
    IOCTL_WFSI_GET_TMD_ABSOLUTE = 0x8b,

    IOCTL_WFSI_SET_FST_BUFFER = 0x8e,

    IOCTL_WFSI_NOOP = 0x8f,

    IOCTL_WFSI_LOAD_DOL = 0x90,

    IOCTL_WFSI_FINALIZE_PATCH_INSTALL = 0x91,

    IOCTL_WFSI_CHECK_HAS_SPACE = 0x95,
  };
};
}  // namespace IOS::HLE
