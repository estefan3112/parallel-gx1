/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/FileUtil.h"

#include <stdlib.h>
#include <string.h>

#include <file/file_path.h>
#include <retro_dirent.h>
#include <retro_miscellaneous.h>
#include <streams/file_stream.h>

#include "Common/CommonPaths.h"
#include "Common/Logging/LogC.h"

#define FILE_LOG(level) level, COMMON_LOG_COMMON, __FILE__, __LINE__

/* Detailed logs, compiled out with the level they have */
#if defined(_DEBUG) || defined(DEBUGFAST)
#define FILE_DEBUG1(format, a)    common_log(FILE_LOG(COMMON_LOG_LDEBUG), format, a)
#define FILE_DEBUG2(format, a, b) common_log(FILE_LOG(COMMON_LOG_LDEBUG), format, a, b)
#else
#define FILE_DEBUG1(format, a)    ((void)0)
#define FILE_DEBUG2(format, a, b) ((void)0)
#endif

#define LINE_READER_WINDOW (64 * 1024)

/* With its separator once set */
static char s_sys_directory[PATH_MAX_LENGTH];
static char s_user_paths[NUM_PATH_INDICES][PATH_MAX_LENGTH];

void common_file_stat(const char *path, common_file_info_t *info)
{
   const int flags = path_stat(path);

   info->size         = 0;
   info->exists       = (flags & RETRO_VFS_STAT_IS_VALID) != 0;
   info->is_directory = (flags & RETRO_VFS_STAT_IS_DIRECTORY) != 0;
   if (info->exists && !info->is_directory)
   {
      const int64_t size = path_get_size(path);
      info->size         = size > 0 ? (uint64_t)size : 0;
   }
}

bool common_file_exists(const char *path)
{
   return path_is_valid(path);
}

bool common_file_is_directory(const char *path)
{
   return path_is_directory(path);
}

bool common_file_is_file(const char *path)
{
   const int flags = path_stat(path);
   return (flags & RETRO_VFS_STAT_IS_VALID) && !(flags & RETRO_VFS_STAT_IS_DIRECTORY);
}

uint64_t common_file_size(const char *path)
{
   int64_t size;

   if (!common_file_is_file(path))
      return 0;
   size = path_get_size(path);
   return size > 0 ? (uint64_t)size : 0;
}

bool common_file_delete(const char *filename)
{
   const int flags = path_stat(filename);

   FILE_DEBUG1("Delete: file %s", filename);

   /* Return true because we care about the file not being there, not the actual delete. */
   if (!(flags & RETRO_VFS_STAT_IS_VALID))
   {
      common_log(FILE_LOG(COMMON_LOG_LWARNING), "Delete: %s does not exist", filename);
      return true;
   }

   if (flags & RETRO_VFS_STAT_IS_DIRECTORY)
   {
      common_log(FILE_LOG(COMMON_LOG_LWARNING), "Delete failed: %s is a directory", filename);
      return false;
   }

   if (filestream_delete(filename) != 0)
   {
      common_log(FILE_LOG(COMMON_LOG_LWARNING), "Delete: failed on %s", filename);
      return false;
   }
   return true;
}

bool common_file_create_dir(const char *path)
{
   FILE_DEBUG1("CreateDir: directory %s", path);
   if (path_mkdir(path))
      return true;
   common_log(FILE_LOG(COMMON_LOG_LERROR), "CreateDir: failed on %s", path);
   return false;
}

bool common_file_create_full_path(const char *full_path)
{
   char buf[PATH_MAX_LENGTH];
   size_t slash = strlen(full_path);

   FILE_DEBUG1("CreateFullPath: path %s", full_path);
   /* the directory part: up to the last separator */
   while (slash && full_path[slash - 1] != '/'
#ifdef _WIN32
          && full_path[slash - 1] != '\\'
#endif
   )
      slash--;
   if (slash <= 1)
      return true;
   slash--;
   if (slash >= sizeof(buf))
      return false;
   memcpy(buf, full_path, slash);
   buf[slash] = '\0';
   return common_file_create_dir(buf);
}

