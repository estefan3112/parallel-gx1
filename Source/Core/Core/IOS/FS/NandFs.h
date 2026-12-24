/* Copyright 2018 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_FS_NAND_FS_H
#define CORE_IOS_FS_NAND_FS_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

struct pointer_wrap;

/* The NAND's file system: a directory of the host's, with a file beside it for the owners, the
 * modes and the order of the files in it. The emulation thread alone uses one. */
typedef struct nand_fs nand_fs_t;

/* In the order of IOS's error codes */
typedef enum nand_fs_result
{
   NAND_FS_SUCCESS = 0,
   NAND_FS_INVALID,
   NAND_FS_ACCESS_DENIED,
   NAND_FS_SUPERBLOCK_WRITE_FAILED,
   NAND_FS_SUPERBLOCK_INIT_FAILED,
   NAND_FS_ALREADY_EXISTS,
   NAND_FS_NOT_FOUND,
   NAND_FS_FST_FULL,
   NAND_FS_NO_FREE_SPACE,
   NAND_FS_NO_FREE_HANDLE,
   NAND_FS_TOO_MANY_PATH_COMPONENTS,
   NAND_FS_IN_USE,
   NAND_FS_BAD_BLOCK,
   NAND_FS_ECC_ERROR,
   NAND_FS_CRITICAL_ECC_ERROR,
   NAND_FS_FILE_NOT_EMPTY,
   NAND_FS_CHECK_FAILED,
   NAND_FS_UNKNOWN_ERROR
} nand_fs_result_t;

/* How a file can be used, a bit each */
enum
{
   NAND_FS_NONE = 0,
   NAND_FS_READ = 1,
   NAND_FS_WRITE = 2,
   NAND_FS_READ_WRITE = 3
};

enum
{
   NAND_FS_SEEK_SET = 0,
   NAND_FS_SEEK_CURRENT = 1,
   NAND_FS_SEEK_END = 2
};

typedef struct nand_fs_modes
{
   uint8_t owner;
   uint8_t group;
   uint8_t other;
} nand_fs_modes_t;

/* Goes into savestates as it is */
typedef struct nand_fs_metadata
{
   uint32_t uid;
   uint16_t gid;
   uint8_t attribute;
   nand_fs_modes_t modes;
   bool is_file;
   uint32_t size;
   uint16_t fst_index;
} nand_fs_metadata_t;

/* The size of a cluster of the NAND in bytes, how many there are, and how many of them are for
 * bad blocks and similar, which normal writes cannot use */
#define NAND_FS_CLUSTER_SIZE 16384
#define NAND_FS_TOTAL_CLUSTERS 0x7ec0
#define NAND_FS_RESERVED_CLUSTERS 0x0300
#define NAND_FS_USABLE_CLUSTERS (NAND_FS_TOTAL_CLUSTERS - NAND_FS_RESERVED_CLUSTERS)
#define NAND_FS_TOTAL_INODES 0x17ff

typedef struct nand_fs_stats
{
   uint32_t cluster_size;
   uint32_t free_clusters;
   uint32_t used_clusters;
   uint32_t bad_clusters;
   uint32_t reserved_clusters;
   uint32_t free_inodes;
   uint32_t used_inodes;
} nand_fs_stats_t;

typedef struct nand_fs_directory_stats
{
   uint32_t used_clusters;
   uint32_t used_inodes;
} nand_fs_directory_stats_t;

typedef struct nand_fs_file_status
{
   uint32_t offset;
   uint32_t size;
} nand_fs_file_status_t;

/* The most components a path can have, and the most characters it and a file name can have */
#define NAND_FS_MAX_PATH_DEPTH 8
#define NAND_FS_MAX_PATH_LENGTH 64
#define NAND_FS_MAX_FILE_NAME_LENGTH 12

/* The names in a directory */
typedef struct nand_fs_list
{
   char (*names)[NAND_FS_MAX_FILE_NAME_LENGTH + 1];
   uint32_t count;
} nand_fs_list_t;

void nand_fs_list_free(nand_fs_list_t *list);

bool nand_fs_is_valid_path(const char *path);
bool nand_fs_is_valid_non_root_path(const char *path);

/* What IOS answers for it */
int32_t nand_fs_ipc_result(nand_fs_result_t result);

