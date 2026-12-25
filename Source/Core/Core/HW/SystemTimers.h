/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_SYSTEM_TIMERS_H
#define CORE_HW_SYSTEM_TIMERS_H

#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

struct ct_event_type;

/* GameCube                   MHz
 * flipper <-> ARAM bus:      81 (DSP)
 * gekko <-> flipper bus:     162
 * flipper <-> 1T-SRAM bus:   324
 * gekko:                     486
 *
 * Wii, some of it guessed    MHz
 * hollywood <-> GDDR3 bus:   ???
 * broadway <-> hollywood:    243
 * hollywood <-> 1T-SRAM bus: 486
 * broadway:                  729 */

/* CPU clock cycles to one of the time base and the decrementer, which run at 1/4 of the bus clock,
 * itself 1/3 of the CPU's */
#define ST_TIMER_RATIO 12

/* Time base ticks, as the CPU clock ticks CoreTiming counts in */
#define ST_TB_TICKS(tb_ticks) ((u64)(tb_ticks) * ST_TIMER_RATIO)

/* The CPU's clock, and the events on CoreTiming that keep the decrementer, video, audio, DSP,
 * IOS and the patch engine going. A plain struct and functions on it, as everything here is
 * to be. */

typedef enum st_mode
{
  ST_MODE_GC,
  ST_MODE_WII
} st_mode_t;

typedef struct system_timers
{
  core_system_t* system;
  /* the CPU's: its DEC, and EXCEPTION_* */
  u32* decrementer;
  u32* exceptions;

  u32 cpu_core_clock;

  /* completely arbitrary: raise it for lower latency */
  int ipc_hle_period;

  /* The RTC: the local time, in seconds since 1970, at rtc_ticks, from which it runs on
   * emulated time. The date at boot, or the custom RTC's, is the one reading of the host's
   * calendar. */
  s64 rtc_time;
  u64 rtc_ticks;
  /* local time less UTC, at boot */
  s64 rtc_utc_offset;

  struct ct_event_type* event_type_decrementer;
  /* the VI event, which VideoInterface moves to the next half-line with work */
  struct ct_event_type* event_type_vi;
  struct ct_event_type* event_type_audio_dma;
  struct ct_event_type* event_type_dsp;
  struct ct_event_type* event_type_ipc_hle;
  struct ct_event_type* event_type_gpu_sleeper;
  /* the patch engine's: every field */
  struct ct_event_type* event_type_patch_engine;
} system_timers_t;

/* Made with the system */
void st_construct(system_timers_t* st, core_system_t* system, u32* decrementer,
                  u32* exceptions);

/* Split from st_init: VideoInterface's init needs the clock, and st_init VideoInterface */
void st_pre_init(system_timers_t* st);
void st_init(system_timers_t* st);
void st_shutdown(system_timers_t* st);
void st_change_ppc_clock(system_timers_t* st, st_mode_t mode);

static INLINE u32 st_ticks_per_second(const system_timers_t* st)
{
  return st->cpu_core_clock;
}

/* The decrementer and the time base written, and read */
void st_decrementer_set(system_timers_t* st);
u32 st_fake_decrementer(const system_timers_t* st);
void st_time_base_set(system_timers_t* st);
u64 st_fake_time_base(const system_timers_t* st);

/* The RTC now: the local time in seconds since 1970, as emulated time has run it */
s64 st_rtc_time(const system_timers_t* st);
/* The same in UTC, in milliseconds */
s64 st_rtc_utc_ms(const system_timers_t* st);

RETRO_END_DECLS

#endif
