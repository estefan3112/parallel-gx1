/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_VULKAN_VKPIPELINE_H
#define VIDEOBACKENDS_VULKAN_VKPIPELINE_H

/* The backend interface's pipelines and vertex formats (VideoCommon/GfxBackend.h) */

#include <stdint.h>

#include <retro_common_api.h>

#include "VideoBackends/Vulkan/Constants.h"
#include "VideoCommon/GfxBackend.h"
#include "VideoCommon/VideoConfigC.h"

RETRO_BEGIN_DECLS

/* A pipeline's cull mode and depth state, set per draw when the device can: the VkCullModeFlags,
 * depth test, depth write and VkCompareOp, and a bit saying they are set this way. */
#define VK_DYNAMIC_CULL_MASK 0x3u
#define VK_DYNAMIC_DEPTH_TEST (1u << 2)
#define VK_DYNAMIC_DEPTH_WRITE (1u << 3)
#define VK_DYNAMIC_DEPTH_OP_SHIFT 4
#define VK_DYNAMIC_DEPTH_OP_MASK (0x7u << VK_DYNAMIC_DEPTH_OP_SHIFT)
#define VK_DYNAMIC_USED (1u << 31)

/* Its blending, set per draw when the device can as well: the bits of the BlendingState left out
 * of the pipeline (enable, write mask, equations and factors), with use_dual_src, which picks the
 * factors, and a bit saying it is set this way. */
#define VK_DYNAMIC_BLEND_MASK 0x000fff79u
#define VK_DYNAMIC_BLEND_DUAL_SRC 0x00000080u
#define VK_DYNAMIC_BLEND_USED (1u << 31)
/* and, when the device can set it per draw too, the logic op: its enable and mode bits, and a bit
 * saying they are set this way */
#define VK_DYNAMIC_BLEND_LOGIC_MASK 0x00f00002u
#define VK_DYNAMIC_BLEND_LOGIC_USED (1u << 30)
/* and the temporal upscaler's motion vector target, the second colour attachment, where the
 * pipeline has one (FB_MOTION), and whether it may write it: a GX pipeline's specialized shaders
 * do, for draws not blended that update the colour */
#define VK_DYNAMIC_BLEND_MV_TARGET (1u << 28)
#define VK_DYNAMIC_BLEND_MV_GX (1u << 27)

struct vulkan_shared_pipeline;

typedef struct vulkan_pipeline
{
   struct gfx_pipeline base;
   VkPipeline pipeline;
   VkPipelineLayout layout;
   struct vulkan_shared_pipeline *shared; /* NULL where the pipeline is its own */
   uint32_t dynamic_state; /* 0, or the VK_DYNAMIC_* to set before drawing with it */
   uint32_t dynamic_blend; /* 0, or the VK_DYNAMIC_BLEND_* */
   uint32_t mv_bits;       /* VK_DYNAMIC_BLEND_MV_*, set beside its dynamic blending */
} vulkan_pipeline_t;

typedef struct vulkan_vertex_format
{
   struct gfx_vertex_format base;
   uint32_t num_attributes;
   VkVertexInputAttributeDescription attributes[MAX_VERTEX_ATTRIBUTES];
} vulkan_vertex_format_t;

/* As the backend comes up, with no pipeline alive */
void vulkan_pipelines_init(void);
/* The parts kept for linking, at shutdown, with no pipeline left */
void vulkan_pipelines_destroy_libraries(void);
/* Once the last is gone, or is about to be */
void vulkan_pipelines_shutdown(void);

/* What a GX or ubershader pipeline drawing in these states (their words, VideoCommon/GfxState.h)
 * sets per draw, as VK_DYNAMIC_* and VK_DYNAMIC_BLEND_*: 0 for what the device cannot set. */
void vulkan_draw_state(uint32_t rasterization, uint32_t depth, uint32_t blending,
      uint32_t *state, uint32_t *blend);
/* The bits of those words that are (uDrawState*Bits) */
void vulkan_fill_backend_info_draw_state(backend_info_t *info);

/* A BlendingState's, also with the VK_DYNAMIC_BLEND_* in it: how the colour is blended, how the
 * motion vectors are written beside it, and its logic op */
void vulkan_color_blend(VkPipelineColorBlendAttachmentState *out, uint32_t blending);
void vulkan_motion_vector_blend(VkPipelineColorBlendAttachmentState *out, uint32_t blending,
      uint32_t mv_bits);
VkLogicOp vulkan_logic_op(uint32_t logic_mode);

void vulkan_pipeline_fill_ops(struct gfx_backend_ops *ops);

RETRO_END_DECLS

#endif
