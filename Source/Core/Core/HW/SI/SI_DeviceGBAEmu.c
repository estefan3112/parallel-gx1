/* Copyright 2021 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifdef HAS_LIBMGBA

#include "Core/HW/SI/SI_DeviceGBAEmu.h"

#include <stdlib.h>

#include "Common/PointerWrap.h"
#include "Core/CoreTiming.h"
#include "Core/HW/GBACore.h"
#include "Core/HW/GBAPad.h"
#include "Core/HW/SI/SI.h"
#include "Core/HW/SystemTimers.h"
#include "InputCommon/GCPadStatus.h"

/* The states keep the numbers */
#define GBA_SEND_COMMAND 0u
#define GBA_WAIT_TRANSFER_TIME 1u
#define GBA_RECEIVE_RESPONSE 2u

typedef struct si_gba_emulated
{
   si_device_t base; /* first */
   u32 next_action;
   u8 last_command;
   u64 sent_ticks;
   u16 keys;
   gba_core_t core;
} si_gba_emulated_t;

static u64 now_ticks(const si_device_t *device)
{
   return ct_ticks(core_system_timing(device->system));
}

/* A millisecond */
static s64 sync_interval(const si_device_t *device)
{
   return st_ticks_per_second(core_system_timers(device->system)) / 1000;
}

si_device_t *si_gba_emulated_new(const si_device_t *base)
{
   si_gba_emulated_t *const gba = (si_gba_emulated_t*)calloc(1, sizeof(*gba));
   if (!gba)
      abort();
   gba->base = *base;
   gba_core_init(&gba->core, base->system, base->number);
   gba_core_start(&gba->core, now_ticks(base));
   si_schedule_event(core_system_serial_interface(base->system), base->number,
         sync_interval(base), 0);
   return &gba->base;
}

void si_gba_emulated_deinit(si_device_t *device)
{
   si_remove_event(core_system_serial_interface(device->system), device->number);
   gba_core_deinit(&((si_gba_emulated_t*)device)->core);
}

int si_gba_emulated_transfer_interval(si_device_t *device)
{
   return si_gba_transfer_time(core_system_timers(device->system),
         ((si_gba_emulated_t*)device)->last_command);
}

static void send_command(si_gba_emulated_t *gba, const u8 *buffer)
{
   si_device_t *const device    = &gba->base;
   serial_interface_t *const si = core_system_serial_interface(device->system);
   int interval, i;

   gba->last_command = buffer[0];
   gba->sent_ticks   = now_ticks(device);
   interval          = si_gba_emulated_transfer_interval(device);
   gba_core_send_command(&gba->core, gba->sent_ticks, interval, buffer, gba->keys);

   si_remove_event(si, device->number);
   si_schedule_event(si, device->number, interval + sync_interval(device), 0);
   /* The other ones run as far */
   for (i = 0; i < SI_MAX_CHANNELS; i++)
   {
      if (i == device->number || si_device_type(si, i) != device->type)
         continue;
      si_remove_event(si, i);
      si_schedule_event(si, i, 0, (u64)interval);
   }
}

int si_gba_emulated_run_buffer(si_device_t *device, u8 *buffer)
{
   si_gba_emulated_t *const gba = (si_gba_emulated_t*)device;
   int length;

   if (gba->next_action > GBA_RECEIVE_RESPONSE)
   {
      common_log(SI_LOG(COMMON_LOG_LERROR), "Unknown state %u", gba->next_action);
      return -1;
   }
   if (gba->next_action == GBA_SEND_COMMAND)
   {
      send_command(gba, buffer);
      gba->next_action = GBA_WAIT_TRANSFER_TIME;
   }
   /* It is asked again after the interval */
   if (gba->next_action == GBA_WAIT_TRANSFER_TIME
         && si_gba_emulated_transfer_interval(device) > (int)(now_ticks(device) - gba->sent_ticks))
      return 0;

   gba->next_action = GBA_SEND_COMMAND;
   length           = gba_core_get_response(&gba->core, buffer);
   return length ? length : -1;
}

void si_gba_emulated_poll(si_device_t *device)
{
   /* Of the GBA's keys, from the lowest bit on */
   static const u16 buttons[10] = {
      PAD_BUTTON_A, PAD_BUTTON_B,
      PAD_TRIGGER_Z,    /* Select */
      PAD_BUTTON_START, PAD_BUTTON_RIGHT, PAD_BUTTON_LEFT, PAD_BUTTON_UP, PAD_BUTTON_DOWN,
      PAD_TRIGGER_R, PAD_TRIGGER_L
   };
   si_gba_emulated_t *const gba = (si_gba_emulated_t*)device;
   const GCPadStatus status     = pad_get_gba_status(device->number);
   u32 i;

   gba->keys = 0;
   for (i = 0; i < 10; i++)
      if (status.button & buttons[i])
         gba->keys |= (u16)(1u << i);

   /* Use X button as a reset signal for NetPlay/Movies */
   if (status.button & PAD_BUTTON_X)
      gba_core_reset(&gba->core);
}

void si_gba_emulated_do_state(si_device_t *device, struct pointer_wrap *p)
{
   si_gba_emulated_t *const gba = (si_gba_emulated_t*)device;
   POINTER_WRAP_DO(p, gba->next_action);
   POINTER_WRAP_DO(p, gba->last_command);
   POINTER_WRAP_DO(p, gba->sent_ticks);
   POINTER_WRAP_DO(p, gba->keys);
   gba_core_do_state(&gba->core, p);
}

void si_gba_emulated_on_event(si_device_t *device, u64 userdata)
{
   si_gba_emulated_t *const gba = (si_gba_emulated_t*)device;
   gba_core_sync(&gba->core, now_ticks(device) + userdata, gba->keys);
   si_schedule_event(core_system_serial_interface(device->system), device->number,
         (s64)userdata + sync_interval(device), 0);
}

#endif /* HAS_LIBMGBA */
