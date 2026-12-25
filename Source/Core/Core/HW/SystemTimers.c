/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* This file controls all system timers */

/* (shuffle2) I don't know who wrote this, but take it with salt. For starters, "time" is
 * contextual...
 * "Time" is measured in frames, not time: These update frequencies are determined by the passage
 * of frames. So if a game runs slow, on a slow computer for example, these updates will occur
 * less frequently. This makes sense because almost all console games are controlled by frames
 * rather than time, so if a game can't keep up with the normal framerate all animations and
 * actions slows down and the game runs to slow. This is different from PC games that are
 * often controlled by time instead and may not have maximum framerates.
 *
 * However, I'm not sure if the Bluetooth communication for the Wii Remote is entirely frame
 * dependent, the timing problems with the ack command in Zelda - TP may be related to
 * time rather than frames? For now the IPC_HLE_PERIOD is frame dependent, but because of
 * different conditions on the way to PluginWiimote::Wiimote_Update() the updates may actually
 * be time related after all, or not?
 *
 * I'm not sure about this but the text below seems to assume that 60 fps means that the game
 * runs in the normal intended speed. In that case an update time of [GetTicksPerSecond() / 60]
 * would mean one update per frame and [GetTicksPerSecond() / 250] would mean four updates per
 * frame.
 *
 *
 * IPC_HLE_PERIOD: For the Wii Remote this is the call schedule:
 *   IPC_HLE_UpdateCallback()  In this file
 *
 *      This function seems to call all devices' Update() function four times per frame
 *     IOS::HLE::Update()
 *
 *        If the AclFrameQue is empty this will call Wiimote_Update() and make it send
 *       the current input status to the game. I'm not sure if this occurs approximately
 *       once every frame or if the frequency is not exactly tied to rendered frames
 *       bluetooth_update (BluetoothEmu.c)
 *       PluginWiimote::Wiimote_Update()
 *
 *        This is also a device updated by IOS::HLE::Update() but it doesn't
 *       seem to ultimately call PluginWiimote::Wiimote_Update(). However it can be called
 *       by the /dev/usb/oh1 device if the AclFrameQue is empty.
 *       wiimote_device_update() */

#include "Core/HW/SystemTimers.h"

#include "AudioCommon/FieldAudio.h"
#include "Common/Timer.h"
#include "Core/Config/MainSettings.h"
#include "Core/CoreTiming.h"
#include "Core/DSPEmulator.h"
#include "Core/HW/AudioInterface.h"
#include "Core/HW/DSP.h"
#include "Core/HW/EXI/EXI_DeviceIPL.h"
#include "Core/HW/VideoInterface.h"
#include "Core/IOS/IosKernel.h"
#include "Core/PatchEngine.h"
#include "Core/PowerPC/PowerPCC.h"

#define ST_CLOCK_GC 486000000u  /* 486 MHz */
#define ST_CLOCK_WII 729000000u /* 729 MHz */

/* How often IOS's devices are updated in a second. AyuanX: TO BE TWEAKED. Now the 1500 is a pure
 * assumption. We need to figure out the real frequency though. */
#define ST_IPC_HLE_FREQUENCY 1500

/* The patch engine tries again after this many cycles */
#define ST_PATCH_RETRY_CYCLES 1000

/* The events */

/* DSP/CPU timeslicing: splits up the cycle budget in case LLE is used, and gives all of the slice
 * to HLE */
static void st_dsp_callback(core_system_t *system, u64 userdata, s64 cycles_late)
{
   dsp_interface_t *const dsp = core_system_dsp(system);
   (void)userdata;
   dspi_update_dsp_slice(dsp, (int)(dsp_emu_update_rate(dsp->dsp_emulator) - cycles_late));
   ct_schedule_event(core_system_timing(system),
         dsp_emu_update_rate(dsp->dsp_emulator) - cycles_late,
         core_system_timers(system)->event_type_dsp, 0, CT_FROM_CPU);
}

static int st_audio_dma_period(const system_timers_t *st)
{
   /* System internal sample rate is fixed at 32KHz * 4 (16bit Stereo) / 32 bytes DMA */
   return (int)((u64)st->cpu_core_clock
         * ai_aid_sample_rate_divisor(core_system_audio_interface(st->system))
         / (FIELD_AUDIO_RATE_DIVIDEND * 4 / 32));
}

