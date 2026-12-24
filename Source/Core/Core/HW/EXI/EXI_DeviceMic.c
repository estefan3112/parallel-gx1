/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/EXI/EXI_DeviceMic.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <libretro.h>
#include <retro_atomic.h>
#include <retro_spsc.h>

#include "Common/CallGate.h"
#include "Common/FrameClock.h"
#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Core/CoreTiming.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/GCPad.h"
#include "Core/HW/SystemTimers.h"
#include "DolphinLibretro/Common/GlobalsC.h"

#define MIC_LOG(level) level, COMMON_LOG_EXPANSIONINTERFACE, __FILE__, __LINE__

/* An input stream is opened and started when the active bit is set. The interrupt is scheduled
 * from the sample rate and the buffer size set with it. When the console handles the interrupt
 * it sends MIC_GET_BUFFER, and that takes from what was buffered since. */

/* The commands */
#define MIC_ID 0x00
#define MIC_GET_BUFFER 0x20
#define MIC_GET_STATUS 0x40
#define MIC_SET_STATUS 0x80

/* The status. The 4 bits below these are MICSet/GetOut's, the one after always 0 for
 * MICGetDeviceID, and 3 of the button's look unused. */
#define MIC_STATUS_BUTTON 0x0100u
#define MIC_STATUS_OVERFLOW 0x0200u    /* bytes the console had not read were written over */
#define MIC_STATUS_GAIN 0x0400u        /* 0dB or 15dB */
#define MIC_STATUS_RATE_SHIFT 11       /* 2 bits: 11025, 22050, 44100, ?? */
#define MIC_STATUS_SIZE_SHIFT 13       /* 2 bits: 32, 64, 128 bytes, ?? */
#define MIC_STATUS_ACTIVE 0x8000u

#define MIC_RATE_BASE 11025
#define MIC_RING_BASE 32u
#define MIC_RING_MAX 128u

/* The most that waits for the console: 64 samples a read, 500 reads deep */
#define MIC_STREAM_SIZE (64 * 500 * sizeof(s16))

typedef struct exi_mic
{
   exi_device_t base;
   /* 0 while there is no interrupt to come, else the CPU's ticks it comes at */
   u64 next_int_ticks;
   /* The samples of the frontend's microphone, from its thread to the CPU thread */
   retro_spsc_t stream;
   /* The open frontend microphone, or NULL. The CPU thread opens and closes it; the frontend's
    * thread reads it inside gate, so that a close waits for a read in progress. */
   retro_atomic_ptr_t source;
   call_gate_t gate;
   /* The frontend's thread: the frame clock at the last read. Set before source is. */
   u64 read_us;
   int slot;
   u32 position;
   u32 command;
   /* The status' rate, and its size in bytes */
   u32 sample_rate;
   u32 buffer_size;
   u32 ring_position;
   /* Set by the frontend's thread where samples had to be dropped, taken by the CPU thread */
   retro_atomic_int_t overflowed;
   u16 status;
   u8 ring[MIC_RING_MAX];
} exi_mic_t;

static void exi_mic_stream_stop(exi_mic_t *mic)
{
   retro_microphone_t *const source =
      (retro_microphone_t*)retro_atomic_exchange_ptr(&mic->source, NULL);
   if (source)
   {
      /* A read the frontend's thread already started finishes before the microphone goes */
      call_gate_close(&mic->gate);
      libretro_microphone_interface.close_mic(source);
      call_gate_reopen(&mic->gate);
   }

   retro_spsc_skip(&mic->stream, retro_spsc_read_avail(&mic->stream));
}

static void exi_mic_stream_start(exi_mic_t *mic)
{
   retro_microphone_params_t params;
   retro_microphone_t *source;

   if (!libretro_has_microphone_support)
      return;

   /* From an empty stream */
   exi_mic_stream_stop(mic);

   params.rate = mic->sample_rate;
   source      = libretro_microphone_interface.open_mic(&params);
   if (!source)
   {
      common_log(MIC_LOG(COMMON_LOG_LWARNING), "EXI MIC: failed to open the microphone at %uHz",
            mic->sample_rate);
      return;
   }

   libretro_microphone_interface.set_mic_state(source, true);
   mic->read_us = frame_clock_time_us();
   retro_atomic_store_release_ptr(&mic->source, source);
}

