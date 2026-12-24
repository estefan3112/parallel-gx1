/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_IOS_REQUEST_H
#define CORE_IOS_IOS_REQUEST_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/Logging/LogC.h"
#include "Core/HW/MemmapC.h"
#include "Core/HW/SystemTimers.h"
#include "Core/IOS/ReturnCodes.h"

RETRO_BEGIN_DECLS

/* What the PPC asks of IOS, as read from the emulated memory it is written in, and what a device
 * replies */

enum
{
   IPC_CMD_OPEN = 1,
   IPC_CMD_CLOSE = 2,
   IPC_CMD_READ = 3,
   IPC_CMD_WRITE = 4,
   IPC_CMD_SEEK = 5,
   IPC_CMD_IOCTL = 6,
   IPC_CMD_IOCTLV = 7,
   /* Written over a command when it is replied to */
   IPC_REPLY = 8
};

typedef struct ios_request
{
   uint32_t address;
   uint32_t command; /* IPC_CMD_* */
   uint32_t fd;
} ios_request_t;

#define IOS_OPEN_NONE 0
#define IOS_OPEN_READ 1
#define IOS_OPEN_WRITE 2
#define IOS_OPEN_RW (IOS_OPEN_READ | IOS_OPEN_WRITE)

/* IOS's paths are at most 64 bytes; a longer one, which every device and the file system refuse, is
 * kept only up to this length */
#define IOS_MAX_REQUEST_PATH 255

typedef struct ios_open_request
{
   ios_request_t base;
   char path[IOS_MAX_REQUEST_PATH + 1];
   uint32_t flags; /* IOS_OPEN_* */
   /* Not from the PPC: IOS has them when the request reaches it */
   uint32_t uid;
   uint16_t gid;
} ios_open_request_t;

typedef struct ios_transfer_request
{
   ios_request_t base;
   uint32_t buffer;
   uint32_t size;
} ios_transfer_request_t;

#define IOS_SEEK_SET 0
#define IOS_SEEK_CUR 1
#define IOS_SEEK_END 2

typedef struct ios_seek_request
{
   ios_request_t base;
   uint32_t offset;
   uint32_t mode; /* IOS_SEEK_* */
} ios_seek_request_t;

typedef struct ios_ioctl_request
{
   ios_request_t base;
   uint32_t request;
   uint32_t buffer_in;
   uint32_t buffer_in_size;
   /* Contrary to the name, it can have input as well */
   uint32_t buffer_out;
   uint32_t buffer_out_size;
} ios_ioctl_request_t;

/* The most vectors of each kind that are kept: far more than any call takes */
#define IOS_MAX_VECTORS 32

typedef struct ios_ioctlv_request
{
   ios_request_t base;
   uint32_t request;
   uint32_t num_in;
   uint32_t num_io;
   /* Input mostly, but the network code has output in them. Those past num_in are empty. */
   mem_buffer_t in_vectors[IOS_MAX_VECTORS];
   /* Output mostly, and input as well */
   mem_buffer_t io_vectors[IOS_MAX_VECTORS];
} ios_ioctlv_request_t;

ios_request_t ios_request_at(const memory_manager_t *memory, uint32_t address);
ios_ioctl_request_t ios_ioctl_request_at(const memory_manager_t *memory, uint32_t address);
void ios_read_open_request(ios_open_request_t *request, const memory_manager_t *memory,
      uint32_t address, uint32_t uid, uint16_t gid);
void ios_read_transfer_request(ios_transfer_request_t *request, const memory_manager_t *memory,
      uint32_t address);
void ios_read_seek_request(ios_seek_request_t *request, const memory_manager_t *memory,
      uint32_t address);
void ios_read_ioctlv_request(ios_ioctlv_request_t *request, const memory_manager_t *memory,
      uint32_t address);

/* The vector at index. One past the end is of a request the call does not expect: it is logged, and
 * an empty vector. */
const mem_buffer_t *ios_in_vector(const ios_ioctlv_request_t *request, uint32_t index);
const mem_buffer_t *ios_io_vector(const ios_ioctlv_request_t *request, uint32_t index);
/* The one at index with the two kinds in a row; NULL past the end */
const mem_buffer_t *ios_any_vector(const ios_ioctlv_request_t *request, uint32_t index);
/* Whether it has that many of each, all empty or somewhere */
bool ios_ioctlv_has(const ios_ioctlv_request_t *request, uint32_t num_in, uint32_t num_io);

/* To the log, as a type at a level (Common/Logging/LogC.h): the request alone, or what is in its
 * buffers as well */
void ios_ioctl_log(const ios_ioctl_request_t *request, const char *device, int type, int level);
void ios_ioctl_dump(const ios_ioctl_request_t *request, const memory_manager_t *memory,
      const char *description, int type, int level);
void ios_ioctlv_dump(const ios_ioctlv_request_t *request, const memory_manager_t *memory,
      const char *description, int type, int level);
/* One the device does not know */
void ios_ioctl_dump_unknown(const ios_ioctl_request_t *request, const memory_manager_t *memory,
      const char *device, int type, int level);
void ios_ioctlv_dump_unknown(const ios_ioctlv_request_t *request, const memory_manager_t *memory,
      const char *device, int type, int level);

/* The least time a device takes to reply */
#define IPC_OVERHEAD_TICKS ST_TB_TICKS(2700)

typedef struct ios_device_reply
{
   uint64_t reply_delay_ticks;
   int32_t return_value; /* negative for errors */
   bool has_reply; /* false when the device replies later, by ios_kernel_reply */
} ios_reply_t;

static INLINE ios_reply_t ios_reply_after(int32_t value, uint64_t ticks)
{
   ios_reply_t reply;
   reply.reply_delay_ticks = ticks;
   reply.return_value      = value;
   reply.has_reply         = true;
   return reply;
}

/* In an average time, for where the time it takes is not known. On hardware a device takes at least
 * about 2700 ticks, the kernel 960, and either much longer for a lot of work, 10000 and more, above
 * all when the NAND is accessed. As timings are not very accurate, the least there can be would be
 * much too fast in most cases. */
static INLINE ios_reply_t ios_reply(int32_t value)
{
   return ios_reply_after(value, ST_TB_TICKS(4000));
}

static INLINE ios_reply_t ios_reply_none(void)
{
   ios_reply_t reply;
   reply.reply_delay_ticks = 0;
   reply.return_value      = 0;
   reply.has_reply         = false;
   return reply;
}

RETRO_END_DECLS

#endif
