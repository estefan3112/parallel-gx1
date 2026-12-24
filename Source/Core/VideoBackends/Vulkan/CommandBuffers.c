/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoBackends/Vulkan/CommandBuffers.h"

#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>

#include "Common/MsgHandler.h"
#include "Common/WorkQueue.h"
#include "VideoBackends/Vulkan/ObjectCacheC.h"
#include "VideoBackends/Vulkan/VulkanContext.h"

#define DESCRIPTOR_SETS_PER_POOL 1024

/* A command buffer's first room for what is destroyed after it. A savestate's load destroys the
 * textures it replaces, some forty objects in one command buffer: from 16 the list was grown
 * three times, in each command buffer, in play. */
#define CLEANUP_START 256
#define DESCRIPTOR_POOLS_START 16

enum deferred_kind
{
   DEFERRED_BUFFER,
   DEFERRED_IMAGE,
   DEFERRED_IMAGE_VIEW,
   DEFERRED_FRAMEBUFFER
};

/* An object destroyed once the GPU is done with the command buffer it was last used in */
typedef struct deferred
{
   enum deferred_kind kind;
   union
   {
      VkBuffer buffer;
      VkImage image;
      VkImageView image_view;
      VkFramebuffer framebuffer;
   } object;
   vk_heap_alloc_t alloc; /* a buffer's or an image's */
} deferred_t;

typedef struct command_buffer
{
   VkCommandPool pool;
   VkCommandBuffer buffers[2]; /* for uploads, for draws */
   VkFence fence;
   uint64_t fence_counter;
   retro_atomic_int_t is_waiting_for_submit;
   uint32_t frame;
   bool is_init_used;          /* as it was submitted; the current one's is in g_vulkan_commands */
   /* kept after each clear: grows to what a command buffer frees, then no more */
   uint32_t num_deferred;
   uint32_t deferred_capacity;
   deferred_t *deferred;
} command_buffer_t;

typedef struct frame
{
   VkDescriptorPool *pools;
   uint32_t num_pools;
   uint32_t pools_capacity;
   uint32_t current_pool;
} frame_t;

vulkan_commands_t g_vulkan_commands;

static struct
{
   command_buffer_t command_buffers[NUM_COMMAND_BUFFERS];
   frame_t frames[NUM_FRAMES_IN_FLIGHT];
   uint64_t next_fence;
   uint32_t current;
   uint32_t current_frame;
   uint32_t num_descriptor_sets; /* of the pool that takes the place of a frame's several */
   vulkan_before_submit_fn before_submit;
   void *before_submit_user;
   work_queue_t submit_queue;    /* of uint32_t, the index of the command buffer */
   bool has_submit_thread;
} s_commands;

#define NEXT_COMMAND_BUFFER(index) (((index) + 1) % NUM_COMMAND_BUFFERS)

static void vulkan_commands_alert(const char *what, VkResult res)
{
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         "Failed to %s command buffer: %s (%d)", what, vulkan_result_string(res), (int)res);
}

/* Room for one more of size bytes in a list grown by doubling: false where none was left */
static bool reserve(void **data, uint32_t count, uint32_t *capacity, size_t size, uint32_t start)
{
   void *grown;
   uint32_t n;
   if (count < *capacity)
      return true;
   n     = *capacity ? *capacity * 2 : start;
   grown = realloc(*data, (size_t)n * size);
   if (!grown)
      return false;
   *data     = grown;
   *capacity = n;
   return true;
}

static bool reserve_pool(frame_t *frame)
{
   return reserve((void**)&frame->pools, frame->num_pools, &frame->pools_capacity,
         sizeof(*frame->pools), DESCRIPTOR_POOLS_START);
}

static bool reserve_deferred(command_buffer_t *cb)
{
   return reserve((void**)&cb->deferred, cb->num_deferred, &cb->deferred_capacity,
         sizeof(*cb->deferred), CLEANUP_START);
}

