/* Copyright 2018 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/FS/FsCore.h"

#include <stdlib.h>
#include <string.h>

#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/WiiNand.h"

/* Time base ticks in the CPU's (SystemTimers.h) */
#define FS_TB_TICKS(tb_ticks) ((uint64_t)(tb_ticks) * 12)
#define FS_IPC_OVERHEAD_TICKS FS_TB_TICKS(2700)
#define FS_FREE_CLUSTER_CHECK_TICKS FS_TB_TICKS(1000)

/* The first ones are for the PPC */
#define FS_FIRST_FD 0x18

/* The commands */
#define ISFS_IOCTL_FORMAT 1
#define ISFS_IOCTL_GETSTATS 2
#define ISFS_IOCTL_CREATEDIR 3
#define ISFS_IOCTLV_READDIR 4
#define ISFS_IOCTL_SETATTR 5
#define ISFS_IOCTL_GETATTR 6
#define ISFS_IOCTL_DELETE 7
#define ISFS_IOCTL_RENAME 8
#define ISFS_IOCTL_CREATEFILE 9
#define ISFS_IOCTL_SETFILEVERCTRL 10
#define ISFS_IOCTL_GETFILESTATS 11
#define ISFS_IOCTLV_GETUSAGE 12
#define ISFS_IOCTL_SHUTDOWN 13

/* A path in a command, and the parameters some have: a uid, a gid, a path, the modes and the
 * attribute, big endian */
#define ISFS_PATH_SIZE 64
#define ISFS_PARAMS_SIZE 0x4a
#define ISFS_PARAMS_GID 0x04
#define ISFS_PARAMS_PATH 0x06
#define ISFS_PARAMS_MODES 0x46
#define ISFS_PARAMS_ATTRIBUTE 0x49

typedef struct isfs_params
{
   uint32_t uid;
   uint16_t gid;
   uint8_t attribute;
   nand_fs_modes_t modes;
   char path[ISFS_PATH_SIZE + 1];
} isfs_params_t;

/* How long things take, measured on consoles */

static void fs_add_ticks(uint64_t *ticks, uint64_t more)
{
   if (ticks)
      *ticks += more;
}

static uint64_t fs_superblock_write_ticks(uint32_t ios_version)
{
   if (ios_version == 28 || ios_version == 80)
      return FS_TB_TICKS(3350000);
   if (ios_version < 28)
      return FS_TB_TICKS(4100000);
   return FS_TB_TICKS(3170000);
}

/* Half of what two clusters take */
static uint64_t fs_cluster_write_ticks(uint32_t ios_version)
{
   return ios_version < 28 ? FS_TB_TICKS(370000) : FS_TB_TICKS(300000);
}

static uint64_t fs_cluster_read_ticks(uint32_t ios_version)
{
   if (ios_version == 28 || ios_version == 80)
      return FS_TB_TICKS(125000);
   if (ios_version < 28)
      return FS_TB_TICKS(165000);
   return FS_TB_TICKS(115000);
}

/* What is cached is copied from or to a buffer. These are a linear regression on cached reads of
 * various sizes, with an R^2 of 0.9999. Older versions have a simple memcpy, without larger
 * steps for large copies. */
static uint64_t fs_copy_ticks(uint32_t ios_version, uint32_t size)
{
   if (ios_version < 28)
      return FS_TB_TICKS(size + 3);
   return FS_TB_TICKS(0.636 * size + 150.0);
}

/* A lookup stops at the first path that does not exist, but it is taken to go all the way, or each
 * component would have to be checked. With split, the parent and the file name are looked up
 * separately. */
static uint64_t fs_lookup_ticks(const char *path, bool split)
{
   unsigned components = 0;
   const char *c;

   for (c = path; *c; c++)
   {
      if (*c == '/')
         components++;
   }
   if (!components)
      return 0;
   /* Paths that end with a slash are rejected early */
   if (c[-1] == '/')
      return FS_TB_TICKS(300);
   return split ? FS_TB_TICKS(1000 + 340 * components) : FS_TB_TICKS(680 * components);
}