/* Replaces dest if it exists. */
bool common_file_rename(const char *src, const char *dest)
{
   FILE_DEBUG2("Rename: %s --> %s", src, dest);
   if (filestream_rename(src, dest) == 0)
      return true;
   /* a frontend VFS may refuse to replace */
   if (common_file_is_file(dest) && filestream_delete(dest) == 0
       && filestream_rename(src, dest) == 0)
      return true;
   common_log(FILE_LOG(COMMON_LOG_LERROR), "Rename failed: %s --> %s", src, dest);
   return false;
}

bool common_file_copy_regular(const char *src, const char *dest)
{
   FILE_DEBUG2("CopyRegularFile: %s --> %s", src, dest);
   if (filestream_copy(src, dest) == 0)
      return true;
   common_log(FILE_LOG(COMMON_LOG_LERROR), "CopyRegularFile: failed %s --> %s", src, dest);
   return false;
}

bool common_file_create_empty(const char *filename)
{
   FILE_DEBUG1("CreateEmptyFile: %s", filename);
   if (!filestream_write_file(filename, "", 0))
   {
      common_log(FILE_LOG(COMMON_LOG_LERROR), "CreateEmptyFile: failed %s", filename);
      return false;
   }
   return true;
}

/* directory and name with a separator between them, unless directory ends in one or is
 * empty; malloc'd, and *name_at is where name starts in it */
static char *file_join_alloc(const char *directory, const char *name, size_t *name_at)
{
   const size_t dir_len  = strlen(directory);
   const size_t name_len = strlen(name);
   const bool sep        = dir_len && directory[dir_len - 1] != DIR_SEP_CHR;
   char *joined          = (char*)malloc(dir_len + sep + name_len + 1);

   if (!joined)
      return NULL;
   memcpy(joined, directory, dir_len);
   if (sep)
      joined[dir_len] = DIR_SEP_CHR;
   memcpy(joined + dir_len + sep, name, name_len + 1);
   if (name_at)
      *name_at = dir_len + sep;
   return joined;
}

static bool file_is_dot_entry(const char *name)
{
   return name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2]));
}

static void file_scan_into(common_fst_entry_t *parent, bool recursive)
{
   struct RDIR *dir = retro_opendir_include_hidden(parent->physical_name, true);
   size_t capacity  = 0;
   size_t i;

   if (!dir)
      return;
   while (retro_readdir(dir))
   {
      const char *name = retro_dirent_get_name(dir);
      common_fst_entry_t *entry;
      int64_t size = 0;
      size_t name_at;
      char *physical_name;

      if (!name || file_is_dot_entry(name))
         continue;
      if (parent->num_children == capacity)
      {
         const size_t grown_capacity = capacity ? capacity * 2 : 16;
         common_fst_entry_t *grown   = (common_fst_entry_t*)realloc(
            parent->children, grown_capacity * sizeof(*grown));
         if (!grown)
            break;
         parent->children = grown;
         capacity         = grown_capacity;
      }
      physical_name = file_join_alloc(parent->physical_name, name, &name_at);
      if (!physical_name)
         break;

      entry                = &parent->children[parent->num_children++];
      entry->size          = 0;
      entry->physical_name = physical_name;
      entry->virtual_name  = physical_name + name_at;
      entry->children      = NULL;
      entry->num_children  = 0;
      entry->is_directory  = retro_dirent_is_dir(dir, NULL);
      if (!entry->is_directory && retro_dirent_stat(dir, &size, NULL) && size > 0)
         entry->size = (uint64_t)size;
   }
   retro_closedir(dir);

   /* A directory's size is the recursive count of its children. */
   parent->size += parent->num_children;
   for (i = 0; i < parent->num_children; i++)
   {
      common_fst_entry_t *child = &parent->children[i];
      if (!child->is_directory)
         continue;
      if (recursive)
         file_scan_into(child, true);
      parent->size += child->size;
   }
}

