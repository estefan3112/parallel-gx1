/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_VULKAN_OBJECT_CACHE_H
#define VIDEOBACKENDS_VULKAN_OBJECT_CACHE_H

/* What is made once and used by everything: the descriptor set and pipeline layouts, the
 * samplers, the render passes, the driver's pipeline cache and the memory textures are uploaded
 * through */

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "VideoBackends/Vulkan/Constants.h"
#include "VideoBackends/Vulkan/StreamBuffer.h"
#include "VideoCommon/GfxBackend.h"

RETRO_BEGIN_DECLS

typedef struct vulkan_objects
{
   VkDescriptorSetLayout set_layouts[NUM_DESCRIPTOR_SET_LAYOUTS];
   VkPipelineLayout pipeline_layouts[NUM_PIPELINE_LAYOUTS];
   VkSampler point_sampler;
   /* given to the driver wherever a pipeline is made */
   VkPipelineCache pipeline_cache;
   vulkan_stream_buffer_t texture_upload;
} vulkan_objects_t;

extern vulkan_objects_t g_vulkan_objects;

/* As the backend comes up, on the device: first of all that is made on it. Where it fails, what
 * was made is destroyed with vulkan_objects_destroy as well. */
bool vulkan_objects_create(void);
/* As it goes, last; also where there are none */
void vulkan_objects_destroy(void);

/* The sampler of a state, VK_NULL_HANDLE where the driver makes none */
VkSampler vulkan_get_sampler(const struct gfx_sampler_state *state);
/* Destroys them, for when the anisotropy changes: the GPU has to be done with them */
void vulkan_clear_samplers(void);

/* A render pass of these attachments: the colour, the depth, then the temporal upscaler's motion
 * vectors, each VK_FORMAT_UNDEFINED for none. VK_NULL_HANDLE where it cannot be made. */
VkRenderPass vulkan_get_render_pass(VkFormat color_format, VkFormat depth_format,
      VkFormat mv_format, uint32_t samples, VkAttachmentLoadOp load_op);

/* The driver's cache to disk; and to disk, then the one of the settings now */
void vulkan_save_pipeline_cache(void);
void vulkan_reload_pipeline_cache(void);
/* Where on disk, by the settings (VKMain.cpp) */
void vulkan_pipeline_cache_path(char *path, size_t size);

/* The most descriptors of a type one set of any layout holds: a pool with this many for each set
 * it may allocate never runs out of a type first */
uint32_t vulkan_most_descriptors_per_set(VkDescriptorType type);

RETRO_END_DECLS

#endif