/* Logs a command by its name and path, and what came of it, which is returned as IOS's result */
static int32_t fs_log_result(const char *what, const char *path, nand_fs_result_t result)
{
   const int32_t ipc_result = nand_fs_ipc_result(result);
   common_log(result == NAND_FS_SUCCESS ? COMMON_LOG_LINFO : COMMON_LOG_LERROR, COMMON_LOG_IOS_FS,
         __FILE__, __LINE__, "Command: %s(%.64s): Result %d", what, path, (int)ipc_result);
   return ipc_result;
}

/* Descriptors. They stay where they are while they are open. */

static fs_core_handle_t *fs_find(fs_core_t *core, uint64_t fd)
{
   int i;
   for (i = 0; i < FS_CORE_MAX_FILES; i++)
   {
      if (core->files[i].used && core->files[i].fd == fd)
         return &core->files[i].handle;
   }
   return NULL;
}

/* The one open on a file; NULL for others */
static fs_core_handle_t *fs_find_file(fs_core_t *core, uint64_t fd)
{
   fs_core_handle_t *const handle = fs_find(core, fd);
   return handle && handle->nand_fd != FS_CORE_NO_FILE ? handle : NULL;
}

/* A zeroed handle for the descriptor, which there has to be room for */
static fs_core_handle_t *fs_add(fs_core_t *core, uint64_t fd)
{
   fs_core_handle_t *handle = fs_find(core, fd);
   int i;
   for (i = 0; !handle && i < FS_CORE_MAX_FILES; i++)
   {
      if (core->files[i].used)
         continue;
      core->files[i].used = true;
      core->files[i].fd   = fd;
      core->file_count++;
      handle = &core->files[i].handle;
   }
   if (handle)
      memset(handle, 0, sizeof(*handle));
   return handle;
}

static void fs_remove(fs_core_t *core, uint64_t fd)
{
   int i;
   for (i = 0; i < FS_CORE_MAX_FILES; i++)
   {
      if (core->files[i].used && core->files[i].fd == fd)
      {
         core->files[i].used = false;
         core->file_count--;
         return;
      }
   }
}

void fs_core_init(fs_core_t *core, nand_fs_t *nand, uint32_t ios_version)
{
   memset(core, 0, sizeof(*core));
   core->nand        = nand;
   core->ios_version = ios_version;
   core->next_fd     = FS_FIRST_FD;
   wii_nand_clear_tmp(nand);
}

void fs_core_do_state(fs_core_t *core, pointer_wrap_t *p)
{
   uint32_t count = (uint32_t)core->file_count;
   uint32_t i;

   pointer_wrap_do_bool(p, &core->dirty_cache);
   POINTER_WRAP_DO(p, core->cache_chain_index);
   pointer_wrap_do_bool(p, &core->has_cache_fd);
   if (core->has_cache_fd)
      POINTER_WRAP_DO(p, core->cache_fd);
   POINTER_WRAP_DO(p, core->next_fd);

   /* Each descriptor and its handle, by descriptor */
   POINTER_WRAP_DO(p, count);
   if (pointer_wrap_is_read(p))
   {
      for (i = 0; i < FS_CORE_MAX_FILES; i++)
         core->files[i].used = false;
      core->file_count = 0;
      for (i = 0; i < count && pointer_wrap_is_read(p); i++)
      {
         uint64_t fd = 0;
         fs_core_handle_t handle;
         fs_core_handle_t *added;

         memset(&handle, 0, sizeof(handle));
         POINTER_WRAP_DO(p, fd);
         POINTER_WRAP_DO(p, handle);
         added = fs_add(core, fd);
         if (added)
            *added = handle;
      }
   }
   else
   {
      fs_core_file_t *order[FS_CORE_MAX_FILES];
      uint32_t used = 0;
      for (i = 0; i < FS_CORE_MAX_FILES; i++)
      {
         uint32_t j;
         if (!core->files[i].used)
            continue;
         for (j = used++; j > 0 && order[j - 1]->fd > core->files[i].fd; j--)
            order[j] = order[j - 1];
         order[j] = &core->files[i];
      }
      for (i = 0; i < used; i++)
      {
         POINTER_WRAP_DO(p, order[i]->fd);
         POINTER_WRAP_DO(p, order[i]->handle);
      }
   }
}

