/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoBackends/Software/TransformUnit.h"

#include <boolean.h>
#include <math.h>
#include <retro_inline.h>
#include <retro_miscellaneous.h>
#include <string.h>

#include "Common/CommonTypes.h"
#include "Common/Logging/LogC.h"
#include "Common/Matrix.h"
#include "Common/MsgHandler.h"
#include "VideoBackends/Software/SWVertex.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/XFMemory.h"

/* The registers have room for more */
#define NUM_TEXGENS MIN(xfmem.numTexGen.numTexGens, 8u)

/* A light as XF's memory has it */
struct light
{
   u32 reserved[3];
   u8 color[4]; /* alpha, blue, green and red */
   common_vec3_t cos_attenuation;
   common_vec3_t distance_attenuation;
   common_vec3_t position;
   common_vec3_t direction;
};

static const struct light *get_light(u32 index)
{
   return (const struct light *)(const void *)&xfmem.lights[index];
}

/* A row of a matrix, by x, y, z and 1 */
static INLINE float row4(const float *row, const common_vec3_t *v)
{
   return row[0] * v->x + row[1] * v->y + row[2] * v->z + row[3];
}

/* And by x, y, 1 and 1 */
static INLINE float row2(const float *row, const common_vec3_t *v)
{
   return row[0] * v->x + row[1] * v->y + row[2] + row[3];
}

static INLINE common_vec3_t transform_normal(const float *mtx, const common_vec3_t *v)
{
   return common_vec3_make(mtx[0] * v->x + mtx[1] * v->y + mtx[2] * v->z,
         mtx[3] * v->x + mtx[4] * v->y + mtx[5] * v->z,
         mtx[6] * v->x + mtx[7] * v->y + mtx[8] * v->z);
}

static void transform_position(const struct sw_input_vertex *in, struct sw_vertex *out)
{
   const float *const mtx = &xfmem.posMatrices[in->pos_mtx * 4];
   const float *const projection = xfmem.projection.rawProjection;
   const common_vec3_t view = common_vec3_make(
         row4(mtx, &in->position), row4(mtx + 4, &in->position), row4(mtx + 8, &in->position));
   out->view_position = view;
   if (xfmem.projection.type == PROJECTION_TYPE_PERSPECTIVE)
   {
      out->projected.x = projection[0] * view.x + projection[1] * view.z;
      out->projected.y = projection[2] * view.y + projection[3] * view.z;
      out->projected.z = (projection[4] * view.z + projection[5]) * (1.0f - (float)1e-7);
      out->projected.w = -view.z;
   }
   else
   {
      out->projected.x = projection[0] * view.x + projection[1];
      out->projected.y = projection[2] * view.y + projection[3];
      out->projected.z = projection[4] * view.z + projection[5];
      out->projected.w = 1;
   }
}

static void transform_normals(const struct sw_input_vertex *in, struct sw_vertex *out)
{
   const float *const mtx = &xfmem.normalMatrices[(in->pos_mtx & 31) * 3];
   int i;
   for (i = 0; i < 3; i++)
      out->normal[i] = transform_normal(mtx, &in->normal[i]);
   /* The first, which lighting takes, is made unit length. The others keep the matrix's scale,
    * which says how large the effect of an emboss map is: one matrix does for both. */
   out->normal[0] = common_vec3_normalized(out->normal[0]);
}

/* ---- lighting */

static INLINE float safe_divide(float n, float d)
{
   return d == 0 ? (n > 0 ? 1.0f : 0.0f) : n / d;
}

/* How strong a light is; *to_light, which is from the vertex, is given the length it counts with */
static float light_attenuation(const struct light *light, common_vec3_t *to_light,
      const common_vec3_t *normal, LitChannel channel)
{
   switch (channel.attnfunc)
   {
      case ATTENUATION_FUNC_SPEC:
      {
         float a;
         common_vec3_t powers;
         common_vec3_t distance = light->distance_attenuation;
         *to_light = common_vec3_normalized(*to_light);
         a = common_vec3_dot(*to_light, *normal) >= 0.0f ?
               sw_max_f(0.0f, common_vec3_dot(light->direction, *normal)) :
               0.0f;
         powers = common_vec3_make(1.0f, a, a * a);
         if (channel.diffusefunc != DIFFUSE_FUNC_NONE)
            distance = common_vec3_normalized(distance);
         return safe_divide(sw_max_f(0.0f, common_vec3_dot(powers, light->cos_attenuation)),
               common_vec3_dot(powers, distance));
      }
      case ATTENUATION_FUNC_SPOT:
      {
         const common_vec3_t *const c = &light->cos_attenuation;
         const common_vec3_t *const d = &light->distance_attenuation;
         const float distance2 = common_vec3_length_squared(*to_light);
         const float distance = sqrtf(distance2);
         float a;
         *to_light = common_vec3_div(*to_light, distance);
         a = sw_max_f(0.0f, common_vec3_dot(*to_light, light->direction));
         return safe_divide(sw_max_f(0.0f, c->x + (c->y * a) + (c->z * a * a)),
               d->x + (d->y * distance) + (d->z * distance2));
      }
      default:
         /* ATTENUATION_FUNC_NONE and ATTENUATION_FUNC_DIR */
         *to_light = common_vec3_normalized(*to_light);
         if (to_light->x == 0.0f && to_light->y == 0.0f && to_light->z == 0.0f)
            *to_light = *normal;
         return 1.0f;
   }
}

