/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoBackends/Software/SWEfbInterface.h"

#include <math.h>
#include <retro_inline.h>
#include <retro_miscellaneous.h>
#include <string.h>

#include "Common/Logging/LogC.h"
#include "Core/Config/GraphicsSettings.h"
#include "VideoBackends/Software/SWGfx.h"
#include "VideoBackends/Software/SWVertex.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/GfxQuery.h"
#include "VideoCommon/GfxRect.h"
#include "VideoCommon/LookUpTables.h"

#define EFB_PLANE (SW_EFB_STRIDE * EFB_HEIGHT)
/* A copy is of whole blocks, of up to eight rows, each of two where it is scaled down */
#define EFB_SPARE (SW_EFB_STRIDE * 17)

/* All the colors, then all the depths */
static u8 s_efb[EFB_PLANE * 2 + EFB_SPARE];

static u32 s_queries[GFX_QUERY_TYPES];
static u32 s_quad_pixels[GFX_QUERY_TYPES];

static INLINE u8 *color_at(u32 x, u32 y)
{
   return &s_efb[(x + y * EFB_WIDTH) * SW_EFB_PIXEL];
}

static INLINE u8 *depth_at(u32 x, u32 y)
{
   return &s_efb[(x + y * EFB_WIDTH) * SW_EFB_PIXEL + EFB_PLANE];
}

const u8 *sw_efb_pixels(int x, int y, bool depth)
{
   return depth ? depth_at((u32)x, (u32)y) : color_at((u32)x, (u32)y);
}

/* Three bytes, the low ones of a word, with whatever is after them above */
static INLINE u32 load24(const u8 *from)
{
   u32 value;
   memcpy(&value, from, sizeof(value));
   return value;
}

/* Those bytes, but for the bits outside of mask */
static INLINE void store24(u8 *to, u32 value, u32 mask)
{
   u32 word = load24(to);
   word = (word & ~mask) | (value & mask);
   memcpy(to, &word, sizeof(word));
}

/* ---- the formats. TODO: RGB565_Z16 is not right yet: it is as RGB8_Z24 is */

static bool has_alpha(void)
{
   return bpmem.zcontrol.pixel_format == PIXEL_FORMAT_RGBA6_Z24;
}

/* Whether the format is one for pixels at all */
static INLINE bool is_supported(void)
{
   switch (bpmem.zcontrol.pixel_format)
   {
      case PIXEL_FORMAT_RGB8_Z24:
      case PIXEL_FORMAT_RGBA6_Z24:
      case PIXEL_FORMAT_RGB565_Z16:
      case PIXEL_FORMAT_Z24:
         return true;
      default:
         common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "Unsupported pixel format: %u", (unsigned)bpmem.zcontrol.pixel_format);
         return false;
   }
}

/* A color as a word: red in the highest byte, then green, blue and alpha */
static INLINE u32 color_word(const u8 *color)
{
   u32 word;
   memcpy(&word, color, sizeof(word));
   return word;
}

static u32 read_color(u32 x, u32 y)
{
   u32 value;
   if (!is_supported())
      return 0;
   value = load24(color_at(x, y));
   if (!has_alpha())
      return 0xff | value << 8;
   return (u32)Convert6To8(value & 0x3f) | (u32)Convert6To8((value >> 6) & 0x3f) << 8
         | (u32)Convert6To8((value >> 12) & 0x3f) << 16
         | (u32)Convert6To8((value >> 18) & 0x3f) << 24;
}

/* As far as the color and alpha updates are on */
static void write_color(u32 x, u32 y, u32 color)
{
   const bool rgb = bpmem.blendmode.color_update;
   const bool alpha = bpmem.blendmode.alpha_update;
   if ((!rgb && !alpha) || !is_supported())
      return;
   if (has_alpha())
      store24(color_at(x, y),
            ((color >> 2) & 0x3f) | ((color >> 4) & 0xfc0) | ((color >> 6) & 0x3f000)
                  | ((color >> 8) & 0xfc0000),
            (rgb ? 0xffffc0 : 0) | (alpha ? 0x3f : 0));
   else if (rgb)
      store24(color_at(x, y), color >> 8, 0xffffff);
}

static INLINE u32 read_depth(u32 x, u32 y)
{
   return is_supported() ? load24(depth_at(x, y)) & 0xffffff : 0;
}

