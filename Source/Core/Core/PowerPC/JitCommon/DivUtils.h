/* Copyright 2021 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_JITCOMMON_DIV_UTILS_H
#define CORE_POWERPC_JITCOMMON_DIV_UTILS_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"

RETRO_BEGIN_DECLS

typedef struct signed_magic
{
   s32 multiplier;
   u8 shift;
} signed_magic_t;

/* Calculate the constants required to optimize a signed 32-bit integer division.
 * Taken from The PowerPC Compiler Writer's Guide and LLVM.
 * Divisor must not be -1, 0, 1 or INT_MIN. */
signed_magic_t signed_division_constants(s32 divisor);

typedef struct unsigned_magic
{
   u32 multiplier;
   u8 shift;
   bool fast;
} unsigned_magic_t;

/* Calculate the constants required to optimize an unsigned 32-bit integer
 * division.
 * Divisor must not be 0, 1, or a power of two.
 *
 * Original implementation by calc84maniac.
 * Results are the same as the approach laid out in Hacker's Delight, with an
 * improvement for so-called uncooperative divisors (e.g. 7), as discovered by
 * ridiculousfish.
 *
 * See also:
 * https://ridiculousfish.com/blog/posts/labor-of-division-episode-iii.html
 * https://rubenvannieuwpoort.nl/posts/division-by-constant-unsigned-integers */
unsigned_magic_t unsigned_division_constants(u32 divisor);

RETRO_END_DECLS

#endif
