/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The states a pipeline draws in, each a word: how primitives are rasterized, tested against
 * the depth and blended, what they are drawn into, and a sampler's two words. A backend reads
 * the words with GfxState.h's macros. */
#ifndef VIDEOCOMMON_RENDER_STATE_H
#define VIDEOCOMMON_RENDER_STATE_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/GXEnums.h"

RETRO_BEGIN_DECLS

typedef union RasterizationState
{
   u32 hex;
   struct
   {
      CullMode cull_mode : 2;
      u32 : 1;
      PrimitiveType primitive : 2;
   };
} RasterizationState;

typedef union FramebufferState
{
   u32 hex;
   struct
   {
      u32 color_texture_format : 8; /* enum gfx_texture_format */
      u32 depth_texture_format : 8;
      u32 samples : 8;
      u32 per_sample_shading : 1;
      /* a second colour target, RG16F, the temporal upscaler's motion vectors (Upscaler.h) */
      u32 motion_vectors : 1;
   };
} FramebufferState;

typedef union DepthState
{
   u32 hex;
   struct
   {
      u32 test_enable : 1;
      u32 update_enable : 1;
      CompareMode func : 3;
   };
} DepthState;

typedef union BlendingState
{
   u32 hex;
   struct
   {
      u32 blend_enable : 1;
      u32 logic_op_enable : 1;
      u32 : 1;
      u32 color_update : 1;
      u32 alpha_update : 1;
      u32 subtract : 1;
      u32 subtract_alpha : 1;
      u32 use_dual_src : 1;
      DstBlendFactor dst_factor : 3;
      SrcBlendFactor src_factor : 3;
      DstBlendFactor dst_factor_alpha : 3;
      SrcBlendFactor src_factor_alpha : 3;
      LogicOp logic_mode : 4;
   };
} BlendingState;

/* TexMode0 and TexMode1 (BPMemory.h), but with slightly higher precision and some
 * simplifications */
typedef union SamplerTM0
{
   u32 hex;
   struct
   {
      /* BP's mipmap_filter can be None, but that is represented here by setting min_lod and
       * max_lod to 0 */
      FilterMode min_filter : 1;
      FilterMode mag_filter : 1;
      FilterMode mipmap_filter : 1;
      /* Guaranteed to be valid values (i.e. not 3) */
      WrapMode wrap_u : 2;
      WrapMode wrap_v : 2;
      LODType diag_lod : 1;
      s32 lod_bias : 16; /* multiplied by 256, higher precision than normal */
      u32 lod_clamp : 1; /* TODO: This isn't currently implemented */
      u32 anisotropic_filtering : 4;
   };
} SamplerTM0;

typedef union SamplerTM1
{
   u32 hex;
   struct
   {
      /* Min is guaranteed to be less than or equal to max */
      u32 min_lod : 8; /* multiplied by 16 */
      u32 max_lod : 8; /* multiplied by 16 */
   };
} SamplerTM1;

typedef struct SamplerState
{
   SamplerTM0 tm0;
   SamplerTM1 tm1;
} SamplerState;

/* What the registers ask for */
RasterizationState rasterization_state_from_bp(const BPMemory *bp, PrimitiveType primitive);
DepthState depth_state_from_bp(const BPMemory *bp);
BlendingState blending_state_from_bp(const BPMemory *bp);
SamplerState sampler_state_from_bp(const BPMemory *bp, u32 index);

/* A word no state has: compares unlike every one */
RasterizationState rasterization_state_invalid(void);
DepthState depth_state_invalid(void);
BlendingState blending_state_invalid(void);

RasterizationState rasterization_state_no_cull(PrimitiveType primitive);
RasterizationState rasterization_state_cull_back(PrimitiveType primitive);
DepthState depth_state_no_test(void);
DepthState depth_state_always_write(void);
BlendingState blending_state_no_blend(void);
BlendingState blending_state_no_color_write(void);
SamplerState sampler_state_point(void);
SamplerState sampler_state_linear(void);
/* format is an enum gfx_texture_format */
FramebufferState framebuffer_state_color(u32 format);
FramebufferState framebuffer_state_rgba8(void);

/* Whether it blends with a second source */
bool blending_state_requires_dual_src(BlendingState state);
/* HACK: Replaces logical operations with blend operations. Will not be bit-correct, and in some
 * cases not even remotely in the same ballpark. */
void blending_state_approximate_logic_op(BlendingState *state);
bool blending_state_approximation_is_exact(BlendingState state);
bool blending_state_approximation_wants_shader(BlendingState state);

RETRO_END_DECLS

#endif
