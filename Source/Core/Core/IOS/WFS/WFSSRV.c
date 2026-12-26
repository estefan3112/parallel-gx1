/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/WFS/WFSSRV.h"

#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>

#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/NandPaths.h"
#include "Common/RFile.h"
#include "Core/HW/Memmap.h"

enum
{
   IOCTL_WFS_INIT = 0x02,
   IOCTL_WFS_SHUTDOWN = 0x03,
   IOCTL_WFS_DEVICE_INFO = 0x04,
   IOCTL_WFS_GET_DEVICE_NAME = 0x05,
   IOCTL_WFS_UNMOUNT_VOLUME = 0x06,
   IOCTL_WFS_UNKNOWN_8 = 0x08,
   IOCTL_WFS_FLUSH = 0x0a,
   IOCTL_WFS_MKDIR = 0x0c,
   IOCTL_WFS_GLOB_START = 0x0d,
   IOCTL_WFS_GLOB_NEXT = 0x0e,
   IOCTL_WFS_GLOB_END = 0x0f,
   IOCTL_WFS_SET_HOMEDIR = 0x10,
   IOCTL_WFS_CHDIR = 0x11,
   IOCTL_WFS_GET_HOMEDIR = 0x12,
   IOCTL_WFS_GETCWD = 0x13,
   IOCTL_WFS_DELETE = 0x15,
   IOCTL_WFS_RENAME = 0x16,
   IOCTL_WFS_GET_ATTRIBUTES = 0x17,
   IOCTL_WFS_CREATE_OPEN = 0x19,
   IOCTL_WFS_OPEN = 0x1A,
   IOCTL_WFS_GET_SIZE = 0x1B,
   IOCTL_WFS_CLOSE = 0x1E,
   IOCTL_WFS_READ = 0x20,
   IOCTL_WFS_WRITE = 0x22,
   IOCTL_WFS_ATTACH_DETACH = 0x2d,
   IOCTL_WFS_ATTACH_DETACH_2 = 0x2e,
   IOCTL_WFS_RENAME_2 = 0x41,
   IOCTL_WFS_CLOSE_2 = 0x47,
   IOCTL_WFS_READ_ABSOLUTE = 0x48,
   IOCTL_WFS_WRITE_ABSOLUTE = 0x49
};

#define WFS_MAX_FDS 64

/* The drive, e.g. msc01 or msc02 */
#define WFS_DEVICE_NAME "msc01"
#define WFS_DEVICE_NAME_LENGTH (sizeof(WFS_DEVICE_NAME) - 1)

typedef struct wfs_fd
{
   RFILE *file; /* NULL when it is free */
   char path[WFS_PATH_SIZE];
} wfs_fd_t;

typedef struct wfssrv_device
{
   ios_device_t base;
   char home[WFS_PATH_SIZE];
   char current[WFS_PATH_SIZE];
   wfs_fd_t fds[WFS_MAX_FDS];
   /* The requests that are replied to at shutdown: grown by doubling, and kept */
   uint32_t *hanging;
   size_t num_hanging;
   size_t max_hanging;
} wfssrv_device_t;

/* ---- Paths */

const char *wfs_native_path(const char *path, wfs_native_path_t *native)
{
   const size_t root_length =
         strlcpy(native->path, common_file_user_path(D_WFSROOT_IDX), sizeof(native->path));
   if (root_length >= sizeof(native->path)
         || !common_nand_escape_path(path, native->path + root_length,
            sizeof(native->path) - root_length))
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WFS, __FILE__, __LINE__, "Path too long: %s",
            path);
      native->path[0] = '\0';
   }
   return native->path;
}

bool wfs_guest_string(const memory_manager_t *memory, uint32_t address, size_t size, char *out,
      size_t out_size)
{
   size_t length = 0;
   if (size != 0 && size < out_size)
   {
      mem_copy_string_from_emu(memory, out, address, size);
      return true;
   }
   while (length < out_size && (size == 0 || length < size))
   {
      out[length] = (char)mem_read_u8(memory, address + (uint32_t)length);
      if (out[length] == '\0')
         return true;
      length++;
   }
   out[0] = '\0';
   return false;
}

/* Appends the directories and the name in path to the length characters of out, with . and ..
 * taken out. False when it does not fit. */
