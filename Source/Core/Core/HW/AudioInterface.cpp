// Copyright 2003 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

/*
Here is a nice ascii overview of audio flow affected by this file:

(RAM)---->[AI FIFO]---->[SRC]---->[Mixer]---->[DAC]---->(Speakers)
                          ^
                          |
                      [L/R Volume]
                           \
(DVD)---->[Drive I/F]---->[SRC]---->[Counter]

Notes:
Output at "48KHz" is actually 48043Hz.
Sample counter counts streaming stereo samples after upsampling.
[DAC] causes [AI I/F] to read from RAM at rate selected by AIDFR.
Each [SRC] will upsample a 32KHz source, or pass through the 48KHz
  source. The [Mixer]/[DAC] only operate at 48KHz.

AIS == disc streaming == DTK(Disk Track Player) == streaming audio, etc.

Supposedly, the retail hardware only supports 48KHz streaming from
  [Drive I/F]. However it's more likely that the hardware supports
  32KHz streaming, and the upsampling is transparent to the user.
  TODO check if anything tries to stream at 32KHz.

The [Drive I/F] actually supports simultaneous requests for audio and
  normal data. For this reason, we can't really get rid of the crit section.

IMPORTANT:
This file mainly deals with the [Drive I/F], however [AIDFR] controls
  the rate at which the audio data is DMA'd from RAM into the [AI FIFO]
  (and the speed at which the FIFO is read by its SRC). Everything else
  relating to AID happens in DSP.cpp. It's kinda just bad hardware design.
  TODO maybe the files should be merged?
*/

#include "Core/HW/AudioInterface.h"

#include "AudioCommon/FieldAudio.h"
#include "Common/CommonTypes.h"
#include "Common/PointerWrap.h"
#include "Core/CoreTiming.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/SystemTimers.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"

/* the registers, from the interface's base */
enum
{
  AI_CONTROL_REGISTER = 0x6C00,
  AI_VOLUME_REGISTER = 0x6C04,
  AI_SAMPLE_COUNTER = 0x6C08,
  AI_INTERRUPT_TIMING = 0x6C0C,
};

static u32 ai_48khz_sample_rate_divisor(const audio_interface_t* ai)
{
  return (ai->system->IsWii() ? 1125 : 1124) * 2;
}

static u32 ai_32khz_sample_rate_divisor(const audio_interface_t* ai)
{
  return ai_48khz_sample_rate_divisor(ai) * 3 / 2;
}

void ai_construct(audio_interface_t* ai, Core::System* system)
{
  ai->system = system;
  ai->control = 0;
  ai->volume = 0;
  ai->sample_counter = 0;
  ai->interrupt_timing = 0;
  ai->last_cpu_time = 0;
  ai->cpu_cycles_per_sample = 0;
  ai->ais_sample_rate_divisor = FIELD_AUDIO_RATE_DIVIDEND / 48000;
  ai->aid_sample_rate_divisor = FIELD_AUDIO_RATE_DIVIDEND / 32000;
  ai->event_type_ai = NULL;
}

void ai_do_state(audio_interface_t* ai, pointer_wrap_t* p)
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
    field_audio_mix_set_volume(FIELD_AUDIO_STREAM, ai->volume & 0xFF, (ai->volume >> 8) & 0xFF);
  }
}

static void ai_update_interrupts(audio_interface_t* ai)
{
  pi_set_interrupt(&ai->system->GetProcessorInterface(), PI_INT_CAUSE_AI,
                   (ai->control & AI_CR_AIINT) && (ai->control & AI_CR_AIINTMSK));
}

static void ai_increase_sample_count(audio_interface_t* ai, u32 amount)
{
  u32 old_sample_counter;
  if (!ai_is_playing(ai))
    return;

  old_sample_counter = ai->sample_counter + 1;
  ai->sample_counter += amount;

  if ((ai->interrupt_timing - old_sample_counter) <= (ai->sample_counter - old_sample_counter))
  {
    DEBUG_LOG(AUDIO_INTERFACE, "GenerateAudioInterrupt %08x:%08x at PC %08x control.AIINTVLD=%u",
              ai->sample_counter, ai->interrupt_timing, ai->system->GetPPCState().pc,
              (ai->control & AI_CR_AIINTVLD) ? 1u : 0u);
    ai->control |= AI_CR_AIINT;
    ai_update_interrupts(ai);
  }
}

