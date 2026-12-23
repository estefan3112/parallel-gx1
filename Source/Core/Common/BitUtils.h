/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_BITUTILS_H
#define COMMON_BITUTILS_H

#include <stdint.h>

#include <boolean.h>
#include <retro_inline.h>

/* Whether mask is of the form 0b00...0011...11, all zeros and all ones
 * included */
static INLINE bool common_is_low_mask(uint32_t mask)
{
   return (mask & (mask + 1)) == 0;
}

static INLINE void common_set_bit(uint8_t *bits, unsigned bit, bool set)
{
   if (set)
      *bits = (uint8_t)(*bits | (1u << bit));
   else
      *bits = (uint8_t)(*bits & ~(1u << bit));
}

/* An N-bit value made one of N + bits, the new low bits all its lowest:
 * 0b101 to 0b10111. bits is 1 to 16. */
static INLINE uint16_t common_expand_u16(uint16_t value, unsigned bits)
{
   return (uint16_t)((value << bits) | ((value & 1) ? (1u << bits) - 1 : 0));
}

#endif