static bool append_normalized(char *out, size_t out_size, size_t *length, const char *path)
{
   while (*path)
   {
      const char *const slash = strchr(path, '/');
      const size_t size       = slash ? (size_t)(slash - path) : strlen(path);
      if (size == 2 && path[0] == '.' && path[1] == '.' && *length != 0)
      {
         while (out[--*length] != '/')
            ;
      }
      else if (size != 0 && !(size == 1 && path[0] == '.'))
      {
         if (size + 1 >= out_size - *length)
            return false;
         out[(*length)++] = '/';
         memcpy(out + *length, path, size);
         *length += size;
      }
      path += slash ? size + 1 : size;
   }
   return true;
}

/* path from the root on, in out of WFS_PATH_SIZE; false, with out empty, when it does not fit */
static bool normalize_path(const wfssrv_device_t *wfs, const char *path, char *out)
{
   size_t length = 0;
   bool fits     = true;
   if (path[0] == '~')
      fits = append_normalized(out, WFS_PATH_SIZE, &length, wfs->home);
   else if (path[0] != '/')
      fits = append_normalized(out, WFS_PATH_SIZE, &length, wfs->current);
   fits = fits
         && append_normalized(out, WFS_PATH_SIZE, &length, path[0] == '~' ? path + 1 : path);
   if (!fits)
      length = 0;
   else if (length == 0)
      out[length++] = '/';
   out[length] = '\0';
   return fits;
}

/* The path in a request, with its length before it, normalized and as the host has it. */
static bool read_path(const wfssrv_device_t *wfs, uint32_t address, char *path)
{
   const memory_manager_t *const memory = wfs->base.kernel->memory;
   char text[WFS_PATH_SIZE];
   return wfs_guest_string(memory, address + 2, mem_read_u16(memory, address), text,
               sizeof(text))
         && normalize_path(wfs, text, path);
}

/* ---- Files */

static wfs_fd_t *find_fd(wfssrv_device_t *wfs, uint32_t fd)
{
   return fd < WFS_MAX_FDS && wfs->fds[fd].file ? &wfs->fds[fd] : NULL;
}

static void close_fd(wfssrv_device_t *wfs, uint32_t fd)
{
   wfs_fd_t *const open_fd = find_fd(wfs, fd);
   if (!open_fd)
      return;
   rfile_close(open_fd->file);
   open_fd->file = NULL;
}

static bool is_open(const wfssrv_device_t *wfs, const char *path)
{
   unsigned i;
   for (i = 0; i < WFS_MAX_FDS; i++)
   {
      if (wfs->fds[i].file && !strcmp(wfs->fds[i].path, path))
         return true;
   }
   return false;
}

static int32_t wfs_open(wfssrv_device_t *wfs, const ios_ioctl_request_t *request)
{
   static const char *const modes[] = { NULL, "rb", "wb", "r+b" };
   memory_manager_t *const memory   = wfs->base.kernel->memory;
   const bool create                = request->request == IOCTL_WFS_CREATE_OPEN;
   const uint32_t mode              = create ? 2 : mem_read_u32(memory, request->buffer_in);
   wfs_native_path_t native;
   char path[WFS_PATH_SIZE];
   uint32_t fd = 0;

   if (!read_path(wfs, request->buffer_in + 0x20, path))
      return WFS_EINVAL;
   while (fd < WFS_MAX_FDS && wfs->fds[fd].file)
      fd++;
   if (fd == WFS_MAX_FDS)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WFS, __FILE__, __LINE__,
            "IOCTL_WFS_OPEN(%s, %u): no free file descriptor", path, (unsigned)mode);
      return WFS_EBADFD;
   }
   if (mode >= 1 && mode <= 3)
      wfs->fds[fd].file = rfile_open(wfs_native_path(path, &native), modes[mode]);
   if (!wfs->fds[fd].file)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WFS, __FILE__, __LINE__,
            "IOCTL_WFS_OPEN(%s, %u): error opening file", path, (unsigned)mode);
      return WFS_ENOENT;
   }
   memcpy(wfs->fds[fd].path, path, sizeof(path));
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_WFS, __FILE__, __LINE__,
         "IOCTL_WFS_OPEN(%s, %u) -> %u", path, (unsigned)mode, (unsigned)fd);
   mem_write_u16(memory, (uint16_t)fd, request->buffer_out + (create ? 0 : 0x14));
   return IPC_SUCCESS;
}

/* Straight between the file and emulated memory, or not at all; at a position the request has, or
 * where the last one that had none ended */
