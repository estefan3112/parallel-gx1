/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/Network/KD/KdTimeDevice.h"

#include <stdlib.h>
#include <time.h>

#include "Common/Logging/LogC.h"
#include "Common/TimeUtil.h"
#include "Core/HW/SystemTimers.h"
#include "Core/SystemC.h"

enum
{
   KD_GET_UNIVERSAL_TIME = 0x14,
   KD_SET_UNIVERSAL_TIME,
   KD_UNIMPLEMENTED,
   KD_SET_RTC_COUNTER,
   KD_GET_TIME_DIFF
};

typedef struct kd_time_device
{
   ios_device_t base;
   uint64_t rtc;
   /* What the title made of UTC against the console's clock */
   int64_t difference;
} kd_time_device_t;

/* The console's clock is in local time, so this is it as if UTC were that: the time zone's
 * difference off it */
static int64_t clock_utc(const kd_time_device_t *device, int64_t *dst)
{
   const time_t clock =
         (time_t)(uint32_t)st_rtc_time(core_system_timers(device->base.kernel->system));
   struct tm parts;
   uint32_t time;

   common_gm_time(clock, &parts);
   time = (uint32_t)mktime(&parts);
   *dst = parts.tm_isdst == 1 ? 3600 : 0;
   return time;
}

uint64_t ios_kd_time_utc(const ios_device_t *device)
{
   const kd_time_device_t *const kd = (const kd_time_device_t*)device;
   int64_t dst;
   const int64_t time = clock_utc(kd, &dst);
   return (uint64_t)(time + kd->difference - dst);
}

static ios_reply_t kd_time_ioctl(ios_device_t *device, const ios_ioctl_request_t *request)
{
   kd_time_device_t *const kd     = (kd_time_device_t*)device;
   memory_manager_t *const memory = device->kernel->memory;
   int32_t result                 = IPC_SUCCESS;

   /* TODO: The number after what is set is about /shared2/nwc24/misc.bin */
   switch (request->request)
   {
      case KD_GET_UNIVERSAL_TIME:
         mem_write_u64(memory, ios_kd_time_utc(device), request->buffer_out + 4);
         break;
      case KD_SET_UNIVERSAL_TIME:
      {
         int64_t dst;
         const int64_t time = clock_utc(kd, &dst);
         kd->difference     = (int64_t)mem_read_u64(memory, request->buffer_in) - (time - dst);
         break;
      }
      case KD_SET_RTC_COUNTER:
         kd->rtc = mem_read_u32(memory, request->buffer_in);
         break;
      case KD_GET_TIME_DIFF:
         mem_write_u64(memory, ios_kd_time_utc(device) - kd->rtc, request->buffer_out + 4);
         break;
      case KD_UNIMPLEMENTED:
         result = IPC_UNKNOWN;
         break;
      default:
         ios_ioctl_dump_unknown(request, memory, device->name, COMMON_LOG_IOS_WC24,
               COMMON_LOG_LERROR);
         break;
   }
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_WC24, __FILE__, __LINE__,
         "/dev/net/kd/time %#x = %d", (unsigned)request->request, (int)result);
   mem_write_u32(memory, 0, request->buffer_out);
   return ios_reply(result);
}

ios_device_t *ios_kd_time_device_new(ios_kernel_t *kernel)
{
   static const ios_device_ops_t ops = {
      NULL, NULL, NULL, NULL, NULL, NULL, NULL, kd_time_ioctl, NULL, NULL, false
   };
   kd_time_device_t *const kd = (kd_time_device_t*)malloc(sizeof(*kd));

   if (!kd)
      return NULL;
   ios_device_init(&kd->base, &ops, kernel, "/dev/net/kd/time", IOS_DEVICE_STATIC);
   kd->rtc        = 0;
   kd->difference = 0;
   return &kd->base;
}
