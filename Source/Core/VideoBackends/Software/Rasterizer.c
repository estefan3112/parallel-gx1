/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoBackends/Software/Rasterizer.h"

#include <boolean.h>
#include <math.h>
#include <retro_inline.h>
#include <retro_miscellaneous.h>
#include <string.h>

#include "VideoBackends/Software/SWEfbInterface.h"
#include "VideoBackends/Software/SWVertex.h"
#include "VideoBackends/Software/Tev.h"
#include "VideoCommon/BPFunctions.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/GfxQuery.h"
#include "VideoCommon/XFMemory.h"

/* Pixels are drawn in blocks of 2 by 2, whose differences the LOD comes of */
#define BLOCK_SIZE 2

/* The registers have room for more of them than there are */
#define NUM_COLORS MIN(bpmem.genMode.numcolchans, 2u)
#define NUM_TEXGENS MIN(bpmem.genMode.numtexgens, 8u)
#define NUM_INDIRECT_STAGES MIN(bpmem.genMode.numindstages, 4u)

/* Where a triangle's slopes start: near its first vertex, whose offset from there is a float. The
 * two are apart for less to be rounded.
 * TODO: is that needed? */
struct slope_origin
{
   s32 x0;
   s32 y0;
   float x_off;
   float y_off;
};

/* That, and its edges */
struct slope_context
{
   struct slope_origin origin;
   float dx10;
   float dx20;
   float dy10;
   float dy20;
};

/* A value over a triangle */
struct slope
{
   float dfdx;
   float dfdy;
   float f0;
   struct slope_origin origin;
};

struct block_pixel
{
   float uv[8][2];
};

static struct
{
   struct slope z;
   struct slope w;
   struct slope colors[2][4];
   struct slope tex_coords[8][3];

   /* the block being drawn, by x and y */
   struct block_pixel pixels[BLOCK_SIZE][BLOCK_SIZE];

   struct bp_scissor_rect scissors[BP_MAX_SCISSORS];
   u32 num_scissors;
} s_raster;

void sw_rasterizer_init(void)
{
   /* The other slopes are set for each triangle; with zfreeze on for the first one, this one is
    * not.
    * TODO: these are a guess */
   memset(&s_raster.z, 0, sizeof(s_raster.z));
   s_raster.z.f0 = 1.0f;
}

void sw_rasterizer_set_scissor(void)
{
   s_raster.num_scissors = bp_scissor_rects(s_raster.scissors);
}

static void make_context(struct slope_context *context, const struct sw_vertex *v0,
      const struct sw_vertex *v1, const struct sw_vertex *v2, s32 x0, s32 y0, s32 x_off, s32 y_off)
{
   /* a little less than 0.5 */
   const float adjust = 0.495f;
   context->origin.x0 = x0;
   context->origin.y0 = y0;
   context->origin.x_off = ((float)x0 - (v0->screen.x - x_off)) + adjust;
   context->origin.y_off = ((float)y0 - (v0->screen.y - y_off)) + adjust;
   context->dx10 = v1->screen.x - v0->screen.x;
   context->dx20 = v2->screen.x - v0->screen.x;
   context->dy10 = v1->screen.y - v0->screen.y;
   context->dy20 = v2->screen.y - v0->screen.y;
}

static INLINE void make_slope(
      struct slope *slope, const struct slope_context *context, float f0, float f1, float f2)
{
   const float delta_20 = f2 - f0;
   const float delta_10 = f1 - f0;
   const float a = delta_20 * context->dy10 - delta_10 * context->dy20;
   const float b = context->dx20 * delta_10 - context->dx10 * delta_20;
   const float c = context->dx20 * context->dy10 - context->dx10 * context->dy20;
   slope->dfdx = a / c;
   slope->dfdy = b / c;
   slope->f0 = f0;
   slope->origin = context->origin;
}

static INLINE float slope_value(const struct slope *slope, s32 x, s32 y)
{
   const float dx = slope->origin.x_off + (float)(x - slope->origin.x0);
   const float dy = slope->origin.y_off + (float)(y - slope->origin.y0);
   return slope->f0 + (slope->dfdx * dx) + (slope->dfdy * dy);
}