static int32_t wfs_transfer(wfssrv_device_t *wfs, const ios_ioctl_request_t *request)
{
   const memory_manager_t *const memory = wfs->base.kernel->memory;
   const uint32_t address               = mem_read_u32(memory, request->buffer_in);
   const uint32_t position              = mem_read_u32(memory, request->buffer_in + 4);
   const uint32_t size                  = mem_read_u32(memory, request->buffer_in + 8);
   const uint32_t fd                    = mem_read_u16(memory, request->buffer_in + 0xC);
   const bool is_write                  = request->request == IOCTL_WFS_WRITE
         || request->request == IOCTL_WFS_WRITE_ABSOLUTE;
   const bool is_absolute = request->request == IOCTL_WFS_READ_ABSOLUTE
         || request->request == IOCTL_WFS_WRITE_ABSOLUTE;
   const wfs_fd_t *const open_fd = find_fd(wfs, fd);
   uint64_t previous             = 0;
   int64_t done                  = 0;
   uint8_t *data;

   if (!open_fd)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WFS, __FILE__, __LINE__,
            "IOCTL_WFS_%s: invalid file descriptor %u", is_write ? "WRITE" : "READ",
            (unsigned)fd);
      return WFS_EBADFD;
   }
   data = mem_get_pointer_for_range(memory, address, size);
   if (!data)
      return WFS_EINVAL;

   if (is_absolute)
   {
      previous = rfile_tell(open_fd->file);
      rfile_seek(open_fd->file, position, RETRO_VFS_SEEK_POSITION_START);
   }
   /* TODO(wfs): Handle errors. */
   if (is_write)
      rfile_write(open_fd->file, data, size);
   else
      done = filestream_read(open_fd->file, data, size);
   if (is_absolute)
      rfile_seek(open_fd->file, (int64_t)previous, RETRO_VFS_SEEK_POSITION_START);

   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_WFS, __FILE__, __LINE__,
         "IOCTL_WFS_%s: %u bytes, FD %u (%s)", is_write ? "WRITE" : "READ", (unsigned)size,
         (unsigned)fd, open_fd->path);
   return done > 0 ? (int32_t)done : 0;
}

static int32_t wfs_get_size(wfssrv_device_t *wfs, const ios_ioctl_request_t *request)
{
   memory_manager_t *const memory = wfs->base.kernel->memory;
   const uint32_t fd              = mem_read_u16(memory, request->buffer_in);
   const wfs_fd_t *const open_fd  = find_fd(wfs, fd);
   uint64_t size;
   if (!open_fd)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WFS, __FILE__, __LINE__,
            "IOCTL_WFS_GET_SIZE: invalid file descriptor %u", (unsigned)fd);
      return WFS_EBADFD;
   }
   size = rfile_size(open_fd->file);
   if (size > 0xffffffffu)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WFS, __FILE__, __LINE__,
            "IOCTL_WFS_GET_SIZE: file %u too large", (unsigned)fd);
   mem_write_u32(memory, (uint32_t)size, request->buffer_out);
   return IPC_SUCCESS;
}

static int32_t wfs_mkdir(const wfssrv_device_t *wfs, const ios_ioctl_request_t *request)
{
   wfs_native_path_t native;
   char path[WFS_PATH_SIZE];
   if (!read_path(wfs, request->buffer_in + 32, path))
      return WFS_EINVAL;
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_WFS, __FILE__, __LINE__, "IOCTL_WFS_MKDIR(%s)",
         path);
   if (common_file_exists(wfs_native_path(path, &native)))
      return WFS_EEXIST;
   return common_file_create_dir(native.path) ? IPC_SUCCESS : WFS_ENOENT;
}

static int32_t wfs_get_attributes(const wfssrv_device_t *wfs, const ios_ioctl_request_t *request)
{
   memory_manager_t *const memory = wfs->base.kernel->memory;
   wfs_native_path_t native;
   common_file_info_t info;
   char path[WFS_PATH_SIZE];

   mem_memset(memory, request->buffer_out, 0, request->buffer_out_size);
   if (!read_path(wfs, request->buffer_in, path))
      return WFS_EINVAL;
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_WFS, __FILE__, __LINE__,
         "IOCTL_WFS_GET_ATTRIBUTES(%s)", path);
   common_file_stat(wfs_native_path(path, &native), &info);
   if (!info.exists)
      return WFS_ENOENT;
   if (info.is_directory)
      mem_write_u32(memory, 0x80000000, request->buffer_out + 4);
   else
      mem_write_u32(memory, (uint32_t)info.size, request->buffer_out);
   return IPC_SUCCESS;
}

