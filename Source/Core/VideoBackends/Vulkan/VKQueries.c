/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include <retro_miscellaneous.h>

#include "VideoBackends/Vulkan/VKQueries.h"

#include "Common/MsgHandler.h"
#include "VideoBackends/Vulkan/CommandBuffers.h"
#include "VideoBackends/Vulkan/StagingBuffer.h"
#include "VideoBackends/Vulkan/StateTracker.h"
#include "VideoBackends/Vulkan/VKGfx.h"
#include "VideoBackends/Vulkan/VulkanContext.h"
#include "VideoCommon/GfxQuery.h"
#include "VideoCommon/VideoConfigC.h"

/* Occlusion queries in flight: 64 were too few for some games, 128 enough */
#define NUM_QUERIES 512u

/* The bounding box's four values */
#define BBOX_SIZE (4 * sizeof(int32_t))
#define BBOX_SHADER_ACCESS (VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT)

struct active_query
{
   uint64_t fence; /* of the command buffer it is in */
   uint32_t group; /* enum gfx_query_group */
};

static struct
{
   VkQueryPool pool;
   uint32_t first; /* the oldest pending */
   uint32_t next;
   struct active_query queries[NUM_QUERIES];
} s_queries;

static struct
{
   VkBuffer buffer;
   vk_heap_alloc_t alloc;
   vulkan_staging_buffer_t readback;
} s_bbox;

/* ---- the queries */

static void vk_reset_query(struct gfx_perf_query *self)
{
   gfx_query_reset(self);
   s_queries.first = 0;
   s_queries.next  = 0;
   vulkan_end_render_pass();
   vkCmdResetQueryPool(vulkan_command_buffer(), s_queries.pool, 0, NUM_QUERIES);
}

static bool vk_perf_query_initialize(struct gfx_perf_query *self)
{
   VkQueryPoolCreateInfo info;
   VkResult res;
   info.sType              = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
   info.pNext              = NULL;
   info.flags              = 0;
   info.queryType          = VK_QUERY_TYPE_OCCLUSION;
   info.queryCount         = NUM_QUERIES;
   info.pipelineStatistics = 0;
   res = vkCreateQueryPool(g_vulkan.device, &info, NULL, &s_queries.pool);
   if (res != VK_SUCCESS)
   {
      LOG_VULKAN_ERROR(res, "vkCreateQueryPool failed: ");
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Failed to create query pool");
      s_queries.pool = VK_NULL_HANDLE;
      return false;
   }
   /* they have to be reset once before they are used */
   vk_reset_query(self);
   return true;
}

static void vk_perf_query_delete(struct gfx_perf_query *self)
{
   vkDestroyQueryPool(g_vulkan.device, s_queries.pool, NULL);
   s_queries.pool = VK_NULL_HANDLE;
   gfx_default_ops.perf_query_delete(self);
}

/* The oldest count queries into the groups' sums: they are done, and do not wrap around */
static void queries_take(struct gfx_perf_query *self, uint32_t count)
{
   uint32_t results[NUM_QUERIES];
   uint32_t width, height;
   uint32_t i;
   const VkResult res = vkGetQueryPoolResults(g_vulkan.device, s_queries.pool, s_queries.first,
         count, count * sizeof(results[0]), results, sizeof(results[0]),
         VK_QUERY_RESULT_WAIT_BIT);
   if (res != VK_SUCCESS)
   {
      LOG_VULKAN_ERROR(res, "vkGetQueryPoolResults failed: ");
      memset(results, 0, count * sizeof(results[0]));
   }
   vulkan_end_render_pass();
   vkCmdResetQueryPool(vulkan_command_buffer(), s_queries.pool, s_queries.first, count);

   vulkan_efb_size(&width, &height);
   for (i = 0; i < count; i++)
   {
      uint64_t samples = gfx_query_native_count(results[i], width, height);
      if (g_ActiveConfig.iMultisamples > 1)
         samples /= g_ActiveConfig.iMultisamples;
      gfx_query_add_result(self, s_queries.queries[s_queries.first + i].group,
            (uint32_t)samples);
   }
   s_queries.first = (s_queries.first + count) % NUM_QUERIES;
   retro_atomic_fetch_sub_int(&self->query_count, (int)count);
}

