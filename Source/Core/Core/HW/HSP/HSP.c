/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/HSP/HSP.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Core/Config/MainSettings.h"

/* The null device reads and writes nothing; the ARAM expansion is memory of a power of two bytes,
 * at the addresses masked. */
typedef struct hsp_aram_expansion
{
   hsp_device_t base;
   uint32_t size;
   uint32_t mask;
   uint8_t *ptr;
} hsp_aram_expansion_t;

static const hsp_device_t hsp_null_device = { HSP_DEVICE_NONE };

static uint32_t hsp_next_power_of_2(uint32_t value)
{
   --value;
   value |= value >> 1;
   value |= value >> 2;
   value |= value >> 4;
   value |= value >> 8;
   value |= value >> 16;
   return ++value;
}

static hsp_device_t *hsp_aram_expansion_new(void)
{
   hsp_aram_expansion_t *exp = (hsp_aram_expansion_t*)calloc(1, sizeof(*exp));
   if (!exp)
      return NULL;
   exp->base.type = HSP_DEVICE_ARAM_EXPANSION;
   exp->size      = hsp_next_power_of_2(config_get_uint(&MAIN_ARAM_EXPANSION_SIZE));
   exp->mask      = exp->size - 1;
   exp->ptr       = (uint8_t*)calloc(1, exp->size);
   if (!exp->ptr)
   {
      free(exp);
      return NULL;
   }
   return &exp->base;
}

static hsp_device_t *hsp_device_new(const hsp_t *hsp, int type)
{
   hsp_device_t *device = NULL;
   switch (type)
   {
      case HSP_DEVICE_ARAM_EXPANSION:
         device = hsp_aram_expansion_new();
         break;
      case HSP_DEVICE_GBPLAYER:
         device = hsp_gbplayer_new(hsp->system, hsp->gbplayer_event);
         break;
      default:
         break;
   }
   /* none, or none could be made */
   return device ? device : (hsp_device_t*)&hsp_null_device;
}

static void hsp_device_delete(hsp_device_t *device)
{
   if (!device)
      return;
   switch (device->type)
   {
      case HSP_DEVICE_ARAM_EXPANSION:
         {
            hsp_aram_expansion_t *exp = (hsp_aram_expansion_t*)device;
            free(exp->ptr);
            free(exp);
         }
         break;
      case HSP_DEVICE_GBPLAYER:
         hsp_gbplayer_delete(device);
         break;
      default: /* the null device is shared */
         break;
   }
}

/* A new device of type, an HSP_DEVICE_*, made before the old one goes */
static void hsp_set_device(hsp_t *hsp, int type)
{
   hsp_device_t *old_device = hsp->device;
   hsp->device              = hsp_device_new(hsp, type);
   hsp_device_delete(old_device);
}

void hsp_destroy(hsp_t *hsp)
{
   hsp_device_delete(hsp->device);
   hsp->device = NULL;
}

void hsp_init(hsp_t *hsp, core_system_t *system)
{
   hsp->system         = system;
   hsp->gbplayer_event = hsp_gbplayer_register_event(system);
   hsp_set_device(hsp, config_get_int(&MAIN_HSP_DEVICE));
}

void hsp_shutdown(hsp_t *hsp)
{
   hsp_device_delete(hsp->device);
   hsp->device = NULL;
}

void hsp_read(hsp_t *hsp, uint32_t address, uint8_t *data)
{
   hsp_device_t *device = hsp->device;
   if (COMMON_LOG_LDEBUG <= COMMON_LOG_MAX_EFFECTIVE_LEVEL)
      common_log(COMMON_LOG_LDEBUG, COMMON_LOG_HSP, __FILE__, __LINE__,
            "HSP read from 0x%08x", (unsigned)address);

   switch (device->type)
   {
      case HSP_DEVICE_ARAM_EXPANSION:
         {
            const hsp_aram_expansion_t *exp = (const hsp_aram_expansion_t*)device;
            memcpy(data, exp->ptr + (address & exp->mask), HSP_TRANSFER_SIZE);
         }
         break;
      case HSP_DEVICE_GBPLAYER:
         hsp_gbplayer_read(device, address, data);
         break;
      default:
         break;
   }
}

void hsp_write(hsp_t *hsp, uint32_t address, const uint8_t *data)
{
   hsp_device_t *device = hsp->device;
   if (COMMON_LOG_LDEBUG <= COMMON_LOG_MAX_EFFECTIVE_LEVEL)
   {
      char bytes[HSP_TRANSFER_SIZE * 3 + 1];
      size_t i;
      for (i = 0; i < HSP_TRANSFER_SIZE; i++)
         sprintf(bytes + i * 3, i ? " %02x" : "%02x", (unsigned)data[i]);
      common_log(COMMON_LOG_LDEBUG, COMMON_LOG_HSP, __FILE__, __LINE__,
            "HSP write to 0x%08x: %s", (unsigned)address, bytes);
   }

   switch (device->type)
   {
      case HSP_DEVICE_ARAM_EXPANSION:
         {
            hsp_aram_expansion_t *exp = (hsp_aram_expansion_t*)device;
            memcpy(exp->ptr + (address & exp->mask), data, HSP_TRANSFER_SIZE);
         }
         break;
      case HSP_DEVICE_GBPLAYER:
         hsp_gbplayer_write(device, address, data);
         break;
      default:
         break;
   }
}

void hsp_do_state(hsp_t *hsp, pointer_wrap_t *p)
{
   int type = hsp->device->type;
   POINTER_WRAP_DO(p, type);
   /* The state's device, where it is another */
   if (type != hsp->device->type)
      hsp_set_device(hsp, type);

   switch (hsp->device->type)
   {
      case HSP_DEVICE_ARAM_EXPANSION:
         {
            const hsp_aram_expansion_t *exp = (const hsp_aram_expansion_t*)hsp->device;
            pointer_wrap_do(p, exp->ptr, exp->size);
         }
         break;
      case HSP_DEVICE_GBPLAYER:
         hsp_gbplayer_do_state(hsp->device, p);
         break;
      default:
         break;
   }
}