static void st_audio_dma_callback(core_system_t *system, u64 userdata, s64 cycles_late)
{
   const system_timers_t *const st = core_system_timers(system);
   (void)userdata;
   dspi_update_audio_dma(core_system_dsp(system)); /* Push audio to speakers. */
   ct_schedule_event(core_system_timing(system), st_audio_dma_period(st) - cycles_late,
         st->event_type_audio_dma, 0, CT_FROM_CPU);
}

static void st_ipc_hle_update_callback(core_system_t *system, u64 userdata, s64 cycles_late)
{
   const system_timers_t *const st = core_system_timers(system);
   (void)userdata;
   if (!core_system_is_wii())
      return;
   ios_kernel_update_devices(core_system_ios(system));
   ct_schedule_event(core_system_timing(system), st->ipc_hle_period - cycles_late,
         st->event_type_ipc_hle, 0, CT_FROM_CPU);
}

/* The GPU loop parks whenever it is idle, so nothing has to let it any more: kept, doing nothing
 * and never scheduled again, for the savestates that have it queued. */
static void st_gpu_sleep_callback(core_system_t *system, u64 userdata, s64 cycles_late)
{
   (void)system;
   (void)userdata;
   (void)cycles_late;
}

/* VideoInterface runs the half-lines up to the event's time and schedules the next with work. */
static void st_vi_callback(core_system_t *system, u64 userdata, s64 cycles_late)
{
   (void)userdata;
   vi_on_event(core_system_video_interface(system),
         ct_ticks(core_system_timing(system)) - cycles_late);
}

static void st_decrementer_callback(core_system_t *system, u64 userdata, s64 cycles_late)
{
   const system_timers_t *const st = core_system_timers(system);
   (void)userdata;
   (void)cycles_late;
   *st->decrementer = 0xFFFFFFFF;
   *st->exceptions |= EXCEPTION_DECREMENTER;
}

/* There are two periods, the one after an error and the VI's. userdata is how far into the VI's it
 * is, to stay on that without drifting. */
static void st_patch_engine_callback(core_system_t *system, u64 userdata, s64 cycles_late)
{
   const u32 field = vi_ticks_per_field(core_system_video_interface(system));
   s64 cycles      = (s64)((userdata + (u64)cycles_late) % field);
   s64 next;

   if (patch_engine_apply_frame_patches(system))
   {
      next   = field - cycles;
      cycles = 0;
   }
   else
   {
      /* usually because the CPU is in an inappropriate state (interrupt handler) */
      next    = ST_PATCH_RETRY_CYCLES;
      cycles += next;
   }
   ct_schedule_event(core_system_timing(system), next,
         core_system_timers(system)->event_type_patch_engine, (u64)cycles, CT_FROM_CPU);
}

/* The decrementer and the time base */

void st_decrementer_set(system_timers_t *st)
{
   core_timing_t *const timing = core_system_timing(st->system);
   const u32 value             = *st->decrementer;

   ct_remove_event(timing, st->event_type_decrementer);
   if (value & 0x80000000)
      return;
   timing->fake_dec_start_ticks = ct_ticks(timing);
   timing->fake_dec_start_value = value;
   ct_schedule_event(timing, (s64)ST_TB_TICKS(value), st->event_type_decrementer, 0,
         CT_FROM_CPU);
}

u32 st_fake_decrementer(const system_timers_t *st)
{
   const core_timing_t *const timing = core_system_timing(st->system);
   return timing->fake_dec_start_value
      - (u32)((ct_ticks(timing) - timing->fake_dec_start_ticks) / ST_TIMER_RATIO);
}

void st_time_base_set(system_timers_t *st)
{
   core_timing_t *const timing         = core_system_timing(st->system);
   timing->globals.fake_TB_start_ticks = ct_ticks(timing);
   timing->globals.fake_TB_start_value
      = ppc_read_full_time_base_value(core_system_ppc(st->system));
}

u64 st_fake_time_base(const system_timers_t *st)
{
   const core_timing_t *const timing = core_system_timing(st->system);
   return timing->globals.fake_TB_start_value
      + (ct_ticks(timing) - timing->globals.fake_TB_start_ticks) / ST_TIMER_RATIO;
}

/* The RTC. A state from before rtc_ticks runs it back. */

static s64 st_rtc_elapsed(const system_timers_t *st)
{
   return (s64)(ct_ticks(core_system_timing(st->system)) - st->rtc_ticks);
}

s64 st_rtc_time(const system_timers_t *st)
{
   return st->rtc_time + st_rtc_elapsed(st) / (s64)st->cpu_core_clock;
}

s64 st_rtc_utc_ms(const system_timers_t *st)
{
   return (st->rtc_time - st->rtc_utc_offset) * 1000
      + st_rtc_elapsed(st) / (s64)(st->cpu_core_clock / 1000);
}

