/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/BPFunctions.h"

#include <math.h>

#include "Common/Logging/LogC.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/VertexShaderManager.h"
#include "VideoCommon/VideoBackendKind.h"
#include "VideoCommon/VideoCommon.h"
#include "VideoCommon/VideoConfigC.h"
#include "VideoCommon/XFMemory.h"

/* Where a run of the scissor's coordinates ends up in the EFB, half-open */
struct scissor_range
{
   int offset;
   int start;
   int end;
};

/* The registers' ranges, and the viewport they are judged by */
struct scissor_setup
{
   struct scissor_range x[9];
   struct scissor_range y[9];
   u32                  num_x;
   u32                  num_y;
   struct gfx_rect      viewport;
};

static u32 scissor_ranges(struct scissor_range *ranges, int start, int end, int offset,
      int efb_size)
{
   u32 count = 0;
   int extra;
   for (extra = -4096; extra <= 4096; extra += 1024)
   {
      struct scissor_range *range = &ranges[count];
      range->offset = offset + extra;
      range->start = gfx_rect_clamp_value(start - range->offset, 0, efb_size);
      range->end = gfx_rect_clamp_value(end - range->offset + 1, 0, efb_size);
      if (range->start < range->end)
         count++;
   }
   return count;
}

static void scissor_setup(struct scissor_setup *setup)
{
   const XFViewport *viewport = &xfmem.viewport;
   const float x0 = viewport->xOrig - viewport->wd;
   const float x1 = viewport->xOrig + viewport->wd;
   const float y0 = viewport->yOrig - viewport->ht;
   const float y1 = viewport->yOrig + viewport->ht;
   /* Range is [left, right] and [top, bottom] (closed intervals) */
   const int left = bpmem.scissorTL.x;
   const int right = bpmem.scissorBR.x;
   const int top = bpmem.scissorTL.y;
   const int bottom = bpmem.scissorBR.y;

   setup->viewport.left = (int)(x1 < x0 ? x1 : x0);
   setup->viewport.right = (int)(x1 < x0 ? x0 : x1);
   setup->viewport.top = (int)(y1 < y0 ? y1 : y0);
   setup->viewport.bottom = (int)(y1 < y0 ? y0 : y1);

   /* When left > right or top > bottom, nothing renders (even with wrapping from the offsets) */
   setup->num_x = 0;
   setup->num_y = 0;
   if (left > right || top > bottom)
      return;

   /* Note that both the offsets and the coordinates have 342 added to them internally by GX
    * functions (for the offsets, this is before they are divided by 2/right shifted). This code
    * could undo both sets of offsets, but it doesn't need to since they cancel out when
    * subtracting (and those offsets actually matter for the left > right and top > bottom
    * checks). */
   setup->num_x = scissor_ranges(setup->x, left, right, bpmem.scissorOffset.x << 1, EFB_WIDTH);
   setup->num_y = scissor_ranges(setup->y, top, bottom, bpmem.scissorOffset.y << 1, EFB_HEIGHT);
}

/* The rectangle of one range across and one down */
static struct bp_scissor_rect scissor_rect(const struct scissor_range *x,
      const struct scissor_range *y)
{
   struct bp_scissor_rect out;
   out.rect = gfx_rect_make(x->start, y->start, x->end, y->end);
   out.x_off = x->offset;
   out.y_off = y->offset;
   return out;
}

/* How much of the viewport is in a rectangle */
static int viewport_area(const struct bp_scissor_rect *scissor, const struct gfx_rect *viewport)
{
   const struct gfx_rect *rect = &scissor->rect;
   const int x0 = gfx_rect_clamp_value(rect->left + scissor->x_off, viewport->left,
         viewport->right);
   const int x1 = gfx_rect_clamp_value(rect->right + scissor->x_off, viewport->left,
         viewport->right);
   const int y0 = gfx_rect_clamp_value(rect->top + scissor->y_off, viewport->top,
         viewport->bottom);
   const int y1 = gfx_rect_clamp_value(rect->bottom + scissor->y_off, viewport->top,
         viewport->bottom);
   return (x1 - x0) * (y1 - y0);
}

/* Compare so that the best rectangle is the one that is drawn last.
 * The exact iteration order on hardware hasn't been tested, but silly things can happen where a
 * polygon can intersect with itself; this only applies outside of the viewport region (in areas
 * that would normally be affected by clipping). No game is known to care about this. */
static bool scissor_is_worse(const struct bp_scissor_rect *a, const struct bp_scissor_rect *b,
      const struct gfx_rect *viewport)
{
   /* First, penalize any rect that is not in the viewport */
   const int area_a = viewport_area(a, viewport);
   const int area_b = viewport_area(b, viewport);
   if (area_a != area_b)
      return area_a < area_b;
   /* Now compare on total areas, without regard for the viewport */
   return gfx_rect_width(&a->rect) * gfx_rect_height(&a->rect)
      < gfx_rect_width(&b->rect) * gfx_rect_height(&b->rect);
}

