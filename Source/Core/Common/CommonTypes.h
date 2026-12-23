/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_COMMON_TYPES_H
#define COMMON_COMMON_TYPES_H

/* The names the core has for the types of a fixed size, and its times */

#ifdef __cplusplus
/* std:: names too */
#include <cstdint>
#else
#include <stdint.h>
#endif

#ifdef _WIN32
#include <tchar.h>
#if defined(__MINGW32__)
#include <windows.h>
#endif
#endif

#include <retro_inline.h>

#include "Common/FrameClock.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
typedef int64_t s64;

/* The core's clock: elapsed time as retro_run has paced it (Common/FrameClock.h), never the
 * host's. It stands still while the frontend pauses and advances a frame at a time. A TimePoint
 * is an instant on it and a DT a span of it, both in microseconds. */
typedef s64 TimePoint;
typedef s64 DT;

#define DT_FROM_MS(ms) ((DT)(ms) * 1000)
#define DT_FROM_SECONDS(seconds) ((DT)(seconds) * 1000000)
#define DT_TO_MS(dt) ((dt) / 1000)
#define DT_TO_SECONDS(dt) ((double)(dt) / 1000000.0)

static INLINE TimePoint core_clock_now(void)
{
   return (TimePoint)frame_clock_time_us();
}

/* Has the compiler check a printf format (argument f) against the arguments from a on. MinGW
 * names the printf its headers picked. */
#if defined(__MINGW32__)
#define DOLPHIN_PRINTF_ATTR(f, a) __attribute__((format(__MINGW_PRINTF_FORMAT, f, a)))
#elif defined(__GNUC__)
#define DOLPHIN_PRINTF_ATTR(f, a) __attribute__((format(printf, f, a)))
#else
#define DOLPHIN_PRINTF_ATTR(f, a)
#endif

#endif
