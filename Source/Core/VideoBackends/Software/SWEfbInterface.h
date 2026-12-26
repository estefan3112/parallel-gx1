/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_SOFTWARE_SWEFBINTERFACE_H
#define VIDEOBACKENDS_SOFTWARE_SWEFBINTERFACE_H

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/VideoCommon.h"

struct gfx_rect;

/* The software renderer's EFB: three bytes each for a pixel's color and its depth. Colors outside
 * of it are SW_ALPHA and so on (SWVertex.h). */

#define SW_EFB_PIXEL 3
#define SW_EFB_STRIDE (EFB_WIDTH * SW_EFB_PIXEL)

/* Whether z passes the test at a pixel, where it is written then */
bool sw_efb_test_depth(u16 x, u16 y, u32 z);
/* A color, which is changed, is blended with a pixel's */
void sw_efb_blend(u16 x, u16 y, u8 *color);

/* A pixel's color or depth as it is kept, with those after it; a copy may read a few rows on past
 * the end */
const u8 *sw_efb_pixels(int x, int y, bool depth);

/* A rectangle as the num_rows rows of an XFB, stride bytes apart, which y_scale makes of it */
void sw_efb_encode_xfb(u8 *out, u32 stride, u32 num_rows, const struct gfx_rect *rect,
      float y_scale, float gamma);

/* One pixel more for a counter (GFX_QUERY_*), which counts in quads */
void sw_count_quad_pixel(u32 type);

#endif