static int64_t fs_open(fs_core_t *core, uint32_t uid, uint16_t gid, const char *path,
      uint8_t mode, bool has_fd, uint64_t fd, uint64_t *ticks)
{
   const size_t length = strlen(path);
   uint32_t nand_fd    = FS_CORE_NO_FILE;
   fs_core_handle_t *handle;

   fs_add_ticks(ticks, FS_IPC_OVERHEAD_TICKS);
   if (core->file_count >= FS_CORE_MAX_FILES)
      return nand_fs_ipc_result(NAND_FS_NO_FREE_HANDLE);
   if (length >= ISFS_PATH_SIZE)
      return nand_fs_ipc_result(NAND_FS_INVALID);
   if (!has_fd)
      fd = core->next_fd++;

   if (strcmp(path, "/dev/fs"))
   {
      nand_fs_result_t result;
      fs_add_ticks(ticks, fs_lookup_ticks(path, false));
      result = nand_fs_open(core->nand, path, mode, &nand_fd);
      fs_log_result("OpenFile", path, result);
      if (result != NAND_FS_SUCCESS)
         return nand_fs_ipc_result(result);
   }

   handle          = fs_add(core, fd);
   handle->gid     = gid;
   handle->uid     = uid;
   handle->nand_fd = nand_fd;
   if (nand_fd != FS_CORE_NO_FILE)
      memcpy(handle->name, path, length);
   return (int64_t)fd;
}

int64_t fs_core_open(fs_core_t *core, uint32_t uid, uint16_t gid, const char *path, uint8_t mode,
      uint64_t *ticks)
{
   return fs_open(core, uid, gid, path, mode, false, 0, ticks);
}

int32_t fs_core_open_fd(fs_core_t *core, uint32_t uid, uint16_t gid, const char *path,
      uint8_t mode, uint32_t fd, uint64_t *ticks)
{
   return (int32_t)fs_open(core, uid, gid, path, mode, true, fd, ticks);
}

/* The cache of a cluster: what reading and writing it does and takes */

static bool fs_has_cache_for(const fs_core_t *core, uint64_t fd, uint32_t offset)
{
   return core->has_cache_fd && core->cache_fd == fd
      && core->cache_chain_index == (uint16_t)(offset / NAND_FS_CLUSTER_SIZE);
}

static uint64_t fs_flush_cache(fs_core_t *core)
{
   fs_core_handle_t *handle;
   if (!core->has_cache_fd || !core->dirty_cache)
      return 0;
   core->dirty_cache = false;
   handle            = fs_find(core, core->cache_fd);
   if (handle)
      handle->superblock_flush_needed = true;
   return fs_cluster_write_ticks(core->ios_version);
}

static uint64_t fs_populate_cache(fs_core_t *core, uint64_t fd, uint32_t offset,
      uint32_t file_size)
{
   uint64_t ticks;
   if (fs_has_cache_for(core, fd, offset))
      return 0;
   ticks = fs_flush_cache(core);
   if (offset < file_size)
      ticks += fs_cluster_read_ticks(core->ios_version);
   core->cache_fd          = fd;
   core->has_cache_fd      = true;
   core->cache_chain_index = (uint16_t)(offset / NAND_FS_CLUSTER_SIZE);
   return ticks;
}