/* log2(f) in s28.4, nearly: close enough for the LOD */
static INLINE s32 fixed_log2(float f)
{
   u32 bits;
   memcpy(&bits, &f, sizeof(bits));
   return (s32)((bits & 0x7F800000) >> 19) - 2032 + (s32)((bits & 0x007fffff) >> 19);
}

/* A screen position in 28.4, rounded to nearest and moved to match the hardware's output, which
 * rounding down and another offset might too. One that is far off, as those of vertices that are
 * not clipped can be, stays where the edges can be reckoned with. */
#define MAX_FIXED 1073741824.0f
static INLINE s32 to_fixed(float value)
{
   const float scaled = sw_max_f(-MAX_FIXED, sw_min_f(MAX_FIXED, 16.0f * value));
   const s32 whole = (s32)scaled;
   return ((scaled - whole) >= 0.5 ? whole + 1 : whole) - 9;
}

/* The first pixel at or after it */
static INLINE s32 fixed_ceil(s32 value)
{
   return (value + 0xF) >> 4;
}

static void draw_pixel(s32 x, s32 y, const struct block_pixel *pixel)
{
   const s32 z = (s32)sw_clamp_f(slope_value(&s_raster.z, x, y), 0.0f, 16777215.0f);
   u32 i;
   int c;

   if (bp_emulated_z(&bpmem) == EMULATED_Z_EARLY)
   {
      /* TODO: are these counted with the test off? */
      sw_count_quad_pixel(GFX_QUERY_ZCOMP_INPUT_ZCOMPLOC);
      if (bpmem.zmode.test_enable && !sw_efb_test_depth((u16)x, (u16)y, (u32)z))
         return;
      sw_count_quad_pixel(GFX_QUERY_ZCOMP_OUTPUT_ZCOMPLOC);
   }

   g_sw_tev.position[0] = x;
   g_sw_tev.position[1] = y;
   g_sw_tev.position[2] = z;
   for (i = 0; i < NUM_COLORS; i++)
   {
      for (c = 0; c < 4; c++)
         g_sw_tev.color[i][c] = (u8)sw_clamp_f(
               slope_value(&s_raster.colors[i][c], x, y), 0.0f, 255.0f);
   }
   for (i = 0; i < NUM_TEXGENS; i++)
   {
      /* in s17.7, as the TEV has them */
      g_sw_tev.uv[i].s = sw_tev_coord((s32)(pixel->uv[i][0] * 128));
      g_sw_tev.uv[i].t = sw_tev_coord((s32)(pixel->uv[i][1] * 128));
   }
   sw_tev_draw();
}

/* A texture's LOD in the block, in s28.4, and whether it is filtered. The texture's size does not
 * seem to count for it. */
static void calculate_lod(struct sw_tev_lod *out, u32 texmap, u32 texcoord)
{
   const TexUnit *const unit = tex_unit(&bpmem.tex, texmap);
   const TexMode0 mode0 = unit->texMode0;
   const TexMode1 mode1 = unit->texMode1;
   const float *const uv00 = s_raster.pixels[0][0].uv[texcoord];
   const float *const uv10 = s_raster.pixels[1][0].uv[texcoord];
   const float *const uv01 = s_raster.pixels[0][1].uv[texcoord];
   const float dudx = fabsf(uv00[0] - uv10[0]);
   const float dvdx = fabsf(uv00[1] - uv10[1]);
   const float dudy = fabsf(uv00[0] - uv01[0]);
   const float dvdy = fabsf(uv00[1] - uv01[1]);
   const bool diagonal = mode0.diag_lod == LOD_TYPE_DIAGONAL;
   const float s_delta = diagonal ? dudx + dudy : sw_max_f(dudx, dudy);
   const float t_delta = diagonal ? dvdx + dvdy : sw_max_f(dvdx, dvdy);
   /* the bias is s2.5 */
   s32 lod = fixed_log2(sw_max_f(s_delta, t_delta)) + (mode0.lod_bias >> 1);

   out->linear = (lod > 0 ? mode0.min_filter : mode0.mag_filter) == FILTER_MODE_LINEAR;
   /* the larger bound first, should they be the wrong way around */
   if (lod > (s32)mode1.max_lod)
      lod = (s32)mode1.max_lod;
   else if (lod < (s32)mode1.min_lod)
      lod = (s32)mode1.min_lod;
   out->lod = lod;
}