/* The strength of a light's color on a vertex, as an attenuation and what the angle does to it */
static float light_strength(
      const struct light *light, const struct sw_vertex *vertex, LitChannel channel, float *diffuse)
{
   common_vec3_t to_light = common_vec3_sub(light->position, vertex->view_position);
   const float attenuation = light_attenuation(light, &to_light, &vertex->normal[0], channel);
   *diffuse = common_vec3_dot(to_light, vertex->normal[0]);
   switch (channel.diffusefunc)
   {
      case DIFFUSE_FUNC_NONE:
         *diffuse = 1.0f;
         break;
      case DIFFUSE_FUNC_SIGN:
         break;
      case DIFFUSE_FUNC_CLAMP:
         *diffuse = sw_max_f(0.0f, *diffuse);
         break;
      default:
         common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
               "Invalid diffusefunc: %u", (unsigned)channel.diffusefunc);
         return 0.0f;
   }
   return attenuation;
}

/* A component of a color by the light there is of it, in bytes */
static INLINE u8 lit_component(u8 color, float light)
{
   const int value = sw_clamp_s32((s32)light, 0, 255);
   return (u8)((color * (value + (value >> 7))) >> 8);
}

/* A color channel, whose colors are alpha, blue, green and red */
static void light_channel(u32 index, const struct sw_input_vertex *in, struct sw_vertex *out)
{
   const LitChannel color = xfmem.color[index];
   const LitChannel alpha = xfmem.alpha[index];
   const u8 *const vertex_color = in->color[index];
   const u8 *const material = (const u8 *)&xfmem.matColor[index];
   const u8 *const ambient = (const u8 *)&xfmem.ambColor[index];
   const u8 *const from = color.matsource == MAT_SOURCE_VERTEX ? vertex_color : material;
   const u8 material_alpha = alpha.matsource == MAT_SOURCE_VERTEX ? vertex_color[0] :
                                                                    (u8)xfmem.matColor[index];
   u8 result[4];
   u32 mask;
   int i, c;

   if (color.enablelighting)
   {
      const u8 *const base = color.ambsource == AMB_SOURCE_VERTEX ? vertex_color : ambient;
      float light[4];
      for (c = 1; c < 4; c++)
         light[c] = base[c];
      mask = lit_channel_light_mask(color);
      for (i = 0; i < 8; i++)
      {
         const struct light *const source = get_light(i);
         float diffuse, strength;
         if (!(mask & (1 << i)))
            continue;
         strength = light_strength(source, out, color, &diffuse);
         strength *= diffuse;
         for (c = 1; c < 4; c++)
            light[c] += source->color[c] * strength;
      }
      for (c = 1; c < 4; c++)
         result[c] = lit_component(from[c], light[c]);
   }
   else
      memcpy(result, from, sizeof(result));

   result[0] = material_alpha;
   if (alpha.enablelighting)
   {
      float light = alpha.ambsource == AMB_SOURCE_VERTEX ? vertex_color[0] :
                                                           (u8)xfmem.ambColor[index];
      mask = lit_channel_light_mask(alpha);
      for (i = 0; i < 8; i++)
      {
         const struct light *const source = get_light(i);
         float diffuse, strength;
         if (!(mask & (1 << i)))
            continue;
         strength = light_strength(source, out, alpha, &diffuse);
         light += source->color[0] * strength * diffuse;
      }
      result[0] = lit_component(material_alpha, light);
   }

   for (c = 0; c < 4; c++)
      out->color[index][c] = result[3 - c];
}

/* ---- texture coordinates */

static INLINE float nan_to_one(float value)
{
   return value != value ? 1.0f : value;
}

