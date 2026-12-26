/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The vertex loader without generated code: a list of functions, each of which decodes one
 * component of a vertex. */

#include "VideoCommon/VertexLoader.h"

#include <string.h>

#include "Common/Inline.h"
#include "Common/Swap.h"
#include "VideoCommon/VertexLoaderManager.h"

/* ---- Reading and writing */

static DOLPHIN_FORCE_INLINE void soft_write(vertex_loader_t *loader, u32 value)
{
   memcpy(loader->soft.dst, &value, sizeof(value));
   loader->soft.dst += sizeof(value);
}

static DOLPHIN_FORCE_INLINE u32 soft_float_bits(float value)
{
   u32 bits;
   memcpy(&bits, &value, sizeof(bits));
   return bits;
}

/* Value @i of those at @data, as a float's bits: whole numbers scaled, floats as they are */
static DOLPHIN_FORCE_INLINE u32 soft_value(
      const u8 *data, ComponentFormat format, u32 i, float scale)
{
   switch (format)
   {
   case COMPONENT_FORMAT_UBYTE:
      return soft_float_bits((float)data[i] * scale);
   case COMPONENT_FORMAT_BYTE:
      return soft_float_bits((float)(s8)data[i] * scale);
   case COMPONENT_FORMAT_USHORT:
      return soft_float_bits((float)common_read_be16(data + i * 2) * scale);
   case COMPONENT_FORMAT_SHORT:
      return soft_float_bits((float)(s16)common_read_be16(data + i * 2) * scale);
   default:
      return common_read_be32(data + i * 4);
   }
}

/* An element's place in its array, by the index that comes next */
static DOLPHIN_FORCE_INLINE const u8 *soft_read_index(
      vertex_loader_t *loader, VertexComponentFormat type, u32 array, bool *all_ones)
{
   u32 index;
   if (type == VERTEX_COMPONENT_FORMAT_INDEX8)
   {
      index = loader->soft.src[0];
      *all_ones = index == 0xFF;
      loader->soft.src += 1;
   }
   else
   {
      index = common_read_be16(loader->soft.src);
      *all_ones = index == 0xFFFF;
      loader->soft.src += 2;
   }
   return vlm_cached_arraybases[array] + index * g_main_cp_state.array_strides[array];
}

/* The @size bytes of an element: those that come next, or where their index says */
static DOLPHIN_FORCE_INLINE const u8 *soft_read_element(
      vertex_loader_t *loader, VertexComponentFormat type, u32 array, u32 size, bool *all_ones)
{
   const u8 *data;
   if (type != VERTEX_COMPONENT_FORMAT_DIRECT)
      return soft_read_index(loader, type, array, all_ones);
   data = loader->soft.src;
   loader->soft.src += size;
   *all_ones = false;
   return data;
}

/* ---- The components: each is inlined with constants into the functions below */

static DOLPHIN_FORCE_INLINE void soft_position(
      vertex_loader_t *loader, VertexComponentFormat type, ComponentFormat format, u32 count)
{
   const u8 *const data = soft_read_element(
         loader, type, CP_ARRAY_POSITION, component_format_size(format) * count,
         &loader->soft.skip);
   const float scale = loader->soft.pos_scale;
   u32 i;

   for (i = 0; i < count; i++)
   {
      const u32 value = soft_value(data, format, i, scale);
      if (loader->soft.remaining < 3 && !loader->soft.skip)
         memcpy(&vlm_position_cache[loader->soft.remaining][i], &value, sizeof(value));
      soft_write(loader, value);
   }
}

/* @first of @count vectors, of the normal, tangent and binormal in this order */
static DOLPHIN_FORCE_INLINE void soft_vectors(
      vertex_loader_t *loader, const u8 *data, ComponentFormat format, u32 first, u32 count)
{
   const float scale = format == COMPONENT_FORMAT_UBYTE  ? 1.0f / (1 << 7) :
                       format == COMPONENT_FORMAT_BYTE   ? 1.0f / (1 << 6) :
                       format == COMPONENT_FORMAT_USHORT ? 1.0f / (1 << 15) :
                                                           1.0f / (1 << 14);
   u32 i;

   for (i = first * 3; i < (first + count) * 3; i++)
   {
      const u32 value = soft_value(data, format, i, scale);
      if (loader->soft.remaining == 0 && !loader->soft.skip)
      {
         float *const cache = i < 3 ? vlm_normal_cache :
                              i < 6 ? vlm_tangent_cache :
                                      vlm_binormal_cache;
         memcpy(&cache[i % 3], &value, sizeof(value));
      }
      soft_write(loader, value);
   }
}