static void destroy_deferred(deferred_t *d)
{
   switch (d->kind)
   {
      case DEFERRED_BUFFER:
         vk_heap_destroy_buffer(&g_vulkan.heap, d->object.buffer, &d->alloc);
         break;
      case DEFERRED_IMAGE:
         vk_heap_destroy_image(&g_vulkan.heap, d->object.image, &d->alloc);
         break;
      case DEFERRED_IMAGE_VIEW:
         vkDestroyImageView(g_vulkan.device, d->object.image_view, NULL);
         break;
      case DEFERRED_FRAMEBUFFER:
         vkDestroyFramebuffer(g_vulkan.device, d->object.framebuffer, NULL);
         break;
   }
}

/* The next one to be written, or with nowhere to keep it NULL, once the GPU is idle: then the
 * object can be destroyed now. */
static deferred_t *defer(void)
{
   command_buffer_t *const cb = &s_commands.command_buffers[s_commands.current];
   if (!g_vulkan_commands.exists || !reserve_deferred(cb))
   {
      vulkan_wait_submission_thread();
      vkDeviceWaitIdle(g_vulkan.device);
      return NULL;
   }
   return &cb->deferred[cb->num_deferred++];
}

void vulkan_defer_buffer(VkBuffer buffer, const vk_heap_alloc_t *alloc)
{
   deferred_t now;
   deferred_t *const next = defer();
   deferred_t *const d    = next ? next : &now;
   d->kind                = DEFERRED_BUFFER;
   d->object.buffer       = buffer;
   d->alloc               = *alloc;
   if (!next)
      destroy_deferred(d);
}

void vulkan_defer_image(VkImage image, const vk_heap_alloc_t *alloc)
{
   deferred_t now;
   deferred_t *const next = defer();
   deferred_t *const d    = next ? next : &now;
   d->kind                = DEFERRED_IMAGE;
   d->object.image        = image;
   d->alloc               = *alloc;
   if (!next)
      destroy_deferred(d);
}

void vulkan_defer_image_view(VkImageView view)
{
   deferred_t *const d = defer();
   if (!d)
   {
      vkDestroyImageView(g_vulkan.device, view, NULL);
      return;
   }
   d->kind              = DEFERRED_IMAGE_VIEW;
   d->object.image_view = view;
}

void vulkan_defer_framebuffer(VkFramebuffer framebuffer)
{
   deferred_t *const d = defer();
   if (!d)
   {
      vkDestroyFramebuffer(g_vulkan.device, framebuffer, NULL);
      return;
   }
   d->kind               = DEFERRED_FRAMEBUFFER;
   d->object.framebuffer = framebuffer;
}

static VkDescriptorPool create_descriptor_pool(uint32_t num_sets)
{
   /* Each type for the most of it one set of any layout holds (ObjectCache.cpp), so the pool runs
    * out of sets before it runs out of any type: sets of the layouts that hold more of a type than
    * a fixed share (the compute set's eight storage images, the standard set's four uniform
    * buffers) would otherwise empty the pool of that type early, and a driver that doesn't check
    * writes past the pool. */
   static const VkDescriptorType types[] = {
      VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
      VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,
      VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
   };
   VkDescriptorPoolSize sizes[sizeof(types) / sizeof(types[0])];
   VkDescriptorPoolCreateInfo info;
   VkDescriptorPool pool = VK_NULL_HANDLE;
   VkResult res;
   size_t i;

   memset(&info, 0, sizeof(info));
   info.sType      = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
   info.maxSets    = num_sets;
   info.pPoolSizes = sizes;
   for (i = 0; i < sizeof(types) / sizeof(types[0]); i++)
   {
      const uint32_t per_set = vulkan_most_descriptors_per_set(types[i]);
      if (!per_set)
         continue;
      sizes[info.poolSizeCount].type            = types[i];
      sizes[info.poolSizeCount].descriptorCount = num_sets * per_set;
      info.poolSizeCount++;
   }

   res = vkCreateDescriptorPool(g_vulkan.device, &info, NULL, &pool);
   if (res != VK_SUCCESS)
   {
      LOG_VULKAN_ERROR(res, "vkCreateDescriptorPool failed: ");
      return VK_NULL_HANDLE;
   }
   return pool;
}

