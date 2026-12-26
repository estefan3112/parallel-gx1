/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_SOFTWARE_SWVERTEX_H
#define VIDEOBACKENDS_SOFTWARE_SWVERTEX_H

#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "Common/Matrix.h"

/* The order of an EFB color's bytes */
enum
{
   SW_ALPHA,
   SW_BLUE,
   SW_GREEN,
   SW_RED
};

/* A vertex as the vertex loaders have it */
struct sw_input_vertex
{
   u8 pos_mtx;
   u8 tex_mtx[8];
   common_vec3_t position;
   common_vec3_t normal[3];
   u8 color[2][4]; /* SW_ALPHA and so on */
   common_vec2_t tex_coords[8];
};

/* And as XF has made it */
struct sw_vertex
{
   common_vec3_t view_position;
   common_vec4_t projected;
   common_vec3_t screen;
   common_vec3_t normal[3];
   u8 color[2][4]; /* red first, as the TEV's swap tables take them */
   common_vec3_t tex_coords[8];
};

/* Of two, the way std::min and std::max have it: the first where either is no number */
static INLINE float sw_min_f(float a, float b)
{
   return b < a ? b : a;
}

static INLINE float sw_max_f(float a, float b)
{
   return a < b ? b : a;
}

static INLINE float sw_clamp_f(float value, float low, float high)
{
   return value < low ? low : (high < value ? high : value);
}

static INLINE s32 sw_clamp_s32(s32 value, s32 low, s32 high)
{
   return value < low ? low : (high < value ? high : value);
}

#endif
