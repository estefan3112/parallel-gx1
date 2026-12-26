/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/VertexLoaderManager.h"

#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Core/HW/Memmap.h"
#include "Core/SystemC.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/CPUCull.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/IndexGenerator.h"
#include "VideoCommon/UidTable.h"
#include "VideoCommon/VertexManager.h"
#include "VideoCommon/VertexShaderManager.h"
#include "VideoCommon/VideoC.h"
#include "VideoCommon/VideoConfigC.h"
#include "VideoCommon/XFMemory.h"

#define CACHE_ALIGNED __attribute__((aligned(16)))

u32 vlm_position_matrix_index_cache[3];
CACHE_ALIGNED float vlm_position_cache[3][4];
CACHE_ALIGNED float vlm_normal_cache[4];
CACHE_ALIGNED float vlm_tangent_cache[4];
CACHE_ALIGNED float vlm_binormal_cache[4];

u32 vlm_current_components;
u8 *vlm_cached_arraybases[NUM_VERTEX_COMPONENT_ARRAYS];

u8 vlm_main_vat_dirty;
u8 vlm_preprocess_vat_dirty;
bool vlm_bases_dirty;
bool vlm_needs_cp_xf_consistency_check;
vertex_loader_t *vlm_main_loaders[CP_NUM_VAT_REG];
u32 vlm_preprocess_vertex_sizes[CP_NUM_VAT_REG];

/* Every loader made so far, in lists by the hash of their uid */
#define LOADER_BUCKETS 1024
static vertex_loader_t *s_loaders[LOADER_BUCKETS];

/* Each struct gfx_vertex_decl's struct gfx_vertex_format, owned here */
static struct uid_table s_native_formats;
static struct gfx_vertex_format *s_current_format;

/* ---- Starting and ending */

void vlm_init(void)
{
   /* none left from an earlier game */
   vlm_clear();
   vlm_mark_all_dirty();
   vertex_loader_pools_init();
}

void vlm_clear_native_formats(void)
{
   struct uid_table_value *value;
   vertex_loader_t *loader;
   const void *key;
   size_t cursor = 0;
   u32 i;

   for (i = 0; i < LOADER_BUCKETS; i++)
   {
      for (loader = s_loaders[i]; loader; loader = loader->next)
         loader->native_vertex_format = NULL;
   }
   while ((value = uid_table_next(&s_native_formats, &cursor, &key)))
      gfx_vertex_format_delete((struct gfx_vertex_format*)value->object);
   uid_table_clear(&s_native_formats);
   s_current_format = NULL;
   /* each VAT's loader looked up again on its next draw, and given a format there */
   vlm_mark_all_dirty();
}

void vlm_clear(void)
{
   u32 i;
   vlm_clear_native_formats();
   for (i = 0; i < LOADER_BUCKETS; i++)
   {
      while (s_loaders[i])
      {
         vertex_loader_t *const loader = s_loaders[i];
         s_loaders[i]                  = loader->next;
         vertex_loader_delete(loader);
      }
   }
   memset(vlm_main_loaders, 0, sizeof(vlm_main_loaders));
   vertex_loader_pools_free();
   uid_table_free(&s_native_formats);
}

void vlm_mark_all_dirty(void)
{
   vlm_bases_dirty                   = true;
   vlm_main_vat_dirty                = 0xFF;
   vlm_preprocess_vat_dirty          = 0xFF;
   vlm_needs_cp_xf_consistency_check = true;
}

/* ---- The arrays */

static void update_array_pointer(
      struct memory_manager *memory, VertexComponentFormat attribute, u32 array)
{
   /* Some games put invalid addresses into the bases of arrays they do not use (see issue 8591),
    * so only those that are looked at are taken. */
   if (vertex_component_is_indexed(attribute))
   {
      u8 *const base =
            mem_get_pointer_for_range(memory, g_main_cp_state.array_bases[array], sizeof(u32));
      if (base)
         vlm_cached_arraybases[array] = base;
   }
}

