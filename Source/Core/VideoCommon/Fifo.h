/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_FIFO_H
#define VIDEOCOMMON_FIFO_H

/* The FIFO: the GPU's side of the command processor, taking the blocks the CPU put into the
 * FIFO in emulated RAM and running them through the decoder. Dual core, the GPU loop
 * (GpuLoop.c) runs it on the GPU thread, handed work through atomics and eventcounts; single
 * core, or with the deterministic GPU thread or Sync GPU, the CPU thread runs it in slices
 * scheduled on CoreTiming. A plain struct and functions on it, as everything here is to be. */

#include <stddef.h>

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_common_api.h>
#include <retro_inline.h>
#include <rthreads/retro_eventcount.h>

#include "Common/CommonTypes.h"
#include "Core/SystemC.h"
#include "VideoCommon/GpuLoop.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;
struct command_processor;
struct cp_fifo;

struct ct_event_type;
struct core_timing;
struct memory_manager;

#define FIFO_VIDEO_BUFFER_SIZE (2 * 1024 * 1024)
/* The CPU thread signals the GPU loop once this much of the FIFO waits for it, not for each
 * block: a loop that keeps up would run dry after every one, park, and be woken by the next, a
 * system call on the CPU thread each time, hundreds in a field. Less than that is signalled by
 * what waits for the GPU or asks it something (they all signal), and every FIFO_BURST_SLICES-th
 * slice of the CPU's time at the latest. */
#define FIFO_BURST_SIGNAL_AT 0x400
#define FIFO_BURST_SLICES 16

/* What fifo_run_gpu_loop returns */
enum
{
  /* the CPU thread ended the field */
  FIFO_GPU_LOOP_FIELD,
  /* fifo_interrupt_gpu_loop was called */
  FIFO_GPU_LOOP_INTERRUPTED,
  /* nothing at all came for wedge_us: a guard for a wedged CPU thread, never a pace */
  FIFO_GPU_LOOP_WEDGED
};

typedef struct fifo_manager
{
  /* the system's: what this is the GPU's side of, the time, and the RAM the FIFO is in */
  struct command_processor* cp;
  struct core_timing* timing;
  const struct memory_manager* memory;
  /* the system's, taken where fifo_update_deterministic_gpu_thread is called */
  bool is_dual_core;

  gpu_loop_t gpu_loop;
  /* the thread that runs the loop: what one turn has to tell fifo_run_gpu_loop */
  bool gpu_loop_interrupted;
  /* set by fifo_stop_gpu_loop, so that a stop asked for before fifo_run_gpu_loop got going still
   * ends it */
  retro_atomic_int_t stop_gpu_loop_requested;
  /* set by fifo_interrupt_gpu_loop, taken by the run that sees it */
  retro_atomic_int_t gpu_loop_interrupt;

  retro_atomic_int_t emu_running;

  /* most of this is unlikely to be faulted in */
  u8 fifo_aux_data[FIFO_VIDEO_BUFFER_SIZE];
  u8* fifo_aux_write_ptr;
  u8* fifo_aux_read_ptr;

  /* depends on several settings and can change at runtime */
  bool use_deterministic_gpu_thread;

  struct ct_event_type* event_sync_gpu;

  /* STATE_TO_SAVE
   * The read pointer is always the GPU thread's. In normal mode, so is the write pointer, though
   * atomic. With the deterministic GPU thread:
   * - the seen pointer is written by the GPU thread, and points to what it has taken as much
   *   of as it could: short of the read pointer where a partial command stopped it;
   * - the write pointer is written by the CPU thread after it copies from the FIFO, atomic as
   *   the GPU loop polls it;
   * - the pp read pointer is the CPU's preprocessing read pointer. */
  u8* video_buffer;
  u8* video_buffer_read_ptr;
  retro_atomic_ptr_t video_buffer_write_ptr;
  retro_atomic_ptr_t video_buffer_seen_ptr;
  u8* video_buffer_pp_read_ptr;

  retro_atomic_int_t sync_ticks;
  bool syncing_suspended;

  /* the CPU thread: blocks have gone into the FIFO that the GPU loop was not signalled for,
   * and for how many slices */
  bool burst_waits;
  u32 burst_slices;

  /* Sync GPU: the GPU thread lets the CPU thread on that waits for it */
  retro_atomic_int_t sync_wakeup;
  retro_eventcount_t sync_wakeup_wake;

  size_t config_callback_id;
  /* the settings, which any thread changes and both sides read */
  retro_atomic_int_t config_sync_gpu;
  retro_atomic_int_t config_sync_gpu_max_distance;
  retro_atomic_int_t config_sync_gpu_min_distance;
  retro_atomic_int_t config_sync_gpu_overclock; /* a float's bits */
} fifo_manager_t;