void common_file_scan_directory_tree(const char *directory, bool recursive,
                                     common_fst_entry_t *root)
{
   size_t len = strlen(directory);

   FILE_DEBUG1("ScanDirectoryTree: directory %s", directory);
   root->size         = 0;
   root->children     = NULL;
   root->num_children = 0;
   root->is_directory = false;
   /* without its trailing separators, and with the empty virtual name at its end */
   while (len > 1 && directory[len - 1] == DIR_SEP_CHR)
      len--;
   root->physical_name = (char*)malloc(len + 1);
   root->virtual_name  = "";
   if (!root->physical_name)
      return;
   memcpy(root->physical_name, directory, len);
   root->physical_name[len] = '\0';
   root->virtual_name       = root->physical_name + len;
   root->is_directory       = common_file_is_directory(directory);
   if (root->is_directory)
      file_scan_into(root, recursive);
}

void common_fst_entry_free(common_fst_entry_t *root)
{
   size_t i;

   for (i = 0; i < root->num_children; i++)
      common_fst_entry_free(&root->children[i]);
   free(root->children);
   free(root->physical_name);
   root->children      = NULL;
   root->physical_name = NULL;
   root->virtual_name  = "";
   root->num_children  = 0;
}

static bool file_delete_tree(const common_fst_entry_t *dir)
{
   bool ok = true;
   size_t i;

   for (i = 0; i < dir->num_children; i++)
   {
      const common_fst_entry_t *child = &dir->children[i];
      if (child->is_directory)
         ok = file_delete_tree(child) && ok;
      else
         ok = filestream_delete(child->physical_name) == 0 && ok;
   }
   return path_rmdir(dir->physical_name) && ok;
}

bool common_file_delete_dir_recursively(const char *directory)
{
   common_fst_entry_t tree;
   bool ok;

   FILE_DEBUG1("DeleteDirRecursively: %s", directory);
   if (!common_file_is_directory(directory))
      return true;
   common_file_scan_directory_tree(directory, true, &tree);
   ok = tree.physical_name && file_delete_tree(&tree);
   common_fst_entry_free(&tree);
   if (ok)
      return true;
   common_log(FILE_LOG(COMMON_LOG_LERROR), "DeleteDirRecursively: %s failed", directory);
   return false;
}

static bool file_move_tree(const char *src, const char *dest)
{
   common_fst_entry_t tree;
   bool ok;
   size_t i;

   /* a rename moves it whole when the destination does not stand in the way */
   if (filestream_rename(src, dest) == 0)
      return true;
   if (!common_file_is_directory(src))
      return common_file_rename(src, dest);

   /* src is a directory and dest a non-empty one: move the contents one by one */
   common_file_scan_directory_tree(src, false, &tree);
   ok = common_file_create_dir(dest);
   for (i = 0; i < tree.num_children; i++)
   {
      const common_fst_entry_t *child = &tree.children[i];
      const size_t dest_len           = strlen(dest);
      const size_t name_len           = strlen(child->virtual_name);
      char *to                        = (char*)malloc(dest_len + 1 + name_len + 1);

      if (!to)
      {
         ok = false;
         continue;
      }
      memcpy(to, dest, dest_len);
      to[dest_len] = DIR_SEP_CHR;
      memcpy(to + dest_len + 1, child->virtual_name, name_len + 1);
      ok = file_move_tree(child->physical_name, to) && ok;
      free(to);
   }
   common_fst_entry_free(&tree);
   return path_rmdir(src) && ok;
}

bool common_file_move_with_overwrite(const char *src, const char *dest)
{
   FILE_DEBUG2("MoveWithOverwrite: %s --> %s", src, dest);
   if (!file_move_tree(src, dest))
      common_log(FILE_LOG(COMMON_LOG_LERROR), "MoveWithOverwrite: failed %s --> %s", src, dest);
   return true;
}

bool common_file_temp_name(const char *path, char *out, size_t out_len)
{
   const size_t len = strlen(path);

   if (len + sizeof(".xxx") > out_len)
   {
      if (out_len)
         out[0] = '\0';
      return false;
   }
   memmove(out, path, len);
   memcpy(out + len, ".xxx", sizeof(".xxx"));
   return true;
}

