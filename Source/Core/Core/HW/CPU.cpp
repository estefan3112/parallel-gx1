// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/CPU.h"


#include "Common/Thread.h"
#include "Common/Timer.h"
#include "Core/CPUThreadConfigCallback.h"
#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/Host.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"
#include "VideoCommon/Fifo.h"
#include "VideoCommon/AsyncRequests.h"

static_assert(sizeof(retro_atomic_int_t) == sizeof(cpu_state_t), "the JITs read the state");

void cpu_construct(cpu_manager_t* cpu, Core::System* system)
{
  cpu->system = system;
  retro_atomic_int_init(&cpu->state, CPU_STATE_POWER_DOWN);
  retro_atomic_int_init(&cpu->stepping_claimed, 0);
  retro_atomic_int_init(&cpu->cpu_thread_active, 0);
  mpsc_stack_init(&cpu->pending_jobs);
  retro_eventcount_init(&cpu->stepping_released);
  retro_eventcount_init(&cpu->cpu_wake);
  retro_eventcount_init(&cpu->jobs_done);
  retro_eventcount_init(&cpu->cpu_idle);
  retro_atomic_int_init(&cpu->cpu_run_state_reached, 0);
}

static void cpu_finish_job(cpu_manager_t* cpu, cpu_job_t* job)
{
  retro_atomic_int_t* const done = job->done;
  if (done)
  {
    retro_atomic_store_release_int(done, 1);
    retro_eventcount_notify(&cpu->jobs_done);
  }
}

static void cpu_drop_pending_jobs(cpu_manager_t* cpu)
{
  mpsc_stack_node_t* node = mpsc_stack_drain(&cpu->pending_jobs);
  while (node)
  {
    cpu_job_t* const job = (cpu_job_t*)node;
    node = node->next;
    cpu_finish_job(cpu, job);
  }
}

void cpu_destroy(cpu_manager_t* cpu)
{
  cpu_drop_pending_jobs(cpu);
  retro_eventcount_free(&cpu->jobs_done);
  retro_eventcount_free(&cpu->cpu_idle);
  retro_eventcount_free(&cpu->cpu_wake);
  retro_eventcount_free(&cpu->stepping_released);
}

void cpu_init(cpu_manager_t* cpu, enum cpu_core_kind cpu_core)
{
  ppc_init(cpu->system->GetPowerPC(), cpu_core);
  retro_atomic_store_release_int(&cpu->state, CPU_STATE_STEPPING);
}

void cpu_shutdown(cpu_manager_t* cpu)
{
  cpu_stop(cpu);
  cpu_drop_pending_jobs(cpu);
  retro_atomic_store_release_int(&cpu->cpu_run_state_reached, 0);
  ppc_shutdown(cpu->system->GetPowerPC());
}

static void cpu_execute_pending_jobs(cpu_manager_t* cpu)
{
  mpsc_stack_node_t* node;

  retro_atomic_cas_int(&cpu->state, CPU_STATE_RUN_JOBS, CPU_STATE_RUNNING);

  node = mpsc_stack_reverse(mpsc_stack_drain(&cpu->pending_jobs));
  while (node)
  {
    cpu_job_t* const job = (cpu_job_t*)node;
    node = node->next;
    job->run(job->context);
    cpu_finish_job(cpu, job);
  }
}

static void cpu_leave_active(cpu_manager_t* cpu)
{
  retro_atomic_fetch_add_seq_cst_int(&cpu->cpu_thread_active, -1);
  retro_eventcount_notify(&cpu->cpu_idle);
}

/* Marks the CPU thread active unless the state it is about to run in was changed or a pause
 * asked for meanwhile; false means it backed off and must look again. */
static bool cpu_try_enter_active(cpu_manager_t* cpu, cpu_state_t expected)
{
  retro_atomic_fetch_add_seq_cst_int(&cpu->cpu_thread_active, 1);
  retro_atomic_thread_fence_seq_cst();
  if (cpu_state(cpu) == expected)
    return true;
  cpu_leave_active(cpu);
  return false;
}

/* Waits for the CPU thread to leave the state it was running in */
static void cpu_wait_for_idle(cpu_manager_t* cpu)
{
  retro_atomic_thread_fence_seq_cst();
  for (;;)
  {
    int key;
    if (!retro_atomic_load_seq_cst_int(&cpu->cpu_thread_active))
      return;
    key = retro_eventcount_prepare_wait(&cpu->cpu_idle);
    if (!retro_atomic_load_seq_cst_int(&cpu->cpu_thread_active))
    {
      retro_eventcount_cancel_wait(&cpu->cpu_idle);
      return;
    }
    retro_eventcount_commit_wait(&cpu->cpu_idle, key);
  }
}

static void cpu_claim_stepping(cpu_manager_t* cpu)
{
  for (;;)
  {
    int key;
    if (retro_atomic_cas_int(&cpu->stepping_claimed, 0, 1))
      return;
    key = retro_eventcount_prepare_wait(&cpu->stepping_released);
    if (!retro_atomic_load_seq_cst_int(&cpu->stepping_claimed))
    {
      retro_eventcount_cancel_wait(&cpu->stepping_released);
      continue;
    }
    retro_eventcount_commit_wait(&cpu->stepping_released, key);
  }
}

