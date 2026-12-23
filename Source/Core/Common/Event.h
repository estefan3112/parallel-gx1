/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_EVENT_H
#define COMMON_EVENT_H

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_inline.h>
#include <rthreads/retro_eventcount.h>

/* A lock-free auto-reset event: the signal is one atomic flag, and a
 * thread that has to sleep parks on an eventcount, so setting it takes
 * no lock and makes no syscall while nobody waits. Waiting on it is for
 * the core's own threads, never retro_run's. */
typedef struct common_event
{
   retro_atomic_int_t flag;
   retro_eventcount_t wake;
} common_event_t;

static INLINE void common_event_init(common_event_t *event)
{
   retro_atomic_int_init(&event->flag, 0);
   retro_eventcount_init(&event->wake);
}

static INLINE void common_event_free(common_event_t *event)
{
   retro_eventcount_free(&event->wake);
}

static INLINE void common_event_set(common_event_t *event)
{
   if (!retro_atomic_exchange_int(&event->flag, 1))
      retro_eventcount_notify(&event->wake);
}

/* The signal, taken: true where there was one */
static INLINE bool common_event_take(common_event_t *event)
{
   return retro_atomic_load_acquire_int(&event->flag)
      && retro_atomic_exchange_int(&event->flag, 0);
}

/* Until it is set, then clear again */
static INLINE void common_event_wait(common_event_t *event)
{
   while (!common_event_take(event))
   {
      const int key = retro_eventcount_prepare_wait(&event->wake);
      if (common_event_take(event))
      {
         retro_eventcount_cancel_wait(&event->wake);
         return;
      }
      retro_eventcount_commit_wait(&event->wake, key);
   }
}

#endif
