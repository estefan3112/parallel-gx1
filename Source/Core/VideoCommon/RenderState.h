// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>
#include <functional>

#include "Common/CommonTypes.h"

struct BPMemory;

enum class AbstractTextureFormat : u32;

enum class CompareMode : u32;
enum class CullMode : u32;
enum class DstBlendFactor : u32;
enum class FilterMode : u32;
enum class LODType : u32;
enum class LogicOp : u32;
enum class PixelFormat : u32;
enum class SrcBlendFactor : u32;
enum class WrapMode : u32;

enum class PrimitiveType : u32
{
  Points,
  Lines,
  Triangles,
  TriangleStrip,
};

union RasterizationState
{
  void Generate(const BPMemory& bp, PrimitiveType primitive_type);

  RasterizationState() = default;
  RasterizationState(const RasterizationState&) = default;
  RasterizationState& operator=(const RasterizationState& rhs)
  {
    hex = rhs.hex;
    return *this;
  }
  RasterizationState(RasterizationState&&) = default;
  RasterizationState& operator=(RasterizationState&& rhs)
  {
    hex = rhs.hex;
    return *this;
  }

  /* the state of a word, as the backend interface passes it */
  static RasterizationState FromHex(u32 word)
  {
    RasterizationState state;
    state.hex = word;
    return state;
  }

  bool operator==(const RasterizationState& rhs) const { return hex == rhs.hex; }
  bool operator<(const RasterizationState& rhs) const { return hex < rhs.hex; }

  struct
  {
    CullMode cull_mode : 2;
    u32 : 1;
    PrimitiveType primitive : 2;
  };

  u32 hex = 0;
};

union FramebufferState
{
  FramebufferState() = default;
  FramebufferState(const FramebufferState&) = default;
  FramebufferState& operator=(const FramebufferState& rhs)
  {
    hex = rhs.hex;
    return *this;
  }
  FramebufferState(FramebufferState&&) = default;
  FramebufferState& operator=(FramebufferState&& rhs)
  {
    hex = rhs.hex;
    return *this;
  }

  bool operator==(const FramebufferState& rhs) const { return hex == rhs.hex; }

  struct
  {
    AbstractTextureFormat color_texture_format : 8;
    AbstractTextureFormat depth_texture_format : 8;
    u32 samples : 8;
    u32 per_sample_shading : 1;
    // a second colour target, RG16F, the temporal upscaler's motion vectors (Upscaler.h)
    u32 motion_vectors : 1;
  };

  u32 hex = 0;
};

union DepthState
{
  void Generate(const BPMemory& bp);

  DepthState() = default;
  DepthState(const DepthState&) = default;
  DepthState& operator=(const DepthState& rhs)
  {
    hex = rhs.hex;
    return *this;
  }
  DepthState(DepthState&&) = default;
  DepthState& operator=(DepthState&& rhs)
  {
    hex = rhs.hex;
    return *this;
  }

  /* the state of a word, as the backend interface passes it */
  static DepthState FromHex(u32 word)
  {
    DepthState state;
    state.hex = word;
    return state;
  }

  bool operator==(const DepthState& rhs) const { return hex == rhs.hex; }
  bool operator<(const DepthState& rhs) const { return hex < rhs.hex; }

  struct
  {
    u32 test_enable : 1;
    u32 update_enable : 1;
    CompareMode func : 3;
  };

  u32 hex = 0;
};

union BlendingState
{
  void Generate(const BPMemory& bp);

  // HACK: Replaces logical operations with blend operations.
  // Will not be bit-correct, and in some cases not even remotely in the same ballpark.
  void ApproximateLogicOpWithBlending();
  bool LogicOpApproximationIsExact();
  bool LogicOpApproximationWantsShaderHelp();

  BlendingState() = default;
  BlendingState(const BlendingState&) = default;
  BlendingState& operator=(const BlendingState& rhs)
  {
    hex = rhs.hex;
    return *this;
  }
  BlendingState(BlendingState&&) = default;
  BlendingState& operator=(BlendingState&& rhs)
  {
    hex = rhs.hex;
    return *this;
  }