static void transform_tex_coord(
      u32 index, TexMtxInfo info, const struct sw_input_vertex *in, struct sw_vertex *out)
{
   const float *const mtx = &xfmem.posMatrices[in->tex_mtx[index] * 4];
   common_vec3_t source;
   common_vec3_t coord;

   switch (info.sourcerow)
   {
      case SOURCE_ROW_GEOM:
         source = in->position;
         break;
      case SOURCE_ROW_NORMAL:
         source = in->normal[0];
         break;
      case SOURCE_ROW_BINORMAL_T:
         source = in->normal[1];
         break;
      case SOURCE_ROW_BINORMAL_B:
         source = in->normal[2];
         break;
      default:
      {
         /* SOURCE_ROW_TEX0 and on, and values there are none for */
         const common_vec2_t *const from = &in->tex_coords[(info.sourcerow - SOURCE_ROW_TEX0) & 7];
         source = common_vec3_make(from->x, from->y, 1.0f);
         break;
      }
   }
   /* One game has these in cutscenes: https://bugs.dolphin-emu.org/issues/11458 */
   source.x = nan_to_one(source.x);
   source.y = nan_to_one(source.y);
   source.z = nan_to_one(source.z);

   coord.z = 1.0f;
   if (info.inputform == TEX_INPUT_FORM_AB11)
   {
      coord.x = row2(mtx, &source);
      coord.y = row2(mtx + 4, &source);
      if (info.projection != TEX_SIZE_ST)
         coord.z = row2(mtx + 8, &source);
   }
   else
   {
      coord.x = row4(mtx, &source);
      coord.y = row4(mtx + 4, &source);
      if (info.projection != TEX_SIZE_ST)
         coord.z = row4(mtx + 8, &source);
   }

   if (xfmem.dualTexTrans.enabled)
   {
      const PostMtxInfo post = xfmem.postMtxInfo[index];
      const float *const post_mtx = &xfmem.postMatrices[post.index * 4];
      const common_vec3_t before = post.normalize ? common_vec3_normalized(coord) : coord;
      coord.x = row4(post_mtx, &before);
      coord.y = row4(post_mtx + 4, &before);
      coord.z = row4(post_mtx + 8, &before);
   }

   /* The GameCube seems to have a special case for a q of 0, which two games and a libogc example
    * show */
   if (coord.z == 0.0f)
   {
      coord.x = sw_clamp_f(coord.x / 2.0f, -1.0f, 1.0f);
      coord.y = sw_clamp_f(coord.y / 2.0f, -1.0f, 1.0f);
   }
   out->tex_coords[index] = coord;
}

static void make_tex_coords(const struct sw_input_vertex *in, struct sw_vertex *out)
{
   const u32 count = NUM_TEXGENS;
   u32 i;
   for (i = 0; i < count; i++)
   {
      const TexMtxInfo info = xfmem.texMtxInfo[i];
      switch (info.texgentype)
      {
         case TEX_GEN_TYPE_REGULAR:
            transform_tex_coord(i, info, in, out);
            break;
         case TEX_GEN_TYPE_EMBOSS_MAP:
         {
            const common_vec3_t *const from = &out->tex_coords[info.embosssourceshift];
            const common_vec3_t to_light = common_vec3_normalized(
                  common_vec3_sub(get_light(info.embosslightshift)->position, out->view_position));
            out->tex_coords[i] = common_vec3_make(
                  from->x + common_vec3_dot(to_light, out->normal[1]),
                  from->y + common_vec3_dot(to_light, out->normal[2]), from->z);
            break;
         }
         case TEX_GEN_TYPE_COLOR0:
         case TEX_GEN_TYPE_COLOR1:
         {
            const u8 *const color = out->color[info.texgentype == TEX_GEN_TYPE_COLOR1];
            out->tex_coords[i] = common_vec3_make(
                  (float)color[0] / 255.0f, (float)color[1] / 255.0f, 1.0f);
            break;
         }
         default:
            common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
                  "Bad tex gen type %u", (unsigned)info.texgentype);
            break;
      }
   }
   for (i = 0; i < count; i++)
   {
      out->tex_coords[i].x *= bpmem.texcoords[i].s.scale_minus_1 + 1;
      out->tex_coords[i].y *= bpmem.texcoords[i].t.scale_minus_1 + 1;
   }
}

void sw_transform_vertex(const struct sw_input_vertex *in, struct sw_vertex *out)
{
   u32 i;
   transform_position(in, out);
   transform_normals(in, out);
   for (i = 0; i < NUM_XF_COLOR_CHANNELS; i++)
      light_channel(i, in, out);
   make_tex_coords(in, out);
}
