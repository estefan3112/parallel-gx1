// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/RenderState.h"

#include <algorithm>

#include "VideoCommon/BPMemory.h"
#include "VideoCommon/TextureConfig.h"

void RasterizationState::Generate(const BPMemory& bp, PrimitiveType primitive_type)
{
  cull_mode = bp.genMode.cull_mode;
  primitive = primitive_type;

  // Back-face culling should be disabled for points/lines.
  if (primitive_type != PRIMITIVE_TYPE_TRIANGLES && primitive_type != PRIMITIVE_TYPE_TRIANGLE_STRIP)
    cull_mode = CULL_MODE_NONE;
}

void DepthState::Generate(const BPMemory& bp)
{
  test_enable = bp.zmode.test_enable;
  update_enable = bp.zmode.update_enable;
  func = bp.zmode.func;
}

// (the source's factors and the destination's have the alphas' values in common)
static bool IsDualSrc(u32 factor)
{
  return factor == SRC_BLEND_FACTOR_SRC_ALPHA || factor == SRC_BLEND_FACTOR_INV_SRC_ALPHA;
}

bool BlendingState::RequiresDualSrc() const
{
  bool requires_dual_src = false;
  requires_dual_src |= IsDualSrc(src_factor) || IsDualSrc(src_factor_alpha);
  requires_dual_src |= IsDualSrc(dst_factor) || IsDualSrc(dst_factor_alpha);
  requires_dual_src &= blend_enable && use_dual_src;
  return requires_dual_src;
}

// If the framebuffer format has no alpha channel, it is assumed to
// ONE on blending. As the backends may emulate this framebuffer
// configuration with an alpha channel, we just drop all references
// to the destination alpha channel.
static u32 RemoveDstAlphaUsage(u32 factor)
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

// We separate the blending parameter for rgb and alpha. For blending
// the alpha component, CLR and ALPHA are identical. So just always
// use ALPHA as this makes it easier for the backends to use the second
// alpha value of dual source blending.
static DstBlendFactor RemoveSrcColorUsage(DstBlendFactor factor)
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

// Same as RemoveSrcColorUsage, but because of the overlapping enum,
// this must be written as another function.
static SrcBlendFactor RemoveDstColorUsage(SrcBlendFactor factor)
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

void BlendingState::Generate(const BPMemory& bp)
{
  // Start with everything disabled.
  hex = 0;

  const bool target_has_alpha = bp.zcontrol.pixel_format == PIXEL_FORMAT_RGBA6_Z24;
  const bool alpha_test_may_succeed = alpha_test_result(bp.alpha_test) != ALPHA_TEST_FAIL;

  color_update = bp.blendmode.color_update && alpha_test_may_succeed;
  alpha_update = bp.blendmode.alpha_update && target_has_alpha && alpha_test_may_succeed;
  const bool dst_alpha = bp.dstalpha.enable && alpha_update;
  use_dual_src = true;

  if (bp.blendmode.blend_enable)
  {
    if (bp.blendmode.subtract)
    {
      blend_enable = true;
      subtract_alpha = subtract = true;
      src_factor_alpha = src_factor = SRC_BLEND_FACTOR_ONE;
      dst_factor_alpha = dst_factor = DST_BLEND_FACTOR_ONE;

      if (dst_alpha)
      {
        subtract_alpha = false;
        src_factor_alpha = SRC_BLEND_FACTOR_ONE;
        dst_factor_alpha = DST_BLEND_FACTOR_ZERO;
      }
    }
    else
    {
      blend_enable = true;
      src_factor = bp.blendmode.src_factor;
      dst_factor = bp.blendmode.dst_factor;
      if (!target_has_alpha)
      {
        // uses ONE instead of DSTALPHA
        src_factor = RemoveDstAlphaUsage(src_factor);
        dst_factor = RemoveDstAlphaUsage(dst_factor);
      }
      // replaces SrcClr with SrcAlpha and DstClr with DstAlpha, it is important to
      // use the dst function for the src factor and vice versa
      src_factor_alpha = RemoveDstColorUsage(src_factor);
      dst_factor_alpha = RemoveSrcColorUsage(dst_factor);

      if (dst_alpha)
      {
        src_factor_alpha = SRC_BLEND_FACTOR_ONE;
        dst_factor_alpha = DST_BLEND_FACTOR_ZERO;
      }
    }
  }
  else if (bp.blendmode.logic_op_enable)
  {
    if (bp.blendmode.logic_mode == LOGIC_OP_NOOP)
    {
      // Fast path for Kirby's Return to Dreamland, they use it with dst_alpha.
      color_update = false;
      alpha_update = alpha_update && dst_alpha;
    }
    else
    {
      logic_op_enable = true;
      logic_mode = bp.blendmode.logic_mode;

      if (dst_alpha)
      {
        // TODO: Not supported by backends.
      }
    }
  }

  // If we aren't writing color or alpha, don't blend it.
  // Intel GPUs on D3D12 seem to have issues with dual-source blend if the second source is used in
  // the blend state but not actually written (i.e. the alpha src or dst factor is src alpha, but
  // alpha update is disabled). So, change the blending configuration to not use a dual-source
  // factor. Note that in theory, disabling writing should render these irrelevant.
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
}