void vlm_update_vertex_array_pointers(void)
{
   struct memory_manager *const memory = core_system_memory(core_system_instance());
   const TVtxDesc desc                 = g_main_cp_state.vtx_desc;
   u32 i;

   /* the 4 arrays after these are for loading XF registers */
   update_array_pointer(memory, desc.low.Position, CP_ARRAY_POSITION);
   update_array_pointer(memory, desc.low.Normal, CP_ARRAY_NORMAL);
   for (i = 0; i < VTX_DESC_COLORS; i++)
      update_array_pointer(memory, vtx_desc_color(desc, i), CP_ARRAY_COLOR0 + i);
   for (i = 0; i < VTX_DESC_TEX_COORDS; i++)
      update_array_pointer(memory, vtx_desc_tex_coord(desc, i), CP_ARRAY_TEXCOORD0 + i);

   vlm_bases_dirty = false;
}

/* ---- The native formats */

struct gfx_vertex_format *vlm_get_or_create_matching_format(const struct gfx_vertex_decl *decl)
{
   struct uid_table_value *value;
   if (!s_native_formats.key_size)
      uid_table_init(&s_native_formats, sizeof(*decl));
   value = uid_table_get(&s_native_formats, decl);
   if (!value)
      return NULL;
   /* made once: one that failed stays without */
   if (!value->object && !value->pending)
   {
      value->object  = gfx_create_vertex_format(decl);
      value->pending = 1;
   }
   return (struct gfx_vertex_format*)value->object;
}

/* Member by member, as the padding is part of what a format is found by */
static void uber_attribute(struct gfx_attribute *attribute, const struct gfx_attribute *source,
      ComponentFormat type, int components, bool integer)
{
   attribute->type       = source->enable ? source->type : type;
   attribute->components = source->enable ? source->components : components;
   attribute->offset     = source->enable ? source->offset : 0;
   attribute->enable     = true;
   attribute->integer    = source->enable ? source->integer : integer;
}

struct gfx_vertex_format *vlm_get_uber_vertex_format(const struct gfx_vertex_decl *decl)
{
   struct gfx_vertex_decl uber;
   u32 i;

   memset(&uber, 0, sizeof(uber));
   uber.stride = decl->stride;
   uber_attribute(&uber.position, &decl->position, COMPONENT_FORMAT_FLOAT, 1, false);
   for (i = 0; i < ARRAY_SIZE(uber.normals); i++)
      uber_attribute(&uber.normals[i], &decl->normals[i], COMPONENT_FORMAT_FLOAT, 1, false);
   for (i = 0; i < ARRAY_SIZE(uber.colors); i++)
      uber_attribute(&uber.colors[i], &decl->colors[i], COMPONENT_FORMAT_UBYTE, 4, false);
   for (i = 0; i < ARRAY_SIZE(uber.texcoords); i++)
      uber_attribute(&uber.texcoords[i], &decl->texcoords[i], COMPONENT_FORMAT_FLOAT, 1, false);
   uber_attribute(&uber.posmtx, &decl->posmtx, COMPONENT_FORMAT_UBYTE, 1, true);
   return vlm_get_or_create_matching_format(&uber);
}

struct gfx_vertex_format *vlm_get_current_vertex_format(void)
{
   return s_current_format;
}

const struct gfx_vertex_format *vertex_loader_current_format(void)
{
   return s_current_format;
}

/* ---- The loaders */

vertex_loader_t *vlm_find_loader(u32 vtx_attr_group)
{
   const TVtxDesc desc  = g_main_cp_state.vtx_desc;
   const VAT *const vat = &g_main_cp_state.vtx_attr[vtx_attr_group];
   vertex_loader_t *loader;
   vertex_loader_uid_t uid;
   u32 hash = 0xFFFFFFFF;
   u32 i;

   uid.vid[0] = desc.low.Hex;
   uid.vid[1] = desc.high.Hex;
   uid.vid[2] = vat->g0.Hex;
   uid.vid[3] = vat->g1.Hex;
   uid.vid[4] = vat->g2.Hex;
   for (i = 0; i < ARRAY_SIZE(uid.vid); i++)
      hash = hash * 137 + uid.vid[i];
   hash %= LOADER_BUCKETS;

   for (loader = s_loaders[hash]; loader; loader = loader->next)
   {
      if (!memcmp(&loader->uid, &uid, sizeof(uid)))
         break;
   }
   if (!loader)
   {
      loader = vertex_loader_new(desc, vat);
      if (!loader)
         return NULL;
      loader->uid     = uid;
      loader->next    = s_loaders[hash];
      s_loaders[hash] = loader;
   }
   if (!loader->native_vertex_format)
      loader->native_vertex_format = vlm_get_or_create_matching_format(&loader->native_vtx_decl);

   vlm_main_loaders[vtx_attr_group] = loader;
   vlm_main_vat_dirty &= ~COMMON_BIT(vtx_attr_group);
   return loader;
}