const char *common_file_sys_directory(void)
{
#ifdef ANDROID
   if (!s_sys_directory[0])
      common_log(FILE_LOG(COMMON_LOG_LERROR), "Sys directory has not been set");
#endif
   return s_sys_directory[0] ? s_sys_directory : DIR_SEP;
}

void common_file_set_sys_directory(const char *path)
{
   const size_t len = strlen(path);

   common_log(FILE_LOG(COMMON_LOG_LINFO), "Setting Sys directory to %s", path);
#ifdef ANDROID
   if (s_sys_directory[0])
      common_log(FILE_LOG(COMMON_LOG_LERROR), "Sys directory already set to %s",
                 s_sys_directory);
#endif
   if (len + sizeof(DIR_SEP) > sizeof(s_sys_directory))
      return;
   memcpy(s_sys_directory, path, len);
   memcpy(s_sys_directory + len, DIR_SEP, sizeof(DIR_SEP));
}

/* The path at to is the one at from with suffix after it */
static void user_path_derive(unsigned int to, unsigned int from, const char *suffix)
{
   const size_t from_len   = strlen(s_user_paths[from]);
   const size_t suffix_len = strlen(suffix);

   if (from_len + suffix_len >= sizeof(s_user_paths[to]))
   {
      s_user_paths[to][0] = '\0';
      return;
   }
   memcpy(s_user_paths[to], s_user_paths[from], from_len);
   memcpy(s_user_paths[to] + from_len, suffix, suffix_len + 1);
}

