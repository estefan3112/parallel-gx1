// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>
#include <memory>

#include "Common/ObjectPool.h"
#include "VideoBackends/Vulkan/VulkanLoader.h"
#include "VideoCommon/AbstractPipeline.h"
#include "VideoCommon/RenderState.h"
#include "VideoCommon/VideoConfig.h"

namespace Vulkan
{
/* A pipeline's cull mode and depth state, set per draw when the device
 * can (VKPipeline::GetDynamicState): the VkCullModeFlags, depth test,
 * depth write and VkCompareOp, and a bit saying they are set this way. */
#define VK_DYNAMIC_CULL_MASK 0x3u
#define VK_DYNAMIC_DEPTH_TEST (1u << 2)
#define VK_DYNAMIC_DEPTH_WRITE (1u << 3)
#define VK_DYNAMIC_DEPTH_OP_SHIFT 4
#define VK_DYNAMIC_DEPTH_OP_MASK (0x7u << VK_DYNAMIC_DEPTH_OP_SHIFT)
#define VK_DYNAMIC_USED (1u << 31)

/* Its blending, set per draw when the device can as well: the bits of the
 * BlendingState left out of the pipeline (enable, write mask, equations
 * and factors), with use_dual_src, which picks the factors, and a bit
 * saying it is set this way. */
#define VK_DYNAMIC_BLEND_MASK 0x000fff79u
#define VK_DYNAMIC_BLEND_DUAL_SRC 0x00000080u
#define VK_DYNAMIC_BLEND_USED (1u << 31)
/* and, when the device can set it per draw too, the logic op: its enable
 * and mode bits, and a bit saying they are set this way */
#define VK_DYNAMIC_BLEND_LOGIC_MASK 0x00f00002u
#define VK_DYNAMIC_BLEND_LOGIC_USED (1u << 30)
/* and the temporal upscaler's motion vector target, the second colour
 * attachment, where the pipeline has one (FramebufferState::motion_vectors),
 * and whether it may write it: a GX pipeline's specialized shaders do, for
 * draws not blended that update the colour */
#define VK_DYNAMIC_BLEND_MV_TARGET (1u << 28)
#define VK_DYNAMIC_BLEND_MV_GX (1u << 27)

struct VKSharedPipeline;

class VKPipeline final : public AbstractPipeline
{
public:
  explicit VKPipeline(const AbstractPipelineConfig& config, VkPipeline pipeline,
                      VkPipelineLayout pipeline_layout, AbstractPipelineUsage usage,
                      u32 dynamic_state, u32 dynamic_blend, VKSharedPipeline* shared);
  ~VKPipeline();

  /* from the class's pool: made at backend start, destroyed once every one is */
  OBJECT_POOL_MEMBERS

  VkPipeline GetVkPipeline() const { return m_pipeline; }
  VkPipelineLayout GetVkPipelineLayout() const { return m_pipeline_layout; }
  AbstractPipelineUsage GetUsage() const { return m_usage; }
  /* 0, or the VK_DYNAMIC_* state to set before drawing with it */
  u32 GetDynamicState() const { return m_dynamic_state; }
  /* 0, or the VK_DYNAMIC_BLEND_* state to set before drawing with it, for each of its colour
   * attachments */
  u32 GetDynamicBlend() const { return m_dynamic_blend; }
  /* VK_DYNAMIC_BLEND_MV_*: its motion vector target, set beside its dynamic blending */
  u32 GetMotionVectorBits() const { return m_mv_bits; }
  /* the motion vector target's write mask for a draw blended as state, with the pipeline's bits */
  static VkColorComponentFlags GetMotionVectorWriteMask(const BlendingState& state, u32 mv_bits);
  static void GetDynamicBlendState(u32 dynamic_blend, VkBool32* enable,
                                   VkColorBlendEquationEXT* equation,
                                   VkColorComponentFlags* write_mask);
  /* the VkLogicOp of a BlendingState's logic mode */
  static VkLogicOp GetVulkanLogicOp(u32 logic_mode);
  /* What a GX or ubershader pipeline drawing in these states sets per draw, in
   * GetDynamicState's and GetDynamicBlend's forms: 0 for what the device cannot set. */
  static void GetDrawState(const RasterizationState& rasterization, const DepthState& depth,
                           const BlendingState& blending, u32* state, u32* blend);
  /* The bits of those states set per draw (BackendInfo::uDrawState*Bits). */
  static void PopulateBackendInfoDrawState(backend_info_t* backend_info);
  static VKPipeline* Create(const AbstractPipelineConfig& config);
  /* Forgets every shared pipeline; only with none alive, as the backend
   * comes up. */
  static void ResetSharedPipelines();
  /* Destroys the pipeline libraries kept for linking; at shutdown, with no
   * pipeline left. */
  static void DestroySharedLibraries();

private:
  VkPipeline m_pipeline;
  VkPipelineLayout m_pipeline_layout;
  VKSharedPipeline* m_shared;
  AbstractPipelineUsage m_usage;
  u32 m_dynamic_state;
  u32 m_dynamic_blend;
  u32 m_mv_bits;
};

}  // namespace Vulkan
