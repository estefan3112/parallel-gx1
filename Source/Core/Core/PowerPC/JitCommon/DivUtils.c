/* Copyright 2021 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/JitCommon/DivUtils.h"

#include <compat/intrinsics.h>

#include "Common/BitUtils.h"

signed_magic_t signed_division_constants(s32 divisor)
{
   signed_magic_t mag;
   const u32 two31 = 0x80000000u;
   const u32 ad    = divisor < 0 ? 0 - (u32)divisor : (u32)divisor;
   const u32 t     = two31 + (divisor < 0);
   const u32 anc   = t - 1 - t % ad;
   u32 q1          = two31 / anc;
   u32 r1          = two31 - q1 * anc;
   u32 q2          = two31 / ad;
   u32 r2          = two31 - q2 * ad;
   int p           = 31;
   u32 delta;

   do
   {
      p++;

      q1 *= 2;
      r1 *= 2;
      if (r1 >= anc)
      {
         q1++;
         r1 -= anc;
      }

      q2 *= 2;
      r2 *= 2;
      if (r2 >= ad)
      {
         q2++;
         r2 -= ad;
      }
      delta = ad - r2;
   } while (q1 < delta || (q1 == delta && r1 == 0));

   mag.multiplier = (s32)(divisor < 0 ? 0 - (q2 + 1) : q2 + 1);
   mag.shift      = (u8)(p - 32);
   return mag;
}

unsigned_magic_t unsigned_division_constants(u32 divisor)
{
   unsigned_magic_t mag;
   u32 shift              = 31 - common_clz32(divisor);
   u32 multiplier         = (u32)((UINT64_C(0x100000000) << shift) / divisor);
   const u32 max_quotient = multiplier >> shift;

   /* Test for failure in round-up method */
   const u32 round_up =
         (u32)(((u64)(multiplier + 1) * (max_quotient * divisor - 1)) >> (shift + 32));
   const bool fast = round_up == max_quotient - 1;

   if (fast)
   {
      u32 trailing_zeroes;
      multiplier++;

      /* Use smallest magic number and shift amount possible */
      trailing_zeroes = (u32)compat_ctz(multiplier);
      if (trailing_zeroes > shift)
         trailing_zeroes = shift;
      multiplier >>= trailing_zeroes;
      shift -= trailing_zeroes;
   }

   mag.multiplier = multiplier;
   mag.shift      = (u8)shift;
   mag.fast       = fast;
   return mag;
}
