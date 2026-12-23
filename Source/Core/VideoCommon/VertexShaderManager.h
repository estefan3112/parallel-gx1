// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"
#include "Common/Inline.h"
#include "Common/Matrix.h"
#include "VideoCommon/ConstantManager.h"
#include "VideoCommon/NativeVertexFormat.h"
#include "VideoCommon/VRCamera.h"

struct pointer_wrap;
struct PortableVertexDeclaration;
typedef struct xf_state xf_state_t;

typedef libretro_vr_camera_t LibretroVRCamera;

/* The vertex shader's constants, made from XF and CP as they change; dirty while the backend has
 * yet to upload them. A plain struct and functions on it, as everything here is to be. */
typedef struct vertex_shader_manager
{
  VertexShaderConstants constants;
  bool dirty;

  /* the projection last loaded, before the headset's view: for vsm_transform_to_clip_space */
  float projection_matrix[16];
  /* whether a graphics mod changed the projection last loaded */
  bool projection_graphics_mod_change;
} vertex_shader_manager_t;

void vsm_init(vertex_shader_manager_t* vsm);
void vsm_do_state(vertex_shader_manager_t* vsm, struct pointer_wrap* p);

/* Before a draw: the projection alone, or all of them */
void vsm_set_projection_matrix(vertex_shader_manager_t* vsm, xf_state_t* xf_state);
void vsm_set_constants(vertex_shader_manager_t* vsm, const char* const* textures,
                       u32 num_textures, xf_state_t* xf_state);

/* @data: a vertex's x, y and z; @out: its clip space x, y, z and w, by the position matrix
 * @mtx_idx and the projection vsm_set_constants last loaded */
void vsm_transform_to_clip_space(const vertex_shader_manager_t* vsm, const float* data,
                                 float* out, u32 mtx_idx);

/* Whether the vertex shader works out the depth range, which the backend cannot */
bool vsm_use_vertex_depth_range(void);

static DOLPHIN_FORCE_INLINE void vsm_update_value(bool* dirty, u32* old_value, u32 new_value)
{
  if (*old_value == new_value)
    return;
  *old_value = new_value;
  *dirty = true;
}

static DOLPHIN_FORCE_INLINE void vsm_update_offset(bool* dirty, bool include_components,
                                                   u32* old_value,
                                                   const AttributeFormat* attribute)
{
  u32 new_value;
  if (!attribute->enable)
    return;
  new_value = attribute->offset / 4; /* the GPU's offsets are in u32 */
  if (include_components)
    new_value |= attribute->components << 16;
  vsm_update_value(dirty, old_value, new_value);
}

static DOLPHIN_FORCE_INLINE void vsm_update_offsets(bool* dirty, bool include_components,
                                                    u32* old_values,
                                                    const AttributeFormat* attributes, u32 count)
{
  u32 i;
  for (i = 0; i < count; i++)
    vsm_update_offset(dirty, include_components, &old_values[i], &attributes[i]);
}

/* A vertex loader of @components and @format chosen */
static DOLPHIN_FORCE_INLINE void vsm_set_vertex_format(vertex_shader_manager_t* vsm,
                                                       u32 components,
                                                       const PortableVertexDeclaration* format)
{
  VertexShaderConstants* const c = &vsm->constants;
  bool* const dirty = &vsm->dirty;
  vsm_update_value(dirty, &c->components, components);
  vsm_update_value(dirty, &c->vertex_stride, format->stride / 4);
  vsm_update_offset(dirty, true, &c->vertex_offset_position, &format->position);
  vsm_update_offset(dirty, false, &c->vertex_offset_posmtx, &format->posmtx);
  vsm_update_offsets(dirty, true, c->vertex_offset_texcoords, &format->texcoords[0], 8);
  vsm_update_offsets(dirty, false, c->vertex_offset_colors, &format->colors[0], 2);
  vsm_update_offsets(dirty, false, c->vertex_offset_normals, &format->normals[0], 3);
}
