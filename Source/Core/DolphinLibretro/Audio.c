/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DolphinLibretro/Audio.h"

#include <stddef.h>
#include <stdint.h>

#include <libretro.h>

#include "AudioCommon/FieldAudio.h"
#include "Core/SystemC.h"
#include "DolphinLibretro/Common/GlobalsC.h"
#include "DolphinLibretro/GBPlayerHLE.h"

static retro_audio_sample_batch_t s_batch_cb;
/* The rate the frontend was last told; retro_run only. */
static double s_reported_rate;

static double audio_rate_of(unsigned divisor)
{
   return (double)FIELD_AUDIO_RATE_DIVIDEND / (double)divisor;
}

double libretro_audio_sample_rate(void)
{
   unsigned divisor = field_audio_output_divisor();
   /* Before the AI sets it: the DMA rate it starts at, 32 kHz on the console being loaded. */
   if (divisor == 0)
      divisor = (core_system_is_wii() ? 1125 * 2 : 1124 * 2) * 3 / 2;
   s_reported_rate = audio_rate_of(divisor);
   return s_reported_rate;
}

static void audio_push_sealed(void)
{
   const int16_t *samples;
   unsigned frames;
   while (field_audio_take(&samples, &frames))
   {
      /* The frontend may take a field in more than one go. */
      while (frames && s_batch_cb)
      {
         const size_t taken = s_batch_cb(samples, frames);
         if (taken == 0)
            break;
         samples += taken * 2;
         frames -= (unsigned)taken;
      }
      field_audio_release();
   }
}

bool libretro_audio_push_fields_early(void)
{
   const unsigned divisor = field_audio_output_divisor();
   /* A new rate is told with the video driver set up again, which is for the end of the run */
   if (divisor && audio_rate_of(divisor) != s_reported_rate)
      return false;
   audio_push_sealed();
   return true;
}

void libretro_audio_push_fields(void)
{
   const unsigned divisor = field_audio_output_divisor();
   /* The output is the DSP's DMA stream at its own rate, so a game switching that rate changes
    * what the frontend resamples from. */
   if (divisor && audio_rate_of(divisor) != s_reported_rate)
   {
      struct retro_system_av_info info;
      retro_get_system_av_info(&info);
      libretro_environ_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info);
   }
   audio_push_sealed();
}

void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb)
{
   s_batch_cb = cb;
   gbp_hle_set_audio_sample_batch(cb);
}

void retro_set_audio_sample(retro_audio_sample_t cb)
{
   (void)cb;
}
