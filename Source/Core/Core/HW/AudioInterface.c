/* Copyright 2003 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Here is a nice ascii overview of audio flow affected by this file:
 *
 * (RAM)---->[AI FIFO]---->[SRC]---->[Mixer]---->[DAC]---->(Speakers)
 *                           ^
 *                           |
 *                       [L/R Volume]
 *                            \
 * (DVD)---->[Drive I/F]---->[SRC]---->[Counter]
 *
 * Notes:
 * Output at "48KHz" is actually 48043Hz.
 * Sample counter counts streaming stereo samples after upsampling.
 * [DAC] causes [AI I/F] to read from RAM at rate selected by AIDFR.
 * Each [SRC] will upsample a 32KHz source, or pass through the 48KHz
 *   source. The [Mixer]/[DAC] only operate at 48KHz.
 *
 * AIS == disc streaming == DTK(Disk Track Player) == streaming audio, etc.
 *
 * Supposedly, the retail hardware only supports 48KHz streaming from
 *   [Drive I/F]. However it's more likely that the hardware supports
 *   32KHz streaming, and the upsampling is transparent to the user.
 *   TODO check if anything tries to stream at 32KHz.
 *
 * The [Drive I/F] actually supports simultaneous requests for audio and
 *   normal data. For this reason, we can't really get rid of the crit section.
 *
 * IMPORTANT:
 * This file mainly deals with the [Drive I/F], however [AIDFR] controls
 *   the rate at which the audio data is DMA'd from RAM into the [AI FIFO]
 *   (and the speed at which the FIFO is read by its SRC). Everything else
 *   relating to AID happens in DSP.cpp. It's kinda just bad hardware design.
 *   TODO maybe the files should be merged? */

#include "Core/HW/AudioInterface.h"

#include "AudioCommon/FieldAudio.h"
#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"
#include "Core/CoreTiming.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/SystemTimers.h"

#define AI_DEBUG COMMON_LOG_LDEBUG, COMMON_LOG_AUDIO_INTERFACE, __FILE__, __LINE__

/* the registers, from the interface's base */
#define AI_CONTROL_REGISTER 0x6C00
#define AI_VOLUME_REGISTER 0x6C04
#define AI_SAMPLE_COUNTER 0x6C08
#define AI_INTERRUPT_TIMING 0x6C0C

static u32 ai_sample_rate_divisor(bool khz32)
{
   const u32 khz48 = (core_system_is_wii() ? 1125 : 1124) * 2;
   return khz32 ? khz48 * 3 / 2 : khz48;
}

void ai_construct(audio_interface_t *ai, core_system_t *system)
{
   ai->system                  = system;
   ai->control                 = 0;
   ai->volume                  = 0;
   ai->sample_counter          = 0;
   ai->interrupt_timing        = 0;
   ai->last_cpu_time           = 0;
   ai->cpu_cycles_per_sample   = 0;
   ai->ais_sample_rate_divisor = FIELD_AUDIO_RATE_DIVIDEND / 48000;
   ai->aid_sample_rate_divisor = FIELD_AUDIO_RATE_DIVIDEND / 32000;
   ai->event_type_ai           = NULL;
}

static void ai_apply_volume(const audio_interface_t *ai)
{
   field_audio_mix_set_volume(FIELD_AUDIO_STREAM, ai->volume & 0xFF, (ai->volume >> 8) & 0xFF);
}

void ai_do_state(audio_interface_t *ai, pointer_wrap_t *p)
{
   POINTER_WRAP_DO(p, ai->control);
   POINTER_WRAP_DO(p, ai->volume);
   POINTER_WRAP_DO(p, ai->sample_counter);
   POINTER_WRAP_DO(p, ai->interrupt_timing);
   POINTER_WRAP_DO(p, ai->last_cpu_time);
   POINTER_WRAP_DO(p, ai->ais_sample_rate_divisor);
   POINTER_WRAP_DO(p, ai->aid_sample_rate_divisor);
   POINTER_WRAP_DO(p, ai->cpu_cycles_per_sample);

   if (pointer_wrap_is_read(p))
   {
      field_audio_set_dma_rate(ai->aid_sample_rate_divisor);
      field_audio_mix_set_rate(FIELD_AUDIO_STREAM, ai->ais_sample_rate_divisor);
      ai_apply_volume(ai);
   }
}

