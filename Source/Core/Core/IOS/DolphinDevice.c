/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/DolphinDevice.h"

#include <stdlib.h>
#include <string.h>

#include "Common/CommonPaths.h"
#include "Common/FileUtil.h"
#include "Common/RFile.h"
#include "Common/SettingsHandler.h"
#include "Common/Timer.h"
#include "Common/Version.h"
#include "Core/HW/SystemTimers.h"

enum
{
   DOLPHIN_GET_ELAPSED_TIME     = 0x01,
   DOLPHIN_GET_VERSION          = 0x02,
   DOLPHIN_GET_SPEED_LIMIT      = 0x03,
   DOLPHIN_SET_SPEED_LIMIT      = 0x04,
   DOLPHIN_GET_CPU_SPEED        = 0x05,
   DOLPHIN_GET_REAL_PRODUCTCODE = 0x06,
   DOLPHIN_DISCORD_SET_CLIENT   = 0x07,
   DOLPHIN_DISCORD_SET_PRESENCE = 0x08,
   DOLPHIN_DISCORD_RESET        = 0x09,
   DOLPHIN_GET_SYSTEM_TIME      = 0x0a
};

typedef struct dolphin_device
{
   ios_device_t base;
   common_timer_t timer; /* since the kernel started */
} dolphin_device_t;

/* The text into the one vector there is, with zeroes after it when it is shorter; the last
 * character has no terminator when it is not */
static int32_t write_text(memory_manager_t *memory, const mem_buffer_t *out, const char *text)
{
   const size_t length = strlen(text);
   mem_memset(memory, out->address, 0, out->size);
   mem_copy_to_emu(memory, out->address, text, length < out->size ? length : out->size);
   return IPC_SUCCESS;
}

static int32_t get_product_code(memory_manager_t *memory, const mem_buffer_t *out)
{
   char path[2048];
   char code[SETTINGS_VALUE_SIZE];
   settings_buffer_t data;
   settings_reader_t reader;

   if (!common_file_join_path(common_file_user_path(D_BACKUP_IDX), WII_SETTING, path,
            sizeof(path))
         || !rfile_read_first(path, data, sizeof(data)))
      return IPC_ENOENT;
   settings_reader_init(&reader, data);
   settings_reader_get(&reader, "CODE", code, sizeof(code));
   if (!code[0] || !out->size)
      return IPC_ENOENT;
   return write_text(memory, out, code);
}

static int32_t dolphin_command(const dolphin_device_t *dolphin,
      const ios_ioctlv_request_t *request)
{
   const ios_kernel_t *const kernel = dolphin->base.kernel;
   memory_manager_t *const memory   = kernel->memory;
   const mem_buffer_t *const out    = &request->io_vectors[0];

   switch (request->request)
   {
      case DOLPHIN_SET_SPEED_LIMIT:
         /* Taken, but the frontend paces the core */
         return ios_ioctlv_has(request, 1, 0) && request->in_vectors[0].size == 4 ? IPC_SUCCESS
                                                                                  : IPC_EINVAL;
      case DOLPHIN_DISCORD_SET_CLIENT:
      case DOLPHIN_DISCORD_SET_PRESENCE:
      case DOLPHIN_DISCORD_RESET:
         /* As Dolphin with it disabled */
         return IPC_EACCES;
   }

   /* The others have the one output */
   if (!ios_ioctlv_has(request, 0, 1))
      return IPC_EINVAL;
   switch (request->request)
   {
      case DOLPHIN_GET_VERSION:
         return write_text(memory, out, common_scm_desc_str());
      case DOLPHIN_GET_REAL_PRODUCTCODE:
         return get_product_code(memory, out);
      case DOLPHIN_GET_SYSTEM_TIME:
         /* The RTC's, in milliseconds since 1970 */
         if (out->size != 8)
            return IPC_EINVAL;
         mem_write_u64(memory, (uint64_t)st_rtc_utc_ms(core_system_timers(kernel->system)),
               out->address);
         return IPC_SUCCESS;
   }

   if (out->size != 4)
      return IPC_EINVAL;
   switch (request->request)
   {
      case DOLPHIN_GET_ELAPSED_TIME:
         /* For software to see whether emulation is too fast or too slow. Not the time of day, for
          * the sake of software that would get that wrong. */
         mem_write_u32(memory, (uint32_t)common_timer_elapsed_ms(&dolphin->timer), out->address);
         return IPC_SUCCESS;
      case DOLPHIN_GET_SPEED_LIMIT:
         /* Always full speed, in percent */
         mem_write_u32(memory, 100, out->address);
         return IPC_SUCCESS;
      case DOLPHIN_GET_CPU_SPEED:
      {
         const float clock = (float)st_ticks_per_second(core_system_timers(kernel->system));
         mem_write_u32(memory, (uint32_t)(clock * ct_overclock(kernel->timing)), out->address);
         return IPC_SUCCESS;
      }
   }
   return IPC_EINVAL;
}

static ios_reply_t dolphin_device_ioctlv(ios_device_t *device,
      const ios_ioctlv_request_t *request)
{
   return ios_reply(dolphin_command((const dolphin_device_t*)device, request));
}

ios_device_t *ios_dolphin_device_new(ios_kernel_t *kernel)
{
   static const ios_device_ops_t ops = {
      NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, dolphin_device_ioctlv, NULL, false
   };
   dolphin_device_t *const dolphin = (dolphin_device_t*)calloc(1, sizeof(*dolphin));
   if (!dolphin)
      return NULL;
   ios_device_init(&dolphin->base, &ops, kernel, "/dev/dolphin", IOS_DEVICE_STATIC);
   common_timer_start(&dolphin->timer);
   return &dolphin->base;
}