/* Goes through parts of what FS does to read or write. To be called before that is done. */
static uint64_t fs_transfer_ticks(fs_core_t *core, fs_core_handle_t *handle, uint64_t fd,
      bool is_write, uint32_t size)
{
   const uint32_t version       = core->ios_version;
   nand_fs_file_status_t status = { 0, 0 };
   uint64_t ticks               = 0;
   uint32_t offset;

   nand_fs_get_file_status(core->nand, handle->nand_fd, &status);
   offset = status.offset;
   if (!is_write)
   {
      const uint32_t left = offset < status.size ? status.size - offset : 0;
      if (size > left)
         size = left;
   }

   while (size)
   {
      uint32_t step;
      if (size >= NAND_FS_CLUSTER_SIZE && offset % NAND_FS_CLUSTER_SIZE == 0
            && !fs_has_cache_for(core, fd, offset))
      {
         /* A whole cluster goes straight from or to the request */
         step = NAND_FS_CLUSTER_SIZE;
         if (is_write)
         {
            ticks                          += fs_cluster_write_ticks(version);
            handle->superblock_flush_needed = true;
         }
         else
            ticks += fs_cluster_read_ticks(version);
      }
      else
      {
         ticks += fs_populate_cache(core, fd, offset, status.size);
         step   = NAND_FS_CLUSTER_SIZE - offset % NAND_FS_CLUSTER_SIZE;
         if (step > size)
            step = size;
         ticks += fs_copy_ticks(version, step);
         if (is_write)
            ticks += FS_FREE_CLUSTER_CHECK_TICKS;
         core->dirty_cache = is_write;
         if (is_write && (offset + step) % NAND_FS_CLUSTER_SIZE == 0)
            ticks += fs_flush_cache(core);
      }
      offset += step;
      size   -= step;
   }
   return ticks;
}

int32_t fs_core_close(fs_core_t *core, uint64_t fd, uint64_t *ticks)
{
   const fs_core_handle_t *const handle = fs_find_file(core, fd);
   nand_fs_result_t result              = NAND_FS_SUCCESS;

   fs_add_ticks(ticks, FS_IPC_OVERHEAD_TICKS);
   if (handle)
   {
      if (core->has_cache_fd && core->cache_fd == fd)
      {
         fs_add_ticks(ticks, fs_flush_cache(core));
         core->has_cache_fd = false;
      }
      if (handle->superblock_flush_needed)
         fs_add_ticks(ticks, fs_superblock_write_ticks(core->ios_version));
      result = nand_fs_close(core->nand, handle->nand_fd);
      fs_log_result("Close", handle->name, result);
   }
   fs_remove(core, fd);
   return nand_fs_ipc_result(result);
}

int32_t fs_core_read(fs_core_t *core, uint64_t fd, void *data, uint32_t size, uint64_t *ticks)
{
   fs_core_handle_t *const handle = fs_find_file(core, fd);
   uint32_t bytes                 = 0;
   nand_fs_result_t result;

   fs_add_ticks(ticks, FS_IPC_OVERHEAD_TICKS);
   /* data is NULL for a buffer outside emulated memory */
   if (!handle || (size && !data))
      return nand_fs_ipc_result(NAND_FS_INVALID);
   fs_add_ticks(ticks, fs_transfer_ticks(core, handle, fd, false, size));
   result = nand_fs_read(core->nand, handle->nand_fd, data, size, &bytes);
   return result == NAND_FS_SUCCESS ? (int32_t)bytes : nand_fs_ipc_result(result);
}

int32_t fs_core_write(fs_core_t *core, uint64_t fd, const void *data, uint32_t size,
      uint64_t *ticks)
{
   fs_core_handle_t *const handle = fs_find_file(core, fd);
   uint32_t bytes                 = 0;
   nand_fs_result_t result;

   fs_add_ticks(ticks, FS_IPC_OVERHEAD_TICKS);
   if (!handle || (size && !data))
      return nand_fs_ipc_result(NAND_FS_INVALID);
   fs_add_ticks(ticks, fs_transfer_ticks(core, handle, fd, true, size));
   result = nand_fs_write(core->nand, handle->nand_fd, data, size, &bytes);
   return result == NAND_FS_SUCCESS ? (int32_t)bytes : nand_fs_ipc_result(result);
}

