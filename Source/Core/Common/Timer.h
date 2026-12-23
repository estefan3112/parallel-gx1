/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_TIMER_H
#define COMMON_TIMER_H

#include <stdint.h>

#include <boolean.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A stopwatch in milliseconds of the frontend's time: the frame clock, not the host's */
typedef struct common_timer
{
   uint64_t start_ms;
   uint64_t end_ms;
   bool running;
} common_timer_t;

uint64_t common_timer_now_ms(void);

void common_timer_start(common_timer_t *timer);
void common_timer_stop(common_timer_t *timer);
/* Up to now while running; 0 if never started */
uint64_t common_timer_elapsed_ms(const common_timer_t *timer);

/* The host's calendar, read once a boot (common_date_read) and kept: the date the emulated
 * RTC starts from, and the core's only reading of the host's time. Read when first asked for
 * where no boot has read it yet. */
void common_date_read(void);
/* At the reading: local time and UTC, in seconds since the Unix epoch */
int64_t common_date_local(void);
int64_t common_date_utc(void);

#ifdef __cplusplus
}
#endif

#endif
