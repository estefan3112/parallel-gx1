/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_FILE_UTIL_H
#define COMMON_FILE_UTIL_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>

#include "Common/RFile.h"

#ifdef __cplusplus
extern "C" {
#endif

/* User directory indices for GetUserPath */
enum
{
   D_USER_IDX,
   D_GCUSER_IDX,
   D_WIIROOT_IDX,  /* always points to User/Wii or global user-configured directory */
   D_TRIUSER_IDX,
   D_SESSION_WIIROOT_IDX,  /* may point to minimal temporary directory for determinism */
   D_CONFIG_IDX,           /* global settings */
   D_GAMESETTINGS_IDX,     /* user-specified settings which override both the global and the
                            * default settings (per game) */

   D_MAPS_IDX,
   D_CACHE_IDX,
   D_COVERCACHE_IDX,
   D_SHADERCACHE_IDX,
   D_RETROACHIEVEMENTSCACHE_IDX,
   D_HIRESTEXTURES_IDX,
   D_DUMP_IDX,
   D_DUMPOBJECTS_IDX,
   D_DUMPAUDIO_IDX,
   D_DUMPTEXTURES_IDX,
   D_DUMPDSP_IDX,
   D_DUMPSSL_IDX,
   D_LOAD_IDX,
   D_LOGS_IDX,
   D_WFSROOT_IDX,
   D_BACKUP_IDX,
   D_DYNAMICINPUT_IDX,
   D_GRAPHICSMOD_IDX,
   D_FIRMWARE_IDX,
   D_GBAUSER_IDX,
   D_GBASAVES_IDX,
   D_WIISDCARDSYNCFOLDER_IDX,
   D_ASM_ROOT_IDX,
   D_BANNERS_WIIROOT_IDX,
   FIRST_FILE_USER_PATH_IDX,
   F_DOLPHINCONFIG_IDX = FIRST_FILE_USER_PATH_IDX,
   F_GCPADCONFIG_IDX,
   F_WIIPADCONFIG_IDX,
   F_GCKEYBOARDCONFIG_IDX,
   F_GFXCONFIG_IDX,
   F_LOGGERCONFIG_IDX,
   F_MAINLOG_IDX,
   F_GCSRAM_IDX,
   F_WIISDCARDIMAGE_IDX,
   F_GBABIOS_IDX,
   F_RETROACHIEVEMENTSCONFIG_IDX,
   NUM_PATH_INDICES
};

/* What a path is, found once for the queries a caller makes of it. */
typedef struct common_file_info
{
   uint64_t size;     /* a file's length; 0 for anything else */
   bool exists;
   bool is_directory; /* exists and is a directory */
} common_file_info_t;

/* FileSystem tree node */
typedef struct common_fst_entry
{
   uint64_t size;                     /* File length, or for directories, recursive count of
                                       * children */
   char *physical_name;               /* Name on disk */
   const char *virtual_name;          /* Name in FST names table: the end of physical_name, and
                                       * empty for the root */
   struct common_fst_entry *children; /* num_children of them */
   size_t num_children;
   bool is_directory;
} common_fst_entry_t;

/* The lines of a file, one common_line_reader_next() at a time, without their line endings
 * ("\n" or "\r\n"). Lines are lent from the file's mapping where it has one, else from a
 * window read a block at a time; each is valid until the next call. */
typedef struct common_line_reader
{
   RFILE *file;
   const char *map;
   char *window;       /* malloc'd, when the file is not mapped */
   size_t window_size;
   size_t size;        /* mapped length, or octets held in the window */
   size_t pos;         /* the next line's start */
   bool eof;
} common_line_reader_t;

void common_file_stat(const char *path, common_file_info_t *info);

/* Returns true if the path exists */
bool common_file_exists(const char *path);

/* Returns true if the path exists and is a directory */
bool common_file_is_directory(const char *path);

/* Returns true if the path exists and is a file */
bool common_file_is_file(const char *path);

/* Returns the size of a file (or returns 0 if the path isn't a file that exists) */
uint64_t common_file_size(const char *path);

/* Returns true if successful, or path already exists. */
bool common_file_create_dir(const char *path);

/* Creates the full path of full_path: the directories up to its last separator. Returns true
 * on success */
bool common_file_create_full_path(const char *full_path);

/* Deletes a given file; true too when it was not there, which is logged */
bool common_file_delete(const char *filename);

/* Renames/moves file src to dest, replacing dest if it exists */
bool common_file_rename(const char *src, const char *dest);

/* Copies a regular file src to dest */
bool common_file_copy_regular(const char *src, const char *dest);

/* Creates an empty file filename, returns true on success */
bool common_file_create_empty(const char *filename);

/* The files and directories under directory, into root; recursive goes into the directories
 * too. root is freed with common_fst_entry_free() whatever was found. */
void common_file_scan_directory_tree(const char *directory, bool recursive,
                                     common_fst_entry_t *root);
void common_fst_entry_free(common_fst_entry_t *root);

/* Deletes the given directory and anything under it. Returns true on success. */
bool common_file_delete_dir_recursively(const char *directory);

/* Moves src to dest, replacing what is there; a directory over a non-empty one is merged
 * into it. */
bool common_file_move_with_overwrite(const char *src, const char *dest);

/* The name a file is written under before it replaces path: false, with out empty, when
 * out_len octets cannot hold it. */
bool common_file_temp_name(const char *path, char *out, size_t out_len);

/* Returns a pointer to a string with a Dolphin data dir in the user's home
 * directory. To be used in "multi-user" mode (that is, installed). Empty until set. */
const char *common_file_user_path(unsigned int dir_index);

/* Sets a user directory path
 * Rebuilds internal directory structure to compensate for the new directory */
void common_file_set_user_path(unsigned int dir_index, const char *path);

/* Returns the path to where the sys files are, with its separator */
const char *common_file_sys_directory(void);
void common_file_set_sys_directory(const char *path);

/* False when the file cannot be opened; closed with common_line_reader_close() either way. */
bool common_line_reader_open(common_line_reader_t *reader, const char *filename);
/* The next line, lent: false at the end */
bool common_line_reader_next(common_line_reader_t *reader, const char **text, size_t *length);
void common_line_reader_close(common_line_reader_t *reader);

/* path taken relative to directory, unless path is absolute: false, with out empty, when
 * out_len octets cannot hold it. */
bool common_file_join_path(const char *directory, const char *path, char *out, size_t out_len);

/* Calls line(ud, text, length) for each line of the file, without its line ending ("\n" or
 * "\r\n"). Lines are lent from the file's mapping where it has one, else from a window read
 * a block at a time; valid only during the call. False if the file cannot be opened. */
bool common_file_for_each_line(const char *filename,
                               void (*line)(void *ud, const char *text, size_t length),
                               void *ud);

bool common_file_write_string(const char *filename, const char *data, size_t length);
/* The whole file into a malloc'd, terminated buffer of *length octets; the caller frees it. */
bool common_file_read_string(const char *filename, char **data, size_t *length);

#ifdef __cplusplus
}
#endif

#endif