int32_t fs_core_seek(fs_core_t *core, uint64_t fd, uint32_t offset, uint32_t whence,
      uint64_t *ticks)
{
   const fs_core_handle_t *const handle = fs_find_file(core, fd);
   uint32_t new_offset                  = 0;
   nand_fs_result_t result;

   fs_add_ticks(ticks, FS_IPC_OVERHEAD_TICKS);
   if (!handle)
      return nand_fs_ipc_result(NAND_FS_INVALID);
   result = nand_fs_seek(core->nand, handle->nand_fd, offset, whence, &new_offset);
   fs_log_result("Seek", handle->name, result);
   return result == NAND_FS_SUCCESS ? (int32_t)new_offset : nand_fs_ipc_result(result);
}

nand_fs_result_t fs_core_get_status(fs_core_t *core, uint64_t fd, nand_fs_file_status_t *out,
      uint64_t *ticks)
{
   const fs_core_handle_t *const handle = fs_find_file(core, fd);
   nand_fs_result_t result;

   fs_add_ticks(ticks, FS_IPC_OVERHEAD_TICKS);
   if (!handle)
      return NAND_FS_INVALID;
   result = nand_fs_get_file_status(core->nand, handle->nand_fd, out);
   fs_log_result("GetFileStatus", handle->name, result);
   return result;
}

/* The superblock is written, whatever comes of it */
static nand_fs_result_t fs_changed(const fs_core_t *core, const char *what, const char *path,
      nand_fs_result_t result, uint64_t *ticks)
{
   fs_add_ticks(ticks, FS_IPC_OVERHEAD_TICKS + fs_superblock_write_ticks(core->ios_version));
   fs_log_result(what, path, result);
   return result;
}

nand_fs_result_t fs_core_create(fs_core_t *core, uint32_t uid, uint16_t gid, const char *path,
      uint8_t attribute, nand_fs_modes_t modes, uint64_t *ticks)
{
   return fs_changed(core, "CreateFile", path,
         nand_fs_create_file(core->nand, uid, gid, path, attribute, modes), ticks);
}

nand_fs_result_t fs_core_delete(fs_core_t *core, uint32_t uid, uint16_t gid, const char *path,
      uint64_t *ticks)
{
   return fs_changed(core, "Delete", path, nand_fs_delete(core->nand, uid, gid, path), ticks);
}

nand_fs_result_t fs_core_rename(fs_core_t *core, uint32_t uid, uint16_t gid, const char *old_path,
      const char *new_path, uint64_t *ticks)
{
   return fs_changed(core, "Rename", old_path,
         nand_fs_rename(core->nand, uid, gid, old_path, new_path), ticks);
}

uint8_t *fs_core_read_file(fs_core_t *core, const char *path, size_t max_size, size_t *size,
      uint64_t *ticks)
{
   nand_fs_file_status_t status = { 0, 0 };
   uint8_t *data                = NULL;
   const int64_t fd             = fs_core_open(core, 0, 0, path, NAND_FS_READ, ticks);

   if (fd < 0)
      return NULL;
   fs_core_get_status(core, (uint64_t)fd, &status, ticks);
   if (status.size && (!max_size || status.size <= max_size))
      data = (uint8_t*)malloc(status.size);
   if (data && fs_core_read(core, (uint64_t)fd, data, status.size, ticks) != (int32_t)status.size)
   {
      free(data);
      data = NULL;
   }
   fs_core_close(core, (uint64_t)fd, ticks);
   *size = data ? status.size : 0;
   return data;
}