static void user_paths_rebuild(unsigned int dir_index)
{
   switch (dir_index)
   {
   case D_USER_IDX:
      user_path_derive(D_GCUSER_IDX, D_USER_IDX, GC_USER_DIR DIR_SEP);
      user_path_derive(D_WIIROOT_IDX, D_USER_IDX, WII_USER_DIR DIR_SEP);
      user_path_derive(D_TRIUSER_IDX, D_USER_IDX, TRI_USER_DIR DIR_SEP);
      user_path_derive(D_CONFIG_IDX, D_USER_IDX, CONFIG_DIR DIR_SEP);
      user_path_derive(D_GAMESETTINGS_IDX, D_USER_IDX, GAMESETTINGS_DIR DIR_SEP);
      user_path_derive(D_MAPS_IDX, D_USER_IDX, MAPS_DIR DIR_SEP);
      user_path_derive(D_CACHE_IDX, D_USER_IDX, CACHE_DIR DIR_SEP);
      user_path_derive(D_COVERCACHE_IDX, D_CACHE_IDX, COVERCACHE_DIR DIR_SEP);
      user_path_derive(D_SHADERCACHE_IDX, D_CACHE_IDX, SHADERCACHE_DIR DIR_SEP);
      user_path_derive(D_RETROACHIEVEMENTSCACHE_IDX, D_CACHE_IDX,
                       RETROACHIEVEMENTSCACHE_DIR DIR_SEP);
      user_path_derive(D_LOAD_IDX, D_USER_IDX, LOAD_DIR DIR_SEP);
      user_path_derive(D_HIRESTEXTURES_IDX, D_LOAD_IDX, HIRES_TEXTURES_DIR DIR_SEP);
      user_path_derive(D_DUMP_IDX, D_USER_IDX, DUMP_DIR DIR_SEP);
      user_path_derive(D_DUMPOBJECTS_IDX, D_DUMP_IDX, DUMP_OBJECTS_DIR DIR_SEP);
      user_path_derive(D_DUMPAUDIO_IDX, D_DUMP_IDX, DUMP_AUDIO_DIR DIR_SEP);
      user_path_derive(D_DUMPTEXTURES_IDX, D_DUMP_IDX, DUMP_TEXTURES_DIR DIR_SEP);
      user_path_derive(D_DUMPDSP_IDX, D_DUMP_IDX, DUMP_DSP_DIR DIR_SEP);
      user_path_derive(D_DUMPSSL_IDX, D_DUMP_IDX, DUMP_SSL_DIR DIR_SEP);
      user_path_derive(D_LOGS_IDX, D_USER_IDX, LOGS_DIR DIR_SEP);
      user_path_derive(D_WFSROOT_IDX, D_USER_IDX, WFSROOT_DIR DIR_SEP);
      user_path_derive(D_BACKUP_IDX, D_USER_IDX, BACKUP_DIR DIR_SEP);
      user_path_derive(D_DYNAMICINPUT_IDX, D_LOAD_IDX, DYNAMICINPUT_DIR DIR_SEP);
      user_path_derive(D_GRAPHICSMOD_IDX, D_LOAD_IDX, GRAPHICSMOD_DIR DIR_SEP);
      user_path_derive(D_BANNERS_WIIROOT_IDX, D_LOAD_IDX, WIIBANNERS_DIR DIR_SEP);
      user_path_derive(D_FIRMWARE_IDX, D_LOAD_IDX, FIRMWARE_DIR DIR_SEP);
      user_path_derive(D_WIISDCARDSYNCFOLDER_IDX, D_LOAD_IDX, WIISDSYNC_DIR DIR_SEP);
      user_path_derive(F_DOLPHINCONFIG_IDX, D_CONFIG_IDX, DOLPHIN_CONFIG);
      user_path_derive(F_GCPADCONFIG_IDX, D_CONFIG_IDX, GCPAD_CONFIG);
      user_path_derive(F_WIIPADCONFIG_IDX, D_CONFIG_IDX, WIIPAD_CONFIG);
      user_path_derive(F_GCKEYBOARDCONFIG_IDX, D_CONFIG_IDX, GCKEYBOARD_CONFIG);
      user_path_derive(F_GFXCONFIG_IDX, D_CONFIG_IDX, GFX_CONFIG);
      user_path_derive(F_LOGGERCONFIG_IDX, D_CONFIG_IDX, LOGGER_CONFIG);
      user_path_derive(F_RETROACHIEVEMENTSCONFIG_IDX, D_CONFIG_IDX, RETROACHIEVEMENTS_CONFIG);
      user_path_derive(F_MAINLOG_IDX, D_LOGS_IDX, MAIN_LOG);
      user_path_derive(F_GCSRAM_IDX, D_GCUSER_IDX, GC_SRAM);
      user_path_derive(F_WIISDCARDIMAGE_IDX, D_LOAD_IDX, WII_SD_CARD_IMAGE);

      user_path_derive(D_GBAUSER_IDX, D_USER_IDX, GBA_USER_DIR DIR_SEP);
      user_path_derive(D_GBASAVES_IDX, D_GBAUSER_IDX, GBASAVES_DIR DIR_SEP);
      user_path_derive(F_GBABIOS_IDX, D_GBAUSER_IDX, GBA_BIOS);

      user_path_derive(D_ASM_ROOT_IDX, D_USER_IDX, ASSEMBLY_DIR DIR_SEP);

      break;

   case D_CONFIG_IDX:
      user_path_derive(F_DOLPHINCONFIG_IDX, D_CONFIG_IDX, DOLPHIN_CONFIG);
      user_path_derive(F_GCPADCONFIG_IDX, D_CONFIG_IDX, GCPAD_CONFIG);
      user_path_derive(F_GCKEYBOARDCONFIG_IDX, D_CONFIG_IDX, GCKEYBOARD_CONFIG);
      user_path_derive(F_WIIPADCONFIG_IDX, D_CONFIG_IDX, WIIPAD_CONFIG);
      user_path_derive(F_GFXCONFIG_IDX, D_CONFIG_IDX, GFX_CONFIG);
      user_path_derive(F_LOGGERCONFIG_IDX, D_CONFIG_IDX, LOGGER_CONFIG);
      user_path_derive(F_RETROACHIEVEMENTSCONFIG_IDX, D_CONFIG_IDX, RETROACHIEVEMENTS_CONFIG);
      break;

   case D_CACHE_IDX:
      user_path_derive(D_COVERCACHE_IDX, D_CACHE_IDX, COVERCACHE_DIR DIR_SEP);
      user_path_derive(D_SHADERCACHE_IDX, D_CACHE_IDX, SHADERCACHE_DIR DIR_SEP);
      user_path_derive(D_RETROACHIEVEMENTSCACHE_IDX, D_CACHE_IDX,
                       RETROACHIEVEMENTSCACHE_DIR DIR_SEP);
      break;

   case D_GCUSER_IDX:
      user_path_derive(F_GCSRAM_IDX, D_GCUSER_IDX, GC_SRAM);
      break;

   case D_DUMP_IDX:
      user_path_derive(D_DUMPOBJECTS_IDX, D_DUMP_IDX, DUMP_OBJECTS_DIR DIR_SEP);
      user_path_derive(D_DUMPAUDIO_IDX, D_DUMP_IDX, DUMP_AUDIO_DIR DIR_SEP);
      user_path_derive(D_DUMPTEXTURES_IDX, D_DUMP_IDX, DUMP_TEXTURES_DIR DIR_SEP);
      user_path_derive(D_DUMPDSP_IDX, D_DUMP_IDX, DUMP_DSP_DIR DIR_SEP);
      user_path_derive(D_DUMPSSL_IDX, D_DUMP_IDX, DUMP_SSL_DIR DIR_SEP);
      break;

   case D_LOGS_IDX:
      user_path_derive(F_MAINLOG_IDX, D_LOGS_IDX, MAIN_LOG);
      break;

   case D_LOAD_IDX:
      user_path_derive(D_HIRESTEXTURES_IDX, D_LOAD_IDX, HIRES_TEXTURES_DIR DIR_SEP);
      user_path_derive(D_DYNAMICINPUT_IDX, D_LOAD_IDX, DYNAMICINPUT_DIR DIR_SEP);
      user_path_derive(D_GRAPHICSMOD_IDX, D_LOAD_IDX, GRAPHICSMOD_DIR DIR_SEP);
      user_path_derive(D_BANNERS_WIIROOT_IDX, D_LOAD_IDX, WIIBANNERS_DIR DIR_SEP);
      break;
   }
}