/* Made with the system, whose parts it uses, before Init; gone with it */
void fifo_construct(fifo_manager_t* fifo, struct command_processor* cp, struct core_timing* timing,
                    const struct memory_manager* memory);
void fifo_destroy(fifo_manager_t* fifo);

void fifo_init(fifo_manager_t* fifo);
void fifo_shutdown(fifo_manager_t* fifo);
/* The CPU thread */
void fifo_prepare(fifo_manager_t* fifo);
void fifo_do_state(fifo_manager_t* fifo, struct pointer_wrap* p);
/* Sets up the deterministic GPU thread as the GPU determinism mode asks; called while paused */
void fifo_update_deterministic_gpu_thread(fifo_manager_t* fifo, bool is_dual_core);

static INLINE bool fifo_use_deterministic_gpu_thread(const fifo_manager_t* fifo)
{
  return fifo->use_deterministic_gpu_thread;
}

static INLINE bool fifo_use_sync_gpu(const fifo_manager_t* fifo)
{
  return retro_atomic_load_relaxed_int(&fifo->config_sync_gpu) != 0;
}

/* With the deterministic GPU thread, until the GPU is done with what it has */
void fifo_sync_gpu(fifo_manager_t* fifo, bool may_move_read_ptr);
/* Single core, runs the GPU for a slice; dual core, catches up with the GPU thread */
void fifo_sync_gpu_for_register_access(fifo_manager_t* fifo);

void fifo_push_aux_buffer(fifo_manager_t* fifo, const void* ptr, size_t size);
void* fifo_pop_aux_buffer(fifo_manager_t* fifo, size_t size);

void fifo_flush_gpu(fifo_manager_t* fifo);
/* The CPU thread, dual core: until the GPU has taken what is left in the FIFO, or cannot now
 * (reads off, at the breakpoint, an interrupt for the CPU to take first, paused). The GPU loop
 * need not be running yet. */
void fifo_wait_for_gpu_to_take_fifo(fifo_manager_t* fifo);
void fifo_run_gpu(fifo_manager_t* fifo);
/* The CPU thread, a block of the gather pipe gone into the FIFO (FIFO_BURST_SIGNAL_AT) */
void fifo_run_gpu_burst(fifo_manager_t* fifo);

/* The CPU thread, every slice of its time */
static INLINE void fifo_signal_burst(fifo_manager_t* fifo)
{
  if (fifo->burst_waits && ++fifo->burst_slices >= FIFO_BURST_SLICES)
    fifo_run_gpu(fifo);
}

/* Runs the GPU until the CPU thread ends the field, fifo_interrupt_gpu_loop is called, or, with
 * wedge_us not 0, nothing at all comes for that long; the field's remaining work is then the
 * next call's. One of FIFO_GPU_LOOP_*. */
int fifo_run_gpu_loop(fifo_manager_t* fifo, s64 wedge_us);
/* The frontend's thread, before it lets the CPU thread run a field: the run that is to take it
 * is due from here, so that the CPU thread's syncs wait for it, not find it caught up because it
 * has not started yet */
void fifo_arm_gpu_loop(fifo_manager_t* fifo);
/* Any thread: the loop returns soon, its field not ended; kept until a run takes it */
void fifo_interrupt_gpu_loop(fifo_manager_t* fifo);
/* Any thread, the video thread included */
void fifo_exit_gpu_loop(fifo_manager_t* fifo);
void fifo_emulator_state(fifo_manager_t* fifo, bool running);
void fifo_reset_video_buffer(fifo_manager_t* fifo);
/* The CPU thread, at the end of the field */
void fifo_stop_gpu_loop(fifo_manager_t* fifo);

/* Whether the GPU's read pointer is at an enabled breakpoint */
bool fifo_at_breakpoint(const struct cp_fifo* cp_fifo);

RETRO_END_DECLS

#endif
