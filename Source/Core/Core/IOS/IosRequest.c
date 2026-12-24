/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/IosRequest.h"

#include <string.h>

#include "Common/Logging/LogManager.h"
#include "Common/StringUtil.h"

/* Where in a request its parts are */
#define REQUEST_FD 0x08
#define REQUEST_ARGS 0x0c

ios_request_t ios_request_at(const memory_manager_t *memory, uint32_t address)
{
   ios_request_t request;
   request.address = address;
   request.command = mem_read_u32(memory, address);
   request.fd      = mem_read_u32(memory, address + REQUEST_FD);
   return request;
}

void ios_read_open_request(ios_open_request_t *request, const memory_manager_t *memory,
      uint32_t address, uint32_t uid, uint16_t gid)
{
   uint32_t path_address;
   uint32_t i;

   request->base = ios_request_at(memory, address);
   path_address  = mem_read_u32(memory, address + REQUEST_ARGS);
   for (i = 0; i < IOS_MAX_REQUEST_PATH; i++)
   {
      const char c = (char)mem_read_u8(memory, path_address + i);
      if (!c)
         break;
      request->path[i] = c;
   }
   request->path[i] = '\0';
   request->flags   = mem_read_u32(memory, address + REQUEST_ARGS + 4);
   request->uid     = uid;
   request->gid     = gid;
}

void ios_read_transfer_request(ios_transfer_request_t *request, const memory_manager_t *memory,
      uint32_t address)
{
   request->base   = ios_request_at(memory, address);
   request->buffer = mem_read_u32(memory, address + REQUEST_ARGS);
   request->size   = mem_read_u32(memory, address + REQUEST_ARGS + 4);
}

void ios_read_seek_request(ios_seek_request_t *request, const memory_manager_t *memory,
      uint32_t address)
{
   request->base   = ios_request_at(memory, address);
   request->offset = mem_read_u32(memory, address + REQUEST_ARGS);
   request->mode   = mem_read_u32(memory, address + REQUEST_ARGS + 4);
}

ios_ioctl_request_t ios_ioctl_request_at(const memory_manager_t *memory, uint32_t address)
{
   ios_ioctl_request_t request;
   request.base            = ios_request_at(memory, address);
   request.request         = mem_read_u32(memory, address + REQUEST_ARGS);
   request.buffer_in       = mem_read_u32(memory, address + REQUEST_ARGS + 4);
   request.buffer_in_size  = mem_read_u32(memory, address + REQUEST_ARGS + 8);
   request.buffer_out      = mem_read_u32(memory, address + REQUEST_ARGS + 12);
   request.buffer_out_size = mem_read_u32(memory, address + REQUEST_ARGS + 16);
   return request;
}

/* The first count of the vectors at address, the rest of those kept left empty */
static void read_vectors(mem_buffer_t *vectors, uint32_t count, const memory_manager_t *memory,
      uint32_t address)
{
   uint32_t i;
   for (i = 0; i < count; i++)
   {
      vectors[i].address = mem_read_u32(memory, address + i * 8);
      vectors[i].size    = mem_read_u32(memory, address + i * 8 + 4);
   }
   memset(&vectors[count], 0, (IOS_MAX_VECTORS - count) * sizeof(*vectors));
}

void ios_read_ioctlv_request(ios_ioctlv_request_t *request, const memory_manager_t *memory,
      uint32_t address)
{
   uint32_t in_number;
   uint32_t io_number;
   uint32_t vectors;

   request->base    = ios_request_at(memory, address);
   request->request = mem_read_u32(memory, address + REQUEST_ARGS);
   in_number        = mem_read_u32(memory, address + REQUEST_ARGS + 4);
   io_number        = mem_read_u32(memory, address + REQUEST_ARGS + 8);
   vectors          = mem_read_u32(memory, address + REQUEST_ARGS + 12);

   request->num_in  = in_number < IOS_MAX_VECTORS ? in_number : IOS_MAX_VECTORS;
   request->num_io  = io_number < IOS_MAX_VECTORS ? io_number : IOS_MAX_VECTORS;
   if (request->num_in != in_number || request->num_io != io_number)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS, __FILE__, __LINE__,
            "IOCtlV %#x at %#010x: %u in and %u io vectors, more than the %u kept",
            (unsigned)request->request, (unsigned)address, (unsigned)in_number,
            (unsigned)io_number, (unsigned)IOS_MAX_VECTORS);

   read_vectors(request->in_vectors, request->num_in, memory, vectors);
   read_vectors(request->io_vectors, request->num_io, memory, vectors + in_number * 8);
}

static const mem_buffer_t *vector_at(const mem_buffer_t *vectors, uint32_t count, uint32_t index)
{
   static const mem_buffer_t none = {0, 0};
   if (index < count)
      return &vectors[index];
   common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS, __FILE__, __LINE__,
         "IOCtlV vector %u asked for, of %u", (unsigned)index, (unsigned)count);
   return &none;
}