static INLINE void write_depth(u32 x, u32 y, u32 depth)
{
   if (bpmem.zmode.update_enable && is_supported())
      store24(depth_at(x, y), depth, 0xffffff);
}

/* ---- blending */

static INLINE u32 replicate(u32 byte)
{
   return byte * 0x01010101u;
}

/* A factor for each component. Another is that of the other color, dst for the source's factor: the
 * two enums differ in that alone. */
static INLINE u32 blend_factor(u32 mode, const u8 *src, const u8 *dst, const u8 *other)
{
   switch (mode)
   {
      case SRC_BLEND_FACTOR_ZERO:
         return 0;
      case SRC_BLEND_FACTOR_ONE:
         return 0xffffffff;
      case SRC_BLEND_FACTOR_DST_CLR:
         return color_word(other);
      case SRC_BLEND_FACTOR_INV_DST_CLR:
         return ~color_word(other);
      case SRC_BLEND_FACTOR_SRC_ALPHA:
         return replicate(src[SW_ALPHA]);
      case SRC_BLEND_FACTOR_INV_SRC_ALPHA:
         return replicate(0xffu - src[SW_ALPHA]);
      case SRC_BLEND_FACTOR_DST_ALPHA:
         return replicate(dst[SW_ALPHA]);
      default:
         /* SRC_BLEND_FACTOR_INV_DST_ALPHA */
         return replicate(0xffu - dst[SW_ALPHA]);
   }
}

static void blend_colors(const u8 *src, u8 *dst)
{
   u32 src_factor = blend_factor(bpmem.blendmode.src_factor, src, dst, dst);
   u32 dst_factor = blend_factor(bpmem.blendmode.dst_factor, src, dst, src);
   int i;
   for (i = 0; i < 4; i++)
   {
      /* up to 256 */
      const u32 sf = (src_factor & 0xff) + ((src_factor & 0xff) >> 7);
      const u32 df = (dst_factor & 0xff) + ((dst_factor & 0xff) >> 7);
      const u32 color = (src[i] * sf + dst[i] * df) >> 8;
      dst[i] = (u8)MIN(color, 255u);
      src_factor >>= 8;
      dst_factor >>= 8;
   }
}

static u32 logic_op(LogicOp op, u32 src, u32 dst)
{
   switch (op)
   {
      case LOGIC_OP_CLEAR:
         return 0;
      case LOGIC_OP_AND:
         return src & dst;
      case LOGIC_OP_AND_REVERSE:
         return src & ~dst;
      case LOGIC_OP_COPY:
         return src;
      case LOGIC_OP_AND_INVERTED:
         return ~src & dst;
      case LOGIC_OP_XOR:
         return src ^ dst;
      case LOGIC_OP_OR:
         return src | dst;
      case LOGIC_OP_NOR:
         return ~(src | dst);
      case LOGIC_OP_EQUIV:
         return ~(src ^ dst);
      case LOGIC_OP_INVERT:
         return ~dst;
      case LOGIC_OP_OR_REVERSE:
         return src | ~dst;
      case LOGIC_OP_COPY_INVERTED:
         return ~src;
      case LOGIC_OP_OR_INVERTED:
         return ~src | dst;
      case LOGIC_OP_NAND:
         return ~(src & dst);
      case LOGIC_OP_SET:
         return 0xffffffff;
      default:
         /* LOGIC_OP_NOOP */
         return dst;
   }
}

void sw_efb_blend(u16 x, u16 y, u8 *color)
{
   const u32 word = read_color(x, y);
   u8 pixel[4];
   u8 *result = color;
   int i;
   memcpy(pixel, &word, sizeof(pixel));

   if (bpmem.blendmode.blend_enable)
   {
      result = pixel;
      if (bpmem.blendmode.subtract)
      {
         for (i = 0; i < 4; i++)
            pixel[i] = (u8)(pixel[i] > color[i] ? pixel[i] - color[i] : 0);
      }
      else
         blend_colors(color, pixel);
   }
   else if (bpmem.blendmode.logic_op_enable)
   {
      const u32 value = logic_op(bpmem.blendmode.logic_mode, color_word(color), word);
      memcpy(pixel, &value, sizeof(pixel));
      result = pixel;
   }
   if (bpmem.dstalpha.enable)
      result[SW_ALPHA] = bpmem.dstalpha.alpha;

   /* Six bits are dithered with a 2x2 Bayer matrix, the colors alone, it seems */
   if (bpmem.blendmode.dither && bpmem.blendmode.color_update && has_alpha())
   {
      static const u8 dither[2][2] = {{0, 2}, {3, 1}};
      for (i = SW_BLUE; i <= SW_RED; i++)
         result[i] = (u8)(((result[i] - (result[i] >> 6)) + dither[y & 1][x & 1]) & 0xfc);
   }
   write_color(x, y, color_word(result));
}

