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
void BackUpBTInfoSection(const sysconf_t* conf)
{
  const std::string filename =
      std::string(common_file_user_path(D_CONFIG_IDX)) + DIR_SEP WII_BTDINF_BACKUP;
  if (common_file_exists(filename.c_str()))
    return;
  /* created even without the section, as a marker that the backup was made */
  const sysconf_entry_t* btdinf = sysconf_find(conf, "BT.DINF");
  if (!btdinf)
  {
    filestream_write_file(filename.c_str(), "", 0);
    return;
  }

  if (!filestream_write_file(filename.c_str(), btdinf->bytes, btdinf->size))
    ERROR_LOG(IOS_WIIMOTE, "Failed to back up BT.DINF section");
}

void RestoreBTInfoSection(sysconf_t* conf)
{
  const std::string filename =
      std::string(common_file_user_path(D_CONFIG_IDX)) + DIR_SEP WII_BTDINF_BACKUP;
  {
    RFILE* const backup = rfile_open(filename.c_str(), "rb");
    if (!backup)
      return;
    sysconf_entry_t* const section = sysconf_find_or_add(conf, "BT.DINF", SYSCONF_ENTRY_BIG_ARRAY);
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