/* The commands */

static bool isfs_get_params(const memory_manager_t *memory, fs_core_buffer_t in,
      isfs_params_t *out)
{
   uint8_t raw[ISFS_PARAMS_SIZE];
   if (in.size < sizeof(raw))
      return false;
   mem_copy_from_emu(memory, raw, in.address, sizeof(raw));
   out->uid         = common_read_be32(raw);
   out->gid         = common_read_be16(raw + ISFS_PARAMS_GID);
   out->modes.owner = raw[ISFS_PARAMS_MODES];
   out->modes.group = raw[ISFS_PARAMS_MODES + 1];
   out->modes.other = raw[ISFS_PARAMS_MODES + 2];
   out->attribute   = raw[ISFS_PARAMS_ATTRIBUTE];
   memcpy(out->path, raw + ISFS_PARAMS_PATH, ISFS_PATH_SIZE);
   out->path[ISFS_PATH_SIZE] = '\0';
   return true;
}

static nand_fs_result_t isfs_get_stats(fs_core_t *core, memory_manager_t *memory,
      fs_core_buffer_t out)
{
   nand_fs_stats_t stats;
   const nand_fs_result_t result = nand_fs_get_stats(core->nand, &stats);
   fs_log_result("GetNandStats", "", result);
   if (result == NAND_FS_SUCCESS)
   {
      mem_write_u32(memory, stats.cluster_size, out.address);
      mem_write_u32(memory, stats.free_clusters, out.address + 0x04);
      mem_write_u32(memory, stats.used_clusters, out.address + 0x08);
      mem_write_u32(memory, stats.bad_clusters, out.address + 0x0c);
      mem_write_u32(memory, stats.reserved_clusters, out.address + 0x10);
      mem_write_u32(memory, stats.free_inodes, out.address + 0x14);
      mem_write_u32(memory, stats.used_inodes, out.address + 0x18);
   }
   return result;
}

static nand_fs_result_t isfs_get_attribute(fs_core_t *core, const fs_core_handle_t *handle,
      memory_manager_t *memory, fs_core_buffer_t in, fs_core_buffer_t out, uint64_t *ticks)
{
   char path[ISFS_PATH_SIZE + 1];
   nand_fs_metadata_t metadata;
   nand_fs_result_t result;

   if (in.size < ISFS_PATH_SIZE || out.size < ISFS_PARAMS_SIZE)
      return NAND_FS_INVALID;
   mem_copy_string_from_emu(memory, path, in.address, ISFS_PATH_SIZE);
   *ticks += fs_lookup_ticks(path, true);
   result  = nand_fs_get_metadata(core->nand, handle->uid, handle->gid, path, &metadata);
   fs_log_result("GetMetadata", path, result);
   if (result == NAND_FS_SUCCESS)
   {
      /* IOS leaves the path as what its stack had there: it is zeroes here, to be deterministic */
      mem_memset(memory, out.address, 0, ISFS_PARAMS_SIZE);
      mem_write_u32(memory, metadata.uid, out.address);
      mem_write_u16(memory, metadata.gid, out.address + ISFS_PARAMS_GID);
      mem_copy_to_emu(memory, out.address + ISFS_PARAMS_MODES, &metadata.modes,
            sizeof(metadata.modes));
      mem_write_u8(memory, metadata.attribute, out.address + ISFS_PARAMS_ATTRIBUTE);
   }
   return result;
}

