/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/RenderState.h"

#include "VideoCommon/GfxBackend.h"

RasterizationState rasterization_state_from_bp(const BPMemory *bp, PrimitiveType primitive)
{
   RasterizationState state;
   state.hex = 0;
   /* Back-face culling should be disabled for points/lines. */
   if (primitive == PRIMITIVE_TYPE_TRIANGLES || primitive == PRIMITIVE_TYPE_TRIANGLE_STRIP)
      state.cull_mode = bp->genMode.cull_mode;
   else
      state.cull_mode = CULL_MODE_NONE;
   state.primitive = primitive;
   return state;
}

DepthState depth_state_from_bp(const BPMemory *bp)
{
   DepthState state;
   state.hex = 0;
   state.test_enable = bp->zmode.test_enable;
   state.update_enable = bp->zmode.update_enable;
   state.func = bp->zmode.func;
   return state;
}

/* (the source's factors and the destination's have the alphas' values in common) */
static bool is_dual_src(u32 factor)
{
   return factor == SRC_BLEND_FACTOR_SRC_ALPHA || factor == SRC_BLEND_FACTOR_INV_SRC_ALPHA;
}

bool blending_state_requires_dual_src(BlendingState state)
{
   return state.blend_enable && state.use_dual_src
      && (is_dual_src(state.src_factor) || is_dual_src(state.src_factor_alpha)
            || is_dual_src(state.dst_factor) || is_dual_src(state.dst_factor_alpha));
}

/* If the framebuffer format has no alpha channel, it is assumed to ONE on blending. As the
 * backends may emulate this framebuffer configuration with an alpha channel, we just drop all
 * references to the destination alpha channel. */
static u32 remove_dst_alpha(u32 factor)
{
   switch (factor)
   {
      case SRC_BLEND_FACTOR_DST_ALPHA:
         return SRC_BLEND_FACTOR_ONE;
      case SRC_BLEND_FACTOR_INV_DST_ALPHA:
         return SRC_BLEND_FACTOR_ZERO;
      default:
         return factor;
   }
}

/* We separate the blending parameter for rgb and alpha. For blending the alpha component, CLR
 * and ALPHA are identical. So just always use ALPHA as this makes it easier for the backends to
 * use the second alpha value of dual source blending. */
static DstBlendFactor remove_src_color(DstBlendFactor factor)
{
   switch (factor)
   {
      case DST_BLEND_FACTOR_SRC_CLR:
         return DST_BLEND_FACTOR_SRC_ALPHA;
      case DST_BLEND_FACTOR_INV_SRC_CLR:
         return DST_BLEND_FACTOR_INV_SRC_ALPHA;
      default:
         return factor;
   }
}

/* Same as remove_src_color, but because of the overlapping enum, this must be written as another
 * function. */
static SrcBlendFactor remove_dst_color(SrcBlendFactor factor)
{
   switch (factor)
   {
      case SRC_BLEND_FACTOR_DST_CLR:
         return SRC_BLEND_FACTOR_DST_ALPHA;
      case SRC_BLEND_FACTOR_INV_DST_CLR:
         return SRC_BLEND_FACTOR_INV_DST_ALPHA;
      default:
         return factor;
   }
}

