/* Copyright 2018 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* What tells the pipelines the game is drawn with apart: the uid of each shader and the states,
 * as keys compared by their bytes, padding and all. One is zeroed to begin with, and copied
 * whole. */
#ifndef VIDEOCOMMON_GX_PIPELINE_TYPES_H
#define VIDEOCOMMON_GX_PIPELINE_TYPES_H

#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/GeometryShaderGen.h"
#include "VideoCommon/GfxBackend.h"
#include "VideoCommon/PixelShaderGen.h"
#include "VideoCommon/RenderState.h"
#include "VideoCommon/UberShaderPixel.h"
#include "VideoCommon/UberShaderVertex.h"
#include "VideoCommon/VertexShaderGen.h"

RETRO_BEGIN_DECLS

/* This version number must be incremented whenever any of the shader UID structures change.
 * As pipelines encompass both shader UIDs and render states, changes to either of these should
 * also increment the pipeline UID version. Incrementing the UID version will cause all UID
 * caches to be invalidated. */
#define GX_PIPELINE_UID_VERSION 9 /* Last changed in PR 14789 */

struct gx_pipeline_uid
{
   const struct gfx_vertex_format *vertex_format;
   struct vertex_shader_uid_data   vs_uid;
   struct geometry_shader_uid_data gs_uid;
   struct pixel_shader_uid_data    ps_uid;
   RasterizationState              rasterization_state;
   DepthState                      depth_state;
   BlendingState                   blending_state;
};

struct gx_uber_pipeline_uid
{
   const struct gfx_vertex_format   *vertex_format;
   struct vertex_ubershader_uid_data vs_uid;
   struct geometry_shader_uid_data   gs_uid;
   struct pixel_ubershader_uid_data  ps_uid;
   RasterizationState                rasterization_state;
   DepthState                        depth_state;
   BlendingState                     blending_state;
};

/* The same as the disk cache keeps them, the vertex format by what it is: compiler and platform
 * independent */
#pragma pack(push, 1)
struct gx_pipeline_uid_serialized
{
   struct gfx_vertex_decl          vertex_decl;
   struct vertex_shader_uid_data   vs_uid;
   struct geometry_shader_uid_data gs_uid;
   struct pixel_shader_uid_data    ps_uid;
   u32                             rasterization_state_bits;
   u32                             depth_state_bits;
   u32                             blending_state_bits;
};

struct gx_uber_pipeline_uid_serialized
{
   struct gfx_vertex_decl            vertex_decl;
   struct vertex_ubershader_uid_data vs_uid;
   struct geometry_shader_uid_data   gs_uid;
   struct pixel_ubershader_uid_data  ps_uid;
   u32                               rasterization_state_bits;
   u32                               depth_state_bits;
   u32                               blending_state_bits;
};
#pragma pack(pop)

/* uid as the pipeline is made for the backend and driver in use: what they cannot do, done by
 * the shaders */
void gx_pipeline_uid_apply_driver_bugs(struct gx_pipeline_uid *uid);

RETRO_END_DECLS

#endif