static int ai_period(const audio_interface_t* ai)
{
  const u64 period = ai->cpu_cycles_per_sample * (ai->interrupt_timing - ai->sample_counter);
  const u64 s_period =
      ai->cpu_cycles_per_sample * FIELD_AUDIO_RATE_DIVIDEND / ai->ais_sample_rate_divisor;
  if (period == 0)
    return (int)s_period;
  return (int)(period < s_period ? period : s_period);
}

static void ai_update(Core::System& system, u64 userdata, s64 cycles_late)
{
  audio_interface_t* const ai = &system.GetAudioInterface();
  core_timing_t& core_timing = system.GetCoreTiming();
  u64 diff;

  if (!ai_is_playing(ai))
    return;

  diff = ct_ticks(&core_timing) - ai->last_cpu_time;
  if (diff > ai->cpu_cycles_per_sample)
  {
    const u32 samples = (u32)(diff / ai->cpu_cycles_per_sample);
    ai->last_cpu_time += samples * ai->cpu_cycles_per_sample;
    ai_increase_sample_count(ai, samples);
  }
  ct_schedule_event(&core_timing, ai_period(ai) - cycles_late, ai->event_type_ai, 0, CT_FROM_CPU);
}

static void ai_set_aid_sample_rate(audio_interface_t* ai, bool khz32)
{
  if (khz32)
  {
    ai->control |= AI_CR_AIDFR;
    ai->aid_sample_rate_divisor = ai_32khz_sample_rate_divisor(ai);
  }
  else
  {
    ai->control &= ~AI_CR_AIDFR;
    ai->aid_sample_rate_divisor = ai_48khz_sample_rate_divisor(ai);
  }

  field_audio_set_dma_rate(ai->aid_sample_rate_divisor);
}

static void ai_set_ais_sample_rate(audio_interface_t* ai, bool khz32)
{
  if (khz32)
  {
    ai->control &= ~AI_CR_AISFR;
    ai->ais_sample_rate_divisor = ai_32khz_sample_rate_divisor(ai);
  }
  else
  {
    ai->control |= AI_CR_AISFR;
    ai->ais_sample_rate_divisor = ai_48khz_sample_rate_divisor(ai);
  }

  ai->cpu_cycles_per_sample = (u64)st_ticks_per_second(&ai->system->GetSystemTimers()) *
                              ai->ais_sample_rate_divisor / FIELD_AUDIO_RATE_DIVIDEND;
  field_audio_mix_set_rate(FIELD_AUDIO_STREAM, ai->ais_sample_rate_divisor);
}

void ai_init(audio_interface_t* ai)
{
  field_audio_reset();
  ai->control = 0;
  ai_set_ais_sample_rate(ai, false);
  ai_set_aid_sample_rate(ai, true);
  ai->volume = 0;
  ai->sample_counter = 0;
  ai->interrupt_timing = 0;

  ai->last_cpu_time = 0;

  ai->event_type_ai = ct_register_event(&ai->system->GetCoreTiming(), "AICallback", ai_update);
}

/* The sample counter or the interrupt timing changed */
static void ai_reschedule(audio_interface_t* ai, core_timing_t& core_timing)
{
  ct_remove_event(&core_timing, ai->event_type_ai);
  ct_schedule_event(&core_timing, ai_period(ai), ai->event_type_ai, 0, CT_FROM_CPU);
}

