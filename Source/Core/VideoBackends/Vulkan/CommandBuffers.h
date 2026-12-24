/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_VULKAN_COMMAND_BUFFERS_H
#define VIDEOBACKENDS_VULKAN_COMMAND_BUFFERS_H

/* The command buffers that are recorded one after the other, what is submitted of them to the
 * GPU, and what is kept until the GPU is done with one of them */

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "VideoBackends/Vulkan/Constants.h"

RETRO_BEGIN_DECLS

/* Called with the current command buffer before it ends */
typedef void (*vulkan_before_submit_fn)(void *user, VkCommandBuffer command_buffer);

/* What the calls below read: the command buffers recorded now, valid until they are submitted */
typedef struct vulkan_commands
{
   VkCommandBuffer draw;
   VkCommandBuffer init;
   uint64_t current_fence;   /* signaled once the GPU is done with the current ones */
   uint64_t completed_fence; /* the last known to be */
   bool is_init_used;
   bool exists;
} vulkan_commands_t;

extern vulkan_commands_t g_vulkan_commands;

/* With threaded_submission a thread of its own submits what may be */
bool vulkan_commands_create(bool threaded_submission);
/* Also where there are none, or creating them failed; destroys what is kept */
void vulkan_commands_destroy(void);

/* The one for draws, and the one that runs before it, for uploads */
static INLINE VkCommandBuffer vulkan_command_buffer(void)
{
   return g_vulkan_commands.draw;
}

static INLINE VkCommandBuffer vulkan_init_command_buffer(void)
{
   g_vulkan_commands.is_init_used = true;
   return g_vulkan_commands.init;
}

/* From the pools of the frame that is recorded */
VkDescriptorSet vulkan_allocate_descriptor_set(VkDescriptorSetLayout layout);

/* Fence counters tell what the GPU has done: it is done with what the current one was read for
 * once the completed one is no less. It is not to be waited for before it is submitted. */
static INLINE uint64_t vulkan_current_fence(void)
{
   return g_vulkan_commands.current_fence;
}

static INLINE uint64_t vulkan_completed_fence(void)
{
   return g_vulkan_commands.completed_fence;
}

void vulkan_wait_fence(uint64_t fence);
/* Whether the work of fence is done; never waits */
bool vulkan_is_fence_done(uint64_t fence);

/* Until the submission thread has submitted all it was given */
void vulkan_wait_submission_thread(void);

/* Submits the current command buffers and goes on with the next */
void vulkan_submit(bool on_thread, bool wait_for_completion, bool advance_to_next_frame);

/* What the frontend reads at any time, from another thread, is put back in the layout it reads it
 * in by callback, so every submission leaves it so. NULL for none. */
void vulkan_set_before_submit(vulkan_before_submit_fn callback, void *user);

/* Destroyed once the GPU is done with the current command buffers */
void vulkan_defer_buffer(VkBuffer buffer, const vk_heap_alloc_t *alloc);
void vulkan_defer_image(VkImage image, const vk_heap_alloc_t *alloc);
void vulkan_defer_image_view(VkImageView view);
void vulkan_defer_framebuffer(VkFramebuffer framebuffer);

RETRO_END_DECLS

#endif
