/* Copyright 2018 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/FS/FsDevice.h"

#include <stdlib.h>

#include "Common/Logging/LogC.h"

static void fs_device_do_state(ios_device_t *device, struct pointer_wrap *p)
{
   ios_device_do_state(device, p);
   fs_core_do_state(&device->kernel->fs, p);
}

static ios_reply_t fs_device_open(ios_device_t *device, const ios_open_request_t *request)
{
   uint64_t ticks       = 0;
   const int32_t result = fs_core_open_fd(&device->kernel->fs, request->uid, request->gid,
         request->path, (uint8_t)(request->flags & 3), request->base.fd, &ticks);
   return ios_reply_after(result, ticks);
}

static ios_reply_t fs_device_close(ios_device_t *device, uint32_t fd)
{
   uint64_t ticks       = 0;
   const int32_t result = fs_core_close(&device->kernel->fs, fd, &ticks);
   return ios_reply_after(result, ticks);
}

static ios_reply_t fs_device_read(ios_device_t *device, const ios_transfer_request_t *request)
{
   uint64_t ticks       = 0;
   uint8_t *const data  =
         mem_get_pointer_for_range(device->kernel->memory, request->buffer, request->size);
   const int32_t result =
         fs_core_read(&device->kernel->fs, request->base.fd, data, request->size, &ticks);
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_FS, __FILE__, __LINE__,
         "Read(%u, 0x%08x, %u): Result %d", (unsigned)request->base.fd,
         (unsigned)request->buffer, (unsigned)request->size, (int)result);
   return ios_reply_after(result, ticks);
}

static ios_reply_t fs_device_write(ios_device_t *device, const ios_transfer_request_t *request)
{
   uint64_t ticks            = 0;
   const uint8_t *const data =
         mem_get_pointer_for_range(device->kernel->memory, request->buffer, request->size);
   const int32_t result      =
         fs_core_write(&device->kernel->fs, request->base.fd, data, request->size, &ticks);
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_FS, __FILE__, __LINE__,
         "Write(%u, 0x%08x, %u): Result %d", (unsigned)request->base.fd,
         (unsigned)request->buffer, (unsigned)request->size, (int)result);
   return ios_reply_after(result, ticks);
}

static ios_reply_t fs_device_seek(ios_device_t *device, const ios_seek_request_t *request)
{
   uint64_t ticks       = 0;
   const int32_t result = fs_core_seek(&device->kernel->fs, request->base.fd, request->offset,
         request->mode, &ticks);
   return ios_reply_after(result, ticks);
}

static ios_reply_t fs_device_ioctl(ios_device_t *device, const ios_ioctl_request_t *request)
{
   ios_reply_t reply = ios_reply(IPC_SUCCESS);
   mem_buffer_t in;
   mem_buffer_t out;

   in.address  = request->buffer_in;
   in.size     = request->buffer_in_size;
   out.address = request->buffer_out;
   out.size    = request->buffer_out_size;
   reply.return_value = fs_core_ioctl(&device->kernel->fs, device->kernel->memory,
         request->base.fd, request->request, in, out, &reply.reply_delay_ticks);
   return reply;
}

static ios_reply_t fs_device_ioctlv(ios_device_t *device, const ios_ioctlv_request_t *request)
{
   ios_reply_t reply  = ios_reply(IPC_SUCCESS);
   reply.return_value = fs_core_ioctlv(&device->kernel->fs, device->kernel->memory,
         request->base.fd, request->request, request->in_vectors, request->num_in,
         request->io_vectors, request->num_io, &reply.reply_delay_ticks);
   return reply;
}

ios_device_t *ios_fs_device_new(ios_kernel_t *kernel)
{
   static const ios_device_ops_t ops = {
      NULL, fs_device_do_state, fs_device_open, fs_device_close, fs_device_read, fs_device_write,
      fs_device_seek, fs_device_ioctl, fs_device_ioctlv, NULL, false
   };
   ios_device_t *const device = (ios_device_t*)malloc(sizeof(*device));
   if (device)
      ios_device_init(device, &ops, kernel, "/dev/fs", IOS_DEVICE_STATIC);
   return device;
}
