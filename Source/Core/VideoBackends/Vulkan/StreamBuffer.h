/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_VULKAN_STREAM_BUFFER_H
#define VIDEOBACKENDS_VULKAN_STREAM_BUFFER_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "VideoBackends/Vulkan/Constants.h"

RETRO_BEGIN_DECLS

/* A power of two, and more than there are command buffers in flight */
#define VULKAN_STREAM_FENCES 32

/* Up to where in the buffer the command buffers up to a fence used it */
typedef struct vulkan_stream_fence
{
   uint64_t counter;
   uint32_t offset;
} vulkan_stream_fence_t;

/* A ring in memory the GPU reads, mapped for as long as it lives: what is used once is written
 * straight into it, and its room is there again once the GPU is done with it. */
typedef struct vulkan_stream_buffer
{
   VkBuffer buffer;
   uint8_t *map;
   uint32_t size;
   uint32_t offset;       /* where the next is written */
   uint32_t gpu_position; /* what is from here to offset may be read by the GPU still */
   uint32_t reserved;
   uint32_t first_fence;
   uint32_t num_fences;
   /* a ring too, oldest first */
   vulkan_stream_fence_t fences[VULKAN_STREAM_FENCES];
   vk_heap_alloc_t alloc;
} vulkan_stream_buffer_t;

/* False, with nothing made, where there is no memory. heap_usage is VK_HEAP_UPLOAD, or
 * VK_HEAP_UPLOAD_CACHED for what is written in place. */
bool vulkan_stream_buffer_init(vulkan_stream_buffer_t *stream, VkBufferUsageFlags usage,
      uint32_t size, enum vk_heap_usage heap_usage);
/* Once the GPU is done with the current command buffer. Also one that is zeroed. */
void vulkan_stream_buffer_free(vulkan_stream_buffer_t *stream);

/* Room for num_bytes at offset, which is then a multiple of alignment. False where there is only
 * room once the command buffer that is recorded was executed; without wait_for_gpu also where the
 * GPU would have to be waited for. */
bool vulkan_stream_buffer_reserve(vulkan_stream_buffer_t *stream, uint32_t num_bytes,
      uint32_t alignment, bool wait_for_gpu);
/* No more than was reserved, once written; offset is after it then */
void vulkan_stream_buffer_commit(vulkan_stream_buffer_t *stream, uint32_t num_bytes);

/* Where what was reserved is written */
static INLINE uint8_t *vulkan_stream_buffer_pointer(const vulkan_stream_buffer_t *stream)
{
   return stream->map + stream->offset;
}

RETRO_END_DECLS

#endif