VkDescriptorSet vulkan_allocate_descriptor_set(VkDescriptorSetLayout layout)
{
   frame_t *const frame = &s_commands.frames[s_commands.current_frame];
   VkDescriptorSetAllocateInfo info;
   VkDescriptorSet set;
   VkDescriptorPool pool;

   info.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
   info.pNext              = NULL;
   info.descriptorSetCount = 1;
   info.pSetLayouts        = &layout;

   /* A pool that is full is not looked at again this frame. */
   while (frame->current_pool < frame->num_pools)
   {
      info.descriptorPool = frame->pools[frame->current_pool];
      if (vkAllocateDescriptorSets(g_vulkan.device, &info, &set) == VK_SUCCESS)
         return set;
      if (frame->current_pool + 1 == frame->num_pools)
         break;
      frame->current_pool++;
   }

   pool = create_descriptor_pool(DESCRIPTOR_SETS_PER_POOL);
   if (pool == VK_NULL_HANDLE)
      return VK_NULL_HANDLE;
   if (!reserve_pool(frame))
   {
      vkDestroyDescriptorPool(g_vulkan.device, pool, NULL);
      return VK_NULL_HANDLE;
   }
   s_commands.num_descriptor_sets += DESCRIPTOR_SETS_PER_POOL;
   frame->current_pool             = frame->num_pools;
   frame->pools[frame->num_pools++] = pool;

   info.descriptorPool = pool;
   if (vkAllocateDescriptorSets(g_vulkan.device, &info, &set) != VK_SUCCESS)
      return VK_NULL_HANDLE;
   return set;
}

void vulkan_wait_submission_thread(void)
{
   if (s_commands.has_submit_thread)
      work_queue_wait(&s_commands.submit_queue);
}

static void wait_for_command_buffer(uint32_t index)
{
   command_buffer_t *const cb = &s_commands.command_buffers[index];
   const uint64_t completed   = cb->fence_counter;
   uint32_t i;
   VkResult res;

   if (retro_atomic_load_acquire_int(&cb->is_waiting_for_submit))
   {
      vulkan_wait_submission_thread();
      VULKAN_ASSERT(!retro_atomic_load_relaxed_int(&cb->is_waiting_for_submit));
   }

   res = vkWaitForFences(g_vulkan.device, 1, &cb->fence, VK_TRUE, ~(uint64_t)0);
   if (res != VK_SUCCESS)
      LOG_VULKAN_ERROR(res, "vkWaitForFences failed: ");

   /* What is kept for the command buffers from the last known completed one up to this goes: more
    * than one, perhaps. */
   for (i = NEXT_COMMAND_BUFFER(s_commands.current); i != s_commands.current;
         i = NEXT_COMMAND_BUFFER(i))
   {
      command_buffer_t *const done = &s_commands.command_buffers[i];
      uint32_t j;
      if (done->fence_counter > completed)
         break;
      if (done->fence_counter <= g_vulkan_commands.completed_fence)
         continue;
      for (j = 0; j < done->num_deferred; j++)
         destroy_deferred(&done->deferred[j]);
      done->num_deferred = 0;
   }

   g_vulkan_commands.completed_fence = completed;
}

/* The first command buffer whose fence covers this counter, or the current one */
static uint32_t find_fence(uint64_t fence)
{
   uint32_t i = NEXT_COMMAND_BUFFER(s_commands.current);
   while (i != s_commands.current && s_commands.command_buffers[i].fence_counter < fence)
      i = NEXT_COMMAND_BUFFER(i);
   return i;
}

void vulkan_wait_fence(uint64_t fence)
{
   uint32_t index;
   if (g_vulkan_commands.completed_fence >= fence)
      return;
   index = find_fence(fence);
   VULKAN_ASSERT(index != s_commands.current);
   wait_for_command_buffer(index);
}

/* Whether the GPU is done with a command buffer that was submitted, or is to be; never waits */
static bool is_command_buffer_done(command_buffer_t *cb)
{
   return !retro_atomic_load_acquire_int(&cb->is_waiting_for_submit)
      && vkGetFenceStatus(g_vulkan.device, cb->fence) == VK_SUCCESS;
}

