/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/USB/Bluetooth/BTInfo.h"

#include <stdlib.h>
#include <string.h>

#include <streams/file_stream.h>

#include "Common/CommonPaths.h"
#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/RFile.h"

/* On the heap, freed with free(); NULL when out of memory */
static char *bt_info_backup_path(void)
{
   static const char name[]     = DIR_SEP WII_BTDINF_BACKUP;
   const char *const config_dir = common_file_user_path(D_CONFIG_IDX);
   const size_t dir_length      = strlen(config_dir);
   char *const path             = (char*)malloc(dir_length + sizeof(name));
   if (path)
   {
      memcpy(path, config_dir, dir_length);
      memcpy(path + dir_length, name, sizeof(name));
   }
   return path;
}

void bt_info_back_up(const sysconf_t *conf)
{
   char *const path = bt_info_backup_path();
   if (path && !common_file_exists(path))
   {
      /* written even without the section, to mark that the backup was made */
      const sysconf_entry_t *const section = sysconf_find(conf, "BT.DINF");
      if (!filestream_write_file(path, section ? (const void*)section->bytes : "",
               section ? section->size : 0) && section)
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
               "Failed to back up BT.DINF section");
   }
   free(path);
}

void bt_info_restore(sysconf_t *conf)
{
   char *const path    = bt_info_backup_path();
   RFILE *const backup = path ? rfile_open(path, "rb") : NULL;
   if (backup)
   {
      sysconf_entry_t *const section = sysconf_find_or_add(conf, "BT.DINF",
            SYSCONF_ENTRY_BIG_ARRAY);
      const bool read                = section && rfile_read(backup, section->bytes, section->size);
      rfile_close(backup);
      if (read)
         common_file_delete(path);
      else
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
               "Failed to read backed up BT.DINF section");
   }
   free(path);
}