BlendingState blending_state_from_bp(const BPMemory *bp)
{
   const bool target_has_alpha = bp->zcontrol.pixel_format == PIXEL_FORMAT_RGBA6_Z24;
   const bool alpha_test_may_succeed = alpha_test_result(bp->alpha_test) != ALPHA_TEST_FAIL;
   bool color_update = bp->blendmode.color_update && alpha_test_may_succeed;
   bool alpha_update =
      bp->blendmode.alpha_update && target_has_alpha && alpha_test_may_succeed;
   const bool dst_alpha = bp->dstalpha.enable && alpha_update;
   SrcBlendFactor src_factor = 0;
   SrcBlendFactor src_factor_alpha = 0;
   DstBlendFactor dst_factor = 0;
   DstBlendFactor dst_factor_alpha = 0;
   BlendingState state;

   state.hex = 0;
   state.use_dual_src = 1;

   if (bp->blendmode.blend_enable)
   {
      state.blend_enable = 1;
      if (bp->blendmode.subtract)
      {
         state.subtract = 1;
         state.subtract_alpha = !dst_alpha;
         src_factor = src_factor_alpha = SRC_BLEND_FACTOR_ONE;
         dst_factor = dst_factor_alpha = DST_BLEND_FACTOR_ONE;
      }
      else
      {
         src_factor = bp->blendmode.src_factor;
         dst_factor = bp->blendmode.dst_factor;
         if (!target_has_alpha)
         {
            /* uses ONE instead of DSTALPHA */
            src_factor = remove_dst_alpha(src_factor);
            dst_factor = remove_dst_alpha(dst_factor);
         }
         /* replaces SrcClr with SrcAlpha and DstClr with DstAlpha, it is important to use the
          * dst function for the src factor and vice versa */
         src_factor_alpha = remove_dst_color(src_factor);
         dst_factor_alpha = remove_src_color(dst_factor);
      }
      if (dst_alpha)
      {
         src_factor_alpha = SRC_BLEND_FACTOR_ONE;
         dst_factor_alpha = DST_BLEND_FACTOR_ZERO;
      }
   }
   else if (bp->blendmode.logic_op_enable)
   {
      if (bp->blendmode.logic_mode == LOGIC_OP_NOOP)
      {
         /* nothing is drawn but the constant alpha */
         color_update = false;
         alpha_update = dst_alpha;
      }
      else
      {
         /* TODO: a constant alpha beside it is not supported by backends */
         state.logic_op_enable = 1;
         state.logic_mode = bp->blendmode.logic_mode;
      }
   }

   /* If we aren't writing color or alpha, don't blend it.
    * Intel GPUs on D3D12 seem to have issues with dual-source blend if the second source is used
    * in the blend state but not actually written (i.e. the alpha src or dst factor is src alpha,
    * but alpha update is disabled). So, change the blending configuration to not use a
    * dual-source factor. Note that in theory, disabling writing should render these
    * irrelevant. */
   if (!color_update)
   {
      src_factor = SRC_BLEND_FACTOR_ZERO;
      dst_factor = DST_BLEND_FACTOR_ONE;
   }
   if (!alpha_update)
   {
      src_factor_alpha = SRC_BLEND_FACTOR_ZERO;
      dst_factor_alpha = DST_BLEND_FACTOR_ONE;
   }

   state.color_update = color_update;
   state.alpha_update = alpha_update;
   state.src_factor = src_factor;
   state.dst_factor = dst_factor;
   state.src_factor_alpha = src_factor_alpha;
   state.dst_factor_alpha = dst_factor_alpha;
   return state;
}

