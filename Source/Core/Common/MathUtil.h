/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_MATHUTIL_H
#define COMMON_MATHUTIL_H

#include <stdint.h>

#include <boolean.h>
#include <retro_inline.h>

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif

/* A full turn, in radians */
#define COMMON_TAU 6.2831853071795865

/* value held to what the type holds */
static INLINE int16_t common_clamp_s16(int64_t value)
{
   if (value < INT16_MIN)
      return INT16_MIN;
   if (value > INT16_MAX)
      return INT16_MAX;
   return (int16_t)value;
}

/* NaN: undefined */
static INLINE int16_t common_clamp_float_s16(float value)
{
   if (value < (float)INT16_MIN)
      return INT16_MIN;
   if (value >= (float)INT16_MAX)
      return INT16_MAX;
   return (int16_t)value;
}

static INLINE bool common_is_pow2(int64_t value)
{
   return value > 0 && (value & (value - 1)) == 0;
}

/* The power of two value is, or the next one up */
static INLINE uint32_t common_next_pow2(uint32_t value)
{
   value--;
   value |= value >> 1;
   value |= value >> 2;
   value |= value >> 4;
   value |= value >> 8;
   value |= value >> 16;
   return value + 1;
}

/* Rounds down. Of 0: undefined */
static INLINE int common_int_log2(uint64_t value)
{
#if defined(__GNUC__)
   return 63 - __builtin_clzll(value);
#elif defined(_MSC_VER)
   unsigned long bit;
   _BitScanReverse64(&bit, value);
   return (int)bit;
#else
   int bit = 0;
   while (value >>= 1)
      bit++;
   return bit;
#endif
}

#endif
