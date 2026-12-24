/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include <retro_miscellaneous.h>

#include "VideoBackends/Vulkan/VKGfx.h"

#include "Common/Align.h"
#include "Common/MsgHandler.h"
#include "VideoBackends/Vulkan/CommandBuffers.h"
#include "VideoBackends/Vulkan/ObjectCache.h"
#include "VideoBackends/Vulkan/StateTracker.h"
#include "VideoBackends/Vulkan/VKQueries.h"
#include "VideoBackends/Vulkan/VulkanContext.h"
#include "VideoCommon/DriverDetails.h"
#include "VideoCommon/VideoBackendKind.h"

/* What vertices, indices, constants and texel buffers are streamed through */
#define VERTEX_STREAM_SIZE (48u * 1024u * 1024u)
#define INDEX_STREAM_SIZE (8u * 1024u * 1024u)
#define UNIFORM_STREAM_SIZE (64u * 1024u * 1024u)
#define TEXEL_STREAM_SIZE (16u * 1024u * 1024u)

/* TexelBufferFormat: R8, R16, RGBA8, R32G32 */
#define NUM_TEXEL_FORMATS 4
#define TEXEL_SIZE(format) (1u << (format))

static struct gfx_backend_ops s_ops;

static struct
{
   struct gfx_links links;
   struct gfx_framebuffer **framebuffer; /* VideoCommon's slot */
   void *output;
   float backbuffer_scale;
   /* what the samplers bound were made of, so most draws look none up */
   struct gfx_sampler_state samplers[NUM_PIXEL_SAMPLERS];
} s_gfx;

static struct
{
   vulkan_stream_buffer_t vertices;
   vulkan_stream_buffer_t indices;
   vulkan_stream_buffer_t uniforms;
   vulkan_stream_buffer_t texels;
   VkBufferView texel_views[NUM_TEXEL_FORMATS];
   /* Room that is made for a stage's constants, more than any has: the validation layer wants
    * the largest offset and the largest range together to be within the buffer */
   uint32_t uniform_reserve;
} s_vm;

static void gfx_alert(const char *what)
{
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         "%s", what);
}

/* Submits what was recorded for the GPU to make room in a stream buffer, once it is waited for */
static void execute_for_room(const char *buffer)
{
   common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
         "Executing command buffer while waiting for space in %s buffer", buffer);
   vulkan_execute(false, false);
}

void vulkan_efb_size(uint32_t *width, uint32_t *height)
{
   s_gfx.links.efb_size(width, height);
}

/* ---- the device: what draws are made with */

static void vk_set_pipeline(struct gfx_device *self, const struct gfx_pipeline *pipeline)
{
   (void)self;
   vulkan_bind_pipeline((const vulkan_pipeline_t*)pipeline);
}

static void vk_set_draw_state(struct gfx_device *self, uint32_t rasterization, uint32_t depth,
      uint32_t blending)
{
   uint32_t state, blend;
   (void)self;
   vulkan_draw_state(rasterization, depth, blending, &state, &blend);
   vulkan_bind_draw_state(state, blend);
}