void blending_state_approximate_logic_op(BlendingState *state)
{
   /* blend_enable, subtract, src_factor, dst_factor
    * TODO: This previously had a warning about SRC and DST being aliased and not to mix them, but
    * INVSRCCLR and INVDSTCLR were also aliased and were mixed. Thus, NOR, EQUIV, INVERT,
    * COPY_INVERTED, and OR_INVERTED duplicate(d) other values. */
   static const u8 approximations[16][4] = {
      {0, 0, SRC_BLEND_FACTOR_ONE, DST_BLEND_FACTOR_ZERO},                 /* CLEAR: 0 */
      {1, 0, SRC_BLEND_FACTOR_DST_CLR, DST_BLEND_FACTOR_ZERO},             /* AND */
      {1, 1, SRC_BLEND_FACTOR_ONE, DST_BLEND_FACTOR_INV_SRC_CLR},          /* AND_REVERSE */
      {0, 0, SRC_BLEND_FACTOR_ONE, DST_BLEND_FACTOR_ZERO},                 /* COPY */
      {1, 1, SRC_BLEND_FACTOR_DST_CLR, DST_BLEND_FACTOR_ONE},              /* AND_INVERTED */
      {1, 0, SRC_BLEND_FACTOR_ZERO, DST_BLEND_FACTOR_ONE},                 /* NOOP */
      {1, 0, SRC_BLEND_FACTOR_INV_DST_CLR, DST_BLEND_FACTOR_INV_SRC_CLR},  /* XOR */
      {1, 0, SRC_BLEND_FACTOR_INV_DST_CLR, DST_BLEND_FACTOR_ONE},          /* OR */
      {1, 0, SRC_BLEND_FACTOR_INV_DST_CLR, DST_BLEND_FACTOR_INV_SRC_CLR},  /* NOR */
      {1, 0, SRC_BLEND_FACTOR_INV_DST_CLR, DST_BLEND_FACTOR_ZERO},         /* EQUIV */
      {1, 0, SRC_BLEND_FACTOR_INV_DST_CLR, DST_BLEND_FACTOR_ZERO},         /* INVERT: 255 */
      {1, 0, SRC_BLEND_FACTOR_ONE, DST_BLEND_FACTOR_INV_DST_ALPHA},        /* OR_REVERSE */
      {0, 0, SRC_BLEND_FACTOR_ONE, DST_BLEND_FACTOR_ZERO},                 /* COPY_INVERTED */
      {1, 0, SRC_BLEND_FACTOR_INV_DST_CLR, DST_BLEND_FACTOR_ONE},          /* OR_INVERTED */
      {1, 0, SRC_BLEND_FACTOR_INV_DST_CLR, DST_BLEND_FACTOR_INV_SRC_CLR},  /* NAND */
      {0, 0, SRC_BLEND_FACTOR_ONE, DST_BLEND_FACTOR_ZERO}                  /* SET: 255 */
   };
   const u8 *with = approximations[state->logic_mode];

   state->logic_op_enable = 0;
   state->use_dual_src = 0;
   if (with[0])
   {
      state->blend_enable = 1;
      state->subtract = with[1];
      state->src_factor = with[2];
      state->src_factor_alpha = with[2];
      state->dst_factor = with[3];
      state->dst_factor_alpha = with[3];
   }
}

bool blending_state_approximation_wants_shader(BlendingState state)
{
   switch (state.logic_mode)
   {
      case LOGIC_OP_CLEAR:
      case LOGIC_OP_SET:
      case LOGIC_OP_NOOP:
      case LOGIC_OP_INVERT:
      case LOGIC_OP_COPY_INVERTED:
         return true;
      default:
         return false;
   }
}

bool blending_state_approximation_is_exact(BlendingState state)
{
   return state.logic_mode == LOGIC_OP_COPY || blending_state_approximation_wants_shader(state);
}

/* Hardware testing indicates that wrap_mode set to 3 behaves the same as clamp. */
static WrapMode valid_wrap(WrapMode mode)
{
   return mode <= WRAP_MODE_MIRROR ? mode : WRAP_MODE_CLAMP;
}

SamplerState sampler_state_from_bp(const BPMemory *bp, u32 index)
{
   const TexUnit *tex = tex_unit(&bp->tex, index);
   const TexMode0 bp_tm0 = tex->texMode0;
   const TexMode1 bp_tm1 = tex->texMode1;
   SamplerState state;

   state.tm0.hex = 0;
   state.tm1.hex = 0;

   /* GX can configure the mip filter to none. However, D3D and Vulkan can't express this in their
    * sampler states. Therefore, we set the min/max LOD to zero if this option is used. */
   state.tm0.min_filter = bp_tm0.min_filter;
   state.tm0.mipmap_filter =
      bp_tm0.mipmap_filter == MIP_MODE_LINEAR ? FILTER_MODE_LINEAR : FILTER_MODE_NEAR;
   state.tm0.mag_filter = bp_tm0.mag_filter;

   /* If mipmaps are disabled, clamp min/max lod */
   if (bp_tm0.mipmap_filter != MIP_MODE_NONE)
   {
      /* NOTE: When comparing, max is checked first, then min; if max is less than min, max
       * wins */
      const u32 max_lod = bp_tm1.max_lod;
      const u32 min_lod = bp_tm1.min_lod;
      state.tm1.max_lod = max_lod;
      state.tm1.min_lod = max_lod < min_lod ? max_lod : min_lod;
      state.tm0.lod_bias = bp_tm0.lod_bias * (256 / 32);
   }

   state.tm0.wrap_u = valid_wrap(bp_tm0.wrap_s);
   state.tm0.wrap_v = valid_wrap(bp_tm0.wrap_t);
   if (bp_tm0.max_aniso == MAX_ANISO_TWO)
      state.tm0.anisotropic_filtering = 1;
   else if (bp_tm0.max_aniso == MAX_ANISO_FOUR)
      state.tm0.anisotropic_filtering = 2;

   state.tm0.diag_lod = bp_tm0.diag_lod;
   state.tm0.lod_clamp = bp_tm0.lod_clamp; /* TODO: What does this do? */
   return state;
}