const mem_buffer_t *ios_in_vector(const ios_ioctlv_request_t *request, uint32_t index)
{
   return vector_at(request->in_vectors, request->num_in, index);
}

const mem_buffer_t *ios_io_vector(const ios_ioctlv_request_t *request, uint32_t index)
{
   return vector_at(request->io_vectors, request->num_io, index);
}

const mem_buffer_t *ios_any_vector(const ios_ioctlv_request_t *request, uint32_t index)
{
   if (index < request->num_in)
      return &request->in_vectors[index];
   index -= request->num_in;
   return index < request->num_io ? &request->io_vectors[index] : NULL;
}

static bool vectors_are_valid(const mem_buffer_t *vectors, uint32_t count)
{
   uint32_t i;
   for (i = 0; i < count; i++)
   {
      if (vectors[i].size && !vectors[i].address)
         return false;
   }
   return true;
}

bool ios_ioctlv_has(const ios_ioctlv_request_t *request, uint32_t num_in, uint32_t num_io)
{
   return request->num_in == num_in && request->num_io == num_io
         && vectors_are_valid(request->in_vectors, num_in)
         && vectors_are_valid(request->io_vectors, num_io);
}

void ios_ioctl_log(const ios_ioctl_request_t *request, const char *device, int type, int level)
{
   common_log(level, type, __FILE__, __LINE__,
         "%s (fd %u) - IOCtl %#x (in_size=%#x, out_size=%#x)", device,
         (unsigned)request->base.fd, (unsigned)request->request,
         (unsigned)request->buffer_in_size, (unsigned)request->buffer_out_size);
}

/* What is there under a title; nothing for a buffer that is not all in memory */
static void dump_buffer(const memory_manager_t *memory, uint32_t address, uint32_t size,
      const char *title, int type, int level)
{
   const uint8_t *const data    = mem_get_pointer_for_range(memory, address, size);
   const common_log_text_t text = common_hex_dump(data, data ? size : 0);
   common_log(level, type, __FILE__, __LINE__, "%s\n%s", title, text.str);
}

static void dump_ioctl(const ios_ioctl_request_t *request, const memory_manager_t *memory,
      const char *prefix, const char *description, int type, int level)
{
   if (!common_log_is_enabled(type, level))
      return;
   common_log(level, type, __FILE__, __LINE__,
         "===== %s%s (fd %u) - IOCtl %#x (in_size=%#x, out_size=%#x)", prefix, description,
         (unsigned)request->base.fd, (unsigned)request->request,
         (unsigned)request->buffer_in_size, (unsigned)request->buffer_out_size);
   dump_buffer(memory, request->buffer_in, request->buffer_in_size, "In buffer", type, level);
   dump_buffer(memory, request->buffer_out, request->buffer_out_size, "Out buffer", type, level);
}

static void dump_ioctlv(const ios_ioctlv_request_t *request, const memory_manager_t *memory,
      const char *prefix, const char *description, int type, int level)
{
   uint32_t i;

   if (!common_log_is_enabled(type, level))
      return;
   common_log(level, type, __FILE__, __LINE__, "===== %s%s (fd %u) - IOCtlV %#x (%u in, %u io)",
         prefix, description, (unsigned)request->base.fd, (unsigned)request->request,
         (unsigned)request->num_in, (unsigned)request->num_io);
   for (i = 0; i < request->num_in; i++)
   {
      common_log(level, type, __FILE__, __LINE__, "in[%u] (size=%#x):", (unsigned)i,
            (unsigned)request->in_vectors[i].size);
      dump_buffer(memory, request->in_vectors[i].address, request->in_vectors[i].size, "", type,
            level);
   }
   for (i = 0; i < request->num_io; i++)
      common_log(level, type, __FILE__, __LINE__, "io[%u] (size=%#x)", (unsigned)i,
            (unsigned)request->io_vectors[i].size);
}

void ios_ioctl_dump(const ios_ioctl_request_t *request, const memory_manager_t *memory,
      const char *description, int type, int level)
{
   dump_ioctl(request, memory, "", description, type, level);
}

void ios_ioctlv_dump(const ios_ioctlv_request_t *request, const memory_manager_t *memory,
      const char *description, int type, int level)
{
   dump_ioctlv(request, memory, "", description, type, level);
}

void ios_ioctl_dump_unknown(const ios_ioctl_request_t *request, const memory_manager_t *memory,
      const char *device, int type, int level)
{
   dump_ioctl(request, memory, "Unknown IOCtl - ", device, type, level);
}

void ios_ioctlv_dump_unknown(const ios_ioctlv_request_t *request, const memory_manager_t *memory,
      const char *device, int type, int level)
{
   dump_ioctlv(request, memory, "Unknown IOCtlV - ", device, type, level);
}
