/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/*
Portions of this file are based off work by Markus Trenkwalder.
Copyright (c) 2007, 2008 Markus Trenkwalder

All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

* Redistributions of source code must retain the above copyright notice,
  this list of conditions and the following disclaimer.

* Redistributions in binary form must reproduce the above copyright notice,
  this list of conditions and the following disclaimer in the documentation
  and/or other materials provided with the distribution.

* Neither the name of the library's copyright owner nor the names of its
  contributors may be used to endorse or promote products derived from this
  software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
"AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR
CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

#include "VideoBackends/Software/Clipper.h"

#include <boolean.h>
#include <math.h>
#include <retro_inline.h>
#include <retro_miscellaneous.h>
#include <string.h>

#include "Common/CommonTypes.h"
#include "VideoBackends/Software/Rasterizer.h"
#include "VideoBackends/Software/SWVertex.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/XFMemory.h"

/* Each plane cuts a polygon in two places at most, but for what rounding does to a thin one */
#define MAX_NEW_VERTICES 30
#define MAX_POLYGON (3 + MAX_NEW_VERTICES)

enum
{
   CLIP_POS_X = 1 << 0,
   CLIP_NEG_X = 1 << 1,
   CLIP_POS_Y = 1 << 2,
   CLIP_NEG_Y = 1 << 3,
   CLIP_POS_Z = 1 << 4,
   CLIP_NEG_Z = 1 << 5
};

/* What x, y, z and w count for in how far inside of each is: CLIP_POS_X and so on. That of a
 * triangle's CLIP_POS_Z is another than a line's. */
static const common_vec4_t s_triangle_planes[6] = {{{-1, 0, 0, 1}}, {{1, 0, 0, 1}}, {{0, -1, 0, 1}},
      {{0, 1, 0, 1}}, {{0, 0, 0, 1}}, {{0, 0, 1, 1}}};
static const common_vec4_t s_line_planes[6] = {{{-1, 0, 0, 1}}, {{1, 0, 0, 1}}, {{0, -1, 0, 1}},
      {{0, 1, 0, 1}}, {{0, 0, -1, 1}}, {{0, 0, 1, 1}}};

/* The vertices made along the edges */
static struct sw_vertex s_new_vertices[MAX_NEW_VERTICES];

static INLINE int clip_mask(const struct sw_vertex *vertex)
{
   const common_vec4_t pos = vertex->projected;
   int mask = 0;
   if (pos.w - pos.x < 0)
      mask |= CLIP_POS_X;
   if (pos.x + pos.w < 0)
      mask |= CLIP_NEG_X;
   if (pos.w - pos.y < 0)
      mask |= CLIP_POS_Y;
   if (pos.y + pos.w < 0)
      mask |= CLIP_NEG_Y;
   if (pos.w * pos.z > 0)
      mask |= CLIP_POS_Z;
   if (pos.z + pos.w < 0)
      mask |= CLIP_NEG_Z;
   return mask;
}

static INLINE float plane_distance(const struct sw_vertex *vertex, const common_vec4_t *plane)
{
   return vertex->projected.x * plane->x + vertex->projected.y * plane->y
         + vertex->projected.z * plane->z + vertex->projected.w * plane->w;
}

static INLINE float lerp(float t, float a, float b)
{
   return a + (b - a) * t;
}

static INLINE common_vec3_t lerp_vec3(float t, common_vec3_t a, common_vec3_t b)
{
   return common_vec3_add(a, common_vec3_scale(common_vec3_sub(b, a), t));
}

/* out is what is at t on the way from a to b */
static void interpolate(
      struct sw_vertex *out, float t, const struct sw_vertex *a, const struct sw_vertex *b)
{
   const int t_int = (u16)(t * 256);
   int i;
   out->view_position = lerp_vec3(t, a->view_position, b->view_position);
   for (i = 0; i < 4; i++)
      out->projected.data[i] = lerp(t, a->projected.data[i], b->projected.data[i]);
   for (i = 0; i < 3; i++)
      out->normal[i] = lerp_vec3(t, a->normal[i], b->normal[i]);
   for (i = 0; i < 4; i++)
   {
      out->color[0][i] = (u8)(a->color[0][i] + (((b->color[0][i] - a->color[0][i]) * t_int) >> 8));
      out->color[1][i] = (u8)(a->color[1][i] + (((b->color[1][i] - a->color[1][i]) * t_int) >> 8));
   }
   for (i = 0; i < 8; i++)
      out->tex_coords[i] = lerp_vec3(t, a->tex_coords[i], b->tex_coords[i]);
}

static void perspective_divide(struct sw_vertex *vertex)
{
   const float w_inverse = 1.0f / vertex->projected.w;
   vertex->screen.x = vertex->projected.x * w_inverse * xfmem.viewport.wd + xfmem.viewport.xOrig;
   vertex->screen.y = vertex->projected.y * w_inverse * xfmem.viewport.ht + xfmem.viewport.yOrig;
   vertex->screen.z = vertex->projected.z * w_inverse * xfmem.viewport.zRange + xfmem.viewport.farZ;
}