/* The texture coordinates of a block, and the LODs of what is sampled at them */
static void build_block(s32 block_x, s32 block_y)
{
   const u32 num_texgens = NUM_TEXGENS;
   s32 xi, yi;
   u32 i;

   for (yi = 0; num_texgens && yi < BLOCK_SIZE; yi++)
   {
      for (xi = 0; xi < BLOCK_SIZE; xi++)
      {
         struct block_pixel *const pixel = &s_raster.pixels[xi][yi];
         const s32 x = xi + block_x;
         const s32 y = yi + block_y;
         const float inv_w = 1.0f / slope_value(&s_raster.w, x, y);
         for (i = 0; i < num_texgens; i++)
         {
            const struct slope *const slopes = s_raster.tex_coords[i];
            const float q = slope_value(&slopes[2], x, y) * inv_w;
            const float projection = q != 0.0f ? inv_w / q : inv_w;
            pixel->uv[i][0] = slope_value(&slopes[0], x, y) * projection;
            pixel->uv[i][1] = slope_value(&slopes[1], x, y) * projection;
         }
      }
   }

   for (i = 0; i < NUM_INDIRECT_STAGES; i++)
      calculate_lod(&g_sw_tev.indirect_lods[i], iref_texmap(bpmem.tevindref, i),
            iref_texcoord(bpmem.tevindref, i));
   for (i = 0; i <= bpmem.genMode.numtevstages; i++)
   {
      const TwoTevStageOrders order = bpmem.tevorders[i >> 1];
      if (tev_order_enable(order, i & 1))
         calculate_lod(&g_sw_tev.texture_lods[i], tev_order_texmap(order, i & 1),
               tev_order_texcoord(order, i & 1));
   }
}

void sw_update_z_slope(const struct sw_vertex *v0, const struct sw_vertex *v1,
      const struct sw_vertex *v2, s32 x_off, s32 y_off)
{
   struct slope_context context;
   if (bpmem.genMode.zfreeze)
      return;
   make_context(&context, v0, v1, v2, fixed_ceil(to_fixed(v0->screen.x - x_off)),
         fixed_ceil(to_fixed(v0->screen.y - y_off)), x_off, y_off);
   make_slope(&s_raster.z, &context, v0->screen.z, v1->screen.z, v2->screen.z);
}

/* An edge: inside is where c + dx * y - dy * x is above 0, all in 28.4 */
struct edge
{
   s64 c;
   s64 dx;
   s64 dy;
};

static void make_edge(struct edge *edge, s32 x1, s32 y1, s32 x2, s32 y2)
{
   edge->dx = (s64)x1 - x2;
   edge->dy = (s64)y1 - y2;
   edge->c = edge->dy * x1 - edge->dx * y1;
   /* a pixel right on it is one triangle's alone */
   if (edge->dy < 0 || (edge->dy == 0 && edge->dx > 0))
      edge->c++;
}

/* Which of a block's corners are inside, a bit each */
static INLINE u32 edge_corners(const struct edge *edge, s32 x0, s32 y0, s32 x1, s32 y1)
{
   const s64 top = edge->c + edge->dx * y0;
   const s64 bottom = edge->c + edge->dx * y1;
   const s64 left = edge->dy * x0;
   const s64 right = edge->dy * x1;
   return (u32)(top - left > 0) | (u32)(top - right > 0) << 1 | (u32)(bottom - left > 0) << 2
         | (u32)(bottom - right > 0) << 3;
}

