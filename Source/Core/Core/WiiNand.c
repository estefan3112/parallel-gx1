/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/WiiNand.h"

#include <stdlib.h>

#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"

#define SYSCONF_PATH "/shared2/sys/SYSCONF"
#define SYSCONF_TEMP_PATH "/tmp/SYSCONF"

static const nand_fs_modes_t public_modes = {
   NAND_FS_READ_WRITE, NAND_FS_READ_WRITE, NAND_FS_READ_WRITE
};

nand_fs_t *wii_nand_open(void)
{
   nand_fs_t *const fs = nand_fs_new(common_file_user_path(D_WIIROOT_IDX));
   if (fs)
   {
      wii_nand_clear_tmp(fs);
      wii_nand_create_directories(fs);
   }
   return fs;
}

void wii_nand_clear_tmp(nand_fs_t *fs)
{
   if (nand_fs_delete(fs, 0, 0, "/tmp") == NAND_FS_SUCCESS)
      nand_fs_create_directory(fs, 0, 0, "/tmp", 0, public_modes);
}

void wii_nand_create_directories(nand_fs_t *fs)
{
   static const struct
   {
      const char *path;
      nand_fs_modes_t modes;
      uint32_t uid;
      uint16_t gid;
   } directories[] = {
      { "/sys", { NAND_FS_READ_WRITE, NAND_FS_READ_WRITE, NAND_FS_NONE }, 0, 0 },
      { "/ticket", { NAND_FS_READ_WRITE, NAND_FS_READ_WRITE, NAND_FS_NONE }, 0, 0 },
      { "/title", { NAND_FS_READ_WRITE, NAND_FS_READ_WRITE, NAND_FS_READ }, 0, 0 },
      { "/shared1", { NAND_FS_READ_WRITE, NAND_FS_READ_WRITE, NAND_FS_NONE }, 0, 0 },
      { "/shared2", { NAND_FS_READ_WRITE, NAND_FS_READ_WRITE, NAND_FS_READ_WRITE }, 0, 0 },
      { "/tmp", { NAND_FS_READ_WRITE, NAND_FS_READ_WRITE, NAND_FS_READ_WRITE }, 0, 0 },
      { "/import", { NAND_FS_READ_WRITE, NAND_FS_READ_WRITE, NAND_FS_NONE }, 0, 0 },
      { "/meta", { NAND_FS_READ_WRITE, NAND_FS_READ_WRITE, NAND_FS_READ_WRITE },
         WII_SYSTEM_MENU_UID, WII_SYSTEM_MENU_GID },
      { "/wfs", { NAND_FS_READ_WRITE, NAND_FS_NONE, NAND_FS_NONE }, 19, 19 } /* unknown */
   };
   size_t i;

   for (i = 0; i < sizeof(directories) / sizeof(directories[0]); i++)
   {
      /* ES makes them, and does so as uid 0 */
      const nand_fs_result_t result = nand_fs_create_directory(fs, 0, 0, directories[i].path, 0,
            directories[i].modes);
      if (result != NAND_FS_SUCCESS && result != NAND_FS_ALREADY_EXISTS)
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_ES, __FILE__, __LINE__,
               "Failed to create %s: error %d", directories[i].path,
               (int)nand_fs_ipc_result(result));
      nand_fs_set_metadata(fs, 0, directories[i].path, directories[i].uid, directories[i].gid, 0,
            directories[i].modes);
   }
}

bool wii_nand_load_sysconf(nand_fs_t *fs, sysconf_t *conf)
{
   uint32_t fd;

   sysconf_init(conf);
   if (nand_fs_open(fs, SYSCONF_PATH, NAND_FS_READ, &fd) == NAND_FS_SUCCESS)
   {
      nand_fs_file_status_t status;
      uint32_t size  = 0;
      uint8_t *image = NULL;

      if (nand_fs_get_file_status(fs, fd, &status) == NAND_FS_SUCCESS
            && status.size == SYSCONF_SIZE)
         image = (uint8_t*)malloc(SYSCONF_SIZE);
      if (image)
         nand_fs_read(fs, fd, image, SYSCONF_SIZE, &size);
      nand_fs_close(fs, fd);
      if (size != SYSCONF_SIZE)
         free(image);
      else if (sysconf_parse(conf, image)) /* takes it */
         return true;
   }
   common_log(COMMON_LOG_LWARNING, COMMON_LOG_CORE, __FILE__, __LINE__,
         "No valid SYSCONF detected. Creating a new one.");
   sysconf_add_defaults(conf);
   return false;
}

bool wii_nand_save_sysconf(nand_fs_t *fs, const sysconf_t *conf)
{
   uint8_t *const image    = (uint8_t*)malloc(SYSCONF_SIZE);
   nand_fs_result_t result = NAND_FS_UNKNOWN_ERROR;
   uint32_t size;
   uint32_t fd;

   if (!image)
      return false;
   sysconf_write(conf, image);
   if (nand_fs_create_and_open(fs, WII_SYSTEM_MENU_UID, WII_SYSTEM_MENU_GID, SYSCONF_TEMP_PATH,
            public_modes, &fd) == NAND_FS_SUCCESS)
   {
      result = nand_fs_write(fs, fd, image, SYSCONF_SIZE, &size);
      nand_fs_close(fs, fd);
   }
   free(image);
   if (result != NAND_FS_SUCCESS)
      return false;
   nand_fs_create_directory(fs, WII_SYSTEM_MENU_UID, WII_SYSTEM_MENU_GID, "/shared2/sys", 0,
         public_modes);
   return nand_fs_rename(fs, WII_SYSTEM_MENU_UID, WII_SYSTEM_MENU_GID, SYSCONF_TEMP_PATH,
         SYSCONF_PATH) == NAND_FS_SUCCESS;
}

bool wii_nand_create_shop_logs(nand_fs_t *fs)
{
   static const char *const paths[] = {
      "/shared2/ec/shopsetu.log", "/shared2/succession/shop.log"
   };
   static const uint8_t empty[32] = { 0 };
   size_t i;

   for (i = 0; i < sizeof(paths) / sizeof(paths[0]); i++)
   {
      nand_fs_result_t result;
      uint32_t size;
      uint32_t fd;

      if (nand_fs_create_full_path(fs, WII_SYSTEM_MENU_UID, WII_SYSTEM_MENU_GID, paths[i], 0,
               public_modes) != NAND_FS_SUCCESS)
         return false;
      if (nand_fs_open(fs, paths[i], NAND_FS_READ_WRITE, &fd) == NAND_FS_SUCCESS)
      {
         nand_fs_close(fs, fd);
         continue;
      }
      if (nand_fs_create_and_open(fs, WII_SYSTEM_MENU_UID, WII_SYSTEM_MENU_GID, paths[i],
               public_modes, &fd) != NAND_FS_SUCCESS)
         return false;
      result = nand_fs_write(fs, fd, empty, sizeof(empty), &size);
      nand_fs_close(fs, fd);
      if (result != NAND_FS_SUCCESS)
         return false;
   }
   return true;
}