bool vulkan_is_fence_done(uint64_t fence)
{
   uint32_t index;
   if (g_vulkan_commands.completed_fence >= fence)
      return true;
   index = find_fence(fence);
   return index != s_commands.current
      && is_command_buffer_done(&s_commands.command_buffers[index]);
}

/* The command buffers the GPU has finished since the last look, oldest first as they were
 * submitted, are completed: what they deferred is destroyed. Nothing is waited for. */
static void take_completed(void)
{
   uint32_t newest = NUM_COMMAND_BUFFERS;
   uint32_t i;
   for (i = NEXT_COMMAND_BUFFER(s_commands.current); i != s_commands.current;
         i = NEXT_COMMAND_BUFFER(i))
   {
      command_buffer_t *const cb = &s_commands.command_buffers[i];
      if (cb->fence_counter <= g_vulkan_commands.completed_fence)
         continue;
      if (!is_command_buffer_done(cb))
         break;
      newest = i;
   }
   /* its fence is signaled: this returns at once */
   if (newest != NUM_COMMAND_BUFFERS)
      wait_for_command_buffer(newest);
}

/* Whether a command buffer that allocated from the frame's descriptor pools is not yet known to be
 * finished */
static bool is_frame_in_use(uint32_t frame)
{
   uint32_t i;
   for (i = 0; i < NUM_COMMAND_BUFFERS; i++)
   {
      const command_buffer_t *const cb = &s_commands.command_buffers[i];
      if (cb->frame == frame && cb->fence_counter > g_vulkan_commands.completed_fence)
         return true;
   }
   return false;
}

/* The next frame's descriptor pools are reset, so no command buffer the GPU has yet to finish may
 * have used them. The frame taken is one with none, found without waiting: the GPU can be a frame
 * or more behind, and the video thread is not held for it here. There is one more frame than there
 * are command buffers, so one always has none. */
static void advance_frame(void)
{
   frame_t *frame;
   uint32_t index;
   uint32_t i;

   take_completed();
   for (index = 0; index < NUM_FRAMES_IN_FLIGHT; index++)
   {
      if (index != s_commands.current_frame && !is_frame_in_use(index))
         break;
   }
   if (index == NUM_FRAMES_IN_FLIGHT)
   {
      /* cannot happen: waits for the one after */
      index = (s_commands.current_frame + 1) % NUM_FRAMES_IN_FLIGHT;
      for (i = 0; i < NUM_COMMAND_BUFFERS; i++)
      {
         const command_buffer_t *const cb = &s_commands.command_buffers[i];
         if (i != s_commands.current && cb->frame == index
               && cb->fence_counter > g_vulkan_commands.completed_fence)
            wait_for_command_buffer(i);
      }
   }
   s_commands.current_frame = index;
   frame                    = &s_commands.frames[index];
   frame->current_pool      = 0;

   if (frame->num_pools == 1)
   {
      const VkResult res = vkResetDescriptorPool(g_vulkan.device, frame->pools[0], 0);
      if (res != VK_SUCCESS)
         LOG_VULKAN_ERROR(res, "vkResetDescriptorPool failed: ");
      return;
   }

   /* one pool for them all, where the list already has room */
   for (i = 0; i < frame->num_pools; i++)
      vkDestroyDescriptorPool(g_vulkan.device, frame->pools[i], NULL);
   frame->num_pools = 0;
   if (reserve_pool(frame))
   {
      const VkDescriptorPool pool = create_descriptor_pool(s_commands.num_descriptor_sets);
      if (pool != VK_NULL_HANDLE)
         frame->pools[frame->num_pools++] = pool;
   }
}