static void ai_update_interrupts(audio_interface_t *ai)
{
   pi_set_interrupt(core_system_processor_interface(ai->system), PI_INT_CAUSE_AI,
         (ai->control & AI_CR_AIINT) && (ai->control & AI_CR_AIINTMSK));
}

static void ai_increase_sample_count(audio_interface_t *ai, u32 amount)
{
   const u32 next = ai->sample_counter + 1;
   ai->sample_counter += amount;

   if (ai->interrupt_timing - next <= ai->sample_counter - next)
   {
      if (COMMON_LOG_HAS_DEBUG)
         common_log(AI_DEBUG, "GenerateAudioInterrupt %08x:%08x control.AIINTVLD=%d",
               (unsigned)ai->sample_counter, (unsigned)ai->interrupt_timing,
               (ai->control & AI_CR_AIINTVLD) != 0);
      ai->control |= AI_CR_AIINT;
      ai_update_interrupts(ai);
   }
}

static int ai_period(const audio_interface_t *ai)
{
   const u64 period   = ai->cpu_cycles_per_sample * (ai->interrupt_timing - ai->sample_counter);
   const u64 s_period = ai->cpu_cycles_per_sample * FIELD_AUDIO_RATE_DIVIDEND
      / ai->ais_sample_rate_divisor;
   return (int)(period != 0 && period < s_period ? period : s_period);
}

static void ai_update(core_system_t *system, u64 userdata, s64 cycles_late)
{
   audio_interface_t *const ai = core_system_audio_interface(system);
   core_timing_t *const timing = core_system_timing(system);
   u64 cycles;
   (void)userdata;

   if (!ai_is_playing(ai))
      return;

   cycles = ct_ticks(timing) - ai->last_cpu_time;
   if (cycles > ai->cpu_cycles_per_sample)
   {
      const u32 samples  = (u32)(cycles / ai->cpu_cycles_per_sample);
      ai->last_cpu_time += samples * ai->cpu_cycles_per_sample;
      ai_increase_sample_count(ai, samples);
   }
   ct_schedule_event(timing, ai_period(ai) - cycles_late, ai->event_type_ai, 0, CT_FROM_CPU);
}

static void ai_set_aid_sample_rate(audio_interface_t *ai, bool khz32)
{
   if (khz32)
      ai->control |= AI_CR_AIDFR;
   else
      ai->control &= ~AI_CR_AIDFR;
   ai->aid_sample_rate_divisor = ai_sample_rate_divisor(khz32);
   field_audio_set_dma_rate(ai->aid_sample_rate_divisor);
}

static void ai_set_ais_sample_rate(audio_interface_t *ai, bool khz32)
{
   if (khz32)
      ai->control &= ~AI_CR_AISFR;
   else
      ai->control |= AI_CR_AISFR;
   ai->ais_sample_rate_divisor = ai_sample_rate_divisor(khz32);
   ai->cpu_cycles_per_sample   = (u64)st_ticks_per_second(core_system_timers(ai->system))
      * ai->ais_sample_rate_divisor / FIELD_AUDIO_RATE_DIVIDEND;
   field_audio_mix_set_rate(FIELD_AUDIO_STREAM, ai->ais_sample_rate_divisor);
}

void ai_init(audio_interface_t *ai)
{
   field_audio_reset();
   ai->control = 0;
   ai_set_ais_sample_rate(ai, false);
   ai_set_aid_sample_rate(ai, true);
   ai->volume           = 0;
   ai->sample_counter   = 0;
   ai->interrupt_timing = 0;
   ai->last_cpu_time    = 0;
   ai->event_type_ai    = ct_register_event(core_system_timing(ai->system), "AICallback",
         ai_update);
}

/* The sample counter or the interrupt timing changed */
static void ai_reschedule(audio_interface_t *ai, core_timing_t *timing)
{
   ct_remove_event(timing, ai->event_type_ai);
   ct_schedule_event(timing, ai_period(ai), ai->event_type_ai, 0, CT_FROM_CPU);
}

/* The registers: ctx is the interface */