exi_device_t *exi_mic_new(int slot)
{
   exi_mic_t *const mic = (exi_mic_t*)calloc(1, sizeof(*mic));
   if (!mic || !retro_spsc_init(&mic->stream, MIC_STREAM_SIZE))
      abort();
   mic->base.device_class = EXI_CLASS_MIC;
   mic->slot              = slot;
   mic->sample_rate       = MIC_RATE_BASE;
   mic->buffer_size       = MIC_RING_BASE;
   return &mic->base;
}

void exi_mic_free(exi_device_t *device)
{
   exi_mic_t *const mic = (exi_mic_t*)device;
   exi_mic_stream_stop(mic);
   retro_spsc_free(&mic->stream);
   free(mic);
}

void exi_mic_set_cs(exi_device_t *device, u32 cs)
{
   if (cs) /* not selected to selected */
      ((exi_mic_t*)device)->position = 0;
}

static void exi_mic_schedule_interrupt(exi_mic_t *mic)
{
   core_system_t *const system = mic->base.system;
   const int ticks = (int)(st_ticks_per_second(core_system_timers(system)) / mic->sample_rate
         * (mic->buffer_size / sizeof(s16)));
   mic->next_int_ticks = ct_ticks(core_system_timing(system)) + ticks;
   exi_schedule_update_interrupts(core_system_exi(system), CT_FROM_CPU, ticks);
}

void exi_mic_do_state(exi_device_t *device, struct pointer_wrap *p)
{
   exi_mic_t *const mic = (exi_mic_t*)device;
   /* The time of the next one is from before the state was loaded, and can be far off now */
   if (pointer_wrap_is_read(p) && (mic->status & MIC_STATUS_ACTIVE))
      exi_mic_schedule_interrupt(mic);
}

bool exi_mic_is_interrupt_set(exi_device_t *device)
{
   exi_mic_t *const mic = (exi_mic_t*)device;

   if (!mic->next_int_ticks
         || ct_ticks(core_system_timing(device->system)) < mic->next_int_ticks)
      return false;

   if (mic->status & MIC_STATUS_ACTIVE)
      exi_mic_schedule_interrupt(mic);
   else
      mic->next_int_ticks = 0;
   return true;
}

static void exi_mic_set_status(exi_mic_t *mic, u32 shift, u8 byte)
{
   const bool was_active = (mic->status & MIC_STATUS_ACTIVE) != 0;
   bool is_active;

   mic->status = (u16)((mic->status & ~(0xffu << shift)) | ((u32)byte << shift));
   is_active   = (mic->status & MIC_STATUS_ACTIVE) != 0;

   if (!was_active && is_active)
   {
      mic->sample_rate = (u32)MIC_RATE_BASE << ((mic->status >> MIC_STATUS_RATE_SHIFT) & 3);
      mic->buffer_size = MIC_RING_BASE << ((mic->status >> MIC_STATUS_SIZE_SHIFT) & 3);
      /* what the last size is, if it is one, is not known: no more than there is room for */
      if (mic->buffer_size > MIC_RING_MAX)
         mic->buffer_size = MIC_RING_MAX;
      /* silence until there is a buffer, not the last recording's end */
      memset(mic->ring, 0, sizeof(mic->ring));
      mic->ring_position = 0;

      exi_mic_schedule_interrupt(mic);
      exi_mic_stream_start(mic);
   }
   else if (was_active && !is_active)
      exi_mic_stream_stop(mic);
}

