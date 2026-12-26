/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_SOFTWARE_TEV_H
#define VIDEOBACKENDS_SOFTWARE_TEV_H

#include <boolean.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"

/* A texture coordinate in s17.7: 24 bits, sign extended */
struct sw_tev_coords
{
   s32 s;
   s32 t;
};

static INLINE s32 sw_tev_coord(s32 value)
{
   return (s32)((u32)value << 8) >> 8;
}

/* How a texture is sampled: the LOD in s28.4 */
struct sw_tev_lod
{
   s32 lod;
   bool linear;
};

/* What the TEV is given for a pixel */
struct sw_tev
{
   s32 position[3];
   u8 color[2][4]; /* red first, for the swap tables */
   struct sw_tev_coords uv[8];
   struct sw_tev_lod indirect_lods[4];
   struct sw_tev_lod texture_lods[16];
};

extern struct sw_tev g_sw_tev;

/* The constant colors are taken from the registers: before a batch */
void sw_tev_set_constants(void);
/* A pixel, into the EFB where it passes the tests */
void sw_tev_draw(void);

#endif
