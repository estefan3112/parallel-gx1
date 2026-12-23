// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/USB/Bluetooth/BTBase.h"

#include <cstring>
#include <string>
#include <vector>

#include "Common/CommonPaths.h"
#include "Common/CommonTypes.h"
#include "Common/FileUtil.h"
#include "Common/Logging/Log.h"
#include "Common/RFile.h"
#include "Core/SysConf.h"

namespace IOS::HLE
{
void BackUpBTInfoSection(const SysConf* sysconf)
{
  const std::string filename =
      std::string(common_file_user_path(D_CONFIG_IDX)) + DIR_SEP WII_BTDINF_BACKUP;
  if (common_file_exists(filename.c_str()))
    return;
  /* created even without the section, as a marker that the backup was made */
  const SysConf::Entry* btdinf = sysconf->GetEntry("BT.DINF");
  if (!btdinf)
  {
    filestream_write_file(filename.c_str(), "", 0);
    return;
  }

  if (!filestream_write_file(filename.c_str(), btdinf->bytes, btdinf->size))
    ERROR_LOG(IOS_WIIMOTE, "Failed to back up BT.DINF section");
}

void RestoreBTInfoSection(SysConf* sysconf)
{
  const std::string filename =
      std::string(common_file_user_path(D_CONFIG_IDX)) + DIR_SEP WII_BTDINF_BACKUP;
  {
    RFILE* const backup = rfile_open(filename.c_str(), "rb");
    if (!backup)
      return;
    SysConf::Entry* const section =
        sysconf->GetOrAddEntry("BT.DINF", SysConf::Entry::Type::BigArray);
    const bool read = section && rfile_read(backup, section->bytes, section->size);
    rfile_close(backup);
    if (!read)
    {
      ERROR_LOG(IOS_WIIMOTE, "Failed to read backed up BT.DINF section");
      return;
    }
  }

  common_file_delete(filename.c_str());
}
}  // namespace IOS::HLE