static void cpu_release_stepping(cpu_manager_t* cpu)
{
  retro_atomic_store_release_int(&cpu->stepping_claimed, 0);
  retro_eventcount_notify(&cpu->stepping_released);
}

static void cpu_wake_cpu(cpu_manager_t* cpu)
{
  retro_eventcount_notify(&cpu->cpu_wake);
}

void cpu_run(cpu_manager_t* cpu)
{
  Core::System& system = *cpu->system;
  power_pc_t* const power_pc = system.GetPowerPC();

  retro_atomic_store_release_int(&cpu->cpu_run_state_reached, 1);
  fifo_interrupt_gpu_loop(&system.GetFifo());
  while (cpu_state(cpu) != CPU_STATE_POWER_DOWN)
  {
    cpu_execute_pending_jobs(cpu);
    CPUThreadConfigCallback::CheckForConfigChanges();

    switch (cpu_state(cpu))
    {
    case CPU_STATE_RUN_JOBS:
      break;

    case CPU_STATE_RUNNING:
      if (Core::FrameGateOwed())
      {
        Core::FrameGateWait(system, true);
        if (Core::FrameGateOwed())
          break;
      }
      if (!cpu_try_enter_active(cpu, CPU_STATE_RUNNING))
        break;

      ppc_run_loop(power_pc);

      cpu_leave_active(cpu);
      break;

    case CPU_STATE_STEPPING:
      for (;;)
      {
        int key;
        cpu_execute_pending_jobs(cpu);
        CPUThreadConfigCallback::CheckForConfigChanges();
        if (!cpu_is_stepping(cpu))
          break;
        key = retro_eventcount_prepare_wait(&cpu->cpu_wake);
        if (!cpu_is_stepping(cpu) || cpu_has_pending_jobs(cpu))
        {
          retro_eventcount_cancel_wait(&cpu->cpu_wake);
          break;
        }
        retro_eventcount_commit_wait(&cpu->cpu_wake, key);
      }
      break;

    case CPU_STATE_POWER_DOWN:
      break;
    }
  }
}

void cpu_run_single_frame(cpu_manager_t* cpu)
{
  Core::System& system = *cpu->system;

  cpu_execute_pending_jobs(cpu);

  Core::s_frame_step = true;

  Core::SetState(system, Core::State::Running, false, true);

  ppc_run_loop(system.GetPowerPC());

  async_requests_pull();
}

void cpu_stop(cpu_manager_t* cpu)
{
  retro_atomic_exchange_int(&cpu->state, CPU_STATE_POWER_DOWN);
  Core::FrameGateKick();
  cpu_wake_cpu(cpu);
  cpu_wait_for_idle(cpu);

  fifo_emulator_state(&cpu->system->GetFifo(), false);
}

/* @s, unless powered down */
static bool cpu_set_state_checked(cpu_manager_t* cpu, cpu_state_t s)
{
  int cur = retro_atomic_load_seq_cst_int(&cpu->state);
  for (;;)
  {
    if (cur == CPU_STATE_POWER_DOWN)
      return false;
    if (retro_atomic_cas_int(&cpu->state, cur, s))
      break;
    cur = retro_atomic_load_seq_cst_int(&cpu->state);
  }
  return true;
}

void cpu_set_stepping(cpu_manager_t* cpu, bool stepping)
{
  cpu_claim_stepping(cpu);

  if (stepping)
  {
    cpu_set_state_checked(cpu, CPU_STATE_STEPPING);
    Core::FrameGateKick();

    if (!Core::IsCPUThread())
      cpu_wait_for_idle(cpu);

    fifo_emulator_state(&cpu->system->GetFifo(), false);
  }
  else if (cpu_set_state_checked(cpu, CPU_STATE_RUNNING))
  {
    if (!Core::IsCPUThread())
      cpu_wake_cpu(cpu);
    fifo_emulator_state(&cpu->system->GetFifo(), true);
  }

  cpu_release_stepping(cpu);
}

void cpu_break(cpu_manager_t* cpu)
{
  cpu_set_state_checked(cpu, CPU_STATE_STEPPING);
  fifo_emulator_state(&cpu->system->GetFifo(), false);
}

void cpu_add_job(cpu_manager_t* cpu, cpu_job_t* job)
{
  mpsc_stack_push(&cpu->pending_jobs, &job->link);
  /* Out of the run loop at the slice's end, or off the frame gate, for it. In single core the
   * thread runs the CPU only inside its frames, and takes the jobs as the next one starts. */
  if (cpu->system->IsDualCoreMode())
    retro_atomic_cas_int(&cpu->state, CPU_STATE_RUNNING, CPU_STATE_RUN_JOBS);
  Core::FrameGateKick();
  cpu_wake_cpu(cpu);
}

void cpu_wait_for_job(cpu_manager_t* cpu, retro_atomic_int_t* done)
{
  for (;;)
  {
    int key;
    if (retro_atomic_load_acquire_int(done))
      return;
    key = retro_eventcount_prepare_wait(&cpu->jobs_done);
    if (retro_atomic_load_acquire_int(done))
    {
      retro_eventcount_cancel_wait(&cpu->jobs_done);
      return;
    }
    retro_eventcount_commit_wait(&cpu->jobs_done, key);
  }
}