static DOLPHIN_FORCE_INLINE void soft_normal(
      vertex_loader_t *loader, VertexComponentFormat type, ComponentFormat format, u32 count)
{
   bool all_ones;
   const u8 *const data = soft_read_element(
         loader, type, CP_ARRAY_NORMAL, component_format_size(format) * count * 3, &all_ones);
   soft_vectors(loader, data, format, 0, count);
}

/* An index for each vector, which are still behind one another there */
static DOLPHIN_FORCE_INLINE void soft_normal_index3(
      vertex_loader_t *loader, VertexComponentFormat type, ComponentFormat format, u32 count)
{
   bool all_ones;
   u32 i;
   for (i = 0; i < count; i++)
      soft_vectors(
            loader, soft_read_index(loader, type, CP_ARRAY_NORMAL, &all_ones), format, i, 1);
}

static DOLPHIN_FORCE_INLINE void soft_tex_coord(
      vertex_loader_t *loader, VertexComponentFormat type, ComponentFormat format, u32 count)
{
   const int index = loader->soft.tc_index++;
   const float scale = loader->soft.tc_scale[index];
   bool all_ones;
   const u8 *const data = soft_read_element(
         loader, type, CP_ARRAY_TEXCOORD0 + index, component_format_size(format) * count,
         &all_ones);
   u32 i;
   for (i = 0; i < count; i++)
      soft_write(loader, soft_value(data, format, i, scale));
}

static DOLPHIN_FORCE_INLINE void soft_color(
      vertex_loader_t *loader, VertexComponentFormat type, ColorFormat format)
{
   const u32 opaque = 0xFF000000;
   const u32 size   = format == COLOR_FORMAT_RGB565 || format == COLOR_FORMAT_RGBA4444 ? 2 :
                      format == COLOR_FORMAT_RGB888 || format == COLOR_FORMAT_RGBA6666 ? 3 : 4;
   const int index  = loader->soft.color_index++;
   bool all_ones;
   const u8 *const data = soft_read_element(
         loader, type, CP_ARRAY_COLOR0 + index, size, &all_ones);
   u32 value;
   u32 color;

   switch (format)
   {
   case COLOR_FORMAT_RGB565:
      /* RRRRRGGG GGGBBBBB */
      value  = common_read_be16(data);
      color  = (value >> 8) & 0x0000F8;
      color |= (value << 5) & 0x00FC00;
      color |= (value << 19) & 0xF80000;
      color |= (color >> 5) & 0x070007;
      color |= (color >> 6) & 0x000300;
      color |= opaque;
      break;
   case COLOR_FORMAT_RGBA4444:
      /* RRRRGGGG BBBBAAAA */
      color  = data[0] >> 4;
      color |= (u32)(data[0] & 0xF) << 8;
      color |= (u32)(data[1] >> 4) << 16;
      color |= (u32)(data[1] & 0xF) << 24;
      color |= color << 4;
      break;
   case COLOR_FORMAT_RGBA6666:
      /* RRRRRRGG GGGGBBBB BBAAAAAA */
      value  = common_read_be24(data);
      color  = (value >> 16) & 0x000000FC;
      color |= (value >> 2) & 0x0000FC00;
      color |= (value << 12) & 0x00FC0000;
      color |= (value << 26) & 0xFC000000;
      color |= (color >> 6) & 0x03030303;
      break;
   default:
      memcpy(&color, data, sizeof(color));
      if (format != COLOR_FORMAT_RGBA8888)
         color |= opaque;
      break;
   }
   soft_write(loader, color);
}

/* ---- The functions, and which is for what: by type, then by format */

#define SOFT_FUNCTION(name, body, type, format, count) \
   static void name(vertex_loader_t *loader) { body(loader, type, format, count); }