u32 vlm_find_preprocess_vertex_size(u32 vtx_attr_group)
{
   const u32 size = vertex_loader_get_vertex_size(
         g_preprocess_cp_state.vtx_desc, &g_preprocess_cp_state.vtx_attr[vtx_attr_group]);
   vlm_preprocess_vertex_sizes[vtx_attr_group] = size;
   vlm_preprocess_vat_dirty &= ~COMMON_BIT(vtx_attr_group);
   return size;
}

/* ---- The draws */

static void warn_format(const char *what, u32 number, u32 format, u32 vtx_attr_group)
{
   const VAT *const vat = &g_main_cp_state.vtx_attr[vtx_attr_group];
   common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
         "Invalid %s %u format %u for VAT %u - %08x %08x %08x", what, (unsigned)number,
         (unsigned)format, (unsigned)vtx_attr_group, vat->g0.Hex, vat->g1.Hex, vat->g2.Hex);
}

/* Whether the CP and the XF are set up for the same vertices */
static void check_cp_configuration(u32 vtx_attr_group)
{
   const TVtxDesc desc  = g_main_cp_state.vtx_desc;
   const VAT *const vat = &g_main_cp_state.vtx_attr[vtx_attr_group];
   u32 cp_colors        = 0;
   u32 cp_tex_coords    = 0;
   u32 cp_normals;
   u32 xf_normals;
   u32 i;

   for (i = 0; i < VTX_DESC_COLORS; i++)
      cp_colors += vtx_desc_color(desc, i) != VERTEX_COMPONENT_FORMAT_NOT_PRESENT;
   for (i = 0; i < VTX_DESC_TEX_COORDS; i++)
      cp_tex_coords += vtx_desc_tex_coord(desc, i) != VERTEX_COMPONENT_FORMAT_NOT_PRESENT;

   if (desc.low.Normal == VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
      cp_normals = 0;
   else
      cp_normals = vat->g0.NormalElements == NORMAL_COMPONENT_COUNT_NTB ? 3 : 1;

   /* the invalid one counts as 3: see https://bugs.dolphin-emu.org/issues/13070 */
   xf_normals = xfmem.invtxspec.numnormals == NORMAL_COUNT_NONE   ? 0 :
                xfmem.invtxspec.numnormals == NORMAL_COUNT_NORMAL ? 1 : 3;

   if (cp_colors != xfmem.invtxspec.numcolors || cp_normals != xf_normals ||
         cp_tex_coords != xfmem.invtxspec.numtextures)
   {
      /* It goes on, as something may still be drawn right. A console seems to hang. */
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Mismatched configuration between CP and XF stages - %u/%u colors, %u/%u "
            "normals, %u/%u texture coordinates. Please report on the issue tracker.\n\n"
            "VCD: %08x %08x\nVAT %u: %08x %08x %08x\nXF vertex spec: %08x",
            (unsigned)cp_colors, (unsigned)xfmem.invtxspec.numcolors, (unsigned)cp_normals,
            (unsigned)xf_normals, (unsigned)cp_tex_coords, (unsigned)xfmem.invtxspec.numtextures,
            desc.low.Hex, desc.high.Hex, (unsigned)vtx_attr_group, vat->g0.Hex, vat->g1.Hex,
            vat->g2.Hex, xfmem.invtxspec.hex);
   }

   if (g_main_cp_state.matrix_index_a.Hex != xfmem.MatrixIndexA.Hex ||
         g_main_cp_state.matrix_index_b.Hex != xfmem.MatrixIndexB.Hex)
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Mismatched matrix index configuration between CP and XF stages - "
            "index A: %08x/%08x, index B %08x/%08x.",
            g_main_cp_state.matrix_index_a.Hex, xfmem.MatrixIndexA.Hex,
            g_main_cp_state.matrix_index_b.Hex, xfmem.MatrixIndexB.Hex);
   }

   if (vat->g0.PosFormat >= COMPONENT_FORMAT_INVALID_FLOAT5)
      warn_format("position", 0, vat->g0.PosFormat, vtx_attr_group);
   if (vat->g0.NormalFormat >= COMPONENT_FORMAT_INVALID_FLOAT5)
      warn_format("normal", 0, vat->g0.NormalFormat, vtx_attr_group);
   for (i = 0; i < VTX_DESC_TEX_COORDS; i++)
   {
      if (vat_tex_format(vat, i) >= COMPONENT_FORMAT_INVALID_FLOAT5)
         warn_format("texture coordinate", i, vat_tex_format(vat, i), vtx_attr_group);
   }
   for (i = 0; i < VTX_DESC_COLORS; i++)
   {
      if (vat_color_format(vat, i) > COLOR_FORMAT_RGBA8888)
         warn_format("color", i, vat_color_format(vat, i), vtx_attr_group);
   }
}