u32 bp_scissor_rects(struct bp_scissor_rect rects[BP_MAX_SCISSORS])
{
   struct scissor_setup setup;
   u32 count = 0;
   u32 x, y, i;

   scissor_setup(&setup);
   for (x = 0; x < setup.num_x; x++)
   {
      for (y = 0; y < setup.num_y; y++)
      {
         /* worst first, best last */
         const struct bp_scissor_rect rect = scissor_rect(&setup.x[x], &setup.y[y]);
         for (i = count++; i > 0 && scissor_is_worse(&rect, &rects[i - 1], &setup.viewport); i--)
            rects[i] = rects[i - 1];
         rects[i] = rect;
      }
   }
   return count;
}

/* The last of them alone */
static struct bp_scissor_rect best_scissor(void)
{
   struct scissor_setup setup;
   struct bp_scissor_rect best;
   u32 x, y;

   scissor_setup(&setup);
   /* With no rectangles, a bogus one that's out of bounds: a backend cannot be given none */
   if (!setup.num_x || !setup.num_y)
   {
      best.rect = gfx_rect_make(1000, 1000, 1001, 1001);
      best.x_off = 0;
      best.y_off = 0;
      return best;
   }

   best = scissor_rect(&setup.x[0], &setup.y[0]);
   for (x = 0; x < setup.num_x; x++)
   {
      for (y = 0; y < setup.num_y; y++)
      {
         const struct bp_scissor_rect rect = scissor_rect(&setup.x[x], &setup.y[y]);
         if (!scissor_is_worse(&rect, &best, &setup.viewport))
            best = rect;
      }
   }
   return best;
}

static float clamp_depth(float depth)
{
   if (depth < 0.0f)
      return 0.0f;
   return depth > MAX_EFB_DEPTH ? MAX_EFB_DEPTH : depth;
}

void bp_set_scissor_and_viewport(void)
{
   const XFViewport *viewport = &xfmem.viewport;
   const struct bp_scissor_rect native = best_scissor();
   const struct gfx_rect scaled = fbm_scale_rect(&native.rect);
   const u32 framebuffer_height = g_gfx->framebuffer->height;
   struct gfx_viewport_scissor out;
   float x = (viewport->xOrig - native.x_off) - viewport->wd;
   float y = (viewport->yOrig - native.y_off) + viewport->ht;
   float width = 2.0f * viewport->wd;
   float height = -2.0f * viewport->ht;
   float min_depth = (viewport->farZ - viewport->zRange) / 16777216.0f;
   float max_depth = viewport->farZ / 16777216.0f;

   if (video_config_vertex_rounding(&g_ActiveConfig))
   {
      /* Round the viewport to match full 1x IR pixels as well. This eliminates a line some games
       * show at 3x IR and higher. */
      x = roundf(x);
      y = roundf(y);
      width = roundf(width);
      height = roundf(height);
   }

   x = fbm_scale_xf(x);
   y = fbm_scale_yf(y);
   width = fbm_scale_xf(width);
   height = fbm_scale_yf(height);
   if (width < 0.0f)
   {
      x += width;
      width = -width;
   }
   if (height < 0.0f)
   {
      y += height;
      height = -height;
   }

   if (!g_backend_info.bSupportsDepthClamp)
   {
      /* There's no way to support oversized depth ranges in this situation. Let's just clamp the
       * range to the maximum value supported by the console GPU and hope for the best. */
      min_depth = clamp_depth(min_depth);
      max_depth = clamp_depth(max_depth);
   }

   if (vsm_use_vertex_depth_range())
   {
      /* We need to ensure depth values are clamped the maximum value supported by the console GPU.
       * Taking into account whether the depth range is inverted or not. */
      const bool inverted =
         viewport->zRange < 0.0f && g_backend_info.bSupportsReversedDepthRange;
      min_depth = inverted ? MAX_EFB_DEPTH : 0.0f;
      max_depth = inverted ? 0.0f : MAX_EFB_DEPTH;
   }

   /* Set the reversed depth range where there is one. Else we use an inverted depth range here to
    * apply the Reverse Z trick, which makes sure we match the precision provided by the 1:0
    * clipping depth range on the hardware. */
   if (g_backend_info.bSupportsReversedDepthRange)
   {
      out.near_depth = max_depth;
      out.far_depth = min_depth;
   }
   else
   {
      out.near_depth = 1.0f - max_depth;
      out.far_depth = 1.0f - min_depth;
   }

   /* Lower-left flip. */
   if (g_backend_info.bUsesLowerLeftOrigin)
      y = (float)framebuffer_height - y - height;

   out.scissor = gfx_framebuffer_rect_native(&scaled, framebuffer_height);
   out.x = x;
   out.y = y;
   out.width = width;
   out.height = height;
   gfx_set_scissor_rect(&out.scissor);
   gfx_set_viewport(x, y, width, height, out.near_depth, out.far_depth);
   g_gfx->viewport = out;
}

