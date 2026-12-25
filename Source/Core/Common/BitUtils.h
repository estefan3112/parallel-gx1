/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_BITUTILS_H
#define COMMON_BITUTILS_H

#include <stdint.h>

#include <boolean.h>
#include <retro_inline.h>
#include <compat/intrinsics.h>

/* Bit n of a set of up to 32. The set bits, lowest first:
 *    for (left = set; left != 0; left &= left - 1)
 *       n = compat_ctz(left); */
#define COMMON_BIT(n) (1u << (n))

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

/* The width bits of word from bit start up: for a loop that keeps a register's
 * word at hand, where its bit-fields would each be read from memory */
static INLINE uint32_t common_bits(uint32_t word, unsigned start, unsigned width)
{
   return (word >> start) & ((1u << width) - 1);
}

/* bits with bit n set or clear */
static INLINE uint32_t common_with_bit(uint32_t bits, unsigned n, bool set)
{
   return (bits & ~COMMON_BIT(n)) | ((uint32_t)(set ? 1 : 0) << n);
}

/* The zero bits above the highest one: all of them for 0 */
static INLINE unsigned common_clz32(uint32_t bits)
{
#ifdef _MSC_VER
   unsigned long index;
   return _BitScanReverse(&index, bits) ? 31 - (unsigned)index : 32;
#else
   return bits ? (unsigned)__builtin_clz(bits) : 32;
#endif
}

static INLINE unsigned common_popcount32(uint32_t bits)
{
   bits = bits - ((bits >> 1) & 0x55555555u);
   bits = (bits & 0x33333333u) + ((bits >> 2) & 0x33333333u);
   bits = (bits + (bits >> 4)) & 0x0f0f0f0fu;
   return (bits * 0x01010101u) >> 24;
}

/* An N-bit value made one of N + bits, the new low bits all its lowest:
 * 0b101 to 0b10111. bits is 1 to 16. */
static INLINE uint16_t common_expand_u16(uint16_t value, unsigned bits)
{
   return (uint16_t)((value << bits) | ((value & 1) ? (1u << bits) - 1 : 0));
}

#endif