/* Made, set up and gone */

void st_construct(system_timers_t *st, core_system_t *system, u32 *decrementer, u32 *exceptions)
{
   st->system                  = system;
   st->decrementer             = decrementer;
   st->exceptions              = exceptions;
   st->cpu_core_clock          = ST_CLOCK_GC;
   st->ipc_hle_period          = 0;
   st->rtc_time                = 0;
   st->rtc_ticks               = 0;
   st->rtc_utc_offset          = 0;
   st->event_type_decrementer  = NULL;
   st->event_type_vi           = NULL;
   st->event_type_audio_dma    = NULL;
   st->event_type_dsp          = NULL;
   st->event_type_ipc_hle      = NULL;
   st->event_type_gpu_sleeper  = NULL;
   st->event_type_patch_engine = NULL;
}

void st_change_ppc_clock(system_timers_t *st, st_mode_t mode)
{
   core_timing_t *const timing = core_system_timing(st->system);
   const u32 previous          = st->cpu_core_clock;
   /* the RTC counted on the clock it ran at so far */
   st->rtc_time       = st_rtc_time(st);
   st->rtc_ticks      = ct_ticks(timing);
   st->cpu_core_clock = mode == ST_MODE_WII ? ST_CLOCK_WII : ST_CLOCK_GC;
   ct_adjust_event_queue_times(timing, st->cpu_core_clock, previous);
}

void st_pre_init(system_timers_t *st)
{
   st_change_ppc_clock(st, core_system_is_wii() ? ST_MODE_WII : ST_MODE_GC);
   /* the RTC from the custom one or the date at boot, on emulated time from here: before the SRAM
    * is made, which takes it */
   common_date_read();
   st->rtc_utc_offset = common_date_local() - common_date_utc();
   st->rtc_time       = config_get_bool(&MAIN_CUSTOM_RTC_ENABLE)
      ? (s64)config_get_uint(&MAIN_CUSTOM_RTC_VALUE) : common_date_local();
   st->rtc_ticks      = ct_ticks(core_system_timing(st->system));
}

void st_init(system_timers_t *st)
{
   core_timing_t *const timing       = core_system_timing(st->system);
   const video_interface_t *const vi = core_system_video_interface(st->system);

   if (core_system_is_wii())
      st->ipc_hle_period = (int)(st->cpu_core_clock / ST_IPC_HLE_FREQUENCY);

   timing->globals.fake_TB_start_value = (u64)(st->cpu_core_clock / ST_TIMER_RATIO)
      * exi_ipl_emulated_time(st->system, EXI_IPL_GC_EPOCH);
   timing->globals.fake_TB_start_ticks = ct_ticks(timing);
   timing->fake_dec_start_value        = 0xFFFFFFFF;
   timing->fake_dec_start_ticks        = ct_ticks(timing);

   st->event_type_decrementer  = ct_register_event(timing, "DecCallback",
         st_decrementer_callback);
   st->event_type_vi           = ct_register_event(timing, "VICallback", st_vi_callback);
   st->event_type_dsp          = ct_register_event(timing, "DSPCallback", st_dsp_callback);
   st->event_type_audio_dma    = ct_register_event(timing, "AudioDMACallback",
         st_audio_dma_callback);
   st->event_type_ipc_hle      = ct_register_event(timing, "IPC_HLE_UpdateCallback",
         st_ipc_hle_update_callback);
   st->event_type_gpu_sleeper  = ct_register_event(timing, "GPUSleeper", st_gpu_sleep_callback);
   st->event_type_patch_engine = ct_register_event(timing, "PatchEngine",
         st_patch_engine_callback);

   ct_schedule_event(timing, vi_ticks_per_half_line(vi), st->event_type_vi, 0, CT_FROM_CPU);
   ct_schedule_event(timing, 0, st->event_type_dsp, 0, CT_FROM_CPU);
   ct_schedule_event(timing, st_audio_dma_period(st), st->event_type_audio_dma, 0, CT_FROM_CPU);
   ct_schedule_event(timing, vi_ticks_per_field(vi), st->event_type_patch_engine, 0,
         CT_FROM_CPU);
   if (core_system_is_wii())
      ct_schedule_event(timing, st->ipc_hle_period, st->event_type_ipc_hle, 0, CT_FROM_CPU);
}

void st_shutdown(system_timers_t *st)
{
   st->rtc_time  = 0;
   st->rtc_ticks = 0;
}