static void vk_set_texture(struct gfx_device *self, uint32_t index,
      const struct gfx_texture *base)
{
   vulkan_texture_t *texture = (vulkan_texture_t*)base;
   (void)self;
   if (!texture)
   {
      vulkan_bind_texture(index, VK_NULL_HANDLE);
      return;
   }
   /* it should be in this layout already, as a render pass has to end for it */
   if (texture->layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
   {
      if (vulkan_in_render_pass())
      {
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "Transitioning a texture in a render pass");
         vulkan_end_render_pass();
      }
      vulkan_texture_transition(texture, vulkan_command_buffer(),
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
   }
   vulkan_bind_texture(index, texture->view);
}

static void vk_set_sampler_state(struct gfx_device *self, uint32_t index,
      const struct gfx_sampler_state *state)
{
   struct gfx_sampler_state *bound = &s_gfx.samplers[index];
   VkSampler sampler;
   (void)self;
   if (bound->tm0 == state->tm0 && bound->tm1 == state->tm1)
      return;
   sampler = vulkan_get_sampler(state);
   if (sampler == VK_NULL_HANDLE)
      sampler = g_vulkan_objects.point_sampler;
   vulkan_bind_sampler(index, sampler);
   *bound = *state;
}

/* All of them the point sampler, until each is set again; those the settings before made go */
static void reset_samplers(void)
{
   uint32_t i;
   for (i = 0; i < NUM_PIXEL_SAMPLERS; i++)
   {
      s_gfx.samplers[i] = s_gfx.links.point_sampler;
      vulkan_bind_sampler(i, g_vulkan_objects.point_sampler);
   }
   vulkan_clear_samplers();
}

static void vk_set_viewport(struct gfx_device *self, float x, float y, float width, float height,
      float near_depth, float far_depth)
{
   VkViewport viewport;
   (void)self;
   viewport.x        = x;
   viewport.y        = y;
   viewport.width    = width;
   viewport.height   = height;
   viewport.minDepth = near_depth;
   viewport.maxDepth = far_depth;
   vulkan_bind_viewport(&viewport);
}

static void rect_to_vulkan(VkRect2D *out, const struct gfx_rect *rect)
{
   out->offset.x      = rect->left;
   out->offset.y      = rect->top;
   out->extent.width  = (uint32_t)gfx_rect_width(rect);
   out->extent.height = (uint32_t)gfx_rect_height(rect);
}

static void vk_set_scissor_rect(struct gfx_device *self, const struct gfx_rect *rect)
{
   VkRect2D scissor;
   (void)self;
   rect_to_vulkan(&scissor, rect);
   /* it may not begin before the target does */
   if (scissor.offset.x < 0)
   {
      scissor.extent.width += scissor.offset.x;
      scissor.offset.x      = 0;
   }
   if (scissor.offset.y < 0)
   {
      scissor.extent.height += scissor.offset.y;
      scissor.offset.y       = 0;
   }
   vulkan_bind_scissor(&scissor);
}

static void vk_set_compute_image_texture(struct gfx_device *self, uint32_t index,
      struct gfx_texture *base, bool read, bool write)
{
   vulkan_texture_t *texture = (vulkan_texture_t*)base;
   (void)self;
   if (!texture)
   {
      vulkan_bind_image(index, VK_NULL_HANDLE);
      return;
   }
   vulkan_end_render_pass();
   vulkan_bind_image(index, texture->view);
   vulkan_texture_transition_compute(texture, vulkan_command_buffer(), !read
         ? VULKAN_COMPUTE_WRITE : write ? VULKAN_COMPUTE_READ_WRITE : VULKAN_COMPUTE_READ);
}

static void vk_unbind_texture(struct gfx_device *self, const struct gfx_texture *texture)
{
   (void)self;
   vulkan_unbind_view(((const vulkan_texture_t*)texture)->view);
}

/* ---- what they are drawn to */

static void bind_framebuffer(struct gfx_framebuffer *base)
{
   vulkan_framebuffer_t *framebuffer = (vulkan_framebuffer_t*)base;
   vulkan_end_render_pass();
   vulkan_framebuffer_prepare(framebuffer);
   vulkan_set_render_target(framebuffer);
   *s_gfx.framebuffer = base;
}

static void vk_set_framebuffer(struct gfx_device *self, struct gfx_framebuffer *framebuffer)
{
   (void)self;
   if (*s_gfx.framebuffer != framebuffer)
      bind_framebuffer(framebuffer);
}

static void vk_set_and_discard_framebuffer(struct gfx_device *self,
      struct gfx_framebuffer *framebuffer)
{
   (void)self;
   if (*s_gfx.framebuffer == framebuffer)
      return;
   bind_framebuffer(framebuffer);
   /* begun now: were the command buffer submitted before the next draw, what is drawn until then
    * would be discarded there */
   vulkan_begin_discard_render_pass();
}

static void vk_set_and_clear_framebuffer(struct gfx_device *self,
      struct gfx_framebuffer *framebuffer, const float *color, float depth)
{
   VkClearValue color_value;
   VkClearValue depth_value;
   VkRect2D rect;
   (void)self;
   bind_framebuffer(framebuffer);
   memcpy(color_value.color.float32, color, sizeof(color_value.color.float32));
   depth_value.depthStencil.depth   = depth;
   depth_value.depthStencil.stencil = 0;
   vulkan_framebuffer_rect((vulkan_framebuffer_t*)framebuffer, &rect);
   vulkan_framebuffer_clear((vulkan_framebuffer_t*)framebuffer, &rect, &color_value,
         &depth_value);
}

static void vk_clear_region(struct gfx_device *self, const struct gfx_rect *rect,
      bool color_enable, bool alpha_enable, bool z_enable, uint32_t color, uint32_t z)
{
   struct gfx_framebuffer *framebuffer = *s_gfx.framebuffer;
   const bool all_color                = color_enable && alpha_enable;
   VkClearValue color_value;
   VkClearValue depth_value;
   VkClearRect clear;

   /* NVIDIA's driver hangs the GPU, or worse, where a part of a multisampled target is cleared
    * in any of these ways */
   if ((!all_color && !z_enable) || (g_ActiveConfig.iMultisamples > 1
            && driver_has_bug(DRIVER_BUG_BROKEN_MSAA_CLEAR)))
   {
      gfx_default_ops.clear_region(self, rect, color_enable, alpha_enable, z_enable, color, z);
      return;
   }

   rect_to_vulkan(&clear.rect, rect);
   color_value.color.float32[0]     = (float)((color >> 16) & 0xFF) / 255.0f;
   color_value.color.float32[1]     = (float)((color >> 8) & 0xFF) / 255.0f;
   color_value.color.float32[2]     = (float)(color & 0xFF) / 255.0f;
   color_value.color.float32[3]     = (float)((color >> 24) & 0xFF) / 255.0f;
   depth_value.depthStencil.depth   = (float)(z & 0xFFFFFF) / 16777216.0f;
   depth_value.depthStencil.stencil = 0;
   if (!g_backend_info.bSupportsReversedDepthRange)
      depth_value.depthStencil.depth = 1.0f - depth_value.depthStencil.depth;

   /* Before anything is drawn, a render pass that begins with the clear loads nothing. Not where
    * the driver clears more of it than what is drawn. */
   if (all_color && z_enable && !vulkan_in_render_pass()
         && !driver_has_bug(DRIVER_BUG_BROKEN_CLEAR_LOADOP_RENDERPASS))
   {
      vulkan_framebuffer_clear((vulkan_framebuffer_t*)framebuffer, &clear.rect, &color_value,
            &depth_value);
      return;
   }

   /* Within the render pass: the colour, the depth, then the motion vectors with either, as
    * nothing moves where nothing is drawn over what is cleared */
   {
      VkClearAttachment attachments[3];
      uint32_t count = 0;
      if (all_color)
      {
         attachments[count].aspectMask      = VK_IMAGE_ASPECT_COLOR_BIT;
         attachments[count].colorAttachment = 0;
         attachments[count++].clearValue    = color_value;
      }
      if (z_enable)
      {
         attachments[count].aspectMask      = VK_IMAGE_ASPECT_DEPTH_BIT;
         attachments[count].colorAttachment = 0;
         attachments[count++].clearValue    = depth_value;
      }
      if (framebuffer->mv_attachment)
      {
         attachments[count].aspectMask      = VK_IMAGE_ASPECT_COLOR_BIT;
         attachments[count].colorAttachment = 1;
         color_value.color.float32[0]       = 0.0f;
         color_value.color.float32[1]       = 0.0f;
         color_value.color.float32[2]       = 0.0f;
         color_value.color.float32[3]       = 0.0f;
         attachments[count++].clearValue    = color_value;
      }
      clear.baseArrayLayer = 0;
      clear.layerCount     = framebuffer->layers;
      if (!vulkan_in_render_area(clear.rect.offset.x, clear.rect.offset.y,
               clear.rect.extent.width, clear.rect.extent.height))
         vulkan_end_clear_render_pass();
      vulkan_begin_render_pass();
      vkCmdClearAttachments(vulkan_command_buffer(), count, attachments, 1, &clear);
   }

   /* the colour or the alpha alone, by drawing */
   if (!all_color && (color_enable || alpha_enable))
      gfx_default_ops.clear_region(self, rect, color_enable, alpha_enable, false, color, z);
}

/* ---- draws and dispatches */

static void vk_draw(struct gfx_device *self, uint32_t base_vertex, uint32_t num_vertices)
{
   (void)self;
   if (vulkan_bind_draw())
      vkCmdDraw(vulkan_command_buffer(), num_vertices, 1, base_vertex, 0);
}

static void vk_draw_indexed(struct gfx_device *self, uint32_t base_index, uint32_t num_indices,
      uint32_t base_vertex)
{
   (void)self;
   if (vulkan_bind_draw())
      vkCmdDrawIndexed(vulkan_command_buffer(), num_indices, 1, base_index,
            (int32_t)base_vertex, 0);
}

static void vk_dispatch_compute_shader(struct gfx_device *self, const struct gfx_shader *shader,
      uint32_t groupsize_x, uint32_t groupsize_y, uint32_t groupsize_z, uint32_t groups_x,
      uint32_t groups_y, uint32_t groups_z)
{
   (void)self;
   (void)groupsize_x;
   (void)groupsize_y;
   (void)groupsize_z;
   vulkan_bind_compute_shader((const vulkan_shader_t*)shader);
   if (vulkan_bind_dispatch())
      vkCmdDispatch(vulkan_command_buffer(), groups_x, groups_y, groups_z);
}

/* All of it in the command buffer that runs before the draws: no render pass ends for it. The
 * scratch texture is used there alone, and the destination is new or from the pool, whose
 * textures this command buffer's draws do not use, so the layouts each tracks hold. */
static bool vk_decode_texture_ahead(struct gfx_device *self, const struct gfx_shader *shader,
      uint32_t groupsize_x, uint32_t groupsize_y, uint32_t groups_x, uint32_t groups_y,
      struct gfx_texture *scratch, struct gfx_texture *dst, const struct gfx_rect *rect,
      uint32_t dst_level)
{
   const VkCommandBuffer command_buffer = vulkan_init_command_buffer();
   vulkan_texture_t *from               = (vulkan_texture_t*)scratch;
   vulkan_texture_t *to                 = (vulkan_texture_t*)dst;
   VkImageCopy copy;
   (void)self;
   (void)groupsize_x;
   (void)groupsize_y;
   vulkan_bind_image(0, from->view);
   vulkan_texture_transition_compute(from, command_buffer, VULKAN_COMPUTE_WRITE);
   vulkan_bind_compute_shader((const vulkan_shader_t*)shader);
   if (!vulkan_bind_dispatch_in(command_buffer))
      return false;
   vkCmdDispatch(command_buffer, groups_x, groups_y, 1);

   vulkan_texture_transition(from, command_buffer, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
   vulkan_texture_transition(to, command_buffer, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
   copy.srcSubresource.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
   copy.srcSubresource.mipLevel       = 0;
   copy.srcSubresource.baseArrayLayer = 0;
   copy.srcSubresource.layerCount     = 1;
   copy.dstSubresource                = copy.srcSubresource;
   copy.dstSubresource.mipLevel       = dst_level;
   copy.srcOffset.x                   = rect->left;
   copy.srcOffset.y                   = rect->top;
   copy.srcOffset.z                   = 0;
   copy.dstOffset                     = copy.srcOffset;
   copy.extent.width                  = (uint32_t)gfx_rect_width(rect);
   copy.extent.height                 = (uint32_t)gfx_rect_height(rect);
   copy.extent.depth                  = 1;
   vkCmdCopyImage(command_buffer, from->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to->image,
         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
   vulkan_texture_transition(to, command_buffer, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
   vulkan_bind_image(0, VK_NULL_HANDLE);
   return true;
}

/* ---- the frame */

static bool vk_bind_backbuffer(struct gfx_device *self, const float *clear_color)
{
   struct gfx_framebuffer *framebuffer;
   vulkan_end_render_pass();
   vulkan_wait_submission_thread();
   /* the output makes its image ready to be drawn to, outside of a render pass */
   framebuffer = gfx_output_acquire(s_gfx.output);
   if (!framebuffer)
      return false;
   vk_set_and_clear_framebuffer(self, framebuffer, clear_color, 0.0f);
   return true;
}

static void vk_present_backbuffer(struct gfx_device *self)
{
   (void)self;
   /* the output leaves its image readable, submits and hands it on */
   vulkan_end_render_pass();
   gfx_output_present(s_gfx.output);
   vulkan_state_invalidate();
}

static bool vk_present_texture(struct gfx_device *self, const struct gfx_texture *texture,
      uint32_t width, uint32_t height)
{
   bool presented;
   (void)self;
   /* the output makes the texture readable outside of a render pass, submits on this thread and
    * hands it on */
   vulkan_end_render_pass();
   vulkan_wait_submission_thread();
   presented = gfx_output_present_texture(s_gfx.output, texture, width, height);
   vulkan_state_invalidate();
   return presented;
}

static bool vk_is_texture_held(struct gfx_device *self, const struct gfx_texture *texture)
{
   (void)self;
   return gfx_output_is_texture_held(s_gfx.output, texture);
}

static void vk_flush(struct gfx_device *self)
{
   (void)self;
   vulkan_execute(true, false);
}

static void vk_wait_for_gpu_idle(struct gfx_device *self)
{
   (void)self;
   vulkan_execute(false, true);
}

static struct gfx_surface_info vk_get_surface_info(const struct gfx_device *self)
{
   (void)self;
   return gfx_output_surface_info(s_gfx.output, s_gfx.backbuffer_scale);
}

static bool vk_is_headless(const struct gfx_device *self)
{
   (void)self;
   return !s_gfx.output;
}

static void vk_on_config_changed(struct gfx_device *self, uint32_t bits)
{
   gfx_default_ops.on_config_changed(self, bits);
   if (bits & CONFIG_CHANGE_BIT_HOST_CONFIG)
      vulkan_reload_pipeline_cache();
   if (bits & (CONFIG_CHANGE_BIT_ANISOTROPY | CONFIG_CHANGE_BIT_FORCE_TEXTURE_FILTERING))
   {
      vulkan_execute(false, true);
      reset_samplers();
   }
}

static void vk_device_delete(struct gfx_device *self)
{
   gfx_output_delete(s_gfx.output);
   s_gfx.output = NULL;
   gfx_default_ops.device_delete(self);
}

/* ---- the vertex manager: vertices and indices, written in place */

static bool batch_reserve(uint32_t vertex_stride)
{
   return vulkan_stream_buffer_reserve(&s_vm.vertices, s_gfx.links.max_vertex_bytes,
            vertex_stride, true)
      && vulkan_stream_buffer_reserve(&s_vm.indices,
            s_gfx.links.max_indices * (uint32_t)sizeof(uint16_t), sizeof(uint16_t), true);
}

static void vk_reset_buffer(struct gfx_vertex_manager *self, uint32_t vertex_stride)
{
   uint8_t *vertices;
   if (!batch_reserve(vertex_stride))
   {
      execute_for_room("vertex/index");
      if (!batch_reserve(vertex_stride))
         gfx_alert("Failed to allocate space in streaming buffers for pending draw");
   }
   vertices = vulkan_stream_buffer_pointer(&s_vm.vertices);
   gfx_vertex_manager_set_buffer(self, s_vm.vertices.map, vertices,
         vertices + s_gfx.links.max_vertex_bytes,
         (uint16_t*)(void*)vulkan_stream_buffer_pointer(&s_vm.indices));
}

static void vk_commit_buffer(struct gfx_vertex_manager *self, uint32_t num_vertices,
      uint32_t vertex_stride, uint32_t num_indices, uint32_t *out_base_vertex,
      uint32_t *out_base_index)
{
   (void)self;
   *out_base_vertex = vertex_stride ? s_vm.vertices.offset / vertex_stride : 0;
   *out_base_index  = s_vm.indices.offset / (uint32_t)sizeof(uint16_t);
   vulkan_stream_buffer_commit(&s_vm.vertices, num_vertices * vertex_stride);
   vulkan_stream_buffer_commit(&s_vm.indices, num_indices * (uint32_t)sizeof(uint16_t));
   vulkan_set_vertex_buffer(s_vm.vertices.buffer, 0, VERTEX_STREAM_SIZE);
   vulkan_set_index_buffer(s_vm.indices.buffer, 0, VK_INDEX_TYPE_UINT16);
}

/* ---- its constants */

/* Room among them, waited for where it only takes the GPU to read what is there */
static bool uniforms_reserve(uint32_t size)
{
   return vulkan_stream_buffer_reserve(&s_vm.uniforms, size,
         (uint32_t)g_vulkan.info.uniform_buffer_alignment, true);
}

/* A stage's constants to at, offset further than the room that was made, and bound there */
static void write_stage(const struct gfx_stage_constants *stage,
      enum vulkan_uniform_buffer_binding binding, uint32_t offset)
{
   vulkan_bind_gx_uniforms(binding, s_vm.uniforms.buffer, s_vm.uniforms.offset + offset,
         stage->size);
   memcpy(vulkan_stream_buffer_pointer(&s_vm.uniforms) + offset, stage->data, stage->size);
   *stage->dirty = false;
}

/* All of them, in one place: after a submission, which left room for them, but none bound */
static void upload_all_constants(void)
{
   const struct gfx_links *links = &s_gfx.links;
   const uint32_t alignment      = (uint32_t)g_vulkan.info.uniform_buffer_alignment;
   const uint32_t vertex_offset  = common_align_up_u32(links->pixel.size, alignment);
   const uint32_t geometry_offset =
      common_align_up_u32(vertex_offset + links->vertex.size, alignment);
   const uint32_t size           = geometry_offset + links->geometry.size;
   if (!uniforms_reserve(size))
   {
      gfx_alert("Failed to allocate space for constants in streaming buffer");
      return;
   }
   write_stage(&links->pixel, UBO_DESCRIPTOR_SET_BINDING_PS, 0);
   write_stage(&links->vertex, UBO_DESCRIPTOR_SET_BINDING_VS, vertex_offset);
   write_stage(&links->geometry, UBO_DESCRIPTOR_SET_BINDING_GS, geometry_offset);
   /* The motion vector block's binding is never left empty: until a draw's own is uploaded, the
    * vertex constants stand in, read only by pipelines drawing motion vectors */
   if (g_backend_info.bSupportsMotionVectors)
      vulkan_bind_gx_uniforms(UBO_DESCRIPTOR_SET_BINDING_MV, s_vm.uniforms.buffer,
            s_vm.uniforms.offset + vertex_offset, links->motion_block_bytes);
   vulkan_stream_buffer_commit(&s_vm.uniforms, size);
}

/* Room for one stage's; where there was none all of them were uploaded, which is false */
static bool reserve_constants(void)
{
   if (uniforms_reserve(s_vm.uniform_reserve))
      return true;
   execute_for_room("uniform");
   /* a draw comes next, which needs all of them */
   upload_all_constants();
   return false;
}

static void upload_stage(const struct gfx_stage_constants *stage,
      enum vulkan_uniform_buffer_binding binding)
{
   if (!*stage->dirty || !reserve_constants())
      return;
   write_stage(stage, binding, 0);
   vulkan_stream_buffer_commit(&s_vm.uniforms, stage->size);
}

static void vk_upload_uniforms(struct gfx_vertex_manager *self)
{
   (void)self;
   upload_stage(&s_gfx.links.vertex, UBO_DESCRIPTOR_SET_BINDING_VS);
   upload_stage(&s_gfx.links.geometry, UBO_DESCRIPTOR_SET_BINDING_GS);
   upload_stage(&s_gfx.links.pixel, UBO_DESCRIPTOR_SET_BINDING_PS);
}

static float (*vk_map_motion_vectors(struct gfx_vertex_manager *self, uint32_t size))[4]
{
   (void)self;
   if (!uniforms_reserve(size))
   {
      execute_for_room("uniform");
      upload_all_constants();
      if (!uniforms_reserve(size))
         return NULL;
   }
   return (float (*)[4])(void*)vulkan_stream_buffer_pointer(&s_vm.uniforms);
}

static void vk_commit_motion_vectors(struct gfx_vertex_manager *self, uint32_t size)
{
   (void)self;
   vulkan_bind_gx_uniforms(UBO_DESCRIPTOR_SET_BINDING_MV, s_vm.uniforms.buffer,
         s_vm.uniforms.offset, size);
   vulkan_stream_buffer_commit(&s_vm.uniforms, size);
}

static void vk_upload_utility_uniforms(struct gfx_vertex_manager *self, const void *uniforms,
      uint32_t size)
{
   (void)self;
   gfx_vertex_manager_invalidate_constants();
   if (!uniforms_reserve(size))
   {
      execute_for_room("uniform");
      if (!uniforms_reserve(size))
      {
         gfx_alert("Failed to allocate space for utility constants in streaming buffer");
         return;
      }
   }
   vulkan_bind_utility_uniforms(s_vm.uniforms.buffer, s_vm.uniforms.offset, size);
   memcpy(vulkan_stream_buffer_pointer(&s_vm.uniforms), uniforms, size);
   vulkan_stream_buffer_commit(&s_vm.uniforms, size);
}

/* ---- its texel buffers */

static bool vk_upload_texel_buffer(struct gfx_vertex_manager *self, const void *data,
      uint32_t size, uint32_t format, uint32_t *out_offset)
{
   vulkan_stream_buffer_t *texels = &s_vm.texels;
   const uint32_t texel_size      = TEXEL_SIZE(format);
   if (size > texels->size)
      return false;
   if (!vulkan_stream_buffer_reserve(texels, size, texel_size, false))
   {
      /* A texture to decode is not worth the wait for the GPU: the caller decodes it on the CPU.
       * The palette of a conversion has no other way there. */
      if (!gfx_vertex_manager_waits(self))
         return false;
      execute_for_room("texel");
      if (!vulkan_stream_buffer_reserve(texels, size, texel_size, true))
      {
         gfx_alert("Failed to allocate space in texel buffer");
         return false;
      }
   }
   memcpy(vulkan_stream_buffer_pointer(texels), data, size);
   *out_offset = texels->offset / texel_size;
   vulkan_stream_buffer_commit(texels, size);
   vulkan_bind_texel_buffer(0, s_vm.texel_views[format]);
   return true;
}

/* A texture and its palette, to decode: on the CPU where the GPU has yet to make room */
static bool vk_upload_texel_buffer_palette(struct gfx_vertex_manager *self, const void *data,
      uint32_t size, uint32_t format, uint32_t *out_offset, const void *palette,
      uint32_t palette_size, uint32_t palette_format, uint32_t *out_palette_offset)
{
   vulkan_stream_buffer_t *texels = &s_vm.texels;
   const uint32_t texel_size      = TEXEL_SIZE(format);
   const uint32_t entry_size      = TEXEL_SIZE(palette_format);
   const uint32_t palette_at      = common_align_up_u32(size, entry_size);
   uint8_t *out;
   (void)self;
   /* both begin at a whole element of theirs */
   if (palette_at + palette_size > texels->size || !vulkan_stream_buffer_reserve(texels,
            palette_at + palette_size, MAX(texel_size, entry_size), false))
      return false;
   out = vulkan_stream_buffer_pointer(texels);
   memcpy(out, data, size);
   memcpy(out + palette_at, palette, palette_size);
   *out_offset         = texels->offset / texel_size;
   *out_palette_offset = (texels->offset + palette_at) / entry_size;
   vulkan_stream_buffer_commit(texels, palette_at + palette_size);
   vulkan_bind_texel_buffer(0, s_vm.texel_views[format]);
   vulkan_bind_texel_buffer(1, s_vm.texel_views[palette_format]);
   return true;
}

/* The whole of the texel stream buffer as one of its formats: the shaders add the offset */
static VkBufferView texel_view_create(uint32_t format)
{
   static const VkFormat formats[NUM_TEXEL_FORMATS] = {
      VK_FORMAT_R8_UINT, VK_FORMAT_R16_UINT, VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R32G32_UINT
   };
   VkBufferViewCreateInfo info;
   VkBufferView view;
   VkResult res;
   info.sType  = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO;
   info.pNext  = NULL;
   info.flags  = 0;
   info.buffer = s_vm.texels.buffer;
   info.offset = 0;
   info.format = formats[format];
   info.range  = VK_WHOLE_SIZE;
   res = vkCreateBufferView(g_vulkan.device, &info, NULL, &view);
   if (res == VK_SUCCESS)
      return view;
   LOG_VULKAN_ERROR(res, "vkCreateBufferView failed: ");
   return VK_NULL_HANDLE;
}

/* ---- the vertex manager itself */

static bool vk_vertex_manager_initialize(struct gfx_vertex_manager *self)
{
   const struct gfx_links *links = &s_gfx.links;
   const uint32_t alignment      = (uint32_t)g_vulkan.info.uniform_buffer_alignment;
   uint32_t i;

   if (!gfx_default_ops.vertex_manager_initialize(self))
      return false;
   if (!vulkan_stream_buffer_init(&s_vm.vertices,
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
            VERTEX_STREAM_SIZE, VK_HEAP_UPLOAD)
         || !vulkan_stream_buffer_init(&s_vm.indices, VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
            INDEX_STREAM_SIZE, VK_HEAP_UPLOAD)
         || !vulkan_stream_buffer_init(&s_vm.uniforms, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
            UNIFORM_STREAM_SIZE, VK_HEAP_UPLOAD)
         /* an element is a byte at the least */
         || !vulkan_stream_buffer_init(&s_vm.texels, VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT,
            MIN(TEXEL_STREAM_SIZE, g_vulkan.info.max_texel_buffer_elements), VK_HEAP_UPLOAD))
   {
      gfx_alert("Failed to allocate streaming buffers");
      return false;
   }
   for (i = 0; i < NUM_TEXEL_FORMATS; i++)
   {
      s_vm.texel_views[i] = texel_view_create(i);
      if (s_vm.texel_views[i] == VK_NULL_HANDLE)
      {
         gfx_alert("Failed to create texel buffer view");
         return false;
      }
   }
   s_vm.uniform_reserve = common_align_up_u32(
         common_align_up_u32(links->pixel.size, alignment) + links->vertex.size, alignment)
      + links->geometry.size;

   /* something is bound everywhere, also where it is not used, to keep the drivers happy */
   upload_all_constants();
   vulkan_bind_utility_uniforms(s_vm.uniforms.buffer, 0, links->vertex.size);
   for (i = 0; i < NUM_COMPUTE_TEXEL_BUFFERS; i++)
      vulkan_bind_texel_buffer(i, s_vm.texel_views[0]);
   return true;
}

static void vk_vertex_manager_delete(struct gfx_vertex_manager *self)
{
   uint32_t i;
   for (i = 0; i < NUM_TEXEL_FORMATS; i++)
      vkDestroyBufferView(g_vulkan.device, s_vm.texel_views[i], NULL);
   vulkan_stream_buffer_free(&s_vm.vertices);
   vulkan_stream_buffer_free(&s_vm.indices);
   vulkan_stream_buffer_free(&s_vm.uniforms);
   vulkan_stream_buffer_free(&s_vm.texels);
   memset(&s_vm, 0, sizeof(s_vm));
   gfx_default_ops.vertex_manager_delete(self);
}

/* ---- the interface */

static void vulkan_gfx_fill_ops(struct gfx_backend_ops *ops)
{
   ops->set_pipeline                = vk_set_pipeline;
   ops->set_draw_state              = vk_set_draw_state;
   ops->set_texture                 = vk_set_texture;
   ops->set_sampler_state           = vk_set_sampler_state;
   ops->upload_uniforms             = vk_upload_uniforms;
   ops->commit_buffer               = vk_commit_buffer;
   ops->draw_indexed                = vk_draw_indexed;
   ops->draw                        = vk_draw;
   ops->reset_buffer                = vk_reset_buffer;
   ops->set_viewport                = vk_set_viewport;
   ops->set_scissor_rect            = vk_set_scissor_rect;
   ops->set_compute_image_texture   = vk_set_compute_image_texture;
   ops->unbind_texture              = vk_unbind_texture;
   ops->set_framebuffer             = vk_set_framebuffer;
   ops->set_and_discard_framebuffer = vk_set_and_discard_framebuffer;
   ops->set_and_clear_framebuffer   = vk_set_and_clear_framebuffer;
   ops->clear_region                = vk_clear_region;
   ops->dispatch_compute_shader     = vk_dispatch_compute_shader;
   ops->decode_texture_ahead        = vk_decode_texture_ahead;
   ops->upload_utility_uniforms     = vk_upload_utility_uniforms;
   ops->upload_texel_buffer         = vk_upload_texel_buffer;
   ops->upload_texel_buffer_palette = vk_upload_texel_buffer_palette;
   ops->bind_backbuffer             = vk_bind_backbuffer;
   ops->present_backbuffer          = vk_present_backbuffer;
   ops->present_texture             = vk_present_texture;
   ops->is_texture_held             = vk_is_texture_held;
   ops->flush                       = vk_flush;
   ops->wait_for_gpu_idle           = vk_wait_for_gpu_idle;
   ops->get_surface_info            = vk_get_surface_info;
   ops->on_config_changed           = vk_on_config_changed;
   ops->is_headless                 = vk_is_headless;
   ops->device_delete               = vk_device_delete;
   ops->vertex_manager_initialize   = vk_vertex_manager_initialize;
   ops->vertex_manager_delete       = vk_vertex_manager_delete;
   if (g_backend_info.bSupportsMotionVectors)
   {
      ops->map_motion_vectors    = vk_map_motion_vectors;
      ops->commit_motion_vectors = vk_commit_motion_vectors;
   }
}

void vulkan_gfx_install(struct gfx_device *self, void *output, float backbuffer_scale)
{
   uint32_t i;
   memset(&s_gfx, 0, sizeof(s_gfx));
   gfx_links_fill(&s_gfx.links);
   s_gfx.framebuffer      = gfx_device_framebuffer(self);
   s_gfx.output           = output;
   s_gfx.backbuffer_scale = backbuffer_scale;
   for (i = 0; i < NUM_PIXEL_SAMPLERS; i++)
      s_gfx.samplers[i] = s_gfx.links.point_sampler;

   s_ops = gfx_default_ops;
   vulkan_gfx_fill_ops(&s_ops);
   vulkan_texture_fill_ops(&s_ops);
   vulkan_shader_fill_ops(&s_ops);
   vulkan_pipeline_fill_ops(&s_ops);
   vulkan_queries_fill_ops(&s_ops);
   g_gfx_ops            = &s_ops;
   g_video_backend_kind = VIDEO_BACKEND_VULKAN;

   /* what bringing it up recorded, before the first frame begins */
   vulkan_execute(true, false);
}