int32_t fs_core_ioctl(fs_core_t *core, memory_manager_t *memory, uint64_t fd, uint32_t command,
      fs_core_buffer_t in, fs_core_buffer_t out, uint64_t *ticks)
{
   const fs_core_handle_t *const handle = fs_find(core, fd);
   nand_fs_result_t result              = NAND_FS_INVALID;
   isfs_params_t params;

   if (!handle)
      return nand_fs_ipc_result(NAND_FS_INVALID);

   if (command == ISFS_IOCTL_GETSTATS && out.size >= 0x1c)
      return nand_fs_ipc_result(isfs_get_stats(core, memory, out));

   *ticks = FS_IPC_OVERHEAD_TICKS;
   switch (command)
   {
      case ISFS_IOCTL_FORMAT:
         result = nand_fs_format(core->nand, handle->uid);
         if (result == NAND_FS_SUCCESS)
            *ticks += fs_superblock_write_ticks(core->ios_version);
         break;
      case ISFS_IOCTL_CREATEDIR:
         if (!isfs_get_params(memory, in, &params))
            break;
         result = nand_fs_create_directory(core->nand, handle->uid, handle->gid, params.path,
               params.attribute, params.modes);
         fs_log_result("CreateDirectory", params.path, result);
         if (result == NAND_FS_SUCCESS)
            *ticks += fs_superblock_write_ticks(core->ios_version);
         break;
      case ISFS_IOCTL_SETATTR:
         if (!isfs_get_params(memory, in, &params))
            break;
         result = nand_fs_set_metadata(core->nand, handle->uid, params.path, params.uid,
               params.gid, params.attribute, params.modes);
         fs_log_result("SetMetadata", params.path, result);
         if (result == NAND_FS_SUCCESS)
            *ticks += fs_superblock_write_ticks(core->ios_version);
         break;
      case ISFS_IOCTL_GETATTR:
         result = isfs_get_attribute(core, handle, memory, in, out, ticks);
         break;
      case ISFS_IOCTL_DELETE:
         if (in.size < ISFS_PATH_SIZE)
            break;
         mem_copy_string_from_emu(memory, params.path, in.address, ISFS_PATH_SIZE);
         *ticks = 0;
         result = fs_core_delete(core, handle->uid, handle->gid, params.path, ticks);
         break;
      case ISFS_IOCTL_RENAME:
      {
         char new_path[ISFS_PATH_SIZE + 1];
         if (in.size < ISFS_PATH_SIZE * 2)
            break;
         mem_copy_string_from_emu(memory, params.path, in.address, ISFS_PATH_SIZE);
         mem_copy_string_from_emu(memory, new_path, in.address + ISFS_PATH_SIZE, ISFS_PATH_SIZE);
         *ticks = 0;
         result = fs_core_rename(core, handle->uid, handle->gid, params.path, new_path, ticks);
         break;
      }
      case ISFS_IOCTL_CREATEFILE:
         if (!isfs_get_params(memory, in, &params))
            break;
         *ticks = 0;
         result = fs_core_create(core, handle->uid, handle->gid, params.path, params.attribute,
               params.modes, NULL);
         break;
      case ISFS_IOCTL_SETFILEVERCTRL:
         if (!isfs_get_params(memory, in, &params))
            break;
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_FS, __FILE__, __LINE__,
               "SetFileVersionControl(%s, %#x): Stubbed", params.path,
               (unsigned)params.attribute);
         result = NAND_FS_SUCCESS;
         break;
      case ISFS_IOCTL_GETFILESTATS:
      {
         nand_fs_file_status_t status;
         if (out.size < 8)
            break;
         *ticks = 0;
         result = fs_core_get_status(core, fd, &status, ticks);
         if (result == NAND_FS_SUCCESS)
         {
            mem_write_u32(memory, status.size, out.address);
            mem_write_u32(memory, status.offset, out.address + 4);
         }
         break;
      }
      case ISFS_IOCTL_SHUTDOWN:
         result = NAND_FS_SUCCESS;
         break;
      default:
         break;
   }
   return nand_fs_ipc_result(result);
}

