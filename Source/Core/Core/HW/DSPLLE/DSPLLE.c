/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/DSPLLE/DSPLLE.h"

#include <stdlib.h>

#include <retro_atomic.h>
#include <rthreads/retro_eventcount.h>
#include <rthreads/rthreads.h>

#include "Common/Logging/LogC.h"
#include "Core/DSP/DSPCore.h"

/* An event: set by one thread, waited for and taken by another */
typedef struct dsp_lle_event
{
   retro_atomic_int_t flag;
   retro_eventcount_t wake;
} dsp_lle_event_t;

struct dsp_lle
{
   dsp_emulator_t base; /* first */
   dsp_core_t *core;
   sthread_t *dsp_thread;
   bool is_dsp_on_thread;
   bool request_disable_thread;
   retro_atomic_int_t is_running;
   retro_atomic_int_t cycle_count;
   dsp_lle_event_t dsp_event;
   dsp_lle_event_t ppc_event;
};

static void dsp_lle_event_init(dsp_lle_event_t *ev)
{
   retro_atomic_int_init(&ev->flag, 0);
   retro_eventcount_init(&ev->wake);
}

static void dsp_lle_event_free(dsp_lle_event_t *ev)
{
   retro_eventcount_free(&ev->wake);
}

static void dsp_lle_event_set(dsp_lle_event_t *ev)
{
   if (!retro_atomic_exchange_int(&ev->flag, 1))
      retro_eventcount_notify(&ev->wake);
}

static bool dsp_lle_event_take(dsp_lle_event_t *ev)
{
   return retro_atomic_exchange_int(&ev->flag, 0) != 0;
}

static void dsp_lle_event_wait(dsp_lle_event_t *ev)
{
   while (!dsp_lle_event_take(ev))
   {
      const int key = retro_eventcount_prepare_wait(&ev->wake);
      if (dsp_lle_event_take(ev))
      {
         retro_eventcount_cancel_wait(&ev->wake);
         return;
      }
      retro_eventcount_commit_wait(&ev->wake, key);
   }
}

dsp_lle_t *dsp_lle_new(void)
{
   dsp_lle_t *lle = (dsp_lle_t*)calloc(1, sizeof(*lle));
   if (!lle)
      return NULL;
   lle->core = dsp_core_new();
   if (!lle->core)
   {
      free(lle);
      return NULL;
   }
   lle->base.is_lle = true;
   lle->base.wii    = false;
   retro_atomic_int_init(&lle->is_running, 0);
   retro_atomic_int_init(&lle->cycle_count, 0);
   dsp_lle_event_init(&lle->dsp_event);
   dsp_lle_event_init(&lle->ppc_event);
   return lle;
}

void dsp_lle_delete(dsp_lle_t *lle)
{
   if (!lle)
      return;
   dsp_core_shutdown(lle->core);
   dsp_lle_stop_sound_stream(lle);
   dsp_core_delete(lle->core);
   dsp_lle_event_free(&lle->ppc_event);
   dsp_lle_event_free(&lle->dsp_event);
   free(lle);
}

/* The DSP thread: runs the cycles the CPU thread hands it, then waits for more */
static void dsp_lle_thread(void *data)
{
   dsp_lle_t *lle = (dsp_lle_t*)data;
   sthread_setname("DSP thread");

   while (retro_atomic_load_seq_cst_int(&lle->is_running) != 0)
   {
      const int cycles = retro_atomic_load_acquire_int(&lle->cycle_count);
      if (cycles > 0)
      {
         if (dsp_core_is_jit_created(lle->core))
            dsp_core_run_cycles(lle->core, cycles);
         else
            dsp_core_run_cycles_thread(lle->core, cycles);
         retro_atomic_store_release_int(&lle->cycle_count, 0);
         continue;
      }

      dsp_lle_event_set(&lle->ppc_event);
      dsp_lle_event_wait(&lle->dsp_event);
   }
}

bool dsp_lle_initialize(dsp_lle_t *lle, bool is_wii, bool dsp_thread)
{
   lle->request_disable_thread = false;

   if (!dsp_lle_host_initialize_core(lle->core))
      return false;

   /* needs to be after the core's initialization for the JIT */
   if (!dsp_core_is_jit_created(lle->core))
      dsp_thread = false;

   lle->base.wii         = is_wii;
   lle->is_dsp_on_thread = dsp_thread;

   dsp_core_reset(lle->core);

   if (dsp_thread)
   {
      retro_atomic_exchange_int(&lle->is_running, 1);
      lle->dsp_thread = sthread_create(dsp_lle_thread, lle);
   }

   return true;
}