RasterizationState rasterization_state_invalid(void)
{
   RasterizationState state;
   state.hex = 0xffffffffu;
   return state;
}

DepthState depth_state_invalid(void)
{
   DepthState state;
   state.hex = 0xffffffffu;
   return state;
}

BlendingState blending_state_invalid(void)
{
   BlendingState state;
   state.hex = 0xffffffffu;
   return state;
}

RasterizationState rasterization_state_no_cull(PrimitiveType primitive)
{
   RasterizationState state;
   state.hex = 0;
   state.cull_mode = CULL_MODE_NONE;
   state.primitive = primitive;
   return state;
}

RasterizationState rasterization_state_cull_back(PrimitiveType primitive)
{
   RasterizationState state;
   state.hex = 0;
   state.cull_mode = CULL_MODE_BACK;
   state.primitive = primitive;
   return state;
}

DepthState depth_state_no_test(void)
{
   DepthState state;
   state.hex = 0;
   state.func = COMPARE_MODE_ALWAYS;
   return state;
}

DepthState depth_state_always_write(void)
{
   DepthState state;
   state.hex = 0;
   state.test_enable = 1;
   state.update_enable = 1;
   state.func = COMPARE_MODE_ALWAYS;
   return state;
}

BlendingState blending_state_no_color_write(void)
{
   BlendingState state;
   state.hex = 0;
   state.src_factor = SRC_BLEND_FACTOR_ONE;
   state.src_factor_alpha = SRC_BLEND_FACTOR_ONE;
   state.dst_factor = DST_BLEND_FACTOR_ZERO;
   state.dst_factor_alpha = DST_BLEND_FACTOR_ZERO;
   return state;
}

BlendingState blending_state_no_blend(void)
{
   BlendingState state = blending_state_no_color_write();
   state.color_update = 1;
   state.alpha_update = 1;
   return state;
}

static SamplerState sampler_state_filter(FilterMode filter)
{
   SamplerState state;
   state.tm0.hex = 0;
   state.tm1.hex = 0;
   state.tm0.min_filter = filter;
   state.tm0.mag_filter = filter;
   state.tm0.mipmap_filter = filter;
   state.tm0.wrap_u = WRAP_MODE_CLAMP;
   state.tm0.wrap_v = WRAP_MODE_CLAMP;
   state.tm0.diag_lod = LOD_TYPE_EDGE;
   state.tm1.max_lod = 255;
   return state;
}

SamplerState sampler_state_point(void)
{
   return sampler_state_filter(FILTER_MODE_NEAR);
}

SamplerState sampler_state_linear(void)
{
   return sampler_state_filter(FILTER_MODE_LINEAR);
}

FramebufferState framebuffer_state_color(u32 format)
{
   FramebufferState state;
   state.hex = 0;
   state.color_texture_format = format;
   state.depth_texture_format = GFX_TEXFMT_UNDEFINED;
   state.samples = 1;
   return state;
}

FramebufferState framebuffer_state_rgba8(void)
{
   return framebuffer_state_color(GFX_TEXFMT_RGBA8);
}