static void ai_control_write(core_system_t *system, uintptr_t ctx, u32 addr, u32 val)
{
   audio_interface_t *const ai = (audio_interface_t*)ctx;
   core_timing_t *const timing = core_system_timing(system);
   const u32 changed           = ai->control ^ val;
   (void)addr;
   if (COMMON_LOG_HAS_DEBUG)
      common_log(AI_DEBUG, "AI_CONTROL=%08x, was %08x", (unsigned)val, (unsigned)ai->control);

   ai->control ^= changed & (AI_CR_AIINTMSK | AI_CR_AIINTVLD);

   /* the streaming's rate: AISFR's are intentionally inverted wrt yagcd */
   if (changed & AI_CR_AISFR)
      ai_set_ais_sample_rate(ai, !(val & AI_CR_AISFR));

   /* the DMA's rate */
   if (changed & AI_CR_AIDFR)
      ai_set_aid_sample_rate(ai, (val & AI_CR_AIDFR) != 0);

   /* the streaming, and its counter */
   if (changed & AI_CR_PSTAT)
   {
      ai->control      ^= AI_CR_PSTAT;
      ai->last_cpu_time = ct_ticks(timing);
      ai_reschedule(ai, timing);
   }

   /* the interrupt is cleared by a 1 */
   if (val & AI_CR_AIINT)
      ai->control &= ~AI_CR_AIINT;

   if (val & AI_CR_SCRESET)
   {
      ai->sample_counter = 0;
      ai->last_cpu_time  = ct_ticks(timing);
   }

   ai_update_interrupts(ai);
}

static void ai_volume_write(core_system_t *system, uintptr_t ctx, u32 addr, u32 val)
{
   audio_interface_t *const ai = (audio_interface_t*)ctx;
   (void)system;
   (void)addr;
   ai->volume = val;
   ai_apply_volume(ai);
}

static u32 ai_sample_counter_read(core_system_t *system, uintptr_t ctx, u32 addr)
{
   const audio_interface_t *const ai = (const audio_interface_t*)ctx;
   u64 cycles                        = ai->last_cpu_time;
   (void)addr;
   if (ai_is_playing(ai))
      cycles = ct_ticks(core_system_timing(system)) - cycles;
   return ai->sample_counter + (u32)(cycles / ai->cpu_cycles_per_sample);
}

static void ai_sample_counter_write(core_system_t *system, uintptr_t ctx, u32 addr, u32 val)
{
   audio_interface_t *const ai = (audio_interface_t*)ctx;
   core_timing_t *const timing = core_system_timing(system);
   (void)addr;
   ai->sample_counter = val;
   ai->last_cpu_time  = ct_ticks(timing);
   ai_reschedule(ai, timing);
}

static void ai_interrupt_timing_write(core_system_t *system, uintptr_t ctx, u32 addr, u32 val)
{
   audio_interface_t *const ai = (audio_interface_t*)ctx;
   (void)addr;
   if (COMMON_LOG_HAS_DEBUG)
      common_log(AI_DEBUG, "AI_INTERRUPT_TIMING=%08x", (unsigned)val);
   ai->interrupt_timing = val;
   ai_reschedule(ai, core_system_timing(system));
}

void ai_register_mmio(audio_interface_t *ai, mmio_mapping_t *mmio, u32 base)
{
   const uintptr_t ctx = (uintptr_t)ai;
   mmio_register32(mmio, base | AI_CONTROL_REGISTER,
         mmio_direct_read32(&ai->control, 0xFFFFFFFF),
         mmio_complex_write32(ai_control_write, ctx));
   mmio_register32(mmio, base | AI_VOLUME_REGISTER,
         mmio_direct_read32(&ai->volume, 0xFFFFFFFF),
         mmio_complex_write32(ai_volume_write, ctx));
   mmio_register32(mmio, base | AI_SAMPLE_COUNTER,
         mmio_complex_read32(ai_sample_counter_read, ctx),
         mmio_complex_write32(ai_sample_counter_write, ctx));
   mmio_register32(mmio, base | AI_INTERRUPT_TIMING,
         mmio_direct_read32(&ai->interrupt_timing, 0xFFFFFFFF),
         mmio_complex_write32(ai_interrupt_timing_write, ctx));
}