static void exi_mic_fill_ring(exi_mic_t *mic)
{
   size_t waiting = retro_spsc_read_avail(&mic->stream);

   if (retro_atomic_exchange_int(&mic->overflowed, 0))
      mic->status |= MIC_STATUS_OVERFLOW;

   /* A tenth of a second at most waits, as the title reads no faster than it is recorded and would
    * hear all of it late from then on. The hardware has only its small buffer. */
   if (waiting > mic->sample_rate / 10 * sizeof(s16))
   {
      const size_t kept = mic->sample_rate / 40 * sizeof(s16);
      retro_spsc_skip(&mic->stream, waiting - kept);
      waiting      = kept;
      mic->status |= MIC_STATUS_OVERFLOW;
   }

   if (waiting >= mic->buffer_size)
      retro_spsc_read(&mic->stream, mic->ring, mic->buffer_size);
   else /* not the last buffer again */
      memset(mic->ring, 0, mic->buffer_size);
}

void exi_mic_transfer_byte(exi_device_t *device, u8 *byte)
{
   exi_mic_t *const mic = (exi_mic_t*)device;
   const u32 position   = mic->position++;

   if (position == 0)
   {
      mic->command = *byte;
      *byte        = 0xff; /* would be tristate, but we don't care */
      return;
   }

   switch (mic->command)
   {
      case MIC_ID:
         *byte = position == 2 ? 0x0a : 0;
         break;

      case MIC_GET_STATUS:
         /* the status is two bytes, the high one first */
         if (position == 1)
         {
            mic->status &= (u16)~MIC_STATUS_BUTTON;
            if (pad_get_mic_button(mic->slot))
               mic->status |= MIC_STATUS_BUTTON;
            *byte = (u8)(mic->status >> 8);
         }
         else if (position == 2)
         {
            *byte = (u8)mic->status;
            mic->status &= (u16)~MIC_STATUS_OVERFLOW;
         }
         else
            *byte = 0;
         break;

      case MIC_SET_STATUS:
         if (position <= 2)
            exi_mic_set_status(mic, position == 1 ? 8 : 0, *byte);
         break;

      case MIC_GET_BUFFER:
         if (mic->ring_position == 0)
            exi_mic_fill_ring(mic);
         *byte              = mic->ring[mic->ring_position ^ 1];
         mic->ring_position = (mic->ring_position + 1) % mic->buffer_size;
         break;

      default:
         common_log(MIC_LOG(COMMON_LOG_LERROR), "EXI MIC: unknown command byte %02x",
               mic->command);
         break;
   }
}

void exi_mic_poll(exi_device_t *device)
{
   exi_mic_t *const mic = (exi_mic_t*)device;
   retro_microphone_t *source;
   call_gate_frame_t frame;

   if (!device || device->device_class != EXI_CLASS_MIC || !call_gate_enter(&mic->gate, &frame))
      return;

   source = (retro_microphone_t*)retro_atomic_load_acquire_ptr(&mic->source);
   if (source)
   {
      /* What was recorded since the last time, right into the stream */
      const u64 now_us = frame_clock_time_us();
      u64 left = (now_us - mic->read_us) * mic->sample_rate / 1000000;
      mic->read_us += left * 1000000 / mic->sample_rate;

      while (left)
      {
         s16 dropped[64];
         void *room;
         size_t count       = retro_spsc_write_begin(&mic->stream, &room) / sizeof(s16);
         const bool is_full = !count;
         int got;
         /* What there is no room for is still taken from the frontend, which would give it later */
         if (is_full)
         {
            room  = dropped;
            count = sizeof(dropped) / sizeof(dropped[0]);
            retro_atomic_store_release_int(&mic->overflowed, 1);
         }
         if (count > left)
            count = (size_t)left;
         got = libretro_microphone_interface.read_mic(source, (int16_t*)room, count);
         if (!is_full)
            retro_spsc_write_end(&mic->stream, got > 0 ? (size_t)got * sizeof(s16) : 0);
         if (got < (int)count)
            break;
         left -= count;
      }
   }

   call_gate_exit(&mic->gate, &frame);
}
