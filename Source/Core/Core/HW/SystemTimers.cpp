// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// This file controls all system timers

/* (shuffle2) I don't know who wrote this, but take it with salt. For starters, "time" is
contextual...
"Time" is measured in frames, not time: These update frequencies are determined by the passage
of frames. So if a game runs slow, on a slow computer for example, these updates will occur
less frequently. This makes sense because almost all console games are controlled by frames
rather than time, so if a game can't keep up with the normal framerate all animations and
actions slows down and the game runs to slow. This is different from PC games that are
often controlled by time instead and may not have maximum framerates.

However, I'm not sure if the Bluetooth communication for the Wii Remote is entirely frame
dependent, the timing problems with the ack command in Zelda - TP may be related to
time rather than frames? For now the IPC_HLE_PERIOD is frame dependent, but because of
different conditions on the way to PluginWiimote::Wiimote_Update() the updates may actually
be time related after all, or not?

I'm not sure about this but the text below seems to assume that 60 fps means that the game
runs in the normal intended speed. In that case an update time of [GetTicksPerSecond() / 60]
would mean one update per frame and [GetTicksPerSecond() / 250] would mean four updates per
frame.


IPC_HLE_PERIOD: For the Wii Remote this is the call schedule:
  IPC_HLE_UpdateCallback() // In this file

    // This function seems to call all devices' Update() function four times per frame
    IOS::HLE::Update()

      // If the AclFrameQue is empty this will call Wiimote_Update() and make it send
      the current input status to the game. I'm not sure if this occurs approximately
      once every frame or if the frequency is not exactly tied to rendered frames
      IOS::HLE::BluetoothEmuDevice::Update()
      PluginWiimote::Wiimote_Update()

      // This is also a device updated by IOS::HLE::Update() but it doesn't
      seem to ultimately call PluginWiimote::Wiimote_Update(). However it can be called
      by the /dev/usb/oh1 device if the AclFrameQue is empty.
      IOS::HLE::WiimoteDevice::Update()
*/

#include "Core/HW/SystemTimers.h"

#include "AudioCommon/FieldAudio.h"
#include "Common/CommonTypes.h"
#include "Common/Timer.h"
#include "Core/Config/MainSettings.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/DSPEmulator.h"
#include "Core/HW/AudioInterface.h"
#include "Core/HW/DSP.h"
#include "Core/HW/EXI/EXI_DeviceIPL.h"
#include "Core/HW/VideoInterface.h"
#include "Core/IOS/IosKernel.h"
#include "Core/PatchEngine.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"
#include "VideoCommon/Fifo.h"

// DSP/CPU timeslicing.
static void st_dsp_callback(Core::System& system, u64 userdata, s64 cycles_late)
{
  // splits up the cycle budget in case lle is used
  // for hle, just gives all of the slice to hle
  dsp_interface_t* const dsp = &system.GetDSP();
  dspi_update_dsp_slice(dsp, (int)(dsp_emu_update_rate(dsp->dsp_emulator) - cycles_late));
  ct_schedule_event(&system.GetCoreTiming(), dsp_emu_update_rate(dsp->dsp_emulator) - cycles_late,
                    system.GetSystemTimers().event_type_dsp, 0, CT_FROM_CPU);
}

static int st_audio_dma_period(u32 cpu_core_clock, u32 aid_sample_rate_divisor)
{
  // System internal sample rate is fixed at 32KHz * 4 (16bit Stereo) / 32 bytes DMA
  return (u64)cpu_core_clock * aid_sample_rate_divisor / (FIELD_AUDIO_RATE_DIVIDEND * 4 / 32);
}

static void st_audio_dma_callback(Core::System& system, u64 userdata, s64 cycles_late)
{
  system_timers_t* const st = &system.GetSystemTimers();
  int callback_period;
  dspi_update_audio_dma(&system.GetDSP());  // Push audio to speakers.
  callback_period = st_audio_dma_period(st->cpu_core_clock,
                                        ai_aid_sample_rate_divisor(&system.GetAudioInterface()));
  ct_schedule_event(&system.GetCoreTiming(), callback_period - cycles_late,
                    st->event_type_audio_dma, 0, CT_FROM_CPU);
}

static void st_ipc_hle_update_callback(Core::System& system, u64 userdata, s64 cycles_late)
{
  if (system.IsWii())
  {
    system_timers_t* const st = &system.GetSystemTimers();
    ios_kernel_update_devices(system.GetIOS());
    ct_schedule_event(&system.GetCoreTiming(), st->ipc_hle_period - cycles_late,
                      st->event_type_ipc_hle, 0, CT_FROM_CPU);
  }
}

