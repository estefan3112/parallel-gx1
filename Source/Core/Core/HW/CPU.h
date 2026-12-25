/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_CPU_H
#define CORE_HW_CPU_H

/* The CPU thread: its run state, stepping, and the jobs other threads queue for it. A plain
 * struct and functions on it, as everything here is to be. */

#include <boolean.h>
#include <queues/mpsc_stack.h>
#include <retro_atomic.h>
#include <retro_common_api.h>
#include <retro_inline.h>
#include <rthreads/retro_eventcount.h>

#include "Core/PowerPC/CPUCoreBase.h"
#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

struct fifo_manager;
struct power_pc;

/* A job for the CPU thread, in storage its owner keeps until the job is taken: no allocation. */
typedef struct cpu_job
{
  mpsc_stack_node_t link; /* first: the drained chain is cast back to jobs */
  void (*run)(void* context);
  void* context;
  /* set once the job ran or was dropped at shutdown, after which the CPU thread no longer
   * touches the job; NULL for none */
  retro_atomic_int_t* done;
} cpu_job_t;

typedef enum cpu_state
{
  /* the JITs test for 0 */
  CPU_STATE_RUNNING = 0,
  /* left the run loop to take the jobs queued for this thread, then running again */
  CPU_STATE_RUN_JOBS = 1,
  CPU_STATE_STEPPING = 2,
  CPU_STATE_POWER_DOWN = 3
} cpu_state_t;

typedef struct cpu_manager
{
  core_system_t* system;
  struct power_pc* ppc;
  struct fifo_manager* fifo;

  /* a cpu_state_t, written by the host threads and the CPU thread with seq_cst stores, read by
   * the JIT through cpu_state_ptr */
  retro_atomic_int_t state;

  /* only one cpu_set_stepping is in progress at a time: it may wait for the CPU thread, and two
   * waiting together would need extra flags to tell their requests apart */
  retro_atomic_int_t stepping_claimed;
  retro_eventcount_t stepping_released;

  /* the CPU thread is inside RunLoop or SingleStep */
  retro_atomic_int_t cpu_thread_active;
  /* wakes the CPU thread: state changed, or a job was queued */
  retro_eventcount_t cpu_wake;
  /* wakes threads waiting for a job they queued */
  retro_eventcount_t jobs_done;
  /* wakes threads waiting for the CPU thread to go idle */
  retro_eventcount_t cpu_idle;

  mpsc_stack_t pending_jobs;

  retro_atomic_int_t cpu_run_state_reached;
} cpu_manager_t;

/* Made with the system, whose parts it uses; gone with it */
void cpu_construct(cpu_manager_t* cpu, core_system_t* system, struct power_pc* ppc,
                   struct fifo_manager* fifo);
void cpu_destroy(cpu_manager_t* cpu);

void cpu_init(cpu_manager_t* cpu, enum cpu_core_kind cpu_core);
void cpu_shutdown(cpu_manager_t* cpu);

/* The CPU thread: runs until powered down */
void cpu_run(cpu_manager_t* cpu);
/* Single core: one frame */
void cpu_run_single_frame(cpu_manager_t* cpu);

/* Powers down, for good: waits for cpu_run to leave the CPU */
void cpu_stop(cpu_manager_t* cpu);

/* Stepping on or off; waits for the CPU thread to stop when called off it */
void cpu_set_stepping(cpu_manager_t* cpu, bool stepping);
/* A breakpoint from an emulated system: stepping, without waiting for the CPU thread, so as not
 * to deadlock; not for the host */
void cpu_break(cpu_manager_t* cpu);

static INLINE cpu_state_t cpu_state(const cpu_manager_t* cpu)
{
  return (cpu_state_t)retro_atomic_load_seq_cst_int(&cpu->state);
}

/* CPU_STATE_POWER_DOWN is not stepping */
static INLINE bool cpu_is_stepping(const cpu_manager_t* cpu)
{
  return cpu_state(cpu) == CPU_STATE_STEPPING;
}

/* The state for the JITs to read, strictly */
static INLINE const cpu_state_t* cpu_state_ptr(const cpu_manager_t* cpu)
{
  return (const cpu_state_t*)(const void*)&cpu->state;
}

/* Any thread: queues a job for the CPU thread, which leaves the run loop for it at the end of
 * the timing slice, or takes it parked or stepping. A job is queued again only once taken. */
void cpu_add_job(cpu_manager_t* cpu, cpu_job_t* job);
/* Until the job given @done has been taken */
void cpu_wait_for_job(cpu_manager_t* cpu, retro_atomic_int_t* done);

static INLINE bool cpu_has_pending_jobs(cpu_manager_t* cpu)
{
  return !mpsc_stack_empty(&cpu->pending_jobs);
}

static INLINE bool cpu_run_state_reached(const cpu_manager_t* cpu)
{
  return retro_atomic_load_acquire_int(&cpu->cpu_run_state_reached) != 0;
}

RETRO_END_DECLS

#endif