/* Moves to the next command buffer. */
static void begin_command_buffer(void)
{
   const uint32_t next        = NEXT_COMMAND_BUFFER(s_commands.current);
   command_buffer_t *const cb = &s_commands.command_buffers[next];
   VkCommandBufferBeginInfo info;
   VkResult res;
   int i;

   /* The GPU has to be done with it. */
   if (cb->fence_counter > g_vulkan_commands.completed_fence)
      wait_for_command_buffer(next);

   res = vkResetFences(g_vulkan.device, 1, &cb->fence);
   if (res != VK_SUCCESS)
      LOG_VULKAN_ERROR(res, "vkResetFences failed: ");
   res = vkResetCommandPool(g_vulkan.device, cb->pool, 0);
   if (res != VK_SUCCESS)
      LOG_VULKAN_ERROR(res, "vkResetCommandPool failed: ");

   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   for (i = 0; i < 2; i++)
   {
      res = vkBeginCommandBuffer(cb->buffers[i], &info);
      if (res != VK_SUCCESS)
         LOG_VULKAN_ERROR(res, "vkBeginCommandBuffer failed: ");
   }

   cb->fence_counter               = s_commands.next_fence++;
   cb->frame                       = s_commands.current_frame;
   s_commands.current              = next;
   g_vulkan_commands.init          = cb->buffers[0];
   g_vulkan_commands.draw          = cb->buffers[1];
   g_vulkan_commands.current_fence = cb->fence_counter;
   g_vulkan_commands.is_init_used  = false;
}

/* This may be on the submission thread, so it changes nothing. */
static void submit_command_buffer(const command_buffer_t *cb)
{
   VkSubmitInfo info;
   VkResult res;

   memset(&info, 0, sizeof(info));
   info.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   info.commandBufferCount = 2;
   info.pCommandBuffers    = cb->buffers;
   /* Not the upload one with nothing recorded */
   if (!cb->is_init_used)
   {
      info.commandBufferCount = 1;
      info.pCommandBuffers    = &cb->buffers[1];
   }

   res = vkQueueSubmit(g_vulkan.graphics_queue, 1, &info, cb->fence);
   if (res != VK_SUCCESS)
   {
      LOG_VULKAN_ERROR(res, "vkQueueSubmit failed: ");
      vulkan_commands_alert("submit", res);
   }
}

static void submit_queued(void *user, void *item)
{
   command_buffer_t *const cb = &s_commands.command_buffers[*(const uint32_t*)item];
   (void)user;
   submit_command_buffer(cb);
   retro_atomic_store_release_int(&cb->is_waiting_for_submit, 0);
}

void vulkan_submit(bool on_thread, bool wait_for_completion, bool advance_to_next_frame)
{
   command_buffer_t *const cb = &s_commands.command_buffers[s_commands.current];
   int i;

   if (s_commands.before_submit)
      s_commands.before_submit(s_commands.before_submit_user, cb->buffers[1]);
   cb->is_init_used = g_vulkan_commands.is_init_used;
   for (i = 0; i < 2; i++)
   {
      const VkResult res = vkEndCommandBuffer(cb->buffers[i]);
      if (res != VK_SUCCESS)
      {
         LOG_VULKAN_ERROR(res, "vkEndCommandBuffer failed: ");
         vulkan_commands_alert("end", res);
      }
   }

   if (s_commands.has_submit_thread && on_thread && !wait_for_completion)
   {
      uint32_t *item;
      retro_atomic_store_relaxed_int(&cb->is_waiting_for_submit, 1);
      item  = (uint32_t*)work_queue_item(&s_commands.submit_queue);
      *item = s_commands.current;
      work_queue_push(&s_commands.submit_queue, item);
   }
   else
   {
      vulkan_wait_submission_thread();
      submit_command_buffer(cb);
      if (wait_for_completion)
         wait_for_command_buffer(s_commands.current);
   }

   if (advance_to_next_frame)
      advance_frame();
   begin_command_buffer();
}

void vulkan_set_before_submit(vulkan_before_submit_fn callback, void *user)
{
   s_commands.before_submit      = callback;
   s_commands.before_submit_user = user;
}