/* The NAND in the directory root_path of the host's; NULL when out of memory. It ignores some of
 * what a NAND checks, and has defaults for files it has no metadata of. */
nand_fs_t *nand_fs_new(const char *root_path);
/* NULL is let be */
void nand_fs_free(nand_fs_t *fs);

void nand_fs_do_state(nand_fs_t *fs, struct pointer_wrap *p);

nand_fs_result_t nand_fs_format(nand_fs_t *fs, uint32_t uid);

/* A descriptor for a file into *fd, for NAND_FS_READ, NAND_FS_WRITE or both */
nand_fs_result_t nand_fs_open(nand_fs_t *fs, const char *path, uint8_t mode, uint32_t *fd);
/* The same to read and write, for a file created where there is none */
nand_fs_result_t nand_fs_create_and_open(nand_fs_t *fs, uint32_t uid, uint16_t gid,
      const char *path, nand_fs_modes_t modes, uint32_t *fd);
nand_fs_result_t nand_fs_close(nand_fs_t *fs, uint32_t fd);
/* How much was read, which stops at the end of the file, into *bytes_read */
nand_fs_result_t nand_fs_read(nand_fs_t *fs, uint32_t fd, void *data, uint32_t size,
      uint32_t *bytes_read);
nand_fs_result_t nand_fs_write(nand_fs_t *fs, uint32_t fd, const void *data, uint32_t size,
      uint32_t *bytes_written);
nand_fs_result_t nand_fs_seek(nand_fs_t *fs, uint32_t fd, uint32_t offset, uint32_t whence,
      uint32_t *new_offset);
/* Out is left alone on failure, which an open descriptor never has */
nand_fs_result_t nand_fs_get_file_status(nand_fs_t *fs, uint32_t fd, nand_fs_file_status_t *out);

/* The first size bytes of a file into data; false when it has fewer or cannot be read */
bool nand_fs_read_file(nand_fs_t *fs, const char *path, void *data, uint32_t size);
/* Over what is there from its start on, in a file that is made for all to read and write, and so
 * are the directories it is in, where there is none */
bool nand_fs_write_file(nand_fs_t *fs, uint32_t uid, uint16_t gid, const char *path,
      const void *data, uint32_t size);

nand_fs_result_t nand_fs_create_file(nand_fs_t *fs, uint32_t uid, uint16_t gid, const char *path,
      uint8_t attribute, nand_fs_modes_t modes);
nand_fs_result_t nand_fs_create_directory(nand_fs_t *fs, uint32_t uid, uint16_t gid,
      const char *path, uint8_t attribute, nand_fs_modes_t modes);
/* The parents of a path that are not there: "/a" for "/a/b", "/a" and "/a/b" for "/a/b/" */
nand_fs_result_t nand_fs_create_full_path(nand_fs_t *fs, uint32_t uid, uint16_t gid,
      const char *path, uint8_t attribute, nand_fs_modes_t modes);
/* A file, or a directory with all in it */
nand_fs_result_t nand_fs_delete(nand_fs_t *fs, uint32_t uid, uint16_t gid, const char *path);
nand_fs_result_t nand_fs_rename(nand_fs_t *fs, uint32_t uid, uint16_t gid, const char *old_path,
      const char *new_path);

/* The names in a directory, but not in those in it; empty on failure. nand_fs_list_free
 * afterwards in either case. */
nand_fs_result_t nand_fs_read_directory(nand_fs_t *fs, uint32_t uid, uint16_t gid,
      const char *path, nand_fs_list_t *list);

/* Out is left alone on failure */
nand_fs_result_t nand_fs_get_metadata(nand_fs_t *fs, uint32_t uid, uint16_t gid, const char *path,
      nand_fs_metadata_t *out);
nand_fs_result_t nand_fs_set_metadata(nand_fs_t *fs, uint32_t caller_uid, const char *path,
      uint32_t uid, uint16_t gid, uint8_t attribute, nand_fs_modes_t modes);

nand_fs_result_t nand_fs_get_stats(nand_fs_t *fs, nand_fs_stats_t *out);
/* No more is told than a NAND has, however much is in the host's directory */
nand_fs_result_t nand_fs_get_directory_stats(nand_fs_t *fs, const char *path,
      nand_fs_directory_stats_t *out);

RETRO_END_DECLS

#endif