/* The GPU loop parks whenever it is idle, so nothing has to let it any
 * more: kept, doing nothing and never scheduled again, for the savestates
 * that have it queued. */
static void st_gpu_sleep_callback(Core::System& system, u64 userdata, s64 cycles_late)
{
}

static void st_vi_callback(Core::System& system, u64 userdata, s64 cycles_late)
{
  // VideoInterface runs the half-lines up to the event's time and schedules the next with work.
  vi_on_event(&system.GetVideoInterface(), ct_ticks(&system.GetCoreTiming()) - cycles_late);
}

static void st_decrementer_callback(Core::System& system, u64 userdata, s64 cycles_late)
{
  PowerPC::PowerPCState& ppc_state = system.GetPPCState();
  ppc_state.spr[SPR_DEC] = 0xFFFFFFFF;
  ppc_state.Exceptions |= EXCEPTION_DECREMENTER;
}

static void st_patch_engine_callback(Core::System& system, u64 userdata, s64 cycles_late)
{
  // We have 2 periods, a 1000 cycle error period and the VI period.
  // We have to carefully combine these together so that we stay on the VI period without drifting.
  const u32 vi_interval = vi_ticks_per_field(&system.GetVideoInterface());
  s64 cycles_pruned = (userdata + cycles_late) % vi_interval;
  s64 next_schedule = 0;

  // Try to patch mem and run the Action Replay
  if (PatchEngine::ApplyFramePatches(system))
  {
    next_schedule = vi_interval - cycles_pruned;
    cycles_pruned = 0;
  }
  else
  {
    // The patch failed, usually because the CPU is in an inappropriate state (interrupt handler).
    // We'll try again after 1000 cycles.
    next_schedule = 1000;
    cycles_pruned += next_schedule;
  }

  ct_schedule_event(&system.GetCoreTiming(), next_schedule,
                    system.GetSystemTimers().event_type_patch_engine, cycles_pruned, CT_FROM_CPU);
}

void st_construct(system_timers_t* st, Core::System* system)
{
  st->system = system;
  st->cpu_core_clock = 486000000u; /* 486 MHz */
  st->ipc_hle_period = 0;
  st->rtc_time = 0;
  st->rtc_ticks = 0;
  st->rtc_utc_offset = 0;
  st->event_type_decrementer = NULL;
  st->event_type_vi = NULL;
  st->event_type_audio_dma = NULL;
  st->event_type_dsp = NULL;
  st->event_type_ipc_hle = NULL;
  st->event_type_gpu_sleeper = NULL;
  st->event_type_patch_engine = NULL;
}

void st_decrementer_set(system_timers_t* st)
{
  core_timing_t& core_timing = st->system->GetCoreTiming();
  const u32 dec_value = st->system->GetPPCState().spr[SPR_DEC];

  ct_remove_event(&core_timing, st->event_type_decrementer);
  if ((dec_value & 0x80000000) == 0)
  {
    core_timing.fake_dec_start_ticks = ct_ticks(&core_timing);
    core_timing.fake_dec_start_value = dec_value;

    ct_schedule_event(&core_timing, dec_value * ST_TIMER_RATIO, st->event_type_decrementer, 0,
                      CT_FROM_CPU);
  }
}

u32 st_fake_decrementer(const system_timers_t* st)
{
  const core_timing_t& core_timing = st->system->GetCoreTiming();
  return (core_timing.fake_dec_start_value -
          (u32)((ct_ticks(&core_timing) - core_timing.fake_dec_start_ticks) / ST_TIMER_RATIO));
}

void st_time_base_set(system_timers_t* st)
{
  core_timing_t& core_timing = st->system->GetCoreTiming();
  core_timing.globals.fake_TB_start_ticks = ct_ticks(&core_timing);
  core_timing.globals.fake_TB_start_value = ppc_read_full_time_base_value(st->system->GetPowerPC());
}

u64 st_fake_time_base(const system_timers_t* st)
{
  const core_timing_t& core_timing = st->system->GetCoreTiming();
  return core_timing.globals.fake_TB_start_value +
         ((ct_ticks(&core_timing) - core_timing.globals.fake_TB_start_ticks) / ST_TIMER_RATIO);
}

void st_pre_init(system_timers_t* st)
{
  st_change_ppc_clock(st, st->system->IsWii() ? ST_MODE_WII : ST_MODE_GC);
  // the RTC from the custom one or the date at boot, on emulated time from here: before the
  // SRAM is made, which takes it
  common_date_read();
  st->rtc_utc_offset = common_date_local() - common_date_utc();
  st->rtc_time = config_get_bool(&MAIN_CUSTOM_RTC_ENABLE) ?
                     static_cast<s64>(config_get_uint(&MAIN_CUSTOM_RTC_VALUE)) :
                     common_date_local();
  st->rtc_ticks = ct_ticks(&st->system->GetCoreTiming());
}

