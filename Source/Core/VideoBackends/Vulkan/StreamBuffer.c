/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoBackends/Vulkan/StreamBuffer.h"

#include <string.h>

#include "Common/Align.h"
#include "Common/MsgHandler.h"
#include "VideoBackends/Vulkan/CommandBuffers.h"
#include "VideoBackends/Vulkan/VulkanContext.h"

bool vulkan_stream_buffer_init(vulkan_stream_buffer_t *stream, VkBufferUsageFlags usage,
      uint32_t size, enum vk_heap_usage heap_usage)
{
   VkBufferCreateInfo info;
   VkResult res;

   memset(stream, 0, sizeof(*stream));
   memset(&info, 0, sizeof(info));
   info.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   info.size        = size;
   info.usage       = usage;
   info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

   /* Host-visible system memory. Host-visible VRAM is slower in practice. */
   res = vk_heap_create_buffer(&g_vulkan.heap, &info, heap_usage, &stream->buffer,
         &stream->alloc);
   if (res != VK_SUCCESS)
   {
      LOG_VULKAN_ERROR(res, "vk_heap_create_buffer failed: ");
      memset(stream, 0, sizeof(*stream));
      return false;
   }
   stream->map  = (uint8_t*)stream->alloc.mapped;
   stream->size = size;
   return true;
}

void vulkan_stream_buffer_free(vulkan_stream_buffer_t *stream)
{
   if (stream->buffer != VK_NULL_HANDLE)
      vulkan_defer_buffer(stream->buffer, &stream->alloc);
   memset(stream, 0, sizeof(*stream));
}

static vulkan_stream_fence_t *stream_fence(vulkan_stream_buffer_t *stream, uint32_t i)
{
   return &stream->fences[(stream->first_fence + i) & (VULKAN_STREAM_FENCES - 1)];
}

static void drop_fences(vulkan_stream_buffer_t *stream, uint32_t count)
{
   stream->first_fence = (stream->first_fence + count) & (VULKAN_STREAM_FENCES - 1);
   stream->num_fences -= count;
}

/* What the GPU is done with by now */
static void update_gpu_position(vulkan_stream_buffer_t *stream)
{
   const uint64_t completed = vulkan_completed_fence();
   uint32_t done            = 0;
   while (done < stream->num_fences && completed >= stream_fence(stream, done)->counter)
   {
      stream->gpu_position = stream_fence(stream, done)->offset;
      done++;
   }
   drop_fences(stream, done);
}

/* What was committed is the current command buffer's. */
static void update_current_fence(vulkan_stream_buffer_t *stream)
{
   const uint64_t counter = vulkan_current_fence();
   vulkan_stream_fence_t *fence;

   /* None where the GPU is caught up with the buffer */
   if (stream->offset == stream->gpu_position)
      return;

   if (stream->num_fences)
   {
      fence = stream_fence(stream, stream->num_fences - 1);
      if (fence->counter == counter)
      {
         fence->offset = stream->offset;
         return;
      }
   }

   /* The first of a new command buffer: the GPU may have got on. */
   update_gpu_position(stream);
   if (stream->num_fences == VULKAN_STREAM_FENCES)
   {
      /* Never with fewer command buffers in flight than that; made room for all the same. */
      vulkan_wait_fence(stream_fence(stream, 0)->counter);
      stream->gpu_position = stream_fence(stream, 0)->offset;
      drop_fences(stream, 1);
   }
   fence          = stream_fence(stream, stream->num_fences++);
   fence->counter = counter;
   fence->offset  = stream->offset;
}

/* Waits for as many fences as it takes for num_bytes to have room. */
static bool wait_for_room(vulkan_stream_buffer_t *stream, uint32_t num_bytes)
{
   uint32_t new_offset       = 0;
   uint32_t new_gpu_position = 0;
   uint64_t counter;
   uint32_t i;

   for (i = 0; i < stream->num_fences; i++)
   {
      const uint32_t gpu_position = stream_fence(stream, i)->offset;

      /* The last resort: a command buffer was executed with nothing written after it, so once its
       * fence is signaled the whole buffer is consumed. */
      if (stream->offset == gpu_position)
         break;

      if (stream->offset > gpu_position)
      {
         /* The GPU has followed, and wrapped around: from the offset to the end is free, and from
          * the start to the GPU. */
         if (stream->size - stream->offset >= num_bytes)
         {
            new_offset       = stream->offset;
            new_gpu_position = gpu_position;
            break;
         }
         /* Never up to the GPU: that would look like it has consumed what was just written. */
         if (gpu_position > num_bytes)
         {
            new_gpu_position = gpu_position;
            break;
         }
      }
      else if (gpu_position - stream->offset > num_bytes)
      {
         /* Behind the GPU, there is room up to it. */
         new_offset       = stream->offset;
         new_gpu_position = gpu_position;
         break;
      }
   }

   /* The command buffer that is recorded has to be executed first, by the caller. */
   if (i == stream->num_fences)
      return false;
   counter = stream_fence(stream, i)->counter;
   if (counter == vulkan_current_fence())
      return false;

   vulkan_wait_fence(counter);
   drop_fences(stream,
         stream->offset == stream_fence(stream, i)->offset ? stream->num_fences : i + 1);
   stream->offset       = new_offset;
   stream->gpu_position = new_gpu_position;
   return true;
}

bool vulkan_stream_buffer_reserve(vulkan_stream_buffer_t *stream, uint32_t num_bytes,
      uint32_t alignment, bool wait_for_gpu)
{
   const uint32_t required = num_bytes + alignment;

   if (required > stream->size)
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Attempting to allocate %u bytes from a %u byte stream buffer", (unsigned)num_bytes,
            (unsigned)stream->size);
      return false;
   }

   update_current_fence(stream);
   if (stream->offset >= stream->gpu_position)
   {
      /* From the offset to the end is free, or else from the start to the GPU; up to but never as
       * far as it, which would mean that it has caught up. */
      if (required > stream->size - stream->offset)
      {
         if (required < stream->gpu_position)
         {
            stream->offset   = 0;
            stream->reserved = num_bytes;
            return true;
         }
         if (!wait_for_gpu || !wait_for_room(stream, required))
            return false;
      }
   }
   else if (required >= stream->gpu_position - stream->offset
         && (!wait_for_gpu || !wait_for_room(stream, required)))
      return false;

   stream->offset   = common_align_up_u32(stream->offset, alignment);
   stream->reserved = num_bytes;
   return true;
}

void vulkan_stream_buffer_commit(vulkan_stream_buffer_t *stream, uint32_t num_bytes)
{
   VULKAN_ASSERT(num_bytes <= stream->reserved);

   /* nothing to do on coherent memory */
   vk_heap_flush(&g_vulkan.heap, &stream->alloc, stream->offset, num_bytes);
   stream->offset += num_bytes;
}