/* Don't call prior to setting the base user directory */
const char *common_file_user_path(unsigned int dir_index)
{
   return s_user_paths[dir_index];
}

void common_file_set_user_path(unsigned int dir_index, const char *path)
{
   const bool is_directory = dir_index < FIRST_FILE_USER_PATH_IDX;
   size_t len              = strlen(path);
   char *out               = s_user_paths[dir_index];

   /* Directories should end with a separator, files should not. */
   while (len && (path[len - 1] == '/'
#ifdef _WIN32
                  || path[len - 1] == '\\'
#endif
         ))
      len--;
   if (!len || len + is_directory >= sizeof(s_user_paths[dir_index]))
      return;

   memmove(out, path, len);
#ifdef _WIN32
   {
      /* On Windows, replace all '\' with '/' since we assume the latter in various places in
       * the codebase. */
      size_t i;
      for (i = 0; i < len; i++)
      {
         if (out[i] == '\\')
            out[i] = '/';
      }
   }
#endif
   if (is_directory)
      out[len++] = '/';
   out[len] = '\0';

   user_paths_rebuild(dir_index);
}

bool common_file_join_path(const char *directory, const char *path, char *out, size_t out_len)
{
   const size_t dir_len  = strlen(directory);
   const size_t path_len = strlen(path);
   size_t at             = 0;

   if (dir_len && !path_is_absolute(path))
   {
      const bool sep =
         directory[dir_len - 1] != DIR_SEP_CHR && directory[dir_len - 1] != '\\';
      if (dir_len + sep + path_len >= out_len)
      {
         if (out_len)
            out[0] = '\0';
         return false;
      }
      memcpy(out, directory, dir_len);
      at = dir_len;
      if (sep)
         out[at++] = DIR_SEP_CHR;
   }
   else if (path_len >= out_len)
   {
      if (out_len)
         out[0] = '\0';
      return false;
   }
   memcpy(out + at, path, path_len + 1);
   return true;
}