/* The part of the count vertices of a polygon inside of a plane, into out: how many it has */
static int clip_polygon(struct sw_vertex **out, struct sw_vertex *const *in, int count,
      const common_vec4_t *plane, int *num_new)
{
   struct sw_vertex *previous = in[0];
   float previous_distance = plane_distance(previous, plane);
   int out_count = 0;
   int i;
   for (i = 1; i <= count; i++)
   {
      struct sw_vertex *const vertex = in[i == count ? 0 : i];
      const float distance = plane_distance(vertex, plane);
      if (previous_distance >= 0)
         out[out_count++] = previous;
      if (((distance <= 0 && previous_distance > 0) || (distance > 0 && previous_distance <= 0))
            && *num_new < MAX_NEW_VERTICES)
      {
         /* from the one outside, for an edge two triangles share to be cut in one place */
         struct sw_vertex *const cut = &s_new_vertices[(*num_new)++];
         if (distance < 0)
            interpolate(cut, distance / (distance - previous_distance), vertex, previous);
         else
            interpolate(cut, previous_distance / (previous_distance - distance), previous, vertex);
         out[out_count++] = cut;
      }
      previous = vertex;
      previous_distance = distance;
   }
   return out_count;
}

static bool is_backface(
      const struct sw_vertex *v0, const struct sw_vertex *v1, const struct sw_vertex *v2)
{
   const common_vec4_t *const a = &v0->projected;
   const common_vec4_t *const b = &v1->projected;
   const common_vec4_t *const c = &v2->projected;
   const float normal_z = (a->x * c->w - c->x * a->w) * b->y + (c->x * a->y - a->x * c->y) * b->w
         + (c->y * a->w - a->y * c->w) * b->x;
   const bool backface = normal_z <= 0.0f;
   /* The viewport mirrors the vertices for nearly every game, and that turns the test around where
    * one has a positive height. */
   return xfmem.viewport.ht > 0 ? !backface : backface;
}

/* What decides whether a triangle has to be clipped.
 * TODO: with the detection off the hardware still clips somewhere, it seems, and with it on there
 * is a guardband around the viewport, which is what is clipped to here. One game breaks without
 * this in widescreen: https://bugs.dolphin-emu.org/issues/12769 */
static bool skips_clipping(
      const struct sw_vertex *v0, const struct sw_vertex *v1, const struct sw_vertex *v2)
{
   /* A negative w would flip the coordinates as they are divided by it, which breaks what is
    * assumed after, the backface test included. This is not what the hardware goes by. */
   return xfmem.clipDisable.disable_clipping_detection && v0->projected.w >= 0
         && v1->projected.w >= 0 && v2->projected.w >= 0;
}

void sw_clip_triangle(struct sw_vertex *v0, struct sw_vertex *v1, struct sw_vertex *v2)
{
   struct sw_vertex *lists[2][MAX_POLYGON];
   struct sw_vertex **polygon = lists[0];
   struct sw_vertex **clipped = lists[1];
   const int mask0 = clip_mask(v0);
   const int mask1 = clip_mask(v1);
   const int mask2 = clip_mask(v2);
   bool backface;
   int count = 3;
   int num_new = 0;
   int i;

   /* all of it is outside: zfreeze's slope is not to be of this one */
   if (mask0 & mask1 & mask2)
      return;

   backface = is_backface(v0, v1, v2);
   polygon[0] = v0;
   polygon[1] = backface ? v2 : v1;
   polygon[2] = backface ? v1 : v2;

   if (bpmem.genMode.cull_mode == CULL_MODE_ALL
         || bpmem.genMode.cull_mode == (backface ? CULL_MODE_FRONT : CULL_MODE_BACK))
   {
      /* zfreeze takes its slope from this one too */
      for (i = 0; i < 3; i++)
         perspective_divide(polygon[i]);
      sw_update_z_slope(polygon[0], polygon[1], polygon[2], bpmem.scissorOffset.x * 2,
            bpmem.scissorOffset.y * 2);
      return;
   }

   if ((mask0 | mask1 | mask2) && !skips_clipping(polygon[0], polygon[1], polygon[2]))
   {
      for (i = 0; i < 6; i++)
      {
         struct sw_vertex **const from = polygon;
         if (!((mask0 | mask1 | mask2) & (1 << i)))
            continue;
         count = clip_polygon(clipped, polygon, count, &s_triangle_planes[i], &num_new);
         if (count < 3)
            return;
         polygon = clipped;
         clipped = from;
      }
   }

   for (i = 0; i < count; i++)
      perspective_divide(polygon[i]);
   for (i = 2; i < count; i++)
      sw_draw_triangle(polygon[0], polygon[i - 1], polygon[i]);
}

/* What a line's or a point's texture coordinates are moved by, in texels */
static const float s_tex_offsets[8] = {0, 1 / 16.f, 1 / 8.f, 1 / 4.f, 1 / 2.f, 1, 1, 1};

