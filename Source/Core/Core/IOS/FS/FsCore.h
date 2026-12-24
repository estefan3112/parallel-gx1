/* Copyright 2018 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_FS_FS_CORE_H
#define CORE_IOS_FS_FS_CORE_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/HW/MemmapC.h"
#include "Core/IOS/FS/NandFs.h"

RETRO_BEGIN_DECLS

/* IOS's file system module, /dev/fs: the NAND's files by its descriptors, and how long a Wii takes
 * for each command. Where ticks is not NULL, that is added to it, what the command costs to send
 * included. */

#define FS_CORE_MAX_FILES 16
#define FS_CORE_NO_FILE 0xffffffffu

/* Goes into savestates as it is */
typedef struct fs_core_handle
{
   uint16_t gid;
   uint32_t uid;
   uint32_t nand_fd; /* FS_CORE_NO_FILE for the device itself */
   char name[64];    /* not terminated when it fills this */
   bool superblock_flush_needed;
} fs_core_handle_t;

typedef struct fs_core_file
{
   bool used;
   uint64_t fd;
   fs_core_handle_t handle;
} fs_core_file_t;

typedef struct fs_core
{
   nand_fs_t *nand;      /* lent */
   uint32_t ios_version; /* what the timing depends on */

   /* The cluster it keeps in memory */
   bool dirty_cache;
   bool has_cache_fd;
   uint16_t cache_chain_index;
   uint64_t cache_fd; /* with has_cache_fd */

   uint64_t next_fd;
   fs_core_file_t files[FS_CORE_MAX_FILES];
   int file_count;
} fs_core_t;

/* Empties /tmp, as IOS does when it starts */
void fs_core_init(fs_core_t *core, nand_fs_t *nand, uint32_t ios_version);

struct pointer_wrap;
void fs_core_do_state(fs_core_t *core, struct pointer_wrap *p);

/* These return IOS's results, negative for errors */

/* A new descriptor, or the one the PPC asks for */
int64_t fs_core_open(fs_core_t *core, uint32_t uid, uint16_t gid, const char *path, uint8_t mode,
      uint64_t *ticks);
int32_t fs_core_open_fd(fs_core_t *core, uint32_t uid, uint16_t gid, const char *path,
      uint8_t mode, uint32_t fd, uint64_t *ticks);
int32_t fs_core_close(fs_core_t *core, uint64_t fd, uint64_t *ticks);
/* How many bytes; data can be NULL for none */
int32_t fs_core_read(fs_core_t *core, uint64_t fd, void *data, uint32_t size, uint64_t *ticks);
int32_t fs_core_write(fs_core_t *core, uint64_t fd, const void *data, uint32_t size,
      uint64_t *ticks);
/* The new offset; whence is a NAND_FS_SEEK_* */
int32_t fs_core_seek(fs_core_t *core, uint64_t fd, uint32_t offset, uint32_t whence,
      uint64_t *ticks);

nand_fs_result_t fs_core_get_status(fs_core_t *core, uint64_t fd, nand_fs_file_status_t *out,
      uint64_t *ticks);
nand_fs_result_t fs_core_create(fs_core_t *core, uint32_t uid, uint16_t gid, const char *path,
      uint8_t attribute, nand_fs_modes_t modes, uint64_t *ticks);
nand_fs_result_t fs_core_delete(fs_core_t *core, uint32_t uid, uint16_t gid, const char *path,
      uint64_t *ticks);
nand_fs_result_t fs_core_rename(fs_core_t *core, uint32_t uid, uint16_t gid, const char *old_path,
      const char *new_path, uint64_t *ticks);

/* The whole file on the heap, of a nonzero max_size at most; NULL when it is empty or cannot be
 * read */
uint8_t *fs_core_read_file(fs_core_t *core, const char *path, size_t max_size, size_t *size,
      uint64_t *ticks);

/* Buffers in emulated memory */
typedef struct fs_core_buffer
{
   uint32_t address;
   uint32_t size;
} fs_core_buffer_t;

/* The device's commands. *ticks is set to how long it takes, or left alone where that is not
 * known. */
int32_t fs_core_ioctl(fs_core_t *core, memory_manager_t *memory, uint64_t fd, uint32_t command,
      fs_core_buffer_t in, fs_core_buffer_t out, uint64_t *ticks);
/* in and out have in_count and out_count, but no more than 2 are looked at */
int32_t fs_core_ioctlv(fs_core_t *core, memory_manager_t *memory, uint64_t fd, uint32_t command,
      const fs_core_buffer_t *in, size_t in_count, const fs_core_buffer_t *out, size_t out_count,
      uint64_t *ticks);

RETRO_END_DECLS

#endif