bool common_line_reader_open(common_line_reader_t *reader, const char *filename)
{
   int64_t size = 0;

   reader->file        = rfile_open(filename, "rb");
   reader->map         = NULL;
   reader->window      = NULL;
   reader->window_size = 0;
   reader->size        = 0;
   reader->pos         = 0;
   reader->eof         = false;
   if (!reader->file)
      return false;
   reader->map = (const char*)filestream_get_mapped_ptr(reader->file, &size);
   if (reader->map)
   {
      reader->size = (size_t)size;
      return true;
   }
   reader->window_size = LINE_READER_WINDOW;
   reader->window      = (char*)malloc(reader->window_size);
   if (!reader->window)
   {
      rfile_close(reader->file);
      reader->file = NULL;
      return false;
   }
   return true;
}

void common_line_reader_close(common_line_reader_t *reader)
{
   rfile_close(reader->file);
   free(reader->window);
   reader->file   = NULL;
   reader->window = NULL;
}

bool common_line_reader_next(common_line_reader_t *reader, const char **text, size_t *length)
{
   const char *base;
   const char *nl;
   size_t len;

   if (!reader->file)
      return false;

   for (;;)
   {
      int64_t got;

      base = reader->map ? reader->map : reader->window;
      nl   = (const char*)memchr(base + reader->pos, '\n', reader->size - reader->pos);
      if (nl || reader->map || reader->eof)
         break;

      /* keep the partial line, then fill behind it; the window grows only
       * for a line longer than it */
      memmove(reader->window, reader->window + reader->pos, reader->size - reader->pos);
      reader->size -= reader->pos;
      reader->pos   = 0;
      if (reader->size == reader->window_size)
      {
         char *grown = (char*)realloc(reader->window, reader->window_size * 2);
         if (!grown)
         {
            reader->eof = true;
            continue;
         }
         reader->window       = grown;
         reader->window_size *= 2;
      }
      got = filestream_read(reader->file, reader->window + reader->size,
                            (int64_t)(reader->window_size - reader->size));
      if (got <= 0)
         reader->eof = true;
      else
         reader->size += (size_t)got;
   }

   if (nl)
      len = (size_t)(nl - (base + reader->pos));
   else if (reader->pos < reader->size)
      len = reader->size - reader->pos;
   else
      return false;

   *text        = base + reader->pos;
   reader->pos += len + (nl ? 1 : 0);
   if (len && (*text)[len - 1] == '\r')
      len--;
   *length = len;
   return true;
}

bool common_file_for_each_line(const char *filename,
                               void (*line)(void *ud, const char *text, size_t length),
                               void *ud)
{
   common_line_reader_t reader;
   const char *text;
   size_t length;

   if (!common_line_reader_open(&reader, filename))
      return false;
   while (common_line_reader_next(&reader, &text, &length))
      line(ud, text, length);
   common_line_reader_close(&reader);
   return true;
}

bool common_file_write_string(const char *filename, const char *data, size_t length)
{
   return filestream_write_file(filename, data, (int64_t)length);
}

bool common_file_read_string(const char *filename, char **data, size_t *length)
{
   RFILE *file = rfile_open(filename, "rb");
   uint64_t file_size;
   size_t size;
   char *buf = NULL;
   bool ok;

   *data   = NULL;
   *length = 0;
   if (!file)
      return false;
   /* what opens without being a file, as a directory can, has no size that fits memory */
   file_size = rfile_size(file);
   size      = (size_t)file_size;
   if (!(file_size >> 48))
      buf = (char*)malloc(size + 1);
   ok = buf && rfile_read(file, buf, size);
   rfile_close(file);
   if (!ok)
   {
      free(buf);
      return false;
   }
   buf[size] = '\0';
   *data     = buf;
   *length   = size;
   return true;
}
