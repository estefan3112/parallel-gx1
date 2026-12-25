/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_VIDEO_COMMON_H
#define VIDEOCOMMON_VIDEO_COMMON_H

#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/BPMemory.h"

RETRO_BEGIN_DECLS

/* These are accurate (disregarding AA modes). */
#define EFB_WIDTH 640u
#define EFB_HEIGHT 528u

/* The maximum depth that is written to the depth buffer should never exceed this value. This is
 * necessary because we use a 2^24 divisor for all our depth values to prevent floating-point
 * round-trip errors. However the console GPU doesn't ever write a value to the depth buffer that
 * exceeds 2^24 - 1. */
#define MAX_EFB_DEPTH (16777215.0f / 16777216.0f)

/* Max XFB width is 720. You can only copy out 640 wide areas of efb to XFB so you need multiple
 * copies to do the full width. The VI can do horizontal scaling (TODO: emulate). */
#define MAX_XFB_WIDTH 720u

/* Although EFB height is 528, 576-line XFB's can be created either with vertical scaling by the
 * EFB copy operation or copying to multiple XFB's that are next to each other in memory (TODO:
 * handle that situation). */
#define MAX_XFB_HEIGHT 576u

static INLINE u32 RGBA8ToRGBA6ToRGBA8(u32 src)
{
   u32 color = src & 0xFCFCFCFC;
   color |= (color >> 6) & 0x03030303;
   return color;
}

static INLINE u32 RGBA8ToRGB565ToRGBA8(u32 src)
{
   u32 color = src & 0xF8FCF8;
   color |= (color >> 5) & 0x070007;
   color |= (color >> 6) & 0x000300;
   color |= 0xFF000000;
   return color;
}

static INLINE u32 Z24ToZ16ToZ24(u32 src)
{
   return (src & 0xFFFF00) | (src >> 16);
}

/* A depth of 24 bits as the EFB's 16 bit formats keep it, which adjust where the bulk of the
 * precision lies: one of the rest is a linear depth buffer with 16 bits of precision */
static INLINE u32 CompressZ16(u32 z24depth, DepthFormat format)
{
   /* ZNEAR/ZMID/ZFAR are custom floating point formats with 2/3/4 bits of exponent. The exponent is
    * simply the number of leading ones that have been removed. The first zero bit is skipped and
    * not stored. The mantissa contains the next 14/13/12 bits. If exponent is at the MAX (3, 7, or
    * 12) then the next bit might still be a one, and can't be skipped, so the mantissa simply
    * contains the next 14/13/12 bits */
   u32 max_ones; /* the hardware only uses values 0 to 12 in the largest exponent */
   u32 exp_bits;
   u32 mantissa_bits;
   u32 ones = 0;
   u32 top;

   switch (format)
   {
      case DEPTH_FORMAT_ZNEAR:
         exp_bits = 2;
         max_ones = 3;
         break;
      case DEPTH_FORMAT_ZMID:
         exp_bits = 3;
         max_ones = 7;
         break;
      case DEPTH_FORMAT_ZFAR:
         exp_bits = 4;
         max_ones = 12;
         break;
      default:
         return z24depth >> 8;
   }

   while (ones < max_ones && ((z24depth >> (23 - ones)) & 1))
      ones++;

   /* Calculate which bits we need to extract from z24depth for our mantissa */
   mantissa_bits = 16 - exp_bits;
   top = 24 - ones;
   if (top < mantissa_bits)
      top = mantissa_bits;
   if (ones < max_ones)
      top--; /* We know the next bit is zero, so we don't need to include it. */

   return (ones << mantissa_bits)
      | ((z24depth >> (top - mantissa_bits)) & ((1u << mantissa_bits) - 1));
}

RETRO_END_DECLS

#endif
