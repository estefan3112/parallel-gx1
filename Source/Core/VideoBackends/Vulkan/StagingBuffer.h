/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_VULKAN_STAGING_BUFFER_H
#define VIDEOBACKENDS_VULKAN_STAGING_BUFFER_H

#include <boolean.h>
#include <retro_common_api.h>

#include "VideoBackends/Vulkan/Constants.h"

RETRO_BEGIN_DECLS

/* A buffer to upload from or read back into, mapped for as long as it lives */
typedef struct vulkan_staging_buffer
{
   VkBuffer buffer;
   vk_heap_alloc_t alloc;
   VkDeviceSize size;
   char *map; /* alloc's */
} vulkan_staging_buffer_t;

/* False, with nothing made, where there is no memory */
bool vulkan_staging_buffer_init(vulkan_staging_buffer_t *staging,
      enum vulkan_staging_buffer_type type, VkDeviceSize size, VkBufferUsageFlags usage);
/* Once the GPU is done with the current command buffer. Also one that is zeroed. */
void vulkan_staging_buffer_free(vulkan_staging_buffer_t *staging);

/* What was written into the map is there for the GPU */
void vulkan_staging_buffer_flush(vulkan_staging_buffer_t *staging);
/* What the GPU wrote, and has finished, is there in the map */
void vulkan_staging_buffer_invalidate(vulkan_staging_buffer_t *staging);

/* Before the GPU writes it, and after, for it to be read here */
void vulkan_staging_buffer_before_gpu_write(const vulkan_staging_buffer_t *staging,
      VkCommandBuffer command_buffer, VkAccessFlags access, VkPipelineStageFlags stage);
void vulkan_staging_buffer_after_gpu_write(const vulkan_staging_buffer_t *staging,
      VkCommandBuffer command_buffer, VkAccessFlags access, VkPipelineStageFlags stage);

/* A barrier for a part of a buffer */
void vulkan_buffer_barrier(VkCommandBuffer command_buffer, VkBuffer buffer,
      VkAccessFlags src_access, VkAccessFlags dst_access, VkDeviceSize offset, VkDeviceSize size,
      VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage);

RETRO_END_DECLS

#endif