bool sw_efb_test_depth(u16 x, u16 y, u32 z)
{
   const u32 depth = read_depth(x, y);
   bool pass;
   switch (bpmem.zmode.func)
   {
      case COMPARE_MODE_NEVER:
         pass = false;
         break;
      case COMPARE_MODE_LESS:
         pass = z < depth;
         break;
      case COMPARE_MODE_EQUAL:
         pass = z == depth;
         break;
      case COMPARE_MODE_LEQUAL:
         pass = z <= depth;
         break;
      case COMPARE_MODE_GREATER:
         pass = z > depth;
         break;
      case COMPARE_MODE_NEQUAL:
         pass = z != depth;
         break;
      case COMPARE_MODE_GEQUAL:
         pass = z >= depth;
         break;
      default:
         /* COMPARE_MODE_ALWAYS */
         pass = true;
         break;
   }
   if (pass)
      write_depth(x, y, z);
   return pass;
}

void sw_clear_efb(void)
{
   const u32 color = bpmem.clearcolorAR << 24 | bpmem.clearcolorGB << 8
         | (bpmem.clearcolorAR & 0xff00) >> 8;
   const u32 left = bpmem.copyTexSrcXY.x;
   const u32 top = bpmem.copyTexSrcXY.y;
   const u32 right = MIN(left + bpmem.copyTexSrcWH.x + 1, EFB_WIDTH);
   const u32 bottom = MIN(top + bpmem.copyTexSrcWH.y + 1, EFB_HEIGHT);
   u32 x, y;
   for (y = top; y < bottom; y++)
   {
      for (x = left; x < right; x++)
      {
         write_color(x, y, color);
         write_depth(x, y, bpmem.clearZValue);
      }
   }
}

/* ---- XFB copies */

/* The three rows a filtered pixel comes of */
enum
{
   ROW_ABOVE,
   ROW_OWN,
   ROW_BELOW
};

/* BT.601 as the console rounds it, which hardware tests found; Y is without its 16, and U and V are
 * around 0 */
struct yuv
{
   u8 y;
   s8 u;
   s8 v;
};

static INLINE struct yuv to_yuv(s32 red, s32 green, s32 blue)
{
   const u16 y = (u16)(66 * red + 129 * green + 25 * blue);
   const s16 u = (s16)(-38 * red + -74 * green + 112 * blue);
   const s16 v = (s16)(112 * red + -94 * green + -18 * blue);
   struct yuv out;
   out.y = (u8)((y >> 8) + ((y >> 7) & 1));
   out.u = (s8)((u >> 8) + ((u >> 7) & 1));
   out.v = (s8)((v >> 8) + ((v >> 7) & 1));
   return out;
}

/* What the copy filter's weights are for the row above, the pixel's own and the one below. They
 * should come to 64; games have them brighten or darken a picture with others.
 * TODO: multisampling, where each weight is for a sample. */
static void filter_rows(u32 weights[3])
{
   const CopyFilterWeights filter = copy_filter_weights(bpmem.copyfilter);
   weights[ROW_ABOVE] = filter.w[0] + filter.w[1];
   weights[ROW_OWN] = filter.w[2] + filter.w[3] + filter.w[4];
   weights[ROW_BELOW] = filter.w[5] + filter.w[6];
   /* the software renderer has no enhancements, but this one is of use for debugging */
   if (config_get_bool(&GFX_ENHANCE_DISABLE_COPY_FILTER))
   {
      weights[ROW_OWN] += weights[ROW_ABOVE] + weights[ROW_BELOW];
      weights[ROW_ABOVE] = 0;
      weights[ROW_BELOW] = 0;
   }
}

/* A row of the EFB as YUYV, two bytes a pixel. This assumes an even start and width, which are not
 * certain. */
