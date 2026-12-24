/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoBackends/Vulkan/StagingBuffer.h"

#include <string.h>

#include "VideoBackends/Vulkan/CommandBuffers.h"
#include "VideoBackends/Vulkan/VulkanContext.h"
#include "VideoCommon/DriverDetails.h"

bool vulkan_staging_buffer_init(vulkan_staging_buffer_t *staging,
      enum vulkan_staging_buffer_type type, VkDeviceSize size, VkBufferUsageFlags usage)
{
   enum vk_heap_usage heap_usage =
         type == STAGING_BUFFER_TYPE_UPLOAD ? VK_HEAP_UPLOAD : VK_HEAP_READBACK;
   VkBufferCreateInfo info;
   VkResult res;

   memset(&info, 0, sizeof(info));
   info.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   info.size        = size;
   info.usage       = usage;
   info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

   /* Where cached memory is slow to read back, coherent memory is taken whatever else it is,
    * cached if there is such. */
   if (driver_has_bug(DRIVER_BUG_SLOW_CACHED_READBACK_MEMORY))
      heap_usage = VK_HEAP_HOST_COHERENT;

   res = vk_heap_create_buffer(&g_vulkan.heap, &info, heap_usage, &staging->buffer,
         &staging->alloc);
   if (res != VK_SUCCESS)
   {
      LOG_VULKAN_ERROR(res, "vk_heap_create_buffer failed: ");
      memset(staging, 0, sizeof(*staging));
      return false;
   }

   if (type == STAGING_BUFFER_TYPE_UPLOAD
         && !(vk_heap_flags(&g_vulkan.heap, &staging->alloc)
            & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Vulkan: Failed to find a coherent memory type for uploads, this will affect "
            "performance.");

   staging->size = size;
   staging->map  = (char*)staging->alloc.mapped;
   return true;
}

void vulkan_staging_buffer_free(vulkan_staging_buffer_t *staging)
{
   if (staging->buffer != VK_NULL_HANDLE)
      vulkan_defer_buffer(staging->buffer, &staging->alloc);
   memset(staging, 0, sizeof(*staging));
}

/* Nothing to do on coherent memory, either way */

void vulkan_staging_buffer_flush(vulkan_staging_buffer_t *staging)
{
   vk_heap_flush(&g_vulkan.heap, &staging->alloc, 0, VK_WHOLE_SIZE);
}

void vulkan_staging_buffer_invalidate(vulkan_staging_buffer_t *staging)
{
   vk_heap_invalidate(&g_vulkan.heap, &staging->alloc, 0, VK_WHOLE_SIZE);
}

void vulkan_staging_buffer_before_gpu_write(const vulkan_staging_buffer_t *staging,
      VkCommandBuffer command_buffer, VkAccessFlags access, VkPipelineStageFlags stage)
{
   vulkan_buffer_barrier(command_buffer, staging->buffer, VK_ACCESS_MEMORY_WRITE_BIT, access, 0,
         VK_WHOLE_SIZE, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, stage);
}

void vulkan_staging_buffer_after_gpu_write(const vulkan_staging_buffer_t *staging,
      VkCommandBuffer command_buffer, VkAccessFlags access, VkPipelineStageFlags stage)
{
   vulkan_buffer_barrier(command_buffer, staging->buffer, access, VK_ACCESS_HOST_READ_BIT, 0,
         VK_WHOLE_SIZE, stage, VK_PIPELINE_STAGE_HOST_BIT);
}

void vulkan_buffer_barrier(VkCommandBuffer command_buffer, VkBuffer buffer,
      VkAccessFlags src_access, VkAccessFlags dst_access, VkDeviceSize offset, VkDeviceSize size,
      VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage)
{
   VkBufferMemoryBarrier barrier;
   barrier.sType               = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
   barrier.pNext               = NULL;
   barrier.srcAccessMask       = src_access;
   barrier.dstAccessMask       = dst_access;
   barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   barrier.buffer              = buffer;
   barrier.offset              = offset;
   barrier.size                = size;
   vkCmdPipelineBarrier(command_buffer, src_stage, dst_stage, 0, 0, NULL, 1, &barrier, 0, NULL);
}