#define SOFT_FORMATS(name, body, type, count) \
   SOFT_FUNCTION(name##_u8, body, type, COMPONENT_FORMAT_UBYTE, count) \
   SOFT_FUNCTION(name##_s8, body, type, COMPONENT_FORMAT_BYTE, count) \
   SOFT_FUNCTION(name##_u16, body, type, COMPONENT_FORMAT_USHORT, count) \
   SOFT_FUNCTION(name##_s16, body, type, COMPONENT_FORMAT_SHORT, count) \
   SOFT_FUNCTION(name##_float, body, type, COMPONENT_FORMAT_FLOAT, count)

#define SOFT_ROW(name) \
   { \
      name##_u8, name##_s8, name##_u16, name##_s16, name##_float, name##_float, name##_float, \
            name##_float \
   }

#define SOFT_INDEXED(name, body, count) \
   SOFT_FORMATS(name##_index8, body, VERTEX_COMPONENT_FORMAT_INDEX8, count) \
   SOFT_FORMATS(name##_index16, body, VERTEX_COMPONENT_FORMAT_INDEX16, count)

#define SOFT_TABLE(name, body, count) \
   SOFT_FORMATS(name##_direct, body, VERTEX_COMPONENT_FORMAT_DIRECT, count) \
   SOFT_INDEXED(name, body, count) \
   static const vertex_loader_stage_t name##_table[4][8] = {{NULL}, SOFT_ROW(name##_direct), \
         SOFT_ROW(name##_index8), SOFT_ROW(name##_index16)};

SOFT_TABLE(soft_position_xy, soft_position, 2)
SOFT_TABLE(soft_position_xyz, soft_position, 3)
SOFT_TABLE(soft_normal_n, soft_normal, 1)
SOFT_TABLE(soft_normal_ntb, soft_normal, 3)
SOFT_TABLE(soft_tex_coord_s, soft_tex_coord, 1)
SOFT_TABLE(soft_tex_coord_st, soft_tex_coord, 2)

SOFT_INDEXED(soft_normal_ntb3, soft_normal_index3, 3)
static const vertex_loader_stage_t soft_normal_ntb3_table[4][8] = {
      {NULL}, {NULL}, SOFT_ROW(soft_normal_ntb3_index8), SOFT_ROW(soft_normal_ntb3_index16)};

#define SOFT_COLOR(name, type, format) \
   static void name(vertex_loader_t *loader) { soft_color(loader, type, format); }

#define SOFT_COLORS(name, type) \
   SOFT_COLOR(name##_565, type, COLOR_FORMAT_RGB565) \
   SOFT_COLOR(name##_888, type, COLOR_FORMAT_RGB888) \
   SOFT_COLOR(name##_888x, type, COLOR_FORMAT_RGB888X) \
   SOFT_COLOR(name##_4444, type, COLOR_FORMAT_RGBA4444) \
   SOFT_COLOR(name##_6666, type, COLOR_FORMAT_RGBA6666) \
   SOFT_COLOR(name##_8888, type, COLOR_FORMAT_RGBA8888)

#define SOFT_COLOR_ROW(name) \
   { \
      name##_565, name##_888, name##_888x, name##_4444, name##_6666, name##_8888 \
   }

SOFT_COLORS(soft_color_direct, VERTEX_COMPONENT_FORMAT_DIRECT)
SOFT_COLORS(soft_color_index8, VERTEX_COMPONENT_FORMAT_INDEX8)
SOFT_COLORS(soft_color_index16, VERTEX_COMPONENT_FORMAT_INDEX16)
static const vertex_loader_stage_t soft_color_table[4][6] = {{NULL},
      SOFT_COLOR_ROW(soft_color_direct), SOFT_COLOR_ROW(soft_color_index8),
      SOFT_COLOR_ROW(soft_color_index16)};

/* ---- The other stages */

static void soft_position_matrix(vertex_loader_t *loader)
{
   const u32 index = *loader->soft.src++ & 0x3F;
   if (loader->soft.remaining < 3)
      vlm_position_matrix_index_cache[loader->soft.remaining] = index;
   soft_write(loader, index);
}

/* A position that is not there: it is what comes next, which stays there */
static void soft_position_unread(vertex_loader_t *loader)
{
   const u32 count = loader->vtx_attr.g0.PosElements == COORD_COMPONENT_COUNT_XY ? 2 : 3;
   loader->soft.src -= component_format_size(loader->vtx_attr.g0.PosFormat) * count;
}

static void soft_tex_matrix_read(vertex_loader_t *loader)
{
   loader->soft.tex_mtx[loader->soft.tex_mtx_read++] = *loader->soft.src++ & 0x3F;
}

static void soft_tex_matrix_write(vertex_loader_t *loader)
{
   const float index = (float)loader->soft.tex_mtx[loader->soft.tex_mtx_write++];
   soft_write(loader, soft_float_bits(index));
}

/* behind one coordinate, or none */
static void soft_tex_matrix_write_2(vertex_loader_t *loader)
{
   soft_write(loader, 0);
   soft_tex_matrix_write(loader);
}

static void soft_tex_matrix_write_3(vertex_loader_t *loader)
{
   soft_write(loader, 0);
   soft_tex_matrix_write_2(loader);
}

/* Past a color or a coordinate that is not there, for the next to find its array */
static void soft_color_step(vertex_loader_t *loader)
{
   loader->soft.color_index++;
}

static void soft_tex_coord_step(vertex_loader_t *loader)
{
   loader->soft.tc_index++;
}

/* A color of a format there is not: black, its index passed over */
static void soft_color_invalid_index8(vertex_loader_t *loader)
{
   loader->soft.src += 1;
   loader->soft.color_index++;
   soft_write(loader, 0);
}

static void soft_color_invalid_index16(vertex_loader_t *loader)
{
   loader->soft.src += 2;
   loader->soft.color_index++;
   soft_write(loader, 0);
}

static void soft_color_invalid_direct(vertex_loader_t *loader)
{
   loader->soft.color_index++;
   soft_write(loader, 0);
}

/* The next vertex goes over this one when it is left out */
static void soft_skip(vertex_loader_t *loader)
{
   if (loader->soft.skip)
   {
      loader->soft.dst -= loader->native_vtx_decl.stride;
      loader->soft.skipped++;
   }
}

/* ---- The loader */

static void soft_add(vertex_loader_t *loader, vertex_loader_stage_t stage)
{
   loader->soft.stages[loader->soft.num_stages++] = stage;
}

static vertex_loader_stage_t soft_color_stage(VertexComponentFormat type, ColorFormat format)
{
   if (format <= COLOR_FORMAT_RGBA8888)
      return soft_color_table[type][format];
   return type == VERTEX_COMPONENT_FORMAT_INDEX8  ? soft_color_invalid_index8 :
          type == VERTEX_COMPONENT_FORMAT_INDEX16 ? soft_color_invalid_index16 :
                                                    soft_color_invalid_direct;
}

/* An attribute at *offset, which moves past it */
static void soft_attribute(struct gfx_attribute *attribute, ComponentFormat type, int components,
      bool integer, int *offset)
{
   attribute->type       = type;
   attribute->components = components;
   attribute->offset     = *offset;
   attribute->enable     = true;
   attribute->integer    = integer;
   *offset += type == COMPONENT_FORMAT_FLOAT ? components * 4 : 4;
}

void vertex_loader_soft_init(vertex_loader_t *loader)
{
   struct gfx_vertex_decl *const decl = &loader->native_vtx_decl;
   const TVtxDesc desc                = loader->vtx_desc;
   const VAT *const vat               = &loader->vtx_attr;
   const bool has_position            = desc.low.Position != VERTEX_COMPONENT_FORMAT_NOT_PRESENT;
   const VertexComponentFormat position =
         has_position ? desc.low.Position : VERTEX_COMPONENT_FORMAT_DIRECT;
   int offset = 0;
   u32 i;

   loader->soft.pos_scale = vat->g0.ByteDequant ? 1.0f / (1U << vat->g0.PosFrac) : 1.0f;
   for (i = 0; i < VTX_DESC_TEX_COORDS; i++)
      loader->soft.tc_scale[i] = vat->g0.ByteDequant ? 1.0f / (1U << vat_tex_frac(vat, i)) : 1.0f;

   if (desc.low.PosMatIdx)
   {
      soft_add(loader, soft_position_matrix);
      soft_attribute(&decl->posmtx, COMPONENT_FORMAT_UBYTE, 4, true, &offset);
   }
   for (i = 0; i < VTX_DESC_TEX_COORDS; i++)
   {
      if (vtx_desc_tex_matrix_index(desc, i))
         soft_add(loader, soft_tex_matrix_read);
   }

   if (vat->g0.PosElements == COORD_COMPONENT_COUNT_XY)
   {
      soft_add(loader, soft_position_xy_table[position][vat->g0.PosFormat]);
      soft_attribute(&decl->position, COMPONENT_FORMAT_FLOAT, 2, false, &offset);
   }
   else
   {
      soft_add(loader, soft_position_xyz_table[position][vat->g0.PosFormat]);
      soft_attribute(&decl->position, COMPONENT_FORMAT_FLOAT, 3, false, &offset);
   }
   if (!has_position)
      soft_add(loader, soft_position_unread);

   if (desc.low.Normal != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
   {
      const bool ntb = vat->g0.NormalElements == NORMAL_COMPONENT_COUNT_NTB;
      if (!ntb)
         soft_add(loader, soft_normal_n_table[desc.low.Normal][vat->g0.NormalFormat]);
      else if (vat->g0.NormalIndex3 && vertex_component_is_indexed(desc.low.Normal))
         soft_add(loader, soft_normal_ntb3_table[desc.low.Normal][vat->g0.NormalFormat]);
      else
         soft_add(loader, soft_normal_ntb_table[desc.low.Normal][vat->g0.NormalFormat]);
      for (i = 0; i < (ntb ? 3u : 1u); i++)
         soft_attribute(&decl->normals[i], COMPONENT_FORMAT_FLOAT, 3, false, &offset);
   }

   for (i = 0; i < VTX_DESC_COLORS; i++)
   {
      const VertexComponentFormat type = vtx_desc_color(desc, i);
      if (type == VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
      {
         soft_add(loader, soft_color_step);
         continue;
      }
      soft_add(loader, soft_color_stage(type, vat_color_format(vat, i)));
      soft_attribute(&decl->colors[i], COMPONENT_FORMAT_UBYTE, 4, false, &offset);
   }

   for (i = 0; i < VTX_DESC_TEX_COORDS; i++)
   {
      const VertexComponentFormat type = vtx_desc_tex_coord(desc, i);
      const ComponentFormat format     = vat_tex_format(vat, i);
      const bool st                    = vat_tex_elements(vat, i) == TEX_COMPONENT_COUNT_ST;
      const bool matrix                = vtx_desc_tex_matrix_index(desc, i);

      if (type != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
      {
         soft_add(loader,
               st ? soft_tex_coord_st_table[type][format] : soft_tex_coord_s_table[type][format]);
      }
      else if ((desc.high.Hex & 0xFFFF) >> (2 * i))
         soft_add(loader, soft_tex_coord_step);

      /* the matrix index is always the third */
      if (matrix)
      {
         soft_add(loader, type == VERTEX_COMPONENT_FORMAT_NOT_PRESENT ? soft_tex_matrix_write_3 :
                          st ? soft_tex_matrix_write : soft_tex_matrix_write_2);
         soft_attribute(&decl->texcoords[i], COMPONENT_FORMAT_FLOAT, 3, false, &offset);
      }
      else if (type != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
         soft_attribute(&decl->texcoords[i], COMPONENT_FORMAT_FLOAT, st ? 2 : 1, false, &offset);
   }

   if (vertex_component_is_indexed(desc.low.Position))
      soft_add(loader, soft_skip);

   decl->stride = offset;
}

int vertex_loader_soft_run(vertex_loader_t *loader, const u8 *src, u8 *dst, int count)
{
   const vertex_loader_stage_t *const end = loader->soft.stages + loader->soft.num_stages;

   loader->soft.src     = src;
   loader->soft.dst     = dst;
   loader->soft.skipped = 0;
   for (loader->soft.remaining = count - 1; loader->soft.remaining >= 0; loader->soft.remaining--)
   {
      const vertex_loader_stage_t *stage;
      loader->soft.tc_index      = 0;
      loader->soft.color_index   = 0;
      loader->soft.tex_mtx_write = 0;
      loader->soft.tex_mtx_read  = 0;
      for (stage = loader->soft.stages; stage != end; stage++)
         (*stage)(loader);
   }
   return count - loader->soft.skipped;
}
