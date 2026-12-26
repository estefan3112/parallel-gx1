// Copyright 2009 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

/* Draws a batch: its vertices, as the vertex loaders wrote them, are transformed and put together
 * to the primitives the rasterizer takes */

#include <string.h>

#include "Common/CommonTypes.h"

#include "Core/SystemC.h"

#include "VideoBackends/Software/NativeVertexFormat.h"
#include "VideoBackends/Software/Rasterizer.h"
#include "VideoBackends/Software/SWGfx.h"
#include "VideoBackends/Software/SetupUnit.h"
#include "VideoBackends/Software/Tev.h"
#include "VideoBackends/Software/TransformUnit.h"

#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/VertexLoaderManager.h"
#include "VideoCommon/VertexManager.h"
#include "VideoCommon/VertexShaderManager.h"
#include "VideoCommon/VideoConfigC.h"
#include "VideoCommon/XFMemory.h"

static SetupUnit s_setup_unit;

static void sw_set_matrix_indices(InputVertexData* vertex)
{
  vertex->posMtx = xfmem.MatrixIndexA.PosNormalMtxIdx;
  vertex->texMtx[0] = xfmem.MatrixIndexA.Tex0MtxIdx;
  vertex->texMtx[1] = xfmem.MatrixIndexA.Tex1MtxIdx;
  vertex->texMtx[2] = xfmem.MatrixIndexA.Tex2MtxIdx;
  vertex->texMtx[3] = xfmem.MatrixIndexA.Tex3MtxIdx;
  vertex->texMtx[4] = xfmem.MatrixIndexB.Tex4MtxIdx;
  vertex->texMtx[5] = xfmem.MatrixIndexB.Tex5MtxIdx;
  vertex->texMtx[6] = xfmem.MatrixIndexB.Tex6MtxIdx;
  vertex->texMtx[7] = xfmem.MatrixIndexB.Tex7MtxIdx;
}

/* A component of an attribute of the vertex at src as a float, integers normalized */
static float sw_read_float(const u8* src, const struct gfx_attribute* format, int component)
{
  u16 value16;
  float value;
  src += format->offset + component * component_format_size(format->type);
  switch (format->type)
  {
  case COMPONENT_FORMAT_UBYTE:
    return (float)*src * (float)(1.0 / 255);
  case COMPONENT_FORMAT_BYTE:
    return (float)(s8)*src * (float)(1.0 / 127);
  case COMPONENT_FORMAT_USHORT:
    memcpy(&value16, src, sizeof(value16));
    return (float)value16 * (float)(1.0 / 65535);
  case COMPONENT_FORMAT_SHORT:
    memcpy(&value16, src, sizeof(value16));
    return (float)(s16)value16 * (float)(1.0 / 32767);
  default:
    memcpy(&value, src, sizeof(value));
    return value;
  }
}

/* The same as an octet: its value as it is */
static u8 sw_read_u8(const u8* src, const struct gfx_attribute* format, int component)
{
  u16 value16;
  float value;
  src += format->offset + component * component_format_size(format->type);
  switch (format->type)
  {
  case COMPONENT_FORMAT_UBYTE:
  case COMPONENT_FORMAT_BYTE:
    return *src;
  case COMPONENT_FORMAT_USHORT:
  case COMPONENT_FORMAT_SHORT:
    memcpy(&value16, src, sizeof(value16));
    return (u8)value16;
  default:
    memcpy(&value, src, sizeof(value));
    return (u8)value;
  }
}

/* Up to three components of an attribute, where the vertices have it, the ones it lacks zero */
static void sw_read_floats(float* dst, const u8* src, const struct gfx_attribute* format, int count)
{
  int i;
  if (!format->enable)
    return;
  for (i = 0; i < count; i++)
    dst[i] = i < format->components ? sw_read_float(src, format, i) : 0.0f;
}

/* A color, in the TEV's order, the components it lacks zero but for alpha, which is then 1 */
static void sw_read_color(u8* dst, const u8* src, const struct gfx_attribute* format)
{
  int i;
  for (i = 0; i < 4; i++)
    dst[3 - i] = i < format->components ? sw_read_u8(src, format, i) : i == 3;
}