/* Those the GPU is done with, after all of them where blocking is set */
static void queries_collect(struct gfx_perf_query *self, bool blocking)
{
   uint32_t pending = gfx_query_count(self);
   uint64_t completed;
   /* the oldest is submitted, for the GPU to be done with it some time */
   if (blocking || s_queries.queries[s_queries.first].fence == vulkan_current_fence())
      vulkan_execute(true, blocking);
   completed = vulkan_completed_fence();
   while (pending)
   {
      /* up to where the slots wrap around, then from there on */
      const uint32_t run = MIN(pending, NUM_QUERIES - s_queries.first);
      uint32_t count     = 0;
      while (count < run && s_queries.queries[s_queries.first + count].fence <= completed)
         count++;
      if (count)
         queries_take(self, count);
      if (count != run)
         break;
      pending -= count;
   }
}

static void vk_enable_query(struct gfx_perf_query *self, uint32_t group)
{
   const uint32_t count = gfx_query_count(self);
   /* waits only with no slot free, else keeps half of them free */
   if (count > NUM_QUERIES / 2)
      queries_collect(self, count == NUM_QUERIES);

   /* The state first, with what it may have to submit: a query is not open over that. It begins
    * within the render pass. */
   vulkan_bind_draw();
   if (!gfx_query_is_drawn(group))
      return;
   s_queries.queries[s_queries.next].group = group;
   vulkan_begin_render_pass();
   /* else it only tells whether there was any, which is wrong */
   vkCmdBeginQuery(vulkan_command_buffer(), s_queries.pool, s_queries.next,
         g_vulkan.info.features.occlusionQueryPrecise ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
}

static void vk_disable_query(struct gfx_perf_query *self, uint32_t group)
{
   if (!gfx_query_is_drawn(group))
      return;
   vkCmdEndQuery(vulkan_command_buffer(), s_queries.pool, s_queries.next);
   s_queries.queries[s_queries.next].fence = vulkan_current_fence();
   s_queries.next = (s_queries.next + 1) % NUM_QUERIES;
   retro_atomic_fetch_add_int(&self->query_count, 1);
}

static uint32_t vk_get_query_result(struct gfx_perf_query *self, uint32_t type)
{
   return gfx_query_result(self, type);
}

static bool vk_is_flushed(const struct gfx_perf_query *self)
{
   return gfx_query_count(self) == 0;
}

static void vk_flush_results(struct gfx_perf_query *self)
{
   if (!vk_is_flushed(self))
      queries_collect(self, true);
   VULKAN_ASSERT(vk_is_flushed(self));
}

/* ---- the bounding box: the pixel shaders narrow and widen it in a buffer of the GPU's */

static bool vk_bounding_box_initialize(struct gfx_bounding_box *self)
{
   VkBufferCreateInfo info;
   VkResult res;
   (void)self;
   info.sType                 = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   info.pNext                 = NULL;
   info.flags                 = 0;
   info.size                  = BBOX_SIZE;
   info.usage                 = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
      | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
   info.sharingMode           = VK_SHARING_MODE_EXCLUSIVE;
   info.queueFamilyIndexCount = 0;
   info.pQueueFamilyIndices   = NULL;
   res = vk_heap_create_buffer(&g_vulkan.heap, &info, VK_HEAP_DEVICE, &s_bbox.buffer,
         &s_bbox.alloc);
   if (res != VK_SUCCESS)
   {
      LOG_VULKAN_ERROR(res, "vk_heap_create_buffer failed: ");
      s_bbox.buffer = VK_NULL_HANDLE;
      return false;
   }
   if (!vulkan_staging_buffer_init(&s_bbox.readback, STAGING_BUFFER_TYPE_READBACK, BBOX_SIZE,
            VK_BUFFER_USAGE_TRANSFER_DST_BIT))
      return false;
   vulkan_bind_storage_buffer(s_bbox.buffer, 0, BBOX_SIZE);
   return true;
}

static void vk_bounding_box_delete(struct gfx_bounding_box *self)
{
   if (s_bbox.buffer != VK_NULL_HANDLE)
      vk_heap_destroy_buffer(&g_vulkan.heap, s_bbox.buffer, &s_bbox.alloc);
   vulkan_staging_buffer_free(&s_bbox.readback);
   memset(&s_bbox, 0, sizeof(s_bbox));
   gfx_default_ops.bounding_box_delete(self);
}

/* Between what the shaders do with it and a transfer */
static void bbox_to_transfer(VkCommandBuffer command_buffer, VkAccessFlags access)
{
   vulkan_buffer_barrier(command_buffer, s_bbox.buffer, BBOX_SHADER_ACCESS, access, 0, BBOX_SIZE,
         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
}

static void bbox_from_transfer(VkCommandBuffer command_buffer, VkAccessFlags access)
{
   vulkan_buffer_barrier(command_buffer, s_bbox.buffer, access, BBOX_SHADER_ACCESS, 0, BBOX_SIZE,
         VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
}

static void vk_bounding_box_read(struct gfx_bounding_box *self, uint32_t index, uint32_t length,
      int32_t *values)
{
   VkCommandBuffer command_buffer;
   VkBufferCopy region;
   (void)self;
   vulkan_end_render_pass();
   command_buffer = vulkan_command_buffer();
   bbox_to_transfer(command_buffer, VK_ACCESS_TRANSFER_READ_BIT);
   vulkan_staging_buffer_before_gpu_write(&s_bbox.readback, command_buffer,
         VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
   region.srcOffset = 0;
   region.dstOffset = 0;
   region.size      = BBOX_SIZE;
   vkCmdCopyBuffer(command_buffer, s_bbox.buffer, s_bbox.readback.buffer, 1, &region);
   bbox_from_transfer(command_buffer, VK_ACCESS_TRANSFER_READ_BIT);
   vulkan_staging_buffer_after_gpu_write(&s_bbox.readback, command_buffer,
         VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
   vulkan_execute(false, true);

   vulkan_staging_buffer_invalidate(&s_bbox.readback);
   memcpy(values, s_bbox.readback.map + index * sizeof(*values), length * sizeof(*values));
}

static void vk_bounding_box_write(struct gfx_bounding_box *self, uint32_t index,
      const int32_t *values, uint32_t length)
{
   VkCommandBuffer command_buffer;
   (void)self;
   /* after the draws before it, so not in the command buffer that runs ahead of them */
   vulkan_end_render_pass();
   command_buffer = vulkan_command_buffer();
   bbox_to_transfer(command_buffer, VK_ACCESS_TRANSFER_WRITE_BIT);
   vkCmdUpdateBuffer(command_buffer, s_bbox.buffer, index * sizeof(*values),
         length * sizeof(*values), values);
   bbox_from_transfer(command_buffer, VK_ACCESS_TRANSFER_WRITE_BIT);
}

void vulkan_queries_fill_ops(struct gfx_backend_ops *ops)
{
   ops->perf_query_initialize   = vk_perf_query_initialize;
   ops->perf_query_delete       = vk_perf_query_delete;
   ops->enable_query            = vk_enable_query;
   ops->disable_query           = vk_disable_query;
   ops->reset_query             = vk_reset_query;
   ops->get_query_result        = vk_get_query_result;
   ops->flush_results           = vk_flush_results;
   ops->is_flushed              = vk_is_flushed;
   ops->bounding_box_initialize = vk_bounding_box_initialize;
   ops->bounding_box_delete     = vk_bounding_box_delete;
   ops->bounding_box_read       = vk_bounding_box_read;
   ops->bounding_box_write      = vk_bounding_box_write;
}