/* TODO(wfs): Handle other failures than that there is no such file. */
static bool rename_file(const char *source, const char *dest)
{
   wfs_native_path_t *const native = (wfs_native_path_t*)malloc(2 * sizeof(*native));
   const bool renamed              = native
         && common_file_rename(wfs_native_path(source, &native[0]),
            wfs_native_path(dest, &native[1]));
   free(native);
   return renamed;
}

static int32_t wfs_rename(const wfssrv_device_t *wfs, const ios_ioctl_request_t *request)
{
   char source[WFS_PATH_SIZE], dest[WFS_PATH_SIZE];
   if (!read_path(wfs, request->buffer_in, source)
         || !read_path(wfs, request->buffer_in + 512, dest))
      return WFS_EINVAL;
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_WFS, __FILE__, __LINE__,
         "IOCTL_WFS_RENAME: %s to %s", source, dest);
   if (is_open(wfs, source))
      return WFS_FILE_IS_OPENED;
   return rename_file(source, dest) ? IPC_SUCCESS : WFS_ENOENT;
}

/* ---- The device */

/* The drive is there for good: these are replied to at shutdown. False when out of memory. */
static bool leave_hanging(wfssrv_device_t *wfs, uint32_t address)
{
   if (wfs->num_hanging == wfs->max_hanging)
   {
      const size_t max      = wfs->max_hanging ? wfs->max_hanging * 2 : 8;
      uint32_t *const grown = (uint32_t*)realloc(wfs->hanging, max * sizeof(*grown));
      if (!grown)
         return false;
      wfs->hanging     = grown;
      wfs->max_hanging = max;
   }
   wfs->hanging[wfs->num_hanging++] = address;
   return true;
}

static void write_attached(memory_manager_t *memory, uint32_t address, uint32_t state)
{
   mem_write_u32(memory, state, address);
   mem_write_u32(memory, 0, address + 4); /* device id? */
   mem_write_u32(memory, 0, address + 8);
}

static void reply_to_hanging(wfssrv_device_t *wfs)
{
   ios_kernel_t *const kernel = wfs->base.kernel;
   size_t i;
   for (i = 0; i < wfs->num_hanging; i++)
   {
      const ios_ioctl_request_t request = ios_ioctl_request_at(kernel->memory, wfs->hanging[i]);
      write_attached(kernel->memory, request.buffer_out, 0x80000000);
      ios_kernel_reply(kernel, &request.base, 0);
   }
   wfs->num_hanging = 0;
}