static void sw_default_color(u8* color)
{
  color[Tev::ALP_C] = g_ActiveConfig.iMissingColorValue & 0xFF;
  color[Tev::BLU_C] = (g_ActiveConfig.iMissingColorValue >> 8) & 0xFF;
  color[Tev::GRN_C] = (g_ActiveConfig.iMissingColorValue >> 16) & 0xFF;
  color[Tev::RED_C] = (g_ActiveConfig.iMissingColorValue >> 24) & 0xFF;
}

static void sw_read_colors(InputVertexData* dst, const u8* src, const struct gfx_vertex_decl* decl)
{
  /* With one of the two, whichever it is, channel 0 takes it */
  const struct gfx_attribute* const first =
      decl->colors[0].enable ? &decl->colors[0] : &decl->colors[1];
  if (first->enable)
    sw_read_color(dst->color[0], src, first);
  else
    sw_default_color(dst->color[0]);
  if (decl->colors[0].enable && decl->colors[1].enable)
    sw_read_color(dst->color[1], src, &decl->colors[1]);
  else
    sw_default_color(dst->color[1]);
}

/* Takes the vertex at src apart. The vectors it lacks are the last there were. */
static void sw_read_vertex(InputVertexData* vertex, const u8* src,
                           const struct gfx_vertex_decl* decl,
                           const VertexShaderConstants* constants)
{
  const float* const cached[3] = {constants->cached_normal, constants->cached_tangent,
                                  constants->cached_binormal};
  int i;
  sw_read_floats(&vertex->position.x, src, &decl->position, 3);
  for (i = 0; i < 3; i++)
  {
    if (decl->normals[i].enable)
      sw_read_floats(&vertex->normal[i].x, src, &decl->normals[i], 3);
    else
      memcpy(&vertex->normal[i].x, cached[i], 3 * sizeof(float));
  }
  sw_read_colors(vertex, src, decl);
  for (i = 0; i < 8; i++)
  {
    const struct gfx_attribute* const format = &decl->texcoords[i];
    sw_read_floats(&vertex->texCoords[i].x, src, format, 2);
    /* the matrix index is the third component */
    if (format->enable && format->components >= 3)
      vertex->texMtx[i] = sw_read_u8(src, format, 2);
  }
  if (decl->posmtx.enable)
    vertex->posMtx = sw_read_u8(src, &decl->posmtx, 0);
}

void sw_draw_current_batch(struct gfx_vertex_manager* self, uint32_t base_index,
                           uint32_t num_indices, uint32_t base_vertex)
{
  static const u8 primitives[4] = {PRIM_POINTS, PRIM_LINES, PRIM_TRIANGLES,
                                   PRIM_TRIANGLE_STRIP}; /* by PrimitiveType */
  const struct gfx_vertex_decl* const decl = &vlm_get_current_vertex_format()->decl;
  const VertexShaderConstants* const constants =
      &core_system_vertex_shader_manager(core_system_instance())->constants;
  const u32 count = index_generator_index_len(&self->indices);
  InputVertexData vertex;
  u32 i;
  (void)base_index;
  (void)num_indices;
  (void)base_vertex;

  if (g_bounding_box->active)
    bounding_box_flush();

  s_setup_unit.Init(primitives[self->primitive_type & 3]);
  Rasterizer::SetTevKonstColors();

  for (i = 0; i < count; i++)
  {
    OutputVertexData* const out = s_setup_unit.GetVertex();
    memset(static_cast<void*>(&vertex), 0, sizeof(vertex));
    sw_set_matrix_indices(&vertex);
    sw_read_vertex(&vertex, self->cpu_vertices + self->cpu_indices[i] * decl->stride, decl,
                   constants);

    TransformUnit::TransformPosition(&vertex, out);
    TransformUnit::TransformNormal(&vertex, out);
    TransformUnit::TransformColor(&vertex, out);
    TransformUnit::TransformTexCoord(&vertex, out);

    /* a primitive is rasterized with its last vertex */
    s_setup_unit.SetupVertex();
  }
}

struct gfx_data_reader sw_prepare_for_additional_data(struct gfx_vertex_manager* self,
                                                      uint32_t primitive, uint32_t count,
                                                      uint32_t stride, bool cullall)
{
  (void)cullall;
  /* zfreeze takes its slope from vertices that are not drawn too: none are left out here */
  return vertex_manager_default_prepare_for_additional_data(self, primitive, count, stride, false);
}