void BlendingState::ApproximateLogicOpWithBlending()
{
  struct LogicOpApproximation
  {
    bool blend_enable;
    bool subtract;
    SrcBlendFactor src_factor;
    DstBlendFactor dst_factor;
  };
  // TODO: This previously had a warning about SRC and DST being aliased and not to mix them,
  // but INVSRCCLR and INVDSTCLR were also aliased and were mixed.
  // Thus, NOR, EQUIV, INVERT, COPY_INVERTED, and OR_INVERTED duplicate(d) other values.
  static constexpr LogicOpApproximation approximations[16] = {
      // clang-format off
      {false, false, SRC_BLEND_FACTOR_ONE,         DST_BLEND_FACTOR_ZERO},        // CLEAR: 0
      {true,  false, SRC_BLEND_FACTOR_DST_CLR,     DST_BLEND_FACTOR_ZERO},        // AND
      {true,  true,  SRC_BLEND_FACTOR_ONE,         DST_BLEND_FACTOR_INV_SRC_CLR}, // AND_REVERSE
      {false, false, SRC_BLEND_FACTOR_ONE,         DST_BLEND_FACTOR_ZERO},        // COPY
      {true,  true,  SRC_BLEND_FACTOR_DST_CLR,     DST_BLEND_FACTOR_ONE},         // AND_INVERTED
      {true,  false, SRC_BLEND_FACTOR_ZERO,        DST_BLEND_FACTOR_ONE},         // NOOP
      {true,  false, SRC_BLEND_FACTOR_INV_DST_CLR, DST_BLEND_FACTOR_INV_SRC_CLR}, // XOR
      {true,  false, SRC_BLEND_FACTOR_INV_DST_CLR, DST_BLEND_FACTOR_ONE},         // OR
      {true,  false, SRC_BLEND_FACTOR_INV_DST_CLR, DST_BLEND_FACTOR_INV_SRC_CLR}, // NOR
      {true,  false, SRC_BLEND_FACTOR_INV_DST_CLR, DST_BLEND_FACTOR_ZERO},        // EQUIV
      {true,  false, SRC_BLEND_FACTOR_INV_DST_CLR, DST_BLEND_FACTOR_ZERO},        // INVERT: 255
      {true,  false, SRC_BLEND_FACTOR_ONE,         DST_BLEND_FACTOR_INV_DST_ALPHA}, // OR_REVERSE
      {false, false, SRC_BLEND_FACTOR_ONE,         DST_BLEND_FACTOR_ZERO},        // COPY_INVERTED
      {true,  false, SRC_BLEND_FACTOR_INV_DST_CLR, DST_BLEND_FACTOR_ONE},         // OR_INVERTED
      {true,  false, SRC_BLEND_FACTOR_INV_DST_CLR, DST_BLEND_FACTOR_INV_SRC_CLR}, // NAND
      {false, false, SRC_BLEND_FACTOR_ONE,         DST_BLEND_FACTOR_ZERO},        // SET: 255
      // clang-format on
  };

  logic_op_enable = false;
  use_dual_src = false;
  const LogicOpApproximation& approximation = approximations[static_cast<u32>(logic_mode)];
  if (approximation.blend_enable)
  {
    blend_enable = true;
    subtract = approximation.subtract;
    src_factor = approximation.src_factor;
    src_factor_alpha = approximation.src_factor;
    dst_factor = approximation.dst_factor;
    dst_factor_alpha = approximation.dst_factor;
  }
}