static void encode_xfb_row(u8 *out, const struct gfx_rect *rect, const int rows[3],
      const u32 weights[3], const u8 gamma[256])
{
   /* with room for a border on both sides */
   struct yuv line[EFB_WIDTH + 2];
   const int width = gfx_rect_width(rect);
   int i, c, r;

   for (i = 0; i < width; i++)
   {
      const u32 x = (u32)(rect->left + i);
      u32 colors[3];
      u8 bytes[4] = {0, 0, 0, 0};
      for (r = 0; r < 3; r++)
         colors[r] = read_color(x, (u32)rows[r]);
      for (c = SW_BLUE; c <= SW_RED; c++)
      {
         u32 sum = 0;
         for (r = 0; r < 3; r++)
            sum += (colors[r] >> (8 * c) & 0xff) * weights[r];
         /* TODO: too large values being clamped is not confirmed on the console */
         bytes[c] = gamma[MIN(sum >> 6, 255u)];
      }
      line[i + 1] = to_yuv(bytes[SW_RED], bytes[SW_GREEN], bytes[SW_BLUE]);
   }
   line[0] = line[1];
   line[width + 1] = line[width];

   for (i = 1; i <= width; i += 2)
   {
      const struct yuv *const at = &line[i];
      /* an odd width has half a pair last */
      const struct yuv *const next = i < width ? &line[i + 1] : at;
      out[0] = (u8)(at->y + 16);
      /* a quarter, a half and a quarter of the three, in ten bits for it to round better */
      out[1] = (u8)(128 + ((at[-1].u + at->u * 2 + at[1].u) >> 2));
      if (i < width)
      {
         out[2] = (u8)(next->y + 16);
         out[3] = (u8)(128 + ((at[-1].v + at->v * 2 + at[1].v) >> 2));
      }
      out += 4;
   }
}

void sw_efb_encode_xfb(
      u8 *out, u32 stride, u32 num_rows, const struct gfx_rect *rect, float y_scale, float gamma)
{
   /* The hardware reads on past the EFB without the clamping, and gets garbage from an empty bus.
    * Here that happens to be the first or last row. */
   const int top = bpmem.triggerEFBCopy.clamp_top ? rect->top : 0;
   const int bottom = (bpmem.triggerEFBCopy.clamp_bottom ? rect->bottom : (int)EFB_HEIGHT) - 1;
   const int height = gfx_rect_height(rect);
   const double y_ratio = height / (double)(int)(height * y_scale);
   u8 gammas[256];
   u32 weights[3];
   int encoded = -1;
   u32 i;

   if ((rect->left | rect->right) & 1)
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Trying to copy XFB to from unaligned EFB source");

   filter_rows(weights);
   for (i = 0; i < 256; i++)
      gammas[i] = (u8)sw_clamp_f(powf(i / 255.0f, 1.0f / gamma) * 255.0f, 0.0f, 255.0f);

   /* the nearest row for each: the same one again is the same row of the XFB again */
   for (i = 0; i < num_rows; i++, out += stride)
   {
      const int row = (int)MIN(round(i * y_ratio), height - 1.0);
      const int y = rect->top + row;
      if (row == encoded)
         memcpy(out, out - stride, (size_t)gfx_rect_width(rect) * 2);
      else
      {
         int rows[3];
         rows[ROW_ABOVE] = MAX(y - 1, top);
         rows[ROW_OWN] = y;
         rows[ROW_BELOW] = MIN(y + 1, bottom);
         encode_xfb_row(out, rect, rows, weights, gammas);
      }
      encoded = row;
   }
}

/* ---- what the CPU reads */

uint32_t sw_peek_color(uint16_t x, uint16_t y)
{
   const u32 color = read_color(x, y);
   /* RGBA to ARGB */
   return color >> 8 | (color & 0xff) << 24;
}

uint32_t sw_peek_depth(uint16_t x, uint16_t y)
{
   return read_depth(x, y);
}

void sw_count_quad_pixel(u32 type)
{
   /* The console draws quads, and here it is pixels: a third one counts as one */
   if (++s_quad_pixels[type] != 3)
      return;
   s_quad_pixels[type] = 0;
   s_queries[type]++;
}

uint32_t sw_query_result(uint32_t type)
{
   return s_queries[type];
}

void sw_reset_queries(void)
{
   memset(s_queries, 0, sizeof(s_queries));
}
