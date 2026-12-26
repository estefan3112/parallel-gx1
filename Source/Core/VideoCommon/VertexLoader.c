/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/VertexLoader.h"

#include <string.h>

#include "Common/ObjectPool.h"
#include "VideoCommon/VertexComponents.h"
#include "VideoCommon/VideoConfigC.h"

#if defined(_M_X86_64) || defined(_M_ARM_64)
#define VERTEX_LOADER_HAS_CODE
#endif

static object_pool_t *s_pool;

/* ---- What a layout holds */

/* The bytes of @count values, or of their index */
static u32 vertex_loader_values_size(VertexComponentFormat type, ComponentFormat format, u32 count)
{
   switch (type)
   {
   case VERTEX_COMPONENT_FORMAT_DIRECT:
      return component_format_size(format) * count;
   case VERTEX_COMPONENT_FORMAT_INDEX8:
      return 1;
   case VERTEX_COMPONENT_FORMAT_INDEX16:
      return 2;
   default:
      return 0;
   }
}

u32 vertex_loader_get_vertex_size(TVtxDesc vtx_desc, const VAT *vtx_attr)
{
   /* by ColorFormat; the last two are invalid */
   static const u8 color_sizes[8] = {2, 3, 4, 2, 3, 4, 0, 0};
   const bool ntb = vtx_attr->g0.NormalElements == NORMAL_COMPONENT_COUNT_NTB;
   u32 size = 0;
   u32 i;

   /* a byte for each matrix index */
   for (i = 0; i < 1 + VTX_DESC_TEX_COORDS; i++)
      size += (vtx_desc.low.Hex >> i) & 1;

   size += vertex_loader_values_size(vtx_desc.low.Position, vtx_attr->g0.PosFormat,
         vtx_attr->g0.PosElements == COORD_COMPONENT_COUNT_XY ? 2 : 3);

   /* the normal, tangent and binormal may have an index each */
   if (ntb && vtx_attr->g0.NormalIndex3 && vertex_component_is_indexed(vtx_desc.low.Normal))
      size += 3 * vertex_loader_values_size(vtx_desc.low.Normal, vtx_attr->g0.NormalFormat, 3);
   else
      size += vertex_loader_values_size(
            vtx_desc.low.Normal, vtx_attr->g0.NormalFormat, ntb ? 9 : 3);

   for (i = 0; i < VTX_DESC_COLORS; i++)
   {
      const VertexComponentFormat type = vtx_desc_color(vtx_desc, i);
      size += type == VERTEX_COMPONENT_FORMAT_DIRECT ?
            color_sizes[vat_color_format(vtx_attr, i)] :
            vertex_loader_values_size(type, COMPONENT_FORMAT_UBYTE, 0);
   }
   for (i = 0; i < VTX_DESC_TEX_COORDS; i++)
   {
      size += vertex_loader_values_size(vtx_desc_tex_coord(vtx_desc, i),
            vat_tex_format(vtx_attr, i),
            vat_tex_elements(vtx_attr, i) == TEX_COMPONENT_COUNT_ST ? 2 : 1);
   }
   return size;
}

u32 vertex_loader_get_components(TVtxDesc vtx_desc, const VAT *vtx_attr)
{
   u32 components = 0;
   u32 i;

   if (vtx_desc.low.PosMatIdx)
      components |= VB_HAS_POSMTXIDX;
   /* there is always a position, so there is no bit for it */
   if (vtx_desc.low.Normal != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
   {
      components |= VB_HAS_NORMAL;
      if (vtx_attr->g0.NormalElements == NORMAL_COMPONENT_COUNT_NTB)
         components |= VB_HAS_TANGENT | VB_HAS_BINORMAL;
   }
   for (i = 0; i < VTX_DESC_COLORS; i++)
   {
      if (vtx_desc_color(vtx_desc, i) != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
         components |= VB_HAS_COL0 << i;
   }
   for (i = 0; i < VTX_DESC_TEX_COORDS; i++)
   {
      if (vtx_desc_tex_matrix_index(vtx_desc, i))
         components |= VB_HAS_TEXMTXIDX0 << i;
      if (vtx_desc_tex_coord(vtx_desc, i) != VERTEX_COMPONENT_FORMAT_NOT_PRESENT)
         components |= VB_HAS_UV0 << i;
   }
   return components;
}

/* ---- The loaders */

void vertex_loader_pools_init(void)
{
   if (!s_pool)
      s_pool = object_pool_create(sizeof(vertex_loader_t), 64);
}

void vertex_loader_pools_free(void)
{
   object_pool_destroy(s_pool);
   s_pool = NULL;
#ifdef VERTEX_LOADER_HAS_CODE
   vertex_loader_code_free();
#endif
}

vertex_loader_t *vertex_loader_new(TVtxDesc vtx_desc, const VAT *vtx_attr)
{
   vertex_loader_t *loader = (vertex_loader_t*)object_pool_alloc(s_pool, sizeof(*loader));
   if (!loader)
      return NULL;

   memset(loader, 0, sizeof(*loader));
   loader->vtx_desc          = vtx_desc;
   loader->vtx_attr          = *vtx_attr;
   loader->vertex_size       = vertex_loader_get_vertex_size(vtx_desc, vtx_attr);
   loader->native_components = vertex_loader_get_components(vtx_desc, vtx_attr);

#ifdef VERTEX_LOADER_HAS_CODE
   if (g_ActiveConfig.vertex_loader_type != VERTEX_LOADER_SOFTWARE)
      vertex_loader_code_generate(loader);
#endif
   if (!loader->code)
      vertex_loader_soft_init(loader);
   return loader;
}

void vertex_loader_delete(vertex_loader_t *loader)
{
   if (loader)
      object_pool_free(loader);
}

int vertex_loader_run(vertex_loader_t *loader, const u8 *src, u8 *dst, int count)
{
#ifdef VERTEX_LOADER_HAS_CODE
   if (loader->code)
      return loader->code(src, dst, count, vertex_loader_code_base);
#endif
   return vertex_loader_soft_run(loader, src, dst, count);
}