static bool create_command_buffer(command_buffer_t *cb)
{
   VkCommandPoolCreateInfo pool_info;
   VkCommandBufferAllocateInfo buffer_info;
   VkFenceCreateInfo fence_info;
   VkResult res;

   memset(&pool_info, 0, sizeof(pool_info));
   pool_info.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
   pool_info.queueFamilyIndex = g_vulkan.graphics_queue_family_index;
   res = vkCreateCommandPool(g_vulkan.device, &pool_info, NULL, &cb->pool);
   if (res != VK_SUCCESS)
   {
      LOG_VULKAN_ERROR(res, "vkCreateCommandPool failed: ");
      cb->pool = VK_NULL_HANDLE;
      return false;
   }

   memset(&buffer_info, 0, sizeof(buffer_info));
   buffer_info.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   buffer_info.commandPool        = cb->pool;
   buffer_info.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   buffer_info.commandBufferCount = 2;
   res = vkAllocateCommandBuffers(g_vulkan.device, &buffer_info, cb->buffers);
   if (res != VK_SUCCESS)
   {
      LOG_VULKAN_ERROR(res, "vkAllocateCommandBuffers failed: ");
      return false;
   }

   memset(&fence_info, 0, sizeof(fence_info));
   fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
   fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
   res = vkCreateFence(g_vulkan.device, &fence_info, NULL, &cb->fence);
   if (res != VK_SUCCESS)
   {
      LOG_VULKAN_ERROR(res, "vkCreateFence failed: ");
      cb->fence = VK_NULL_HANDLE;
      return false;
   }
   return true;
}

bool vulkan_commands_create(bool threaded_submission)
{
   int i;

   memset(&s_commands, 0, sizeof(s_commands));
   memset(&g_vulkan_commands, 0, sizeof(g_vulkan_commands));
   work_queue_init(&s_commands.submit_queue, sizeof(uint32_t));
   s_commands.next_fence          = 1;
   s_commands.num_descriptor_sets = DESCRIPTOR_SETS_PER_POOL;
   g_vulkan_commands.exists       = true;

   for (i = 0; i < NUM_COMMAND_BUFFERS; i++)
   {
      /* the lists' first room, now: a frame's first descriptor pool and what is kept allocate
       * nothing */
      if (!create_command_buffer(&s_commands.command_buffers[i])
            || !reserve_deferred(&s_commands.command_buffers[i]))
         return false;
   }
   for (i = 0; i < NUM_FRAMES_IN_FLIGHT; i++)
   {
      if (!reserve_pool(&s_commands.frames[i]))
         return false;
   }

   /* The next is the first. */
   s_commands.current = NUM_COMMAND_BUFFERS - 1;
   begin_command_buffer();

   if (threaded_submission)
   {
      s_commands.has_submit_thread = work_queue_start(&s_commands.submit_queue,
            "VK submission thread", submit_queued, NULL);
      return s_commands.has_submit_thread;
   }
   return true;
}

void vulkan_commands_destroy(void)
{
   int i;
   uint32_t j;

   if (!g_vulkan_commands.exists)
      return;

   /* What is queued is submitted first. */
   work_queue_free(&s_commands.submit_queue);

   for (i = 0; i < NUM_COMMAND_BUFFERS; i++)
   {
      command_buffer_t *const cb = &s_commands.command_buffers[i];
      /* The command buffers go with their pool, and before the objects used in them, so that the
       * validation layers do not take these to be in use. */
      if (cb->pool != VK_NULL_HANDLE)
         vkDestroyCommandPool(g_vulkan.device, cb->pool, NULL);
      for (j = 0; j < cb->num_deferred; j++)
         destroy_deferred(&cb->deferred[j]);
      free(cb->deferred);
      if (cb->fence != VK_NULL_HANDLE)
         vkDestroyFence(g_vulkan.device, cb->fence, NULL);
   }
   for (i = 0; i < NUM_FRAMES_IN_FLIGHT; i++)
   {
      frame_t *const frame = &s_commands.frames[i];
      for (j = 0; j < frame->num_pools; j++)
         vkDestroyDescriptorPool(g_vulkan.device, frame->pools[j], NULL);
      free(frame->pools);
   }

   memset(&s_commands, 0, sizeof(s_commands));
   memset(&g_vulkan_commands, 0, sizeof(g_vulkan_commands));
}
