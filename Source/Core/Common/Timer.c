/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/Timer.h"

#include <time.h>

#include "Common/FrameClock.h"

/* Elapsed time is the frontend's: the frame clock, not the host's. */
uint64_t common_timer_now_ms(void)
{
   return frame_clock_time_us() / 1000;
}

void common_timer_start(common_timer_t *timer)
{
   timer->start_ms = common_timer_now_ms();
   timer->end_ms   = 0;
   timer->running  = true;
}

void common_timer_stop(common_timer_t *timer)
{
   timer->end_ms  = common_timer_now_ms();
   timer->running = false;
}

uint64_t common_timer_elapsed_ms(const common_timer_t *timer)
{
   const uint64_t end = timer->running ? common_timer_now_ms() : timer->end_ms;
   /* Can handle up to 1 rollover event (underflow produces correct result)
    * If started never, will return 0 */
   return end - timer->start_ms;
}

static int64_t s_date_local;
static int64_t s_date_utc;
static bool s_date_read;

void common_date_read(void)
{
   time_t sys_time, tz_diff, tz_dst;
   struct tm *gm_time;
   time(&sys_time);
   gm_time = localtime(&sys_time);

   /* Account for DST where needed */
   if (gm_time->tm_isdst == 1)
      tz_dst = 3600;
   else
      tz_dst = 0;

   /* Lazy way to get local time in sec */
   gm_time = gmtime(&sys_time);
   tz_diff = sys_time - mktime(gm_time);

   s_date_utc   = (int64_t)sys_time;
   s_date_local = (int64_t)(sys_time + tz_diff + tz_dst);
   s_date_read  = true;
}

int64_t common_date_local(void)
{
   if (!s_date_read)
      common_date_read();
   return s_date_local;
}

int64_t common_date_utc(void)
{
   if (!s_date_read)
      common_date_read();
   return s_date_utc;
}