bool BlendingState::LogicOpApproximationIsExact()
{
  switch (logic_mode)
  {
  case LOGIC_OP_CLEAR:
  case LOGIC_OP_SET:
  case LOGIC_OP_NOOP:
  case LOGIC_OP_INVERT:
  case LOGIC_OP_COPY_INVERTED:
  case LOGIC_OP_COPY:
    return true;
  default:
    return false;
  }
}

bool BlendingState::LogicOpApproximationWantsShaderHelp()
{
  switch (logic_mode)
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

void SamplerState::Generate(const BPMemory& bp, u32 index)
{
  const auto& tex = *tex_unit(&bp.tex, index);
  const TexMode0& bp_tm0 = tex.texMode0;
  const TexMode1& bp_tm1 = tex.texMode1;

  // GX can configure the mip filter to none. However, D3D and Vulkan can't express this in their
  // sampler states. Therefore, we set the min/max LOD to zero if this option is used.
  tm0.min_filter = bp_tm0.min_filter;
  tm0.mipmap_filter =
      bp_tm0.mipmap_filter == MIP_MODE_LINEAR ? FILTER_MODE_LINEAR : FILTER_MODE_NEAR;
  tm0.mag_filter = bp_tm0.mag_filter;

  // If mipmaps are disabled, clamp min/max lod
  if (bp_tm0.mipmap_filter == MIP_MODE_NONE)
  {
    tm1.max_lod = 0;
    tm1.min_lod = 0;
    tm0.lod_bias = 0;
  }
  else
  {
    // NOTE: When comparing, max is checked first, then min; if max is less than min, max wins
    tm1.max_lod = bp_tm1.max_lod;
    tm1.min_lod = std::min(tm1.max_lod, bp_tm1.min_lod);
    tm0.lod_bias = bp_tm0.lod_bias * (256 / 32);
  }

  // Wrap modes
  // Hardware testing indicates that wrap_mode set to 3 behaves the same as clamp.
  auto filter_invalid_wrap = [](WrapMode mode) {
    return (mode <= WRAP_MODE_MIRROR) ? mode : WRAP_MODE_CLAMP;
  };
  tm0.wrap_u = filter_invalid_wrap(bp_tm0.wrap_s);
  tm0.wrap_v = filter_invalid_wrap(bp_tm0.wrap_t);
  if (bp_tm0.max_aniso == MAX_ANISO_TWO)
    tm0.anisotropic_filtering = 1;
  else if (bp_tm0.max_aniso == MAX_ANISO_FOUR)
    tm0.anisotropic_filtering = 2;
  else
    tm0.anisotropic_filtering = 0;

  tm0.diag_lod = bp_tm0.diag_lod;
  tm0.lod_clamp = bp_tm0.lod_clamp;  // TODO: What does this do?
}

namespace RenderState
{
RasterizationState GetInvalidRasterizationState()
{
  RasterizationState state;
  state.hex = UINT32_C(0xFFFFFFFF);
  return state;
}

RasterizationState GetNoCullRasterizationState(PrimitiveType primitive)
{
  RasterizationState state = {};
  state.cull_mode = CULL_MODE_NONE;
  state.primitive = primitive;
  return state;
}

RasterizationState GetCullBackFaceRasterizationState(PrimitiveType primitive)
{
  RasterizationState state = {};
  state.cull_mode = CULL_MODE_BACK;
  state.primitive = primitive;
  return state;
}

DepthState GetInvalidDepthState()
{
  DepthState state;
  state.hex = UINT32_C(0xFFFFFFFF);
  return state;
}

DepthState GetNoDepthTestingDepthState()
{
  DepthState state = {};
  state.test_enable = false;
  state.update_enable = false;
  state.func = COMPARE_MODE_ALWAYS;
  return state;
}

DepthState GetAlwaysWriteDepthState()
{
  DepthState state = {};
  state.test_enable = true;
  state.update_enable = true;
  state.func = COMPARE_MODE_ALWAYS;
  return state;
}

BlendingState GetInvalidBlendingState()
{
  BlendingState state;
  state.hex = UINT32_C(0xFFFFFFFF);
  return state;
}

BlendingState GetNoBlendingBlendState()
{
  BlendingState state = {};
  state.use_dual_src = false;
  state.blend_enable = false;
  state.src_factor = SRC_BLEND_FACTOR_ONE;
  state.src_factor_alpha = SRC_BLEND_FACTOR_ONE;
  state.dst_factor = DST_BLEND_FACTOR_ZERO;
  state.dst_factor_alpha = DST_BLEND_FACTOR_ZERO;
  state.logic_op_enable = false;
  state.color_update = true;
  state.alpha_update = true;
  return state;
}

BlendingState GetNoColorWriteBlendState()
{
  BlendingState state = {};
  state.use_dual_src = false;
  state.blend_enable = false;
  state.src_factor = SRC_BLEND_FACTOR_ONE;
  state.src_factor_alpha = SRC_BLEND_FACTOR_ONE;
  state.dst_factor = DST_BLEND_FACTOR_ZERO;
  state.dst_factor_alpha = DST_BLEND_FACTOR_ZERO;
  state.logic_op_enable = false;
  state.color_update = false;
  state.alpha_update = false;
  return state;
}

SamplerState GetPointSamplerState()
{
  SamplerState state = {};
  state.tm0.min_filter = FILTER_MODE_NEAR;
  state.tm0.mag_filter = FILTER_MODE_NEAR;
  state.tm0.mipmap_filter = FILTER_MODE_NEAR;
  state.tm0.wrap_u = WRAP_MODE_CLAMP;
  state.tm0.wrap_v = WRAP_MODE_CLAMP;
  state.tm1.min_lod = 0;
  state.tm1.max_lod = 255;
  state.tm0.lod_bias = 0;
  state.tm0.anisotropic_filtering = false;
  state.tm0.diag_lod = LOD_TYPE_EDGE;
  state.tm0.lod_clamp = false;
  return state;
}

SamplerState GetLinearSamplerState()
{
  SamplerState state = {};
  state.tm0.min_filter = FILTER_MODE_LINEAR;
  state.tm0.mag_filter = FILTER_MODE_LINEAR;
  state.tm0.mipmap_filter = FILTER_MODE_LINEAR;
  state.tm0.wrap_u = WRAP_MODE_CLAMP;
  state.tm0.wrap_v = WRAP_MODE_CLAMP;
  state.tm1.min_lod = 0;
  state.tm1.max_lod = 255;
  state.tm0.lod_bias = 0;
  state.tm0.anisotropic_filtering = false;
  state.tm0.diag_lod = LOD_TYPE_EDGE;
  state.tm0.lod_clamp = false;
  return state;
}

FramebufferState GetColorFramebufferState(AbstractTextureFormat format)
{
  FramebufferState state = {};
  state.color_texture_format = format;
  state.depth_texture_format = AbstractTextureFormat::Undefined;
  state.per_sample_shading = false;
  state.samples = 1;
  return state;
}

FramebufferState GetRGBA8FramebufferState()
{
  return GetColorFramebufferState(AbstractTextureFormat::RGBA8);
}

}  // namespace RenderState
