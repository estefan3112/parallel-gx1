/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The rectangle VideoCommon and the video backends pass around: pixels, with
 * the origin in the upper left corner, right and bottom outside of it. */

#ifndef VIDEOCOMMON_GFX_RECT_H
#define VIDEOCOMMON_GFX_RECT_H

#include <stdlib.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

RETRO_BEGIN_DECLS

struct gfx_rect
{
   int left, top, right, bottom;
};

static INLINE struct gfx_rect gfx_rect_make(int left, int top, int right, int bottom)
{
   struct gfx_rect rect;
   rect.left   = left;
   rect.top    = top;
   rect.right  = right;
   rect.bottom = bottom;
   return rect;
}

static INLINE int gfx_rect_width(const struct gfx_rect *rect)
{
   return abs(rect->right - rect->left);
}

static INLINE int gfx_rect_height(const struct gfx_rect *rect)
{
   return abs(rect->bottom - rect->top);
}

static INLINE bool gfx_rect_equal(const struct gfx_rect *a, const struct gfx_rect *b)
{
   return a->left == b->left && a->top == b->top
         && a->right == b->right && a->bottom == b->bottom;
}

static INLINE int gfx_rect_clamp_value(int value, int low, int high)
{
   return value < low ? low : (high < value ? high : value);
}

/* The part of rect from left, top up to right, bottom */
static INLINE void gfx_rect_clamp(struct gfx_rect *rect, int left, int top, int right,
      int bottom)
{
   rect->left   = gfx_rect_clamp_value(rect->left, left, right);
   rect->right  = gfx_rect_clamp_value(rect->right, left, right);
   rect->top    = gfx_rect_clamp_value(rect->top, top, bottom);
   rect->bottom = gfx_rect_clamp_value(rect->bottom, top, bottom);
}

RETRO_END_DECLS

#endif