s64 st_rtc_time(const system_timers_t* st)
{
  const u64 ticks = ct_ticks(&st->system->GetCoreTiming());
  /* a state from before rtc_ticks runs it back */
  const s64 elapsed = static_cast<s64>(ticks - st->rtc_ticks);
  return st->rtc_time + elapsed / static_cast<s64>(st->cpu_core_clock);
}

s64 st_rtc_utc_ms(const system_timers_t* st)
{
  const u64 ticks = ct_ticks(&st->system->GetCoreTiming());
  const s64 elapsed = static_cast<s64>(ticks - st->rtc_ticks);
  return (st->rtc_time - st->rtc_utc_offset) * 1000 +
         elapsed / static_cast<s64>(st->cpu_core_clock / 1000);
}

void st_change_ppc_clock(system_timers_t* st, st_mode_t mode)
{
  const u32 previous_clock = st->cpu_core_clock;
  /* the RTC counted on the clock it ran at so far */
  if (st->system)
  {
    st->rtc_time = st_rtc_time(st);
    st->rtc_ticks = ct_ticks(&st->system->GetCoreTiming());
  }
  if (mode == ST_MODE_WII)
    st->cpu_core_clock = 729000000u;
  else
    st->cpu_core_clock = 486000000u;
  ct_adjust_event_queue_times(&st->system->GetCoreTiming(), st->cpu_core_clock, previous_clock);
}

void st_init(system_timers_t* st)
{
  Core::System& system = *st->system;
  core_timing_t& core_timing = system.GetCoreTiming();
  video_interface_t* const vi = &system.GetVideoInterface();
  int audio_dma_callback_period;

  if (system.IsWii())
  {
    // AyuanX: TO BE TWEAKED
    // Now the 1500 is a pure assumption
    // We need to figure out the real frequency though
    const int freq = 1500;
    st->ipc_hle_period = st_ticks_per_second(st) / freq;
  }

  core_timing.globals.fake_TB_start_value = (u64)(st->cpu_core_clock / ST_TIMER_RATIO) *
                                            (u64)ExpansionInterface::CEXIIPL::GetEmulatedTime(
                                                system, ExpansionInterface::CEXIIPL::GC_EPOCH);

  core_timing.globals.fake_TB_start_ticks = ct_ticks(&core_timing);

  core_timing.fake_dec_start_value = 0xFFFFFFFF;
  core_timing.fake_dec_start_ticks = ct_ticks(&core_timing);

  st->event_type_decrementer =
      ct_register_event(&core_timing, "DecCallback", st_decrementer_callback);
  st->event_type_vi = ct_register_event(&core_timing, "VICallback", st_vi_callback);
  st->event_type_dsp = ct_register_event(&core_timing, "DSPCallback", st_dsp_callback);
  st->event_type_audio_dma =
      ct_register_event(&core_timing, "AudioDMACallback", st_audio_dma_callback);
  st->event_type_ipc_hle =
      ct_register_event(&core_timing, "IPC_HLE_UpdateCallback", st_ipc_hle_update_callback);
  st->event_type_gpu_sleeper = ct_register_event(&core_timing, "GPUSleeper", st_gpu_sleep_callback);
  st->event_type_patch_engine =
      ct_register_event(&core_timing, "PatchEngine", st_patch_engine_callback);

  ct_schedule_event(&core_timing, vi_ticks_per_half_line(vi), st->event_type_vi, 0, CT_FROM_CPU);
  ct_schedule_event(&core_timing, 0, st->event_type_dsp, 0, CT_FROM_CPU);

  audio_dma_callback_period = st_audio_dma_period(
      st->cpu_core_clock, ai_aid_sample_rate_divisor(&system.GetAudioInterface()));
  ct_schedule_event(&core_timing, audio_dma_callback_period, st->event_type_audio_dma, 0,
                    CT_FROM_CPU);

  ct_schedule_event(&core_timing, vi_ticks_per_field(vi), st->event_type_patch_engine, 0,
                    CT_FROM_CPU);

  if (system.IsWii())
    ct_schedule_event(&core_timing, st->ipc_hle_period, st->event_type_ipc_hle, 0, CT_FROM_CPU);
}

void st_shutdown(system_timers_t* st)
{
  st->rtc_time = 0;
  st->rtc_ticks = 0;
}
