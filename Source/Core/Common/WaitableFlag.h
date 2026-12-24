/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_WAITABLE_FLAG_H
#define COMMON_WAITABLE_FLAG_H

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_inline.h>
#include <rthreads/retro_eventcount.h>

/* A flag other threads can wait to see at a given value. Setting it is
 * one atomic exchange, plus a wake only when the value changed; waiters
 * park on an eventcount. */
typedef struct common_waitable_flag
{
   retro_atomic_int_t flag;
   retro_eventcount_t changed;
} common_waitable_flag_t;

static INLINE void common_waitable_flag_init(common_waitable_flag_t *flag)
{
   retro_atomic_int_init(&flag->flag, 0);
   retro_eventcount_init(&flag->changed);
}

static INLINE void common_waitable_flag_free(common_waitable_flag_t *flag)
{
   retro_eventcount_free(&flag->changed);
}

static INLINE void common_waitable_flag_set(common_waitable_flag_t *flag, bool value)
{
   if (retro_atomic_exchange_int(&flag->flag, value ? 1 : 0) != (value ? 1 : 0))
      retro_eventcount_notify(&flag->changed);
}

static INLINE bool common_waitable_flag_is(common_waitable_flag_t *flag, bool value)
{
   return (retro_atomic_load_acquire_int(&flag->flag) != 0) == value;
}

/* Until it reads value */
static INLINE void common_waitable_flag_wait(common_waitable_flag_t *flag, bool value)
{
   for (;;)
   {
      int key;
      if (common_waitable_flag_is(flag, value))
         return;
      key = retro_eventcount_prepare_wait(&flag->changed);
      if (common_waitable_flag_is(flag, value))
      {
         retro_eventcount_cancel_wait(&flag->changed);
         return;
      }
      retro_eventcount_commit_wait(&flag->changed, key);
   }
}

#endif
