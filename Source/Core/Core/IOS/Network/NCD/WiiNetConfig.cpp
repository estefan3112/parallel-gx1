// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/Network/NCD/WiiNetConfig.h"

#include <cstring>

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Core/HW/Memmap.h"
#include "Core/IOS/FS/FileSystem.h"
#include "Core/IOS/IosKernel.h"
#include "Core/IOS/Uids.h"

namespace IOS::HLE::Net
{
static const std::string CONFIG_PATH = "/shared2/sys/net/02/config.dat";

WiiNetConfig::WiiNetConfig() = default;

void WiiNetConfig::ReadConfig(nand_fs_t* fs)
{
  {
    const auto file = FS::OpenFile(fs, CONFIG_PATH.c_str(), NAND_FS_READ);
    if (file && file.Read(&m_data, 1))
      return;
  }
  ResetConfig(fs);
}

void WiiNetConfig::WriteConfig(nand_fs_t* fs) const
{
  constexpr nand_fs_modes_t public_modes{NAND_FS_READ_WRITE, NAND_FS_READ_WRITE,
                                         NAND_FS_READ_WRITE};
  nand_fs_create_full_path(fs, IOS_PID_NCD, IOS_PID_NCD, CONFIG_PATH.c_str(), 0, public_modes);
  const auto file =
      FS::CreateAndOpenFile(fs, IOS_PID_NCD, IOS_PID_NCD, CONFIG_PATH.c_str(), public_modes);
  if (!file || !file.Write(&m_data, 1))
    ERROR_LOG(IOS_NET, "Failed to write config");
}

void WiiNetConfig::ResetConfig(nand_fs_t* fs)
{
  nand_fs_delete(fs, IOS_PID_NCD, IOS_PID_NCD, CONFIG_PATH.c_str());

  memset(&m_data, 0, sizeof(m_data));
  m_data.connType = ConfigData::IF_WIRED;
  m_data.connection[0].flags =
      ConnectionSettings::WIRED_IF | ConnectionSettings::DNS_DHCP | ConnectionSettings::IP_DHCP |
      ConnectionSettings::CONNECTION_TEST_OK | ConnectionSettings::CONNECTION_SELECTED;

  WriteConfig(fs);
}

void WiiNetConfig::WriteToMem(memory_manager_t& memory, const u32 address) const
{
  mem_copy_to_emu(&memory, address, &m_data, sizeof(m_data));
}

void WiiNetConfig::ReadFromMem(const memory_manager_t& memory, const u32 address)
{
  mem_copy_from_emu(&memory, &m_data, address, sizeof(m_data));
}
}  // namespace IOS::HLE::Net
