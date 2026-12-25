/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_CORE_TIMING_H
#define CORE_CORE_TIMING_H

/* A system to schedule events into the emulated machine's future, in main CPU clock cycles.
 *
 * An event's type is registered first, with its callback; events are then scheduled by the type
 * it gave back. HW/SystemTimers.c has most of the core's use of it.
 *
 * A callback is told how many cycles late it ran, so a regular event schedules itself again,
 * inside its callback, (period - cycles_late) on.
 *
 * A plain struct and functions on it, as everything here is to be. */

#include <boolean.h>
#include <queues/mpsc_stack.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "Common/ObjectPool.h"
#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;

/* The JITs read these directly, by offset */
typedef struct ct_globals
{
  s64 global_timer;
  int slice_length;
  u64 fake_TB_start_value;
  u64 fake_TB_start_ticks;
  float last_OC_factor_inverted;
} ct_globals_t;

/* An event's function: what it needs beyond userdata (which a state saves) it finds through
 * the system. */
#ifdef __cplusplus
typedef void (*ct_callback_t)(core_system_t& system, u64 userdata, s64 cycles_late);
#else
typedef void (*ct_callback_t)(core_system_t* system, u64 userdata, s64 cycles_late);
#endif

/* The name a state saves an event of the type under: unique, and at most this long. */
#define CORE_TIMING_NAME_SIZE 48

typedef struct ct_event_type
{
  ct_callback_t callback;
  char name[CORE_TIMING_NAME_SIZE];
} ct_event_type_t;

/* Sorted by time, then by the order added to the queue. */
typedef struct ct_event
{
  s64 time;
  u64 fifo_order;
  u64 userdata;
  ct_event_type_t* type;
} ct_event_t;

/* Where an event is scheduled from. ANY only where it is called from the CPU thread and at
 * least one other. */
typedef enum ct_from
{
  CT_FROM_CPU,
  CT_FROM_NON_CPU,
  CT_FROM_ANY
} ct_from_t;

/* An event scheduled off the CPU thread, until the CPU thread takes it: its time is from then */
typedef struct ct_thread_safe_event
{
  mpsc_stack_node_t link;
  ct_event_t event;
} ct_thread_safe_event_t;

#define CORE_TIMING_MAX_EVENT_TYPES 128

typedef struct core_timing
{
  ct_globals_t globals;

  core_system_t* system;
  struct power_pc* ppc;
  struct fifo_manager* fifo;
  /* the PPC's, which the slice's time counts down in */
  int* downcount;

  /* the registered types, in place: others keep pointers to them */
  ct_event_type_t event_types[CORE_TIMING_MAX_EVENT_TYPES];
  u32 num_event_types;

  /* STATE_TO_SAVE
   * The queue: a binary min-heap, its room made at init and doubled where it runs out. */
  ct_event_t* event_queue;
  u32 num_events;
  u32 event_capacity;
  u64 event_fifo_id;

  /* events scheduled from other threads, pushed lock-free by any of them and taken all at once
   * by the CPU thread, and their nodes, lock-free from any thread */
  mpsc_stack_t ts_queue;
  object_pool_t* ts_pool;

  float last_oc_factor;

  s64 idled_cycles;
  u32 fake_dec_start_value;
  u64 fake_dec_start_ticks;

  /* in a function that ct_advance called */
  bool is_global_timer_sane;
  /* the event being run, while ct_advance runs them */
  u64 dispatch_time;

  ct_event_type_t* ev_lost;

  size_t registered_config_callback_id;
  float config_oc_factor;
  float config_oc_inv_factor;
  bool config_sync_on_skip_idle;
} core_timing_t;

/* Made with the system; the PPC, its downcount and the FIFO given once the system is whole; gone
 * with it */
void ct_construct(core_timing_t* ct, core_system_t* system);
void ct_attach(core_timing_t* ct, struct power_pc* ppc, int* downcount, struct fifo_manager* fifo);
void ct_destroy(core_timing_t* ct);

/* Timing begins at the boundary of slice -1: a first ct_advance ends it and starts slice 0
 * before the first cycle of code runs. */
void ct_init(core_timing_t* ct);
void ct_shutdown(core_timing_t* ct);

/* The CPU thread only */
static INLINE u64 ct_ticks(const core_timing_t* ct)
{
  u64 ticks = (u64)ct->globals.global_timer;
  if (!ct->is_global_timer_sane)
  {
    const int downcount = (int)(*ct->downcount * ct->globals.last_OC_factor_inverted);
    ticks += ct->globals.slice_length - downcount;
  }
  return ticks;
}

/* The time up to which events have run: the event being run, inside a callback, else the last
 * ct_advance. Lazily counted state (VideoInterface's half-lines) catches up to here, as an event
 * per step would have. */
static INLINE u64 ct_processed_ticks(const core_timing_t* ct)
{
  return ct->is_global_timer_sane ? ct->dispatch_time : (u64)ct->globals.global_timer;
}

void ct_do_state(core_timing_t* ct, struct pointer_wrap* p);

/* The type's name is unique (asserted), and it is registered only during init */
ct_event_type_t* ct_register_event(core_timing_t* ct, const char* name, ct_callback_t callback);

/* userdata may not hold pointers: a state saves and loads it. After the first ct_advance, the
 * slice and the downcount shrink where an event is scheduled sooner than they end (from the CPU
 * thread only); one scheduled from a callback does not change the downcount until ct_advance
 * is done. */
void ct_schedule_event(core_timing_t* ct, s64 cycles_into_future, ct_event_type_t* event_type,
                       u64 userdata, ct_from_t from);

/* Every event of the type queued: by the CPU thread, and with those scheduled off it too */
void ct_remove_event(core_timing_t* ct, ct_event_type_t* event_type);
void ct_remove_all_events(core_timing_t* ct, ct_event_type_t* event_type);

/* At the start of a dispatcher loop, not its end: ends the slice before and begins the next,
 * runs the events due, sets the PPC's downcount and checks its external exceptions. */
void ct_advance(core_timing_t* ct);
/* The events scheduled off the CPU thread into the queue */
void ct_move_events(core_timing_t* ct);

/* As if the CPU ran up to the next event */
void ct_idle(core_timing_t* ct);

void ct_adjust_event_queue_times(core_timing_t* ct, u32 new_ppc_clock, u32 old_ppc_clock);

/* The slice ends within @cycles */
void ct_force_exception_check(core_timing_t* ct, s64 cycles);

static INLINE float ct_overclock(const core_timing_t* ct)
{
  return ct->config_oc_factor;
}

static INLINE bool ct_sync_on_skip_idle(const core_timing_t* ct)
{
  return ct->config_sync_on_skip_idle;
}

/* The JITs' calls: the system's timing */
void ct_global_advance(void);
void ct_global_idle(void);

RETRO_END_DECLS

#endif