  /* the state of a word, as the backend interface passes it */
  static BlendingState FromHex(u32 word)
  {
    BlendingState state;
    state.hex = word;
    return state;
  }

  bool operator==(const BlendingState& rhs) const { return hex == rhs.hex; }
  bool operator<(const BlendingState& rhs) const { return hex < rhs.hex; }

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

  bool RequiresDualSrc() const;

  u32 hex = 0;
};

struct SamplerState
{
  void Generate(const BPMemory& bp, u32 index);

  SamplerState() = default;
  SamplerState(const SamplerState&) = default;
  SamplerState& operator=(const SamplerState& rhs)
  {
    tm0.hex = rhs.tm0.hex;
    tm1.hex = rhs.tm1.hex;
    return *this;
  }
  SamplerState(SamplerState&&) = default;
  SamplerState& operator=(SamplerState&& rhs)
  {
    tm0.hex = rhs.tm0.hex;
    tm1.hex = rhs.tm1.hex;
    return *this;
  }

  bool operator==(const SamplerState& rhs) const { return Hex() == rhs.Hex(); }
  bool operator<(const SamplerState& rhs) const { return Hex() < rhs.Hex(); }

  constexpr u64 Hex() const { return tm0.hex | (static_cast<u64>(tm1.hex) << 32); }

  // Based on BPMemory TexMode0/TexMode1, but with slightly higher precision and some
  // simplifications
  union TM0
  {
    struct
    {
      // BP's mipmap_filter can be None, but that is represented here by setting min_lod and max_lod
      // to 0
      FilterMode min_filter : 1;
      FilterMode mag_filter : 1;
      FilterMode mipmap_filter : 1;
      // Guaranteed to be valid values (i.e. not 3)
      WrapMode wrap_u : 2;
      WrapMode wrap_v : 2;
      LODType diag_lod : 1;
      s32 lod_bias : 16;  // multiplied by 256, higher precision than normal
      u32 lod_clamp : 1;  // TODO: This isn't currently implemented
      u32 anisotropic_filtering : 4;
    };
    u32 hex = 0;
  };
  union TM1
  {
    struct
    {
      // Min is guaranteed to be less than or equal to max
      u32 min_lod : 8;  // multiplied by 16
      u32 max_lod : 8;  // multiplied by 16
    };
    u32 hex = 0;
  };

  TM0 tm0;
  TM1 tm1;
};

template <>
struct std::hash<SamplerState>
{
  std::size_t operator()(const SamplerState& state) const noexcept
  {
    return std::hash<u64>{}(state.Hex());
  }
};

namespace RenderState
{
RasterizationState GetInvalidRasterizationState();
RasterizationState GetNoCullRasterizationState(PrimitiveType primitive);
RasterizationState GetCullBackFaceRasterizationState(PrimitiveType primitive);
DepthState GetInvalidDepthState();
DepthState GetNoDepthTestingDepthState();
DepthState GetAlwaysWriteDepthState();
BlendingState GetInvalidBlendingState();
BlendingState GetNoBlendingBlendState();
BlendingState GetNoColorWriteBlendState();
SamplerState GetPointSamplerState();
SamplerState GetLinearSamplerState();
FramebufferState GetColorFramebufferState(AbstractTextureFormat format);
FramebufferState GetRGBA8FramebufferState();
}  // namespace RenderState

// First bit and width of the fields the generated shaders read
#define SamplerTM0_min_filter_BITS 0, 1
#define SamplerTM0_mag_filter_BITS 1, 1
#define SamplerTM0_mipmap_filter_BITS 2, 1
#define SamplerTM0_wrap_u_BITS 3, 2
#define SamplerTM0_wrap_v_BITS 5, 2
#define SamplerTM0_diag_lod_BITS 7, 1
#define SamplerTM0_lod_bias_BITS 8, 16
#define SamplerTM0_lod_clamp_BITS 24, 1
#define SamplerTM1_min_lod_BITS 0, 8
#define SamplerTM1_max_lod_BITS 8, 8
