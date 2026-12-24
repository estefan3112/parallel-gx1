/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_VULKAN_VKTEXTURE_H
#define VIDEOBACKENDS_VULKAN_VKTEXTURE_H

/* The backend interface's textures, staging textures and framebuffers (VideoCommon/GfxBackend.h),
 * each with the interface's own struct first */

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "VideoBackends/Vulkan/StagingBuffer.h"
#include "VideoBackends/Vulkan/VulkanLoader.h"
#include "VideoCommon/GfxBackend.h"

RETRO_BEGIN_DECLS

/* What a compute shader does with an image, which tells more than its layout does */
enum vulkan_compute_use
{
   VULKAN_COMPUTE_NONE,
   VULKAN_COMPUTE_READ,
   VULKAN_COMPUTE_WRITE,
   VULKAN_COMPUTE_READ_WRITE
};

typedef struct vulkan_texture
{
   struct gfx_texture base;
   VkImage image;
   VkImageView view;
   /* A 2D view of a render target's one layer, for whoever reads it as a plain 2D image: the
    * frontend, when it is handed on; VK_NULL_HANDLE otherwise */
   VkImageView view_2d;
   /* as of the last command recorded, whose use of it the next barrier is after */
   VkImageLayout layout;
   enum vulkan_compute_use compute_use;
   bool drawn_to; /* since the layout last changed */
   vk_heap_alloc_t alloc;
} vulkan_texture_t;

typedef struct vulkan_staging_texture
{
   struct gfx_staging_texture base;
   vulkan_staging_buffer_t buffer;
   /* copied through where the driver is slow at copying a texture into a buffer */
   VkImage linear_image;
   vk_heap_alloc_t linear_alloc;
} vulkan_staging_texture_t;

typedef struct vulkan_framebuffer
{
   struct gfx_framebuffer base;
   VkFramebuffer fb;
   VkRenderPass load_pass;
   VkRenderPass discard_pass;
   VkRenderPass clear_pass;
} vulkan_framebuffer_t;

/* As the backend comes up, before any is made, and once the last is gone, or is about to be */
void vulkan_textures_init(void);
void vulkan_textures_shutdown(void);

/* The interface's formats: enum gfx_texture_format */
VkFormat vulkan_texture_format(uint32_t format);

/* name, of name_len bytes, is for debugging tools; it may be empty. NULL where it cannot be
 * made. */
vulkan_texture_t *vulkan_texture_create(const struct gfx_texture_config *config, const char *name,
      size_t name_len);
/* Ready to be used in the layout, or by a compute shader, by what is recorded from here on. Not
 * within a render pass. */
void vulkan_texture_transition(vulkan_texture_t *texture, VkCommandBuffer command_buffer,
      VkImageLayout layout);
void vulkan_texture_transition_compute(vulkan_texture_t *texture, VkCommandBuffer command_buffer,
      enum vulkan_compute_use use);

vulkan_framebuffer_t *vulkan_framebuffer_create(struct gfx_texture *color,
      struct gfx_texture *depth, struct gfx_texture *motion);
/* What it draws to is bound as no texture, and ready to be drawn to */
void vulkan_framebuffer_prepare(vulkan_framebuffer_t *framebuffer);
/* Before a render pass: after what was drawn to it before */
void vulkan_framebuffer_before_pass(vulkan_framebuffer_t *framebuffer);
/* Begins a render pass which clears rect, the motion vectors to none */
void vulkan_framebuffer_clear(vulkan_framebuffer_t *framebuffer, const VkRect2D *rect,
      const VkClearValue *color, const VkClearValue *depth);

static INLINE void vulkan_framebuffer_rect(const vulkan_framebuffer_t *framebuffer,
      VkRect2D *out)
{
   out->offset.x      = 0;
   out->offset.y      = 0;
   out->extent.width  = framebuffer->base.width;
   out->extent.height = framebuffer->base.height;
}

/* What debugging tools show an object as; an empty name is none */
void vulkan_name_object(VkObjectType type, uint64_t handle, const char *name, size_t name_len);

/* The backend interface's own (struct gfx_backend_ops) */
void vulkan_texture_delete(struct gfx_texture *texture);
void vulkan_framebuffer_delete(struct gfx_framebuffer *framebuffer);
void vulkan_texture_fill_ops(struct gfx_backend_ops *ops);

RETRO_END_DECLS

#endif
