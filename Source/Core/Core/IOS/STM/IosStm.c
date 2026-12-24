/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/STM/IosStm.h"

#include <stdlib.h>

#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "DolphinLibretro/Common/GlobalsC.h"

enum
{
   STM_EVENTHOOK = 0x1000,

   STM_HOTRESET        = 0x2001,
   STM_HOTRESET_FOR_PD = 0x2002,
   STM_SHUTDOWN        = 0x2003,
   STM_IDLE            = 0x2004,
   STM_WAKEUP          = 0x2005,
   STM_GET_IDLEMODE    = 0x3001,
   STM_RELEASE_EH      = 0x3002,
   STM_READDDRREG      = 0x4001,
   STM_READDDRREG2     = 0x4002,
   STM_VIDIMMING       = 0x5001,
   STM_LEDFLASH        = 0x6001,
   STM_LEDMODE         = 0x6002,
   STM_READVER         = 0x7001,
   STM_WRITEDMCU       = 0x8001
};

#define EVENTHOOK_PATH "/dev/stm/eventhook"

typedef struct stm_eventhook
{
   ios_device_t base;
   /* The address of the request that waits, 0 for none: it stays in memory until it is answered */
   uint32_t request;
} stm_eventhook_t;

static stm_eventhook_t *find_eventhook(const ios_kernel_t *kernel)
{
   return (stm_eventhook_t*)ios_kernel_find_device(kernel, EVENTHOOK_PATH);
}

/* Answers the request that waits with an event */
static void answer_hook(stm_eventhook_t *hook, uint32_t event)
{
   ios_kernel_t *const kernel        = hook->base.kernel;
   const ios_ioctl_request_t request = ios_ioctl_request_at(kernel->memory, hook->request);
   mem_write_u32(kernel->memory, event, request.buffer_out);
   ios_kernel_reply(kernel, &request.base, IPC_SUCCESS);
   hook->request = 0;
}

static ios_reply_t immediate_ioctl(ios_device_t *device, const ios_ioctl_request_t *request)
{
   const char *name = NULL;

   switch (request->request)
   {
      case STM_IDLE:
      case STM_SHUTDOWN:
         common_log(COMMON_LOG_LNOTICE, COMMON_LOG_IOS_STM, __FILE__, __LINE__,
               "IOCTL_STM_IDLE or IOCTL_STM_SHUTDOWN received, shutting down");
         libretro_request_shutdown();
         return ios_reply(IPC_SUCCESS);

      case STM_RELEASE_EH:
      {
         stm_eventhook_t *const hook = find_eventhook(device->kernel);
         if (!hook || !hook->request)
            return ios_reply(IPC_ENOENT);
         answer_hook(hook, 0);
         return ios_reply(IPC_SUCCESS);
      }

      case STM_HOTRESET:
         name = "HOTRESET";
         break;
      case STM_VIDIMMING: /* 20 bytes in and out */
         name = "VIDIMMING";
         break;
      case STM_LEDMODE: /* 20 bytes in and out */
         name = "LEDMODE";
         break;

      case STM_HOTRESET_FOR_PD:
      case STM_WAKEUP:
      case STM_GET_IDLEMODE:
      case STM_READDDRREG:
      case STM_READDDRREG2:
      case STM_LEDFLASH:
      case STM_READVER:
      case STM_WRITEDMCU:
         common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_STM, __FILE__, __LINE__,
               "%s - Unimplemented IOCtl: %u", device->name, (unsigned)request->request);
         return ios_reply(IPC_SUCCESS);

      default:
         ios_ioctl_dump_unknown(request, device->kernel->memory, device->name, COMMON_LOG_IOS_STM,
               COMMON_LOG_LERROR);
         return ios_reply(IPC_UNKNOWN);
   }
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_STM, __FILE__, __LINE__,
         "%s - IOCtl: IOCTL_STM_%s", device->name, name);
   return ios_reply(IPC_SUCCESS);
}

ios_device_t *ios_stm_immediate_device_new(ios_kernel_t *kernel)
{
   static const ios_device_ops_t ops = {
      NULL, NULL, NULL, NULL, NULL, NULL, NULL, immediate_ioctl, NULL, NULL, false
   };
   ios_device_t *const device = (ios_device_t*)malloc(sizeof(*device));
   if (device)
      ios_device_init(device, &ops, kernel, "/dev/stm/immediate", IOS_DEVICE_STATIC);
   return device;
}

static ios_reply_t eventhook_ioctl(ios_device_t *device, const ios_ioctl_request_t *request)
{
   stm_eventhook_t *const hook = (stm_eventhook_t*)device;
   if (request->request != STM_EVENTHOOK)
      return ios_reply(IPC_UNKNOWN);
   if (hook->request)
      return ios_reply(IPC_EEXIST);
   hook->request = request->base.address;
   return ios_reply_none();
}

static void eventhook_do_state(ios_device_t *device, pointer_wrap_t *p)
{
   ios_device_do_state(device, p);
   POINTER_WRAP_DO(p, ((stm_eventhook_t*)device)->request);
}

ios_device_t *ios_stm_eventhook_device_new(ios_kernel_t *kernel)
{
   static const ios_device_ops_t ops = {
      NULL, eventhook_do_state, NULL, NULL, NULL, NULL, NULL, eventhook_ioctl, NULL, NULL, false
   };
   stm_eventhook_t *const hook = (stm_eventhook_t*)malloc(sizeof(*hook));
   if (!hook)
      return NULL;
   ios_device_init(&hook->base, &ops, kernel, EVENTHOOK_PATH, IOS_DEVICE_STATIC);
   hook->request = 0;
   return &hook->base;
}

bool ios_stm_has_hook(const ios_kernel_t *kernel)
{
   const stm_eventhook_t *const hook = find_eventhook(kernel);
   return hook && hook->request;
}

void ios_stm_trigger(ios_kernel_t *kernel, uint32_t event)
{
   stm_eventhook_t *const hook = find_eventhook(kernel);
   if (hook && hook->base.is_active && hook->request)
      answer_hook(hook, event);
}