static void ai_control_write(Core::System* system, uintptr_t ctx, u32 addr, u32 val)
{
  audio_interface_t* const ai = &system->GetAudioInterface();
  core_timing_t& core_timing = system->GetCoreTiming();
  const u32 changed = (ai->control ^ val);

  if (changed & AI_CR_AIINTMSK)
  {
    DEBUG_LOG(AUDIO_INTERFACE, "Change AIINTMSK to %u", (val & AI_CR_AIINTMSK) ? 1u : 0u);
    ai->control ^= AI_CR_AIINTMSK;
  }

  if (changed & AI_CR_AIINTVLD)
  {
    DEBUG_LOG(AUDIO_INTERFACE, "Change AIINTVLD to %u", (val & AI_CR_AIINTVLD) ? 1u : 0u);
    ai->control ^= AI_CR_AIINTVLD;
  }

  // Set frequency of streaming audio
  if (changed & AI_CR_AISFR)
  {
    // AISFR rates below are intentionally inverted wrt yagcd
    DEBUG_LOG(AUDIO_INTERFACE, "Change AISFR to %s", (val & AI_CR_AISFR) ? "48khz" : "32khz");
    ai_set_ais_sample_rate(ai, !(val & AI_CR_AISFR));
  }

  // Set frequency of DMA
  if (changed & AI_CR_AIDFR)
  {
    DEBUG_LOG(AUDIO_INTERFACE, "Change AIDFR to %s", (val & AI_CR_AIDFR) ? "32khz" : "48khz");
    ai_set_aid_sample_rate(ai, (val & AI_CR_AIDFR) != 0);
  }

  // Streaming counter
  if (changed & AI_CR_PSTAT)
  {
    DEBUG_LOG(AUDIO_INTERFACE, "%s streaming audio", (val & AI_CR_PSTAT) ? "start" : "stop");
    ai->control ^= AI_CR_PSTAT;
    ai->last_cpu_time = ct_ticks(&core_timing);
    ai_reschedule(ai, core_timing);
  }

  // AI Interrupt
  if (val & AI_CR_AIINT)
  {
    DEBUG_LOG(AUDIO_INTERFACE, "Clear AIS Interrupt");
    ai->control &= ~AI_CR_AIINT;
  }

  // Sample Count Reset
  if (val & AI_CR_SCRESET)
  {
    DEBUG_LOG(AUDIO_INTERFACE, "Reset AIS sample counter");
    ai->sample_counter = 0;

    ai->last_cpu_time = ct_ticks(&core_timing);
  }

  ai_update_interrupts(ai);
}

static void ai_volume_write(Core::System* system, uintptr_t ctx, u32 addr, u32 val)
{
  audio_interface_t* const ai = &system->GetAudioInterface();
  ai->volume = val;
  field_audio_mix_set_volume(FIELD_AUDIO_STREAM, ai->volume & 0xFF, (ai->volume >> 8) & 0xFF);
}

static u32 ai_sample_counter_read(Core::System* system, uintptr_t ctx, u32 addr)
{
  const audio_interface_t* const ai = &system->GetAudioInterface();
  const u64 cycles_streamed = ai_is_playing(ai) ?
                                  (ct_ticks(&system->GetCoreTiming()) - ai->last_cpu_time) :
                                  ai->last_cpu_time;
  return ai->sample_counter + (u32)(cycles_streamed / ai->cpu_cycles_per_sample);
}

static void ai_sample_counter_write(Core::System* system, uintptr_t ctx, u32 addr, u32 val)
{
  audio_interface_t* const ai = &system->GetAudioInterface();
  core_timing_t& core_timing = system->GetCoreTiming();
  ai->sample_counter = val;
  ai->last_cpu_time = ct_ticks(&core_timing);
  ai_reschedule(ai, core_timing);
}

static void ai_interrupt_timing_write(Core::System* system, uintptr_t ctx, u32 addr, u32 val)
{
  audio_interface_t* const ai = &system->GetAudioInterface();
  DEBUG_LOG(AUDIO_INTERFACE, "AI_INTERRUPT_TIMING=%08x at PC: %08x", val, system->GetPPCState().pc);
  ai->interrupt_timing = val;
  ai_reschedule(ai, system->GetCoreTiming());
}

void ai_register_mmio(audio_interface_t* ai, mmio_mapping_t* mmio, u32 base)
{
  mmio_register32(mmio, base | AI_CONTROL_REGISTER, mmio_direct_read32(&ai->control, 0xFFFFFFFF),
                  mmio_complex_write32(ai_control_write, 0));
  mmio_register32(mmio, base | AI_VOLUME_REGISTER, mmio_direct_read32(&ai->volume, 0xFFFFFFFF),
                  mmio_complex_write32(ai_volume_write, 0));
  mmio_register32(mmio, base | AI_SAMPLE_COUNTER, mmio_complex_read32(ai_sample_counter_read, 0),
                  mmio_complex_write32(ai_sample_counter_write, 0));
  mmio_register32(mmio, base | AI_INTERRUPT_TIMING,
                  mmio_direct_read32(&ai->interrupt_timing, 0xFFFFFFFF),
                  mmio_complex_write32(ai_interrupt_timing_write, 0));
}
