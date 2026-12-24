/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/Boot/BootParameters.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/StringUtil.h"

/* The paths of an M3U file not found, a line each, cut when they run past it */
#define BOOT_M3U_MISSING_SIZE 1024

/* What reading an M3U file has found so far */
typedef struct boot_m3u_reader
{
   const char *m3u_path;
   const char *folder_path;
   path_list_t *paths;
   size_t missing_length;
   char missing[BOOT_M3U_MISSING_SIZE];
} boot_m3u_reader_t;

static bool boot_alert(const char *format, const char *path)
{
   return common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         format, path);
}

/* One line of the file: a path, else a comment or nothing */
static void boot_read_m3u_line(void *ud, const char *text, size_t length)
{
   boot_m3u_reader_t *const reader = (boot_m3u_reader_t*)ud;
   size_t joined_size;
   char *line;
   char *path;

   /* U+FEFF in UTF-8 */
   if (length >= 3 && !memcmp(text, "\xEF\xBB\xBF", 3))
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_BOOT, __FILE__, __LINE__,
            "UTF-8 BOM in file: %s", reader->m3u_path);
      text   += 3;
      length -= 3;
   }

   if (!length || text[0] == '#') /* a comment */
      return;

   /* the line, terminated, and after it the room for it joined to the folder */
   joined_size = strlen(reader->folder_path) + 1 + length + 1;
   line        = (char*)malloc(length + 1 + joined_size);
   if (!line)
      return;
   path = line + length + 1;
   memcpy(line, text, length);
   line[length] = '\0';
   common_file_join_path(reader->folder_path, line, path, joined_size);
   if (common_file_exists(path))
      path_list_add(reader->paths, path);
   else if (reader->missing_length < BOOT_M3U_MISSING_SIZE - 1)
   {
      char *const missing = reader->missing + reader->missing_length;
      const size_t room   = BOOT_M3U_MISSING_SIZE - reader->missing_length;
      snprintf(missing, room, "%s%s", reader->missing_length ? "\n" : "", path);
      reader->missing_length += strlen(missing);
   }
   free(line);
}

void boot_read_m3u(const char *m3u_path, const char *folder_path, path_list_t *paths)
{
   boot_m3u_reader_t reader;

   path_list_clear(paths);
   reader.m3u_path       = m3u_path;
   reader.folder_path    = folder_path;
   reader.paths          = paths;
   reader.missing_length = 0;
   common_file_for_each_line(m3u_path, boot_read_m3u_line, &reader);

   if (reader.missing_length)
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Files specified in the M3U file \"%s\" were not found:\n%s", m3u_path,
            reader.missing);
      path_list_clear(paths);
   }
   else if (!paths->count)
      boot_alert("No paths found in the M3U file \"%s\"", m3u_path);
}

static bool boot_is_extension(const char *extension, const char *with)
{
   return common_string_case_equals(extension, strlen(extension), with, strlen(with));
}

/* What the file at boot's path is, opened; false when it is nothing known */
static bool boot_open_file(boot_parameters_t *boot)
{
   /* a program among them can have a disc's header */
   static const char *const disc_extensions[] = {
      ".gcm", ".bin", ".iso", ".tgc", ".wbfs", ".ciso", ".gcz", ".wia", ".rvz", ".nfs", ".dol",
      ".elf"
   };
   const char *const path = boot->path;
   const char *extension;
   size_t name_end = 0;
   size_t i;

   if (!common_file_exists(path))
   {
      boot_alert("The specified file \"%s\" does not exist", path);
      return false;
   }

   common_path_split(path, strlen(path), NULL, &name_end);
   extension = path + name_end;

   for (i = 0; i < sizeof(disc_extensions) / sizeof(disc_extensions[0]); i++)
   {
      if (!boot_is_extension(extension, disc_extensions[i]))
         continue;

      boot->kind   = BOOT_DISC;
      boot->volume = disc_volume_open_disc(path);
      if (boot->volume)
         return true;
      if (boot_is_extension(extension, ".elf") || boot_is_extension(extension, ".dol"))
      {
         /* one that is not valid is told when it is booted */
         boot->kind = BOOT_EXECUTABLE;
         executable_open(&boot->executable,
               boot_is_extension(extension, ".elf") ? EXECUTABLE_ELF : EXECUTABLE_DOL, path);
         return true;
      }
      boot_alert("\"%s\" is an invalid GCM/ISO file, or is not a GC/Wii ISO.", path);
      return false;
   }

   if (boot_is_extension(extension, ".dff"))
   {
      boot->kind = BOOT_DFF;
      return true;
   }

   if (boot_is_extension(extension, ".wad"))
   {
      boot->kind   = BOOT_WAD;
      boot->volume = disc_volume_open_wad(path);
      if (boot->volume)
         return true;
   }

   boot_alert("Could not recognize file %s", path);
   return false;
}

boot_parameters_t *boot_parameters_new(path_list_t *paths)
{
   boot_parameters_t *const boot = (boot_parameters_t*)calloc(1, sizeof(*boot));
   const char *const path        = path_list_get(paths, 0);
   const size_t size             = strlen(path) + 1;

   if (!boot || !(boot->path = (char*)malloc(size)))
   {
      free(boot);
      return NULL;
   }
   common_path_unify_separators(paths->text, paths->text_size);
   memcpy(boot->path, path, size);

   if (!boot_open_file(boot))
   {
      boot_parameters_free(boot);
      return NULL;
   }
   if (boot->kind == BOOT_DISC && paths->count > 1)
      path_list_move(&boot->auto_disc_change_paths, paths);
   return boot;
}

boot_parameters_t *boot_parameters_new_nand_title(uint64_t title_id)
{
   boot_parameters_t *const boot = (boot_parameters_t*)calloc(1, sizeof(*boot));
   if (boot)
   {
      boot->kind     = BOOT_NAND_TITLE;
      boot->title_id = title_id;
   }
   return boot;
}

void boot_parameters_free(boot_parameters_t *boot)
{
   if (!boot)
      return;
   disc_volume_close(boot->volume);
   executable_close(&boot->executable);
   path_list_free(&boot->auto_disc_change_paths);
   free(boot->path);
   free(boot);
}