/* A corner of what a line or point is drawn as: the vertex, moved */
static void move_vertex(struct sw_vertex *out, const struct sw_vertex *vertex, float x, float y)
{
   out->projected = vertex->projected;
   out->screen.x = vertex->screen.x + x;
   out->screen.y = vertex->screen.y + y;
   out->screen.z = vertex->screen.z;
   memcpy(out->normal, vertex->normal, sizeof(out->normal));
   memcpy(out->color, vertex->color, sizeof(out->color));
   memcpy(out->tex_coords, vertex->tex_coords, sizeof(out->tex_coords));
}

static void line_vertex(
      struct sw_vertex *out, const struct sw_vertex *vertex, int px, int py, bool moves_tex_coords)
{
   const float half_width = bpmem.lineptwidth.linesize / 12.0f;
   const float offset = s_tex_offsets[bpmem.lineptwidth.lineoff];
   u32 i;
   move_vertex(out, vertex, px * half_width, py * half_width);
   if (!moves_tex_coords || offset == 0)
      return;
   for (i = 0; i < xfmem.numTexGen.numTexGens; i++)
   {
      if (bpmem.texcoords[i].s.line_offset)
         out->tex_coords[i].x += (bpmem.texcoords[i].s.scale_minus_1 + 1) * offset;
   }
}

void sw_clip_line(struct sw_vertex *v0, struct sw_vertex *v1)
{
   const int mask0 = clip_mask(v0);
   const int mask1 = clip_mask(v1);
   struct sw_vertex *start = v0;
   struct sw_vertex *end = v1;
   struct sw_vertex corners[3];
   float from_start = 0;
   float from_end = 0;
   float dx, dy;
   int px = 0;
   int py = 0;
   int i;

   for (i = 0; i < 6; i++)
   {
      float distance0, distance1;
      if (!((mask0 | mask1) & (1 << i)))
         continue;
      distance0 = plane_distance(v0, &s_line_planes[i]);
      distance1 = plane_distance(v1, &s_line_planes[i]);
      if (distance0 < 0 && distance1 < 0)
         return;
      if (distance1 < 0)
      {
         const float t = distance1 / (distance1 - distance0);
         if (t > from_end)
            from_end = t;
      }
      else if (distance0 < 0)
      {
         const float t = distance0 / (distance0 - distance1);
         if (t > from_start)
            from_start = t;
      }
   }
   if (mask0)
   {
      start = &s_new_vertices[0];
      interpolate(start, from_start, v0, v1);
   }
   if (mask1)
   {
      end = &s_new_vertices[1];
      interpolate(end, from_end, v1, v0);
   }

   perspective_divide(start);
   perspective_divide(end);
   dx = end->screen.x - start->screen.x;
   dy = end->screen.y - start->screen.y;

   /* The ends of a line are not at a right angle to it on the console, but vertical or horizontal,
    * by its slope.
    * FIXME: which are they at 45 degrees?
    * The signs have the triangles drawn counterclockwise. */
   if (fabsf(dx) > fabsf(dy))
      py = (dx > 0) ? -1 : 1;
   else
      px = (dy > 0) ? 1 : -1;

   line_vertex(&corners[0], start, px, py, false);
   line_vertex(&corners[1], end, px, py, false);
   line_vertex(&corners[2], end, -px, -py, true);
   sw_draw_triangle(&corners[2], &corners[1], &corners[0]);
   line_vertex(&corners[1], start, -px, -py, true);
   sw_draw_triangle(&corners[0], &corners[1], &corners[2]);
}

static void point_vertex(
      struct sw_vertex *out, const struct sw_vertex *center, bool right, bool bottom)
{
   const float radius = bpmem.lineptwidth.pointsize / 12.0f;
   const float offset = s_tex_offsets[bpmem.lineptwidth.pointoff];
   u32 i;
   move_vertex(out, center, (right ? 1 : -1) * radius, (bottom ? 1 : -1) * radius);
   if (offset == 0)
      return;
   for (i = 0; i < xfmem.numTexGen.numTexGens; i++)
   {
      if (!bpmem.texcoords[i].s.point_offset)
         continue;
      if (right)
         out->tex_coords[i].x += (bpmem.texcoords[i].s.scale_minus_1 + 1) * offset;
      if (bottom)
         out->tex_coords[i].y += (bpmem.texcoords[i].t.scale_minus_1 + 1) * offset;
   }
}

void sw_clip_point(struct sw_vertex *center)
{
   struct sw_vertex corners[4];
   /* TODO: nothing is clipped */
   perspective_divide(center);
   point_vertex(&corners[0], center, false, false);
   point_vertex(&corners[1], center, true, false);
   point_vertex(&corners[2], center, true, true);
   point_vertex(&corners[3], center, false, true);
   sw_draw_triangle(&corners[0], &corners[3], &corners[1]);
   sw_draw_triangle(&corners[2], &corners[1], &corners[3]);
}