/* There's numerous possible formats for the pixel data in the EFB. However, in the HW accelerated
 * backends we're always using RGBA8 for the EFB format, which causes some problems:
 * - We're using an alpha channel although the game doesn't
 * - If the actual EFB format is RGBA6_Z24 or R5G6B5_Z16, we are using more bits per channel than
 *   the native HW
 *
 * To properly emulate the above points, we're doing the following:
 * (1)
 *   - disable alpha channel writing of any kind of rendering if the actual EFB format doesn't use
 *     an alpha channel
 *   - NOTE: Always make sure that the EFB has been cleared to an alpha value of 0xFF in this case!
 *   - Same for color channels, these need to be cleared to 0x00 though.
 * (2)
 *   - convert the RGBA8 color to RGBA6/RGB8/RGB565 and convert it to RGBA8 again
 *   - convert the Z24 depth value to Z16 and back to Z24 */
bool bp_clear_screen(const struct gfx_rect *rect, bool color_enable, bool alpha_enable,
      bool z_enable, PixelFormat pixel_format, u32 clear_color_ar, u32 clear_color_gb,
      u32 clear_z_value)
{
   u32 color = (clear_color_ar << 16) | clear_color_gb;
   u32 z = clear_z_value;

   /* (1): Disable unused color channels */
   if (pixel_format == PIXEL_FORMAT_RGB8_Z24 || pixel_format == PIXEL_FORMAT_RGB565_Z16
         || pixel_format == PIXEL_FORMAT_Z24)
      alpha_enable = false;

   if (!color_enable && !alpha_enable && !z_enable)
      return false;

   /* (2) drop additional accuracy */
   if (pixel_format == PIXEL_FORMAT_RGBA6_Z24)
      color = RGBA8ToRGBA6ToRGBA8(color);
   else if (pixel_format == PIXEL_FORMAT_RGB565_Z16)
   {
      color = RGBA8ToRGB565ToRGBA8(color);
      z = Z24ToZ16ToZ24(z);
   }
   fbm_clear(rect, color_enable, alpha_enable, z_enable, color, z, pixel_format);
   return true;
}

/* The format's colour bits: Z24 and RGB8_Z24 are treated equal; NONE for one that is not drawn
 * in */
static PixelFormat color_bits(PixelFormat format)
{
   switch (format)
   {
      case PIXEL_FORMAT_Z24:
      case PIXEL_FORMAT_RGB8_Z24:
         return PIXEL_FORMAT_RGB8_Z24;
      case PIXEL_FORMAT_RGBA6_Z24:
      case PIXEL_FORMAT_RGB565_Z16:
         return format;
      default:
         return PIXEL_FORMAT_NONE;
   }
}

void bp_on_pixel_format_change(void)
{
   const PixelFormat format = bpmem.zcontrol.pixel_format;
   const PixelFormat old_format = g_fbm.pixel_format;
   const PixelFormat from = color_bits(old_format);
   const PixelFormat to = color_bits(format);
   EFBReinterpretType type;

   /* TODO : Check for Z compression format change
    * When using 16bit Z, the game may enable a special compression format which we might need to
    * handle. Only a few games even use z compression but it looks like they always use ZFAR when
    * using 16bit Z (on top of linear 24bit Z)
    *
    * Besides, we currently don't even emulate 16bit depth and force it to 24bit.
    *
    * When changing the EFB format, the pixel data won't get converted to the new format but stays
    * the same. Since we are always using an RGBA8 buffer though, this causes issues in some games.
    * Thus, we reinterpret the old EFB data with the new format here. */
   if (!g_ActiveConfig.bEFBEmulateFormatChanges)
      return;

   g_fbm.pixel_format = format;

   /* no need to reinterpret pixel data in these cases */
   if (format == old_format || old_format == PIXEL_FORMAT_NONE)
      return;

   if (from == PIXEL_FORMAT_NONE || to == PIXEL_FORMAT_NONE)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Unhandled EFB format change: %u to %u", (unsigned)old_format, (unsigned)format);
      return;
   }
   if (from == to)
      return;

   if (from == PIXEL_FORMAT_RGB8_Z24)
      type = to == PIXEL_FORMAT_RGBA6_Z24
         ? EFB_REINTERPRET_RGB8_TO_RGBA6 : EFB_REINTERPRET_RGB8_TO_RGB565;
   else if (from == PIXEL_FORMAT_RGBA6_Z24)
      type = to == PIXEL_FORMAT_RGB8_Z24
         ? EFB_REINTERPRET_RGBA6_TO_RGB8 : EFB_REINTERPRET_RGBA6_TO_RGB565;
   else
      type = to == PIXEL_FORMAT_RGB8_Z24
         ? EFB_REINTERPRET_RGB565_TO_RGB8 : EFB_REINTERPRET_RGB565_TO_RGBA6;

   if (g_video_backend_kind != VIDEO_BACKEND_NULL && g_video_backend_kind != VIDEO_BACKEND_SOFTWARE)
      fbm_reinterpret_pixels(type);
}