static ios_reply_t wfssrv_ioctl(ios_device_t *device, const ios_ioctl_request_t *request)
{
   wfssrv_device_t *const wfs     = (wfssrv_device_t*)device;
   memory_manager_t *const memory = device->kernel->memory;
   int32_t result                 = IPC_SUCCESS;

   common_log(COMMON_LOG_LDEBUG, COMMON_LOG_IOS_WFS, __FILE__, __LINE__, "WFSSRV ioctl %#x",
         (unsigned)request->request);
   switch (request->request)
   {
      case IOCTL_WFS_INIT: /* TODO(wfs): Implement. */
      case IOCTL_WFS_FLUSH: /* nothing to do */
         break;

      case IOCTL_WFS_UNKNOWN_8:
         /* TODO(wfs): Figure out what this actually does. */
         mem_write_u8(memory, 7, request->buffer_out);
         mem_copy_to_emu(memory, request->buffer_out + 1, WFS_DEVICE_NAME "\0\0", 8);
         break;

      case IOCTL_WFS_SHUTDOWN:
         reply_to_hanging(wfs);
         break;

      case IOCTL_WFS_DEVICE_INFO:
         mem_write_u64(memory, UINT64_C(16) << 30, request->buffer_out); /* 16 GB of storage */
         mem_write_u8(memory, 4, request->buffer_out + 8);
         break;

      case IOCTL_WFS_GET_DEVICE_NAME:
         mem_write_u8(memory, WFS_DEVICE_NAME_LENGTH, request->buffer_out);
         mem_copy_to_emu(memory, request->buffer_out + 1, WFS_DEVICE_NAME,
               WFS_DEVICE_NAME_LENGTH);
         break;

      case IOCTL_WFS_ATTACH_DETACH_2: /* TODO(wfs): Implement. */
         write_attached(memory, request->buffer_out, 1);
         break;

      case IOCTL_WFS_ATTACH_DETACH:
         if (leave_hanging(wfs, request->base.address))
            return ios_reply_none();
         break;

      case IOCTL_WFS_MKDIR:
         result = wfs_mkdir(wfs, request);
         break;

      /* TODO(wfs): Globbing is not really implemented, we just fake the one case (listing /vol/ *)
       * which is required to get the installer to work. */
      case IOCTL_WFS_GLOB_START:
         mem_memset(memory, request->buffer_out, 0, request->buffer_out_size);
         mem_copy_to_emu(memory, request->buffer_out + 0x14, WFS_DEVICE_NAME,
               WFS_DEVICE_NAME_LENGTH);
         break;

      case IOCTL_WFS_GLOB_NEXT:
         result = WFS_ENOENT;
         break;

      case IOCTL_WFS_GLOB_END:
         mem_memset(memory, request->buffer_out, 0, request->buffer_out_size);
         break;

      case IOCTL_WFS_SET_HOMEDIR:
      case IOCTL_WFS_CHDIR:
         if (!wfs_guest_string(memory, request->buffer_in + 2,
                  mem_read_u16(memory, request->buffer_in),
                  request->request == IOCTL_WFS_CHDIR ? wfs->current : wfs->home,
                  WFS_PATH_SIZE))
            result = WFS_EINVAL;
         break;

      case IOCTL_WFS_GET_HOMEDIR:
      {
         const size_t length = strlen(wfs->home);
         mem_write_u16(memory, (uint16_t)length, request->buffer_out);
         mem_copy_to_emu(memory, request->buffer_out + 2, wfs->home, length);
         break;
      }

      case IOCTL_WFS_GET_ATTRIBUTES:
         result = wfs_get_attributes(wfs, request);
         break;

      case IOCTL_WFS_RENAME:
      case IOCTL_WFS_RENAME_2:
         result = wfs_rename(wfs, request);
         break;

      case IOCTL_WFS_CREATE_OPEN:
      case IOCTL_WFS_OPEN:
         result = wfs_open(wfs, request);
         break;

      case IOCTL_WFS_GET_SIZE:
         result = wfs_get_size(wfs, request);
         break;

      case IOCTL_WFS_CLOSE:
      case IOCTL_WFS_CLOSE_2: /* TODO(wfs): Figure out how it differs from the other. */
         close_fd(wfs, mem_read_u16(memory, request->buffer_in + 4));
         break;

      case IOCTL_WFS_READ:
      case IOCTL_WFS_READ_ABSOLUTE:
      case IOCTL_WFS_WRITE:
      case IOCTL_WFS_WRITE_ABSOLUTE:
         result = wfs_transfer(wfs, request);
         break;

      default:
         /* TODO(wfs): Should be returning -3. However until we have everything properly stubbed
          * it's easier to simulate the methods succeeding. */
         ios_ioctl_dump_unknown(request, memory, device->name, COMMON_LOG_IOS_WFS,
               COMMON_LOG_LWARNING);
         mem_memset(memory, request->buffer_out, 0, request->buffer_out_size);
         break;
   }
   return ios_reply(result);
}

static void wfssrv_destroy(ios_device_t *device)
{
   wfssrv_device_t *const wfs = (wfssrv_device_t*)device;
   uint32_t fd;
   for (fd = 0; fd < WFS_MAX_FDS; fd++)
      close_fd(wfs, fd);
   free(wfs->hanging);
   free(wfs);
}

void ios_wfssrv_set_home(ios_device_t *device, const char *path)
{
   wfssrv_device_t *const wfs = (wfssrv_device_t*)device;
   strlcpy(wfs->home, path, sizeof(wfs->home));
}

ios_device_t *ios_wfssrv_device_new(ios_kernel_t *kernel)
{
   static const ios_device_ops_t ops = {
      wfssrv_destroy, NULL, NULL, NULL, NULL, NULL, NULL, wfssrv_ioctl, NULL, NULL, false
   };
   wfssrv_device_t *const wfs = (wfssrv_device_t*)calloc(1, sizeof(*wfs));
   if (!wfs)
      return NULL;
   ios_device_init(&wfs->base, &ops, kernel, "/dev/usb/wfssrv", IOS_DEVICE_STATIC);
   return &wfs->base;
}
