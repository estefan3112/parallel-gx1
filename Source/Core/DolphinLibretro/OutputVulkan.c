/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DolphinLibretro/Vulkan.h"

#include <stdlib.h>
#include <string.h>

#include "DolphinLibretro/Common/GlobalsC.h"
#include "VideoBackends/Vulkan/CommandBuffers.h"
#include "VideoBackends/Vulkan/StateTracker.h"
#include "VideoBackends/Vulkan/VKTexture.h"
#include "VideoCommon/Upscaler.h"
#include "VideoCommon/VideoConfig.h"

typedef struct vulkan_output
{
   libretro_output_t base;
   const struct retro_hw_render_interface_vulkan *iface;

   vulkan_texture_t *textures[LIBRETRO_OUTPUT_MAX_SLOTS];
   vulkan_framebuffer_t *framebuffers[LIBRETRO_OUTPUT_MAX_SLOTS];
   struct retro_vulkan_image images[LIBRETRO_OUTPUT_MAX_SLOTS];
   uint32_t current;

   /* A texture handed on where it is, through its 2D view: the frontend reads it until another
    * picture is handed on, so it is kept in shader-read layout meanwhile. */
   vulkan_texture_t *direct;
   struct retro_vulkan_image direct_image;

   bool threaded;
   libretro_queue_t queue;
   struct retro_vulkan_image direct_images[LIBRETRO_QUEUE_DIRECT];
} vulkan_output_t;

/* What the frontend is told of a texture, whose view it samples in shader-read layout */
static void describe(struct retro_vulkan_image *out, const vulkan_texture_t *texture,
      VkImageView view)
{
   VkImageViewCreateInfo *const info = &out->create_info;
   memset(out, 0, sizeof(*out));
   out->image_view                   = view;
   out->image_layout                 = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
   info->sType                       = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
   info->image                       = texture->image;
   info->viewType                    = VK_IMAGE_VIEW_TYPE_2D;
   info->format                      = vulkan_texture_format(texture->base.config.format);
   info->components.r                = VK_COMPONENT_SWIZZLE_R;
   info->components.g                = VK_COMPONENT_SWIZZLE_G;
   info->components.b                = VK_COMPONENT_SWIZZLE_B;
   info->components.a                = VK_COMPONENT_SWIZZLE_A;
   info->subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   info->subresourceRange.levelCount = 1;
   info->subresourceRange.layerCount = 1;
}

