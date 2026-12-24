/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/SI/SI_Device.h"

#include <stdlib.h>
#include <string.h>

#include "Common/MsgHandler.h"
#include "Common/Swap.h"
#include "Core/HW/SI/SI_DeviceAMBaseboard.h"
#include "Core/HW/SI/SI_DeviceGBA.h"
#include "Core/HW/SI/SI_DeviceGBAEmu.h"
#include "Core/HW/SI/SI_DeviceGCController.h"
#include "Core/HW/SI/SI_DeviceKeyboard.h"
#include "Core/HW/SystemTimers.h"

#define GC_BITS_PER_SECOND 200000
#define GBA_BITS_PER_SECOND 250000
#define GC_STOP_BIT_NS 6500
#define GBA_STOP_BIT_NS 14000

si_device_t *si_device_new(core_system_t *system, si_device_kind_t type, int number)
{
   si_device_t base;
   si_device_t *device;
   base.system       = system;
   base.device_class = SI_CLASS_NULL;
   base.type         = type;
   base.number       = number;

   switch (type)
   {
      case SIDEVICE_GC_CONTROLLER:
      case SIDEVICE_GC_TARUKONGA:
      case SIDEVICE_GC_STEERING:
      case SIDEVICE_DANCEMAT:
      case SIDEVICE_WIIU_ADAPTER:
         base.device_class = SI_CLASS_GC_CONTROLLER;
         return si_gc_controller_new(&base);
      case SIDEVICE_GC_KEYBOARD:
         base.device_class = SI_CLASS_KEYBOARD;
         return si_keyboard_new(&base);
      case SIDEVICE_GC_GBA:
         base.device_class = SI_CLASS_GBA;
         return si_gba_new(&base);
      case SIDEVICE_GC_GBA_EMULATED:
#ifdef HAS_LIBMGBA
         base.device_class = SI_CLASS_GBA_EMULATED;
         return si_gba_emulated_new(&base);
#else
         common_msg_alert(SI_ALERT,
               "Error: This build does not support emulated GBA controllers");
         break;
#endif
      case SIDEVICE_AM_BASEBOARD:
         base.device_class = SI_CLASS_AM_BASEBOARD;
         return am_baseboard_new(&base);
      default:
         break;
   }

   device = (si_device_t*)malloc(sizeof(*device));
   if (!device)
      abort();
   *device = base;
   return device;
}

void si_device_free(si_device_t *device)
{
   if (!device)
      return;
   switch (device->device_class)
   {
      case SI_CLASS_GBA:
         si_gba_deinit(device);
         break;
#ifdef HAS_LIBMGBA
      case SI_CLASS_GBA_EMULATED:
         si_gba_emulated_deinit(device);
         break;
#endif
      case SI_CLASS_AM_BASEBOARD:
         am_baseboard_deinit(device);
         break;
      default:
         break;
   }
   free(device);
}

int si_device_run_buffer(si_device_t *device, u8 *buffer, int request_length)
{
   switch (device->device_class)
   {
      case SI_CLASS_GC_CONTROLLER:
         return si_gc_controller_run_buffer(device, buffer);
      case SI_CLASS_KEYBOARD:
         return si_keyboard_run_buffer(device, buffer);
      case SI_CLASS_GBA:
         return si_gba_run_buffer(device, buffer);
#ifdef HAS_LIBMGBA
      case SI_CLASS_GBA_EMULATED:
         return si_gba_emulated_run_buffer(device, buffer);
#endif
      case SI_CLASS_AM_BASEBOARD:
         return am_baseboard_run_buffer(device, buffer, request_length);
      default:
         return -1;
   }
}

int si_device_transfer_interval(si_device_t *device)
{
   switch (device->device_class)
   {
      case SI_CLASS_GBA:
         return si_gba_transfer_interval(device);
#ifdef HAS_LIBMGBA
      case SI_CLASS_GBA_EMULATED:
         return si_gba_emulated_transfer_interval(device);
#endif
      default:
         return 0;
   }
}

si_data_response_t si_device_get_data(si_device_t *device, u32 *hi, u32 *lo)
{
   switch (device->device_class)
   {
      case SI_CLASS_NULL:
         return SI_DATA_NO_RESPONSE;
      case SI_CLASS_GC_CONTROLLER:
         return si_gc_controller_get_data(device, hi, lo);
      case SI_CLASS_KEYBOARD:
         return si_keyboard_get_data(device, hi, lo);
#ifdef HAS_LIBMGBA
      case SI_CLASS_GBA_EMULATED:
         si_gba_emulated_poll(device);
         return SI_DATA_NONE;
#endif
      default:
         return SI_DATA_NONE;
   }
}

void si_device_send_command(si_device_t *device, u32 command, bool is_poll)
{
   switch (device->device_class)
   {
      case SI_CLASS_GC_CONTROLLER:
         si_gc_controller_send_command(device, command, is_poll);
         break;
      case SI_CLASS_KEYBOARD:
         si_keyboard_send_command(device, command);
         break;
      case SI_CLASS_AM_BASEBOARD:
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_SERIALINTERFACE_AMBB, __FILE__, __LINE__,
               "Unhandled SendCommand(0x%08x, 0x%02x)", command, (unsigned)is_poll);
         break;
      default:
         break;
   }
}

void si_device_do_state(si_device_t *device, struct pointer_wrap *p)
{
   switch (device->device_class)
   {
      case SI_CLASS_GC_CONTROLLER:
         si_gc_controller_do_state(device, p);
         break;
      case SI_CLASS_KEYBOARD:
         si_keyboard_do_state(device, p);
         break;
#ifdef HAS_LIBMGBA
      case SI_CLASS_GBA_EMULATED:
         si_gba_emulated_do_state(device, p);
         break;
#endif
      case SI_CLASS_AM_BASEBOARD:
         am_baseboard_do_state(device, p);
         break;
      default:
         break;
   }
}

void si_device_on_event(si_device_t *device, u64 userdata)
{
#ifdef HAS_LIBMGBA
   if (device->device_class == SI_CLASS_GBA_EMULATED)
      si_gba_emulated_on_event(device, userdata);
#else
   (void)device;
   (void)userdata;
#endif
}

int si_respond_id(u8 *buffer, u32 id)
{
   buffer[0] = (u8)(id >> 24);
   buffer[1] = (u8)(id >> 16);
   buffer[2] = (u8)(id >> 8);
   return 3;
}

int si_respond_data(u8 *buffer, u32 hi, u32 lo)
{
   common_be32_t data[2];
   data[0] = common_be32_make(hi);
   data[1] = common_be32_make(lo);
   memcpy(buffer, data, sizeof(data));
   return sizeof(data);
}

int si_gba_transfer_time(const struct system_timers *timers, u8 command)
{
   const u32 ticks_per_second = st_ticks_per_second(timers);
   u64 gc_bytes               = 1;
   u64 gba_bytes              = 1;

   switch (command)
   {
      case SI_COMMAND_RESET:
      case SI_COMMAND_STATUS:
         gba_bytes = 3;
         break;
      case SI_COMMAND_READ_GBA:
         gba_bytes = 5;
         break;
      case SI_COMMAND_WRITE_GBA:
         gc_bytes = 5;
         break;
      default:
         gba_bytes = 0;
         break;
   }
   return (int)(gba_bytes * 8 * ticks_per_second / GBA_BITS_PER_SECOND
         + gc_bytes * 8 * ticks_per_second / GC_BITS_PER_SECOND
         + (u64)(GC_STOP_BIT_NS + GBA_STOP_BIT_NS) * ticks_per_second / 1000000000u);
}
