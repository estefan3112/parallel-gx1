/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DolphinLibretro/GpuThread.h"

#include <stddef.h>

#include <retro_atomic.h>
#include <rthreads/retro_eventcount.h>
#include <rthreads/rthreads.h>

#include "AudioCommon/FieldAudio.h"
#include "Core/SystemC.h"
#include "VideoCommon/Fifo.h"
#include "VideoCommon/Present.h"
#include "VideoCommon/VideoCommon.h"

/* Its loop runs the GPU until the CPU thread ends a field, which it counts, or a request to park
 * or quit interrupts it; idle, it parks with no timeout. */
static sthread_t *s_thread;
static bool s_wanted;

/* Asked of the GPU thread by the frontend's, which wakes it with s_to_gpu while it is parked; what
 * it reports, a field ended or its parking, wakes the frontend's thread with s_from_gpu. */
static bool s_events_ready;
static retro_eventcount_t s_to_gpu;
static retro_eventcount_t s_from_gpu;
static retro_atomic_int_t s_quit;
static retro_atomic_int_t s_park;
static retro_atomic_int_t s_parked;
static retro_atomic_int_t s_fields;
static int s_fields_seen; /* the frontend's thread only */

static fifo_manager_t *gpu_fifo(void)
{
   return core_system_fifo(core_system_instance());
}

/* ---- The GPU thread */

static void report_parked(int parked)
{
   retro_atomic_store_release_int(&s_parked, parked);
   if (parked)
      retro_eventcount_notify(&s_from_gpu);
   else
      /* against libretro_gpu_thread_park: its request is seen here, or this is seen there */
      retro_atomic_thread_fence_seq_cst();
}

static bool is_to_go_on(void)
{
   return !retro_atomic_load_acquire_int(&s_park) || retro_atomic_load_acquire_int(&s_quit);
}

static void wait_parked(void)
{
   while (!is_to_go_on())
   {
      const int key = retro_eventcount_prepare_wait(&s_to_gpu);
      if (is_to_go_on())
         retro_eventcount_cancel_wait(&s_to_gpu);
      else
         retro_eventcount_commit_wait(&s_to_gpu, key);
   }
}

static void gpu_thread(void *data)
{
   fifo_manager_t *const fifo = (fifo_manager_t*)data;
   while (!retro_atomic_load_acquire_int(&s_quit))
   {
      if (retro_atomic_load_acquire_int(&s_park))
      {
         report_parked(1);
         wait_parked();
         report_parked(0);
      }
      else if (fifo_run_gpu_loop(fifo, 0) == FIFO_GPU_LOOP_FIELD)
      {
         retro_atomic_fetch_add_int(&s_fields, 1);
         retro_eventcount_notify(&s_from_gpu);
      }
   }
   report_parked(1);
}

/* ---- The CPU thread: a field's audio is ready, which the frontend's may be waiting past */

static void on_audio_sealed(void)
{
   retro_eventcount_notify(&s_from_gpu);
}

/* ---- The frontend's thread */

void libretro_gpu_thread_set_wanted(bool wanted)
{
   s_wanted = wanted;
}

bool libretro_gpu_thread_wanted(void)
{
   return s_wanted;
}

bool libretro_gpu_thread_running(void)
{
   return s_thread != NULL;
}

static bool make_events(void)
{
   if (s_events_ready)
      return true;
   if (!retro_eventcount_init(&s_to_gpu))
      return false;
   if (!retro_eventcount_init(&s_from_gpu))
   {
      retro_eventcount_free(&s_to_gpu);
      return false;
   }
   s_events_ready = true;
   field_audio_set_sealed_hook(on_audio_sealed);
   return true;
}

void libretro_gpu_thread_ensure(void)
{
   if (s_thread || !s_wanted || !core_system_is_dual_core(core_system_instance())
         || !make_events())
      return;
   retro_atomic_store_release_int(&s_quit, 0);
   retro_atomic_store_release_int(&s_park, 0);
   retro_atomic_store_release_int(&s_parked, 0);
   s_fields_seen           = retro_atomic_load_acquire_int(&s_fields);
   g_frontend_takes_frames = true;
   s_thread                = sthread_create(gpu_thread, gpu_fifo());
   if (!s_thread)
      g_frontend_takes_frames = false;
}

void libretro_gpu_thread_stop(void)
{
   if (!s_thread)
      return;
   retro_atomic_store_release_int(&s_quit, 1);
   retro_eventcount_notify(&s_to_gpu);
   fifo_interrupt_gpu_loop(gpu_fifo());
   sthread_join(s_thread);
   s_thread                = NULL;
   g_frontend_takes_frames = false;
}

/* A field has ended since the last wait, or the thread is going */
static bool has_field_ended(void)
{
   return retro_atomic_load_acquire_int(&s_fields) != s_fields_seen
         || retro_atomic_load_acquire_int(&s_quit);
}

/* That, or there is audio the caller asked to be woken for */
static bool is_wait_over(bool (*audio)(void))
{
   const int16_t *samples;
   unsigned frames;
   return has_field_ended() || (audio && field_audio_take(&samples, &frames));
}

bool libretro_gpu_thread_wait_field(int64_t wedge_us, bool (*audio)(void))
{
   int fields;
   bool ended;

   if (!s_thread)
      return false;
   for (;;)
   {
      if (!is_wait_over(audio))
      {
         const int key = retro_eventcount_prepare_wait(&s_from_gpu);
         if (is_wait_over(audio))
            retro_eventcount_cancel_wait(&s_from_gpu);
         else if (retro_eventcount_commit_wait_timeout(&s_from_gpu, key, wedge_us))
            continue;
         else
            break; /* wedged: the frontend gets a repeat, the field a later run */
      }
      if (has_field_ended())
         break;
      /* The CPU thread has sealed the field's audio and the GPU thread is still drawing it; audio
       * that cannot go now waits for the end of the run */
      if (!audio())
         audio = NULL;
   }
   fields        = retro_atomic_load_acquire_int(&s_fields);
   ended         = fields != s_fields_seen;
   s_fields_seen = fields;
   return ended;
}

void libretro_gpu_thread_park(void)
{
   if (!s_thread)
      return;
   retro_atomic_store_release_int(&s_park, 1);
   /* against the GPU thread's unparking: it sees this request, or this sees it running */
   retro_atomic_thread_fence_seq_cst();
   fifo_interrupt_gpu_loop(gpu_fifo());
   while (!retro_atomic_load_acquire_int(&s_parked))
   {
      const int key = retro_eventcount_prepare_wait(&s_from_gpu);
      if (retro_atomic_load_acquire_int(&s_parked))
         retro_eventcount_cancel_wait(&s_from_gpu);
      else
         retro_eventcount_commit_wait(&s_from_gpu, key);
   }
   /* a field swapped while the frontend's thread has the video state, a savestate's say, is not
    * presented */
   g_frontend_takes_frames = false;
}

void libretro_gpu_thread_unpark(void)
{
   if (!s_thread)
      return;
   g_frontend_takes_frames = true;
   retro_atomic_store_release_int(&s_park, 0);
   retro_eventcount_notify(&s_to_gpu);
}