/* Whether a draw may be made of several: only where each primitive has its own vertices */
static bool can_split(u32 primitive)
{
   return primitive == PRIM_QUADS || primitive == PRIM_QUADS_2 || primitive == PRIM_TRIANGLES ||
          primitive == PRIM_LINES || primitive == PRIM_POINTS;
}

void vlm_run_vertices(
      vertex_loader_t *loader, u32 vtx_attr_group, u32 primitive, u32 count, const u8 *src)
{
   /* at most 16383, and this divides by 3 and 4 */
   const u32 max_vertices = 16380;
   const bool triangles   = primitive < PRIM_LINES;
   u32 stride;
   bool cull_all;
   bool can_cpu_cull;

   if (!loader || !count)
      return;

   if (vlm_needs_cp_xf_consistency_check)
   {
      check_cp_configuration(vtx_attr_group);
      vlm_needs_cp_xf_consistency_check = false;
   }

   /* the backend could not make it: there is nothing to draw with */
   if (!loader->native_vertex_format)
      return;

   /* another format does not go into the same draw */
   if (loader->native_vertex_format != s_current_format ||
         loader->native_components != vlm_current_components)
   {
      vertex_manager_flush();
      s_current_format       = loader->native_vertex_format;
      vlm_current_components = loader->native_components;
      vsm_set_vertex_format(core_system_vertex_shader_manager(core_system_instance()),
            loader->native_components, &loader->native_vtx_decl);
   }

   /* CPU culling is faster by encoding fewer GPU commands, not by sending less data, so it is only
    * of use where it may save a flush. */
   can_cpu_cull =
         g_ActiveConfig.bCPUCull && triangles && !vertex_manager_has_sendable_vertices();
   /* Those of which every side is culled are decoded too, for the slope zfreeze refers to. */
   cull_all = triangles && bpmem.genMode.cull_mode == CULL_MODE_ALL;

   stride = (u32)loader->native_vtx_decl.stride;
   do
   {
      const u32 run = can_split(primitive) && count > max_vertices ? max_vertices : count;
      u8 *const dst = vertex_manager_prepare_for_vertices(
            primitive, run, stride, cull_all || can_cpu_cull);
      const u32 loaded = (u32)vertex_loader_run(loader, src, dst, (int)run);

      count -= run;
      src += loader->vertex_size * run;

      /* These went to the CPU's memory: where some are seen after all, they are drawn, and copied
       * to the GPU's, which is slow to read them back from. */
      if (can_cpu_cull && !cull_all &&
            !cpu_cull_all_culled(
                  &loader->native_vtx_decl, primitive, dst, loaded))
      {
         memmove(vertex_manager_disable_cull_all(stride), dst, loaded * stride);
         can_cpu_cull = false;
      }

      vertex_manager_add_vertices(primitive, loaded, stride);
   } while (count);
}
