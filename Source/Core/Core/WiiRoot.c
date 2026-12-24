/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/WiiRoot.h"

#include <stdlib.h>
#include <string.h>

#include <retro_dirent.h>
#include <retro_miscellaneous.h>

#include "Common/CommonPaths.h"
#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/NandPaths.h"
#include "Common/RFile.h"
#include "Core/WiiNand.h"

#define SYSCONF_NAME "SYSCONF"
#define SYSCONF_PATH "/shared2/sys/" SYSCONF_NAME

static bool s_wii_root_initialized;

void wii_root_init(void)
{
   common_file_set_user_path(D_SESSION_WIIROOT_IDX, common_file_user_path(D_WIIROOT_IDX));
   s_wii_root_initialized = true;
}

void wii_root_shutdown(void)
{
   s_wii_root_initialized = false;
}

bool wii_root_is_initialized(void)
{
   return s_wii_root_initialized;
}

/* name in that directory of the user's, on the heap; NULL when out of memory */
static char *wii_root_user_path(unsigned dir_index, const char *name)
{
   const char *const dir   = common_file_user_path(dir_index);
   const size_t dir_length = strlen(dir);
   const size_t name_size  = strlen(name) + 1;
   char *const path        = (char*)malloc(dir_length + name_size);
   if (path)
   {
      memcpy(path, dir, dir_length);
      memcpy(path + dir_length, name, name_size);
   }
   return path;
}

static bool wii_root_copy_file(const char *from, const char *to)
{
   if (!common_file_exists(from))
      return false;
   common_file_create_full_path(to);
   return common_file_copy_regular(from, to);
}

/* The file at a path of the NAND to its backup, or back from there, which is gone then */
static void wii_root_backup_file(const char *nand_path, bool restore)
{
   char *const original = wii_root_user_path(D_WIIROOT_IDX, nand_path);
   char *const backup   = wii_root_user_path(D_BACKUP_IDX, strrchr(nand_path, '/') + 1);
   if (original && backup)
   {
      if (!restore)
         wii_root_copy_file(original, backup);
      else if (wii_root_copy_file(backup, original))
         common_file_delete(backup);
   }
   free(backup);
   free(original);
}

/* setting.txt has no one else to put its values back. The SYSCONF has: its backup is for when
 * emulation does not end by itself. */

void wii_root_backup_settings(void)
{
   char path[COMMON_NAND_PATH_SIZE];
   common_nand_title_data_file_path(WII_SYSTEM_MENU_TITLE, WII_SETTING, path, sizeof(path));
   wii_root_backup_file(path, false);
   wii_root_backup_file(SYSCONF_PATH, false);
}

void wii_root_restore_settings(bool crashed)
{
   char path[COMMON_NAND_PATH_SIZE];
   common_nand_title_data_file_path(WII_SYSTEM_MENU_TITLE, WII_SETTING, path, sizeof(path));
   wii_root_backup_file(path, true);

   if (crashed)
      wii_root_backup_file(SYSCONF_PATH, true);
   else
   {
      /* The emulated software, such as the system menu, can have changed the SYSCONF */
      char *const backup = wii_root_user_path(D_BACKUP_IDX, SYSCONF_NAME);
      if (backup)
         common_file_delete(backup);
      free(backup);
   }
}

/* A file of the host's to one of the NAND that is not there */
static bool wii_root_copy_to_nand(nand_fs_t *fs, const char *host_path, const char *nand_path)
{
   static const nand_fs_modes_t modes = {
      NAND_FS_READ_WRITE, NAND_FS_READ_WRITE, NAND_FS_READ_WRITE
   };
   rfile_loan_t file;
   nand_fs_result_t result;
   uint32_t size;
   uint32_t fd;

   if (!rfile_loan_begin(&file, host_path))
      return false;
   result = nand_fs_create_and_open(fs, WII_SYSTEM_MENU_UID, WII_SYSTEM_MENU_GID, nand_path,
         modes, &fd);
   if (result == NAND_FS_SUCCESS)
   {
      result = nand_fs_write(fs, fd, file.data, (uint32_t)file.size, &size);
      nand_fs_close(fs, fd);
   }
   rfile_loan_end(&file);
   return result == NAND_FS_SUCCESS;
}

/* Puts name after a path of that length in a buffer of PATH_MAX_LENGTH; the length then, or 0
 * when it does not fit */
static size_t wii_root_append(char *path, size_t length, const char *name)
{
   const size_t name_length = strlen(name);
   if (length + 1 + name_length >= PATH_MAX_LENGTH)
      return 0;
   path[length] = '/';
   memcpy(path + length + 1, name, name_length + 1);
   return length + 1 + name_length;
}

/* What is in the host's directory to that of the NAND, but for files it has. The paths are in
 * buffers of PATH_MAX_LENGTH, which those of the entries are built in, without a separator after
 * them; the root of the NAND is "". */
static bool wii_root_copy_directory(nand_fs_t *fs, char *host_path, size_t host_length,
      char *nand_path, size_t nand_length)
{
   static const nand_fs_modes_t modes = {
      NAND_FS_READ_WRITE, NAND_FS_READ_WRITE, NAND_FS_READ_WRITE
   };
   struct RDIR *const dir = retro_opendir_include_hidden(host_path, true);
   bool ok                = true;

   if (!dir)
      return true;
   while (ok && retro_readdir(dir))
   {
      const char *const name = retro_dirent_get_name(dir);
      size_t host_end;
      size_t nand_end;

      if (!name || (name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2]))))
         continue;
      host_end = wii_root_append(host_path, host_length, name);
      nand_end = wii_root_append(nand_path, nand_length, name);
      if (!host_end || !nand_end)
         continue;

      if (retro_dirent_is_dir(dir, NULL))
      {
         nand_fs_create_directory(fs, WII_SYSTEM_MENU_UID, WII_SYSTEM_MENU_GID, nand_path, 0,
               modes);
         ok = wii_root_copy_directory(fs, host_path, host_end, nand_path, nand_end);
      }
      else
      {
         nand_fs_metadata_t metadata;
         if (nand_fs_get_metadata(fs, WII_SYSTEM_MENU_UID, WII_SYSTEM_MENU_GID, nand_path,
                  &metadata) != NAND_FS_SUCCESS)
            ok = wii_root_copy_to_nand(fs, host_path, nand_path);
      }
   }
   retro_closedir(dir);
   return ok;
}

void wii_root_fill(nand_fs_t *fs)
{
   /* Some games assume that the WiiConnect24 files are there from the first launch, as the system
    * menu makes them. It need not have run here, so they are copied. */
   const char *const sys   = common_file_sys_directory();
   const size_t sys_length = strlen(sys);
   const size_t length     = sys_length + sizeof(WII_USER_DIR) - 1;
   char *const host_path   = (char*)malloc(2 * PATH_MAX_LENGTH);
   bool copied             = false;

   if (host_path && length < PATH_MAX_LENGTH)
   {
      char *const nand_path = host_path + PATH_MAX_LENGTH;
      memcpy(host_path, sys, sys_length);
      memcpy(host_path + sys_length, WII_USER_DIR, sizeof(WII_USER_DIR));
      nand_path[0] = '\0';
      copied       = wii_root_copy_directory(fs, host_path, length, nand_path, 0);
   }
   free(host_path);
   if (!copied)
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_CORE, __FILE__, __LINE__,
            "Failed to copy initial System Menu files to the NAND");
}