void dsp_lle_stop_sound_stream(dsp_lle_t *lle)
{
   if (!lle->is_dsp_on_thread)
      return;

   retro_atomic_exchange_int(&lle->is_running, 0);
   dsp_lle_event_set(&lle->ppc_event);
   dsp_lle_event_set(&lle->dsp_event);
   if (lle->dsp_thread)
   {
      sthread_join(lle->dsp_thread);
      lle->dsp_thread = NULL;
   }
}

void dsp_lle_shutdown(dsp_lle_t *lle)
{
   dsp_core_shutdown(lle->core);
}

uint16_t dsp_lle_write_control_register(dsp_lle_t *lle, uint16_t value)
{
   dsp_core_write_control_register(lle->core, value);

   if ((value & 0x0002) != 0) /* CR_EXTERNAL_INT */
   {
      if (lle->is_dsp_on_thread)
      {
         /* External interrupt pending: this is the zelda ucode.
          * Disable the DSP thread because there is no performance gain. */
         lle->request_disable_thread = true;

         dsp_core_set_external_interrupt(lle->core, true);
      }
      else
      {
         dsp_core_check_external_interrupt(lle->core);
         dsp_core_check_exceptions(lle->core);
      }
   }

   return dsp_lle_read_control_register(lle);
}

uint16_t dsp_lle_read_control_register(dsp_lle_t *lle)
{
   return dsp_core_read_control_register(lle->core);
}

uint16_t dsp_lle_read_mailbox_high(dsp_lle_t *lle, bool cpu_mailbox)
{
   return dsp_core_read_mailbox_high(lle->core, cpu_mailbox);
}

uint16_t dsp_lle_read_mailbox_low(dsp_lle_t *lle, bool cpu_mailbox)
{
   return dsp_core_read_mailbox_low(lle->core, cpu_mailbox);
}

void dsp_lle_write_mailbox_high(dsp_lle_t *lle, bool cpu_mailbox, uint16_t value)
{
   if (cpu_mailbox)
   {
      /* the DSP didn't read the previous value */
      if ((dsp_core_peek_mailbox(lle->core, true) & 0x80000000) != 0)
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_DSPLLE, __FILE__, __LINE__,
               "Mailbox isn't empty ... strange");

      dsp_core_write_mailbox_high(lle->core, true, value);
   }
   else
      common_log(COMMON_LOG_LERROR, COMMON_LOG_DSPLLE, __FILE__, __LINE__,
            "CPU can't write to DSP mailbox");
}

void dsp_lle_write_mailbox_low(dsp_lle_t *lle, bool cpu_mailbox, uint16_t value)
{
   if (cpu_mailbox)
      dsp_core_write_mailbox_low(lle->core, true, value);
   else
      common_log(COMMON_LOG_LERROR, COMMON_LOG_DSPLLE, __FILE__, __LINE__,
            "CPU can't write to DSP mailbox");
}

void dsp_lle_update(dsp_lle_t *lle, int cycles)
{
   const int dsp_cycles = cycles / 6;

   if (dsp_cycles <= 0)
      return;

   if (lle->is_dsp_on_thread && lle->request_disable_thread)
   {
      dsp_lle_stop_sound_stream(lle);
      lle->is_dsp_on_thread       = false;
      lle->request_disable_thread = false;
      dsp_lle_host_disable_dsp_thread();
   }

   /* If we're not on a thread, run cycles here. */
   if (!lle->is_dsp_on_thread)
      /* ~1/6th as many cycles as the period PPC-side. */
      dsp_core_run_cycles(lle->core, dsp_cycles);
   else
   {
      /* Wait for DSP thread to complete its cycle. Note: this logic should be thought through. */
      dsp_lle_event_wait(&lle->ppc_event);
      retro_atomic_fetch_add_int(&lle->cycle_count, dsp_cycles);
      dsp_lle_event_set(&lle->dsp_event);
   }
}

dsp_core_t *dsp_lle_core(dsp_lle_t *lle)
{
   return lle->core;
}

int dsp_lle_cycle_count(const dsp_lle_t *lle)
{
   return retro_atomic_load_acquire_int((retro_atomic_int_t*)&lle->cycle_count);
}

void dsp_lle_set_cycle_count(dsp_lle_t *lle, int cycles)
{
   retro_atomic_store_release_int(&lle->cycle_count, cycles);
}
