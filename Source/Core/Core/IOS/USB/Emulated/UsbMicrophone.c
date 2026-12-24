/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/USB/Emulated/UsbMicrophone.h"

#include <math.h>
#include <stddef.h>

#include "Common/CallGate.h"
#include "Common/Logging/LogC.h"
#include "Common/MathUtil.h"
#include "Common/Swap.h"
#include "DolphinLibretro/Common/GlobalsC.h"

/* How many the loudness is of */
#define NUM_MEASURED 128

/* The most that are read at a time while there is no room for them */
#define NUM_DROPPED 256

void usb_microphone_open(usb_microphone_t *microphone, uint32_t rate, uint32_t room)
{
   struct retro_microphone_params params;
   int i;

   if (microphone->source && microphone->rate == rate)
      return;
   usb_microphone_close(microphone);
   if (!libretro_has_microphone_support)
      return;
   params.rate        = rate;
   microphone->rate   = rate;
   microphone->source = libretro_microphone_interface.open_mic(&params);
   if (!microphone->source)
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
            "Microphone: failed to open mic at %uHz", (unsigned)rate);
      return;
   }
   /* It is not polled now, so all of it is this thread's */
   if (microphone->has_samples)
      retro_spsc_free(&microphone->samples);
   microphone->has_samples  = retro_spsc_init(&microphone->samples, room * sizeof(int16_t));
   microphone->is_recording = false;
   for (i = 0; i < LIBRETRO_MAX_ACTIVE_MICROPHONES; i++)
   {
      if (retro_atomic_cas_ptr(&libretro_active_microphones[i], NULL, microphone))
         break;
   }
   common_log(COMMON_LOG_LINFO, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
         "Microphone: opened mic at %uHz", (unsigned)rate);
}

void usb_microphone_close(usb_microphone_t *microphone)
{
   int i;

   if (!microphone->source)
      return;
   for (i = 0; i < LIBRETRO_MAX_ACTIVE_MICROPHONES; i++)
      retro_atomic_cas_ptr(&libretro_active_microphones[i], microphone, NULL);
   /* A poll of it that is under way ends first */
   call_gate_drain(&libretro_microphone_poll_gate);
   libretro_microphone_interface.close_mic(microphone->source);
   microphone->source = NULL;
}

void usb_microphone_free(usb_microphone_t *microphone)
{
   usb_microphone_close(microphone);
   if (microphone->has_samples)
      retro_spsc_free(&microphone->samples);
   microphone->has_samples = false;
}

bool usb_microphone_transfer(usb_microphone_t *microphone, const usb_transfer_t *transfer)
{
   uint8_t *const out = mem_get_pointer_for_range(transfer->kernel->memory, transfer->address,
         transfer->length);
   const uint16_t wanted = transfer->length & ~1u;
   uint16_t size         = 0;
   uint16_t lost;

   if (!out)
      return false;
   if (microphone->has_samples && retro_spsc_read_avail(&microphone->samples) >= wanted)
      size = (uint16_t)retro_spsc_read(&microphone->samples, out, wanted);
   lost = usb_transfer_fill_packets(transfer, size);
   if (lost)
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_IOS_USB, __FILE__, __LINE__,
            "Microphone data truncated, %u byte(s) lost in isochronous message", (unsigned)lost);
   return true;
}

void usb_microphone_drop(usb_microphone_t *microphone)
{
   if (microphone->has_samples)
      retro_spsc_skip(&microphone->samples, retro_spsc_read_avail(&microphone->samples));
}

uint16_t usb_microphone_loudness(usb_microphone_t *microphone)
{
   if (retro_atomic_load_acquire_int(&microphone->is_muted)
         || config_get_bool(microphone->is_muted_by_user))
      return 0;
   return (uint16_t)retro_atomic_load_acquire_int(&microphone->loudness);
}

/* From what Monster Hunter 3 shows for it, it looks to go up to about 0x3a00. Here it is the peak's
 * decibels, with the least there can be as 0 and the most as 0x4000. */
static void measure(usb_microphone_t *microphone, int16_t sample)
{
   const uint32_t size = sample < 0 ? 0u - (uint32_t)sample : (uint32_t)sample;

   if (size > microphone->peak)
      microphone->peak = size < INT16_MAX ? size : INT16_MAX;
   if (++microphone->num_measured < NUM_MEASURED)
      return;
   retro_atomic_store_release_int(&microphone->loudness, microphone->peak
         ? (int)(log10f((float)microphone->peak) / log10f((float)INT16_MAX) * 0x4000) : 0);
   microphone->num_measured = 0;
   microphone->peak         = 0;
}

/* As the title has them, in place */
static void convert(usb_microphone_t *microphone, int16_t *samples, int count)
{
   const float gain = powf(10.0f, (float)config_get_s16(microphone->volume) / 20.0f);
   int i;

   for (i = 0; i < count; i++)
   {
      /* To the nearest: only cutting it off distorts what is quiet */
      const float scaled   = samples[i] * gain;
      const int16_t sample =
            common_clamp_float_s16(scaled < 0.0f ? scaled - 0.5f : scaled + 0.5f);
      measure(microphone, sample);
      samples[i] = microphone->is_big_endian ? (int16_t)common_swap16((uint16_t)sample) : sample;
   }
}

void usb_microphone_poll(usb_microphone_t *microphone, double field_rate)
{
   const bool is_on = retro_atomic_load_acquire_int(&microphone->is_on)
         && !retro_atomic_load_acquire_int(&microphone->is_muted)
         && !config_get_bool(microphone->is_muted_by_user);
   int16_t dropped[NUM_DROPPED];
   int left;

   if (!microphone->source)
      return;
   /* While it is off the frontend's is too, so that what is heard from then on is new */
   if (is_on != microphone->is_recording)
   {
      libretro_microphone_interface.set_mic_state(microphone->source, is_on);
      microphone->is_recording = is_on;
      microphone->due          = 0.0;
   }
   if (!is_on)
      return;
   /* As many as the field took and no more, as a frontend can give silence for what it does not
    * have yet */
   microphone->due  += microphone->rate / field_rate;
   left              = (int)microphone->due;
   microphone->due  -= left;
   while (left > 0)
   {
      void *room     = NULL;
      size_t samples = microphone->has_samples
            ? retro_spsc_write_begin(&microphone->samples, &room) / sizeof(int16_t) : 0;
      const bool is_full = samples == 0;
      int count;

      /* When it is full what is older stays, for the title to catch up on */
      if (is_full)
      {
         room    = dropped;
         samples = NUM_DROPPED;
      }
      if (samples > (size_t)left)
         samples = (size_t)left;
      count = libretro_microphone_interface.read_mic(microphone->source, (int16_t*)room, samples);
      if (count <= 0)
         return;
      convert(microphone, (int16_t*)room, count);
      if (!is_full)
         retro_spsc_write_end(&microphone->samples, (size_t)count * sizeof(int16_t));
      if ((size_t)count < samples)
         return;
      left -= count;
   }
}