static void set_slopes(const struct slope_context *context, const struct sw_vertex *v0,
      const struct sw_vertex *v1, const struct sw_vertex *v2)
{
   const float w0 = 1.0f / v0->projected.w;
   const float w1 = 1.0f / v1->projected.w;
   const float w2 = 1.0f / v2->projected.w;
   u32 i;
   int c;
   make_slope(&s_raster.w, context, w0, w1, w2);
   for (i = 0; i < NUM_COLORS; i++)
   {
      for (c = 0; c < 4; c++)
         make_slope(
               &s_raster.colors[i][c], context, v0->color[i][c], v1->color[i][c], v2->color[i][c]);
   }
   for (i = 0; i < NUM_TEXGENS; i++)
   {
      for (c = 0; c < 3; c++)
         make_slope(&s_raster.tex_coords[i][c], context, v0->tex_coords[i].data[c] * w0,
               v1->tex_coords[i].data[c] * w1, v2->tex_coords[i].data[c] * w2);
   }
}

/* The part of a triangle in one scissor rectangle.
 * Adapted from http://devmaster.net/posts/6145/advanced-rasterization */
static void draw_in_scissor(const struct bp_scissor_rect *scissor, const struct sw_vertex *v0,
      const struct sw_vertex *v1, const struct sw_vertex *v2)
{
   const s32 y1 = to_fixed(v0->screen.y - scissor->y_off);
   const s32 y2 = to_fixed(v1->screen.y - scissor->y_off);
   const s32 y3 = to_fixed(v2->screen.y - scissor->y_off);
   const s32 x1 = to_fixed(v0->screen.x - scissor->x_off);
   const s32 x2 = to_fixed(v1->screen.x - scissor->x_off);
   const s32 x3 = to_fixed(v2->screen.x - scissor->x_off);
   /* its bounds in pixels, within the scissor */
   const s32 min_x = MAX(fixed_ceil(MIN(MIN(x1, x2), x3)), scissor->rect.left);
   const s32 max_x = MIN(fixed_ceil(MAX(MAX(x1, x2), x3)), scissor->rect.right);
   const s32 min_y = MAX(fixed_ceil(MIN(MIN(y1, y2), y3)), scissor->rect.top);
   const s32 max_y = MIN(fixed_ceil(MAX(MAX(y1, y2), y3)), scissor->rect.bottom);
   struct slope_context context;
   struct edge edges[3];
   s32 x, y;
   u32 i;

   /* zfreeze takes it, whether or not any of this is in the scissor */
   sw_update_z_slope(v0, v1, v2, scissor->x_off, scissor->y_off);
   if (min_x >= max_x || min_y >= max_y)
      return;

   make_context(
         &context, v0, v1, v2, fixed_ceil(x1), fixed_ceil(y1), scissor->x_off, scissor->y_off);
   set_slopes(&context, v0, v1, v2);
   make_edge(&edges[0], x1, y1, x2, y2);
   make_edge(&edges[1], x2, y2, x3, y3);
   make_edge(&edges[2], x3, y3, x1, y1);

   for (y = min_y & ~(BLOCK_SIZE - 1); y < max_y; y += BLOCK_SIZE)
   {
      for (x = min_x & ~(BLOCK_SIZE - 1); x < max_x; x += BLOCK_SIZE)
      {
         u32 inside = 0xF;
         bool outside = false;
         for (i = 0; i < 3; i++)
         {
            const u32 corners = edge_corners(
                  &edges[i], x << 4, y << 4, (x + BLOCK_SIZE - 1) << 4, (y + BLOCK_SIZE - 1) << 4);
            /* all of the block is out where it is so for one edge */
            outside |= corners == 0;
            inside &= corners;
         }
         if (outside)
            continue;
         build_block(x, y);
         /* the corners are the pixels; the scissor may cut through the block */
         for (i = 0; i < BLOCK_SIZE * BLOCK_SIZE; i++)
         {
            const s32 px = x + (s32)(i & 1);
            const s32 py = y + (s32)(i >> 1);
            if ((inside >> i & 1) && px >= min_x && px < max_x && py >= min_y && py < max_y)
               draw_pixel(px, py, &s_raster.pixels[i & 1][i >> 1]);
         }
      }
   }
}

void sw_draw_triangle(
      const struct sw_vertex *v0, const struct sw_vertex *v1, const struct sw_vertex *v2)
{
   u32 i;
   for (i = 0; i < s_raster.num_scissors; i++)
      draw_in_scissor(&s_raster.scissors[i], v0, v1, v2);
}