static void make_readable(vulkan_texture_t *texture)
{
   vulkan_texture_transition(texture, vulkan_command_buffer(),
         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

/* The frontend submits whenever its frame is due: whatever it may read is left readable by every
 * submission of the core's, should the core have read it in another layout since, as a copy's
 * source say */
static void before_submit(void *opaque, VkCommandBuffer command_buffer)
{
   vulkan_output_t *const self = (vulkan_output_t*)opaque;
   const void *held[3];
   const uint32_t n = libretro_queue_held_direct(&self->queue, held);
   uint32_t i;
   for (i = 0; i < n; i++)
      vulkan_texture_transition((vulkan_texture_t*)held[i], command_buffer,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

static void show(vulkan_output_t *self, const struct retro_vulkan_image *image, uint32_t width,
      uint32_t height, uint32_t slot)
{
   upscaler_hand_over(slot);
   self->iface->set_image(self->iface->handle, image, 0, NULL, self->iface->queue_index);
   libretro_video_cb(RETRO_HW_FRAME_BUFFER_VALID, width, height, 0);
}

static struct gfx_framebuffer *vk_output_acquire(libretro_output_t *output)
{
   vulkan_output_t *const self = (vulkan_output_t*)output;
   vulkan_texture_t *texture;

   if (self->threaded)
      /* an image the frontend does not read */
      self->current = libretro_queue_acquire_target(&self->queue);
   else
   {
      /* the frontend is done with what it read from this index's image last time it was handed
       * over */
      self->iface->wait_sync_index(self->iface->handle);
      self->current = self->iface->get_sync_index(self->iface->handle);
   }
   texture = self->textures[self->current];
   if (!texture)
      return NULL;

   /* the last picture's contents are not kept */
   texture->layout = VK_IMAGE_LAYOUT_UNDEFINED;
   vulkan_texture_transition(texture, vulkan_command_buffer(),
         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
   return &self->framebuffers[self->current]->base;
}

static void vk_output_present(libretro_output_t *output)
{
   vulkan_output_t *const self     = (vulkan_output_t*)output;
   vulkan_texture_t *const texture = self->textures[self->current];

   /* The layout the frontend reads it in; submitted here, on this thread, before the frontend is
    * told, so its reads follow on the queue */
   if (texture)
      make_readable(texture);
   vulkan_submit(false, false, true);
   if (!texture)
      return;

   self->direct = NULL;
   if (self->threaded)
   {
      libretro_queue_publish(&self->queue, LIBRETRO_PUB_TARGET, self->current, texture,
            output->width, output->height, 0);
      return;
   }
   upscaler_publish(0);
   show(self, &self->images[self->current], output->width, output->height, 0);
}

/* A lent texture as the temporal upscaler takes it, left in shader-read layout ahead of the
 * submission that hands its picture on: false when it has no 2D view */
static bool make_upscaler_image(const struct gfx_texture *lent,
      struct retro_hw_upscaler_image *out)
{
   vulkan_texture_t *const texture = (vulkan_texture_t*)lent;
   if (texture->view_2d == VK_NULL_HANDLE)
      return false;
   make_readable(texture);
   out->image = 0;
   out->view  = 0;
   memcpy(&out->image, &texture->image, sizeof(texture->image));
   memcpy(&out->view, &texture->view_2d, sizeof(texture->view_2d));
   out->format = (unsigned)vulkan_texture_format(texture->base.config.format);
   out->state  = (unsigned)VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
   out->width  = texture->base.config.width;
   out->height = texture->base.config.height;
   return true;
}

static void stage_upscaler_inputs(void)
{
   const struct gfx_texture *depth;
   const struct gfx_texture *motion_vectors;
   const int lend = libretro_output_take_lend(&depth, &motion_vectors);
   struct retro_hw_upscaler_image depth_image, motion_image;
   if (lend >= 0 && upscaler_active() && make_upscaler_image(depth, &depth_image)
         && make_upscaler_image(motion_vectors, &motion_image))
      upscaler_stage(&motion_image, &depth_image,
            g_backend_info.bSupportsReversedDepthRange ? 0 : RETRO_HW_UPSCALER_DEPTH_INVERTED,
            lend);
}

static bool vk_output_present_texture(libretro_output_t *output,
      const struct gfx_texture *source, uint32_t width, uint32_t height)
{
   vulkan_output_t *const self     = (vulkan_output_t*)output;
   vulkan_texture_t *const texture = (vulkan_texture_t*)source;

   /* the texture's own 2D view of its one layer: the frontend's shaders read a 2D image */
   if (texture->view_2d == VK_NULL_HANDLE)
      return false;

   make_readable(texture);
   /* the depth and motion vectors drawn with it, where they were drawn */
   stage_upscaler_inputs();
   vulkan_submit(false, false, true);

   if (self->threaded)
   {
      /* a slot for its description the frontend is not using */
      const uint32_t slot = libretro_queue_free_direct(&self->queue);
      describe(&self->direct_images[slot], texture, texture->view_2d);
      libretro_queue_publish(&self->queue, LIBRETRO_PUB_DIRECT, slot, texture, width, height, 0);
      return true;
   }
   describe(&self->direct_image, texture, texture->view_2d);
   self->direct = texture;
   upscaler_publish(0);
   show(self, &self->direct_image, width, height, 0);
   return true;
}

static bool vk_output_is_texture_held(libretro_output_t *output,
      const struct gfx_texture *texture)
{
   vulkan_output_t *const self = (vulkan_output_t*)output;
   if (self->threaded)
      return libretro_queue_holds(&self->queue, texture);
   return self->direct && &self->direct->base == texture;
}

static void vk_output_hand_over(libretro_output_t *output)
{
   vulkan_output_t *const self = (vulkan_output_t*)output;
   libretro_picture_t picture;
   if (!self->threaded || !libretro_queue_take(&self->queue, &picture))
      return;
   show(self, picture.kind == LIBRETRO_PUB_TARGET ? &self->images[picture.index]
                                                  : &self->direct_images[picture.index],
         picture.width, picture.height, picture.slot);
   /* the frontend's frame that reads it is submitted: the one shown before is free from here on */
   libretro_queue_handed(&self->queue);
}

static void vk_output_keep_readable(libretro_output_t *output)
{
   const vulkan_output_t *const self = (const vulkan_output_t*)output;
   /* Threaded, every submission already leaves it readable. Else the core may have read the
    * texture since in a layout of its own, a copy's source say: back to the one the frontend reads
    * it in, ahead of the frontend's next frame on the queue. */
   if (self->threaded || !self->direct
         || self->direct->layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
      return;
   vulkan_end_render_pass();
   vulkan_wait_submission_thread();
   make_readable(self->direct);
   vulkan_submit(false, false, false);
   vulkan_state_invalidate();
}

static void vk_output_destroy(libretro_output_t *output)
{
   vulkan_output_t *const self = (vulkan_output_t*)output;
   uint32_t i;
   libretro_output_unset_active(output);
   if (self->threaded && g_vulkan_commands.exists)
      vulkan_set_before_submit(NULL, NULL);
   for (i = 0; i < LIBRETRO_OUTPUT_MAX_SLOTS; i++)
   {
      if (self->framebuffers[i])
         vulkan_framebuffer_delete(&self->framebuffers[i]->base);
      if (self->textures[i])
         vulkan_texture_delete(&self->textures[i]->base);
   }
   free(self);
}

static bool make_target(vulkan_output_t *self, uint32_t i)
{
   const struct gfx_texture_config config = libretro_output_config(&self->base);
   vulkan_texture_t *const texture        = vulkan_texture_create(&config, "LibretroOutput", 14);
   self->textures[i]                      = texture;
   if (!texture)
      return false;
   self->framebuffers[i] = vulkan_framebuffer_create(&texture->base, NULL, NULL);
   if (!self->framebuffers[i])
      return false;
   describe(&self->images[i], texture, texture->view);
   return true;
}

libretro_output_t *libretro_vulkan_output_new(
      const struct retro_hw_render_interface_vulkan *iface, uint32_t width, uint32_t height,
      bool threaded)
{
   static const libretro_output_ops_t ops = {
      vk_output_acquire,   vk_output_present, vk_output_present_texture, vk_output_is_texture_held,
      vk_output_keep_readable, vk_output_hand_over, vk_output_destroy
   };
   vulkan_output_t *const self = (vulkan_output_t*)calloc(1, sizeof(*self));
   unsigned mask;
   uint32_t count, i;
   if (!self)
      return NULL;
   self->base.ops    = &ops;
   self->base.width  = width;
   self->base.height = height;
   self->iface       = iface;
   self->threaded    = threaded;
   libretro_queue_init(&self->queue);

   /* threaded, the images are this output's own, not the sync indices' */
   mask  = threaded ? (1u << LIBRETRO_QUEUE_IMAGES) - 1 : iface->get_sync_index_mask(iface->handle);
   count = libretro_output_slot_count(mask);
   for (i = 0; i < count; i++)
   {
      if ((mask & (1u << i)) && !make_target(self, i))
      {
         common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "Failed to create output image %u", (unsigned)i);
         vk_output_destroy(&self->base);
         return NULL;
      }
   }
   if (threaded)
      vulkan_set_before_submit(before_submit, self);
   libretro_output_set_active(&self->base);
   return &self->base;
}
