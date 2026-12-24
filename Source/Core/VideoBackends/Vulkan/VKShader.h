/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_VULKAN_VKSHADER_H
#define VIDEOBACKENDS_VULKAN_VKSHADER_H

/* The backend interface's shaders (VideoCommon/GfxBackend.h), which rslc compiles to SPIR-V */

#include <stdint.h>

#include <retro_common_api.h>

#include "VideoBackends/Vulkan/VulkanLoader.h"
#include "VideoCommon/GfxBackend.h"
#include "VideoCommon/ShaderBinary.h"

RETRO_BEGIN_DECLS

typedef struct vulkan_shader
{
   struct gfx_shader base;
   /* its own among the shaders made since the backend came up: one made where one that is gone
    * was is another */
   uint32_t uid;
   shader_binary_t spirv; /* kept for the disk cache, where there is one */
   VkShaderModule module;       /* a graphics stage's */
   VkPipeline compute_pipeline; /* a compute stage's */
} vulkan_shader_t;

/* As the backend comes up, before any is made, and once the last is gone, or is about to be */
void vulkan_shaders_init(void);
void vulkan_shaders_shutdown(void);

void vulkan_shader_fill_ops(struct gfx_backend_ops *ops);

RETRO_END_DECLS

#endif
