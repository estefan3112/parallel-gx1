/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_JITARMCOMMON_BACK_PATCH_H
#define CORE_POWERPC_JITARMCOMMON_BACK_PATCH_H

#include <retro_inline.h>

#include "Common/CommonTypes.h"

/* What a memory access is */
enum
{
   BACKPATCH_FLAG_STORE    = 1 << 0,
   BACKPATCH_FLAG_LOAD     = 1 << 1,
   BACKPATCH_FLAG_SIZE_8   = 1 << 2,
   BACKPATCH_FLAG_SIZE_16  = 1 << 3,
   BACKPATCH_FLAG_SIZE_32  = 1 << 4,
   BACKPATCH_FLAG_SIZE_64  = 1 << 5,
   BACKPATCH_FLAG_FLOAT    = 1 << 6,
   BACKPATCH_FLAG_PAIR     = 1 << 7,
   BACKPATCH_FLAG_REVERSE  = 1 << 8,
   BACKPATCH_FLAG_EXTEND   = 1 << 9,
   BACKPATCH_FLAG_ZERO_256 = 1 << 10
};

/* Its size in bits */
static INLINE u32 backpatch_flag_size(u32 flags)
{
   u32 size = 0;

   if (flags & BACKPATCH_FLAG_SIZE_8)
      size = 8;
   if (flags & BACKPATCH_FLAG_SIZE_16)
      size = 16;
   if (flags & BACKPATCH_FLAG_SIZE_32)
      size = 32;
   if (flags & BACKPATCH_FLAG_SIZE_64)
      size = 64;
   if (flags & BACKPATCH_FLAG_ZERO_256)
      size = 256;

   if (flags & BACKPATCH_FLAG_PAIR)
      size *= 2;

   return size;
}

#endif