/* The names in a directory with how many there are, or only that */
static nand_fs_result_t isfs_read_directory(fs_core_t *core, const fs_core_handle_t *handle,
      memory_manager_t *memory, const fs_core_buffer_t *in, size_t in_count,
      const fs_core_buffer_t *out, size_t out_count)
{
   const bool has_names = in_count == 2;
   char directory[ISFS_PATH_SIZE + 1];
   nand_fs_list_t list;
   nand_fs_result_t result;
   uint32_t count_address;
   uint32_t max_count = 0;

   if (!in_count || in_count > 2 || in_count != out_count || in[0].size != ISFS_PATH_SIZE)
      return NAND_FS_INVALID;
   if (has_names)
   {
      if (in[1].size != 4 || out[1].size != 4)
         return NAND_FS_INVALID;
      max_count     = mem_read_u32(memory, in[1].address);
      count_address = out[1].address;
      if (out[0].size != (NAND_FS_MAX_FILE_NAME_LENGTH + 1) * max_count)
         return NAND_FS_INVALID;
      mem_write_u32(memory, max_count, count_address);
   }
   else
   {
      if (out[0].size != 4)
         return NAND_FS_INVALID;
      count_address = out[0].address;
   }

   mem_copy_string_from_emu(memory, directory, in[0].address, ISFS_PATH_SIZE);
   result = nand_fs_read_directory(core->nand, handle->uid, handle->gid, directory, &list);
   fs_log_result("ReadDirectory", directory, result);
   if (result != NAND_FS_SUCCESS)
      return result;

   if (has_names && out[0].address)
   {
      uint32_t address = out[0].address;
      uint32_t i;
      if (list.count > max_count)
         list.count = max_count;
      for (i = 0; i < list.count; i++)
      {
         /* one after the other, each terminated */
         const uint32_t length = (uint32_t)strlen(list.names[i]);
         mem_memset(memory, address, 0, NAND_FS_MAX_FILE_NAME_LENGTH + 1);
         mem_copy_to_emu(memory, address, list.names[i], length);
         address += length + 1;
      }
   }
   mem_write_u32(memory, list.count, count_address);
   nand_fs_list_free(&list);
   return NAND_FS_SUCCESS;
}

static nand_fs_result_t isfs_get_usage(fs_core_t *core, memory_manager_t *memory,
      const fs_core_buffer_t *in, size_t in_count, const fs_core_buffer_t *out, size_t out_count)
{
   char directory[ISFS_PATH_SIZE + 1];
   nand_fs_directory_stats_t stats;
   nand_fs_result_t result;

   if (in_count != 1 || out_count != 2 || in[0].size != ISFS_PATH_SIZE || out[0].size != 4
         || out[1].size != 4 || !in[0].address || !out[0].address || !out[1].address)
      return NAND_FS_INVALID;
   mem_copy_string_from_emu(memory, directory, in[0].address, ISFS_PATH_SIZE);
   result = nand_fs_get_directory_stats(core->nand, directory, &stats);
   fs_log_result("GetDirectoryStats", directory, result);
   if (result == NAND_FS_SUCCESS)
   {
      mem_write_u32(memory, stats.used_clusters, out[0].address);
      mem_write_u32(memory, stats.used_inodes, out[1].address);
   }
   return result;
}

int32_t fs_core_ioctlv(fs_core_t *core, memory_manager_t *memory, uint64_t fd, uint32_t command,
      const fs_core_buffer_t *in, size_t in_count, const fs_core_buffer_t *out, size_t out_count,
      uint64_t *ticks)
{
   const fs_core_handle_t *const handle = fs_find(core, fd);
   nand_fs_result_t result              = NAND_FS_INVALID;

   if (!handle)
      return nand_fs_ipc_result(NAND_FS_INVALID);
   *ticks = FS_IPC_OVERHEAD_TICKS;
   if (command == ISFS_IOCTLV_READDIR)
      result = isfs_read_directory(core, handle, memory, in, in_count, out, out_count);
   else if (command == ISFS_IOCTLV_GETUSAGE)
      result = isfs_get_usage(core, memory, in, in_count, out, out_count);
   return nand_fs_ipc_result(result);
}
