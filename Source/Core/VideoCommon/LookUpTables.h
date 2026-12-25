/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The console's narrow channels as 8 bits */
#ifndef VIDEOCOMMON_LOOK_UP_TABLES_H
#define VIDEOCOMMON_LOOK_UP_TABLES_H

#include <retro_inline.h>

#include "Common/CommonTypes.h"

static INLINE u8 Convert3To8(u8 v)
{
   /* Swizzle bits: 00000123 -> 12312312 */
   return (u8)((v << 5) | (v << 2) | (v >> 1));
}

static INLINE u8 Convert4To8(u8 v)
{
   /* Swizzle bits: 00001234 -> 12341234 */
   return (u8)((v << 4) | v);
}

static INLINE u8 Convert5To8(u8 v)
{
   /* Swizzle bits: 00012345 -> 12345123 */
   return (u8)((v << 3) | (v >> 2));
}

static INLINE u8 Convert6To8(u8 v)
{
   /* Swizzle bits: 00123456 -> 12345612 */
   return (u8)((v << 2) | (v >> 4));
}

#endif
