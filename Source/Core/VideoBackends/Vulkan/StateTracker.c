/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "VideoBackends/Vulkan/StateTracker.h"

#include "VideoBackends/Vulkan/CommandBuffers.h"
#include "VideoBackends/Vulkan/ObjectCache.h"
#include "VideoBackends/Vulkan/VulkanContext.h"
#include "VideoCommon/GfxState.h"
#include "VideoCommon/VideoConfigC.h"

/* The descriptor sets of a game's draw, and of a utility one */
#define NUM_GX_SETS 3
#define NUM_UTILITY_SETS 2

enum
{
   DIRTY_GX_UBOS         = 1 << 0,
   DIRTY_GX_UBO_OFFSETS  = 1 << 1,
   DIRTY_UTILITY_UBO     = 1 << 2,
   DIRTY_UTILITY_OFFSET  = 1 << 3,
   DIRTY_GX_SAMPLERS     = 1 << 4,
   DIRTY_GX_SSBO         = 1 << 5,
   DIRTY_UTILITY_BINDING = 1 << 6,
   DIRTY_COMPUTE_BINDING = 1 << 7,
   DIRTY_VERTEX_BUFFER   = 1 << 8,
   DIRTY_INDEX_BUFFER    = 1 << 9,
   DIRTY_VIEWPORT        = 1 << 10,
   DIRTY_SCISSOR         = 1 << 11,
   DIRTY_PIPELINE        = 1 << 12,
   DIRTY_COMPUTE_SHADER  = 1 << 13,
   DIRTY_SETS            = 1 << 14,
   DIRTY_COMPUTE_SET     = 1 << 15,

   /* what every descriptor set that reads textures is written again for */
   DIRTY_TEXTURES        = DIRTY_GX_SAMPLERS | DIRTY_UTILITY_BINDING | DIRTY_COMPUTE_BINDING,
   DIRTY_DESCRIPTORS     = DIRTY_GX_UBOS | DIRTY_UTILITY_UBO | DIRTY_GX_SSBO | DIRTY_TEXTURES
};

static struct
{
   /* what has to be bound before the next draw or dispatch that uses it */
   uint32_t dirty;

   const vulkan_pipeline_t *pipeline;
   const vulkan_shader_t *compute_shader;
   vulkan_framebuffer_t *framebuffer;
   VkRenderPass render_pass; /* the one we are in, VK_NULL_HANDLE for none */
   VkRect2D render_area;

   /* cull mode, depth state and blending set per draw, and the command buffers (their fences)
    * they were set in: 0 where they are not set in the current one */
   uint64_t dynamic_fence;
   uint64_t dynamic_blend_fence;
   uint32_t dynamic_state;
   uint32_t dynamic_blend;
   /* vulkan_bind_draw_state's, where has_draw_state */
   uint32_t draw_state;
   uint32_t draw_blend;
   bool has_draw_state;

   VkViewport viewport;
   VkRect2D scissor;

   VkBuffer vertex_buffer;
   VkDeviceSize vertex_offset;
   VkBuffer index_buffer;
   VkDeviceSize index_offset;
   VkIndexType index_type;

   VkDescriptorBufferInfo gx_ubos[NUM_UBO_DESCRIPTOR_SET_BINDINGS];
   uint32_t gx_ubo_offsets[NUM_UBO_DESCRIPTOR_SET_BINDINGS];
   VkDescriptorBufferInfo utility_ubo;
   uint32_t utility_offset;
   VkDescriptorImageInfo textures[NUM_PIXEL_SAMPLERS];
   VkBufferView texel_buffers[NUM_COMPUTE_TEXEL_BUFFERS];
   VkDescriptorBufferInfo ssbo;
   VkDescriptorBufferInfo vertex_ssbo; /* the vertices, for shaders that load them */
   VkDescriptorImageInfo images[NUM_COMPUTE_SAMPLERS];

   /* the current frame's, VK_NULL_HANDLE where there is none yet */
   VkDescriptorSet gx_sets[NUM_GX_SETS];
   VkDescriptorSet utility_sets[NUM_UTILITY_SETS];
   VkDescriptorSet compute_set;

   vulkan_texture_t *dummy_texture;
   vulkan_texture_t *dummy_image;
} s_state;

/* A texture of one texel, which stands in where none is bound */
static vulkan_texture_t *dummy_create(uint32_t flags, VkImageLayout layout)
{
   struct gfx_texture_config config;
   vulkan_texture_t *texture;
   config.width   = 1;
   config.height  = 1;
   config.levels  = 1;
   config.layers  = 1;
   config.samples = 1;
   config.format  = GFX_TEXFMT_RGBA8;
   config.flags   = flags;
   config.type    = GFX_TEXTYPE_2D_ARRAY;
   texture = vulkan_texture_create(&config, NULL, 0);
   if (texture)
      vulkan_texture_transition(texture, vulkan_init_command_buffer(), layout);
   return texture;
}

bool vulkan_state_create(void)
{
   uint32_t i;
   memset(&s_state, 0, sizeof(s_state));
   s_state.viewport.width        = 1.0f;
   s_state.viewport.height       = 1.0f;
   s_state.viewport.maxDepth     = 1.0f;
   s_state.scissor.extent.width  = 1;
   s_state.scissor.extent.height = 1;
   s_state.index_type            = VK_INDEX_TYPE_UINT16;

   s_state.dummy_texture = dummy_create(0, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
   if (!s_state.dummy_texture)
      return false;
   s_state.dummy_image = dummy_create(GFX_TEXFLAG_COMPUTE_IMAGE, VK_IMAGE_LAYOUT_GENERAL);
   if (!s_state.dummy_image)
      return false;

   for (i = 0; i < NUM_PIXEL_SAMPLERS; i++)
   {
      s_state.textures[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      s_state.textures[i].imageView   = s_state.dummy_texture->view;
      s_state.textures[i].sampler     = g_vulkan_objects.point_sampler;
   }
   for (i = 0; i < NUM_COMPUTE_SAMPLERS; i++)
   {
      s_state.images[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
      s_state.images[i].imageView   = s_state.dummy_image->view;
      s_state.images[i].sampler     = g_vulkan_objects.point_sampler;
   }
   vulkan_state_invalidate();
   return true;
}

void vulkan_state_destroy(void)
{
   vulkan_texture_t *texture = s_state.dummy_texture;
   vulkan_texture_t *image   = s_state.dummy_image;
   /* a texture that goes is unbound: these are not, as they stand in for it */
   memset(&s_state, 0, sizeof(s_state));
   if (texture)
      vulkan_texture_delete(&texture->base);
   if (image)
      vulkan_texture_delete(&image->base);
}

/* ---- what is bound */

void vulkan_set_vertex_buffer(VkBuffer buffer, VkDeviceSize offset, uint32_t size)
{
   VkDescriptorBufferInfo *ssbo = &s_state.vertex_ssbo;
   if (s_state.vertex_buffer != buffer || s_state.vertex_offset != offset)
   {
      s_state.vertex_buffer = buffer;
      s_state.vertex_offset = offset;
      s_state.dirty        |= DIRTY_VERTEX_BUFFER;
   }
   if (ssbo->buffer != buffer || ssbo->offset != offset || ssbo->range != size)
   {
      ssbo->buffer   = buffer;
      ssbo->offset   = offset;
      ssbo->range    = size;
      s_state.dirty |= DIRTY_GX_SSBO;
   }
}

void vulkan_set_index_buffer(VkBuffer buffer, VkDeviceSize offset, VkIndexType type)
{
   if (s_state.index_buffer == buffer && s_state.index_offset == offset
         && s_state.index_type == type)
      return;
   s_state.index_buffer = buffer;
   s_state.index_offset = offset;
   s_state.index_type   = type;
   s_state.dirty       |= DIRTY_INDEX_BUFFER;
}

void vulkan_set_render_target(vulkan_framebuffer_t *framebuffer)
{
   VULKAN_ASSERT(s_state.render_pass == VK_NULL_HANDLE);
   s_state.framebuffer = framebuffer;
}

void vulkan_bind_pipeline(const vulkan_pipeline_t *pipeline)
{
   const vulkan_pipeline_t *last = s_state.pipeline;
   s_state.has_draw_state = false;
   if (last == pipeline)
      return;
   s_state.pipeline = pipeline;
   s_state.dirty   |= DIRTY_PIPELINE;
   /* another use has another layout, for which all is bound again */
   if (pipeline && (!last || last->base.config.usage != pipeline->base.config.usage))
      s_state.dirty |= DIRTY_SETS;
}

void vulkan_bind_draw_state(uint32_t state, uint32_t blend)
{
   s_state.draw_state     = state;
   s_state.draw_blend     = blend;
   s_state.has_draw_state = true;
}

void vulkan_bind_compute_shader(const vulkan_shader_t *shader)
{
   if (s_state.compute_shader == shader)
      return;
   s_state.compute_shader = shader;
   s_state.dirty         |= DIRTY_COMPUTE_SHADER;
}

void vulkan_bind_gx_uniforms(enum vulkan_uniform_buffer_binding index, VkBuffer buffer,
      uint32_t offset, uint32_t size)
{
   VkDescriptorBufferInfo *binding = &s_state.gx_ubos[index];
   if (binding->buffer != buffer || binding->range != size)
   {
      binding->buffer = buffer;
      binding->range  = size;
      s_state.dirty  |= DIRTY_GX_UBOS;
   }
   if (s_state.gx_ubo_offsets[index] != offset)
   {
      s_state.gx_ubo_offsets[index] = offset;
      s_state.dirty                |= DIRTY_GX_UBO_OFFSETS;
   }
}

void vulkan_bind_utility_uniforms(VkBuffer buffer, uint32_t offset, uint32_t size)
{
   VkDescriptorBufferInfo *binding = &s_state.utility_ubo;
   if (binding->buffer != buffer || binding->range != size)
   {
      binding->buffer = buffer;
      binding->range  = size;
      s_state.dirty  |= DIRTY_UTILITY_UBO;
   }
   if (s_state.utility_offset != offset)
   {
      s_state.utility_offset = offset;
      s_state.dirty         |= DIRTY_UTILITY_OFFSET | DIRTY_COMPUTE_SET;
   }
}

void vulkan_bind_texture(uint32_t index, VkImageView view)
{
   if (view == VK_NULL_HANDLE)
      view = s_state.dummy_texture->view;
   if (s_state.textures[index].imageView == view)
      return;
   s_state.textures[index].imageView = view;
   s_state.dirty                    |= DIRTY_TEXTURES;
}

void vulkan_bind_sampler(uint32_t index, VkSampler sampler)
{
   if (s_state.textures[index].sampler == sampler)
      return;
   s_state.textures[index].sampler = sampler;
   s_state.dirty                  |= DIRTY_TEXTURES;
}

void vulkan_bind_storage_buffer(VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size)
{
   VkDescriptorBufferInfo *ssbo = &s_state.ssbo;
   if (ssbo->buffer == buffer && ssbo->offset == offset && ssbo->range == size)
      return;
   ssbo->buffer   = buffer;
   ssbo->offset   = offset;
   ssbo->range    = size;
   s_state.dirty |= DIRTY_GX_SSBO;
}

void vulkan_bind_texel_buffer(uint32_t index, VkBufferView view)
{
   if (s_state.texel_buffers[index] == view)
      return;
   s_state.texel_buffers[index] = view;
   s_state.dirty               |= DIRTY_UTILITY_BINDING | DIRTY_COMPUTE_BINDING;
}

void vulkan_bind_image(uint32_t index, VkImageView view)
{
   VkDescriptorImageInfo *image = &s_state.images[index];
   if (view == VK_NULL_HANDLE)
      view = s_state.dummy_image->view;
   if (image->imageView == view)
      return;
   image->imageView = view;
   s_state.dirty   |= DIRTY_COMPUTE_BINDING;
}

void vulkan_unbind_view(VkImageView view)
{
   /* what is written already stays good for the command buffer it is in, which keeps the view:
    * nothing is written again for this */
   uint32_t i;
   for (i = 0; i < NUM_PIXEL_SAMPLERS; i++)
      if (s_state.textures[i].imageView == view)
         s_state.textures[i].imageView = s_state.dummy_texture->view;
   for (i = 0; i < NUM_COMPUTE_SAMPLERS; i++)
      if (s_state.images[i].imageView == view)
         s_state.images[i].imageView = s_state.dummy_image->view;
}

void vulkan_bind_viewport(const VkViewport *viewport)
{
   if (memcmp(&s_state.viewport, viewport, sizeof(*viewport)) == 0)
      return;
   s_state.viewport = *viewport;
   s_state.dirty   |= DIRTY_VIEWPORT;
}

void vulkan_bind_scissor(const VkRect2D *scissor)
{
   if (memcmp(&s_state.scissor, scissor, sizeof(*scissor)) == 0)
      return;
   s_state.scissor = *scissor;
   s_state.dirty  |= DIRTY_SCISSOR;
}

void vulkan_state_invalidate(void)
{
   memset(s_state.gx_sets, 0, sizeof(s_state.gx_sets));
   memset(s_state.utility_sets, 0, sizeof(s_state.utility_sets));
   s_state.compute_set = VK_NULL_HANDLE;
   s_state.dirty |= DIRTY_DESCRIPTORS | DIRTY_VIEWPORT | DIRTY_SCISSOR | DIRTY_PIPELINE
      | DIRTY_COMPUTE_SHADER | DIRTY_SETS | DIRTY_COMPUTE_SET;
   if (s_state.vertex_buffer != VK_NULL_HANDLE)
      s_state.dirty |= DIRTY_VERTEX_BUFFER;
   if (s_state.index_buffer != VK_NULL_HANDLE)
      s_state.dirty |= DIRTY_INDEX_BUFFER;
}

/* ---- the render pass */

bool vulkan_in_render_pass(void)
{
   return s_state.render_pass != VK_NULL_HANDLE;
}

static void render_pass_begin(VkRenderPass pass, const VkRect2D *area,
      const VkClearValue *values, uint32_t num_values)
{
   VkRenderPassBeginInfo info;
   s_state.render_pass  = pass;
   s_state.render_area  = *area;
   info.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
   info.pNext           = NULL;
   info.renderPass      = pass;
   info.framebuffer     = s_state.framebuffer->fb;
   info.renderArea      = *area;
   info.clearValueCount = num_values;
   info.pClearValues    = values;
   vkCmdBeginRenderPass(vulkan_command_buffer(), &info, VK_SUBPASS_CONTENTS_INLINE);
}

void vulkan_begin_render_pass(void)
{
   VkRect2D area;
   if (s_state.render_pass != VK_NULL_HANDLE)
      return;
   vulkan_framebuffer_before_pass(s_state.framebuffer);
   vulkan_framebuffer_rect(s_state.framebuffer, &area);
   render_pass_begin(s_state.framebuffer->load_pass, &area, NULL, 0);
}

void vulkan_begin_discard_render_pass(void)
{
   VkRect2D area;
   if (s_state.render_pass != VK_NULL_HANDLE)
      return;
   vulkan_framebuffer_rect(s_state.framebuffer, &area);
   render_pass_begin(s_state.framebuffer->discard_pass, &area, NULL, 0);
}

void vulkan_begin_clear_render_pass(const VkRect2D *area, const VkClearValue *values,
      uint32_t num_values)
{
   VULKAN_ASSERT(s_state.render_pass == VK_NULL_HANDLE);
   vulkan_framebuffer_before_pass(s_state.framebuffer);
   render_pass_begin(s_state.framebuffer->clear_pass, area, values, num_values);
}

void vulkan_end_render_pass(void)
{
   if (s_state.render_pass == VK_NULL_HANDLE)
      return;
   vkCmdEndRenderPass(vulkan_command_buffer());
   s_state.render_pass = VK_NULL_HANDLE;
}

void vulkan_end_clear_render_pass(void)
{
   if (s_state.render_pass == s_state.framebuffer->clear_pass)
      vulkan_end_render_pass();
}

bool vulkan_in_render_area(int32_t x, int32_t y, uint32_t width, uint32_t height)
{
   const VkRect2D *area = &s_state.render_area;
   return x >= area->offset.x && y >= area->offset.y
      && x + (int32_t)width <= area->offset.x + (int32_t)area->extent.width
      && y + (int32_t)height <= area->offset.y + (int32_t)area->extent.height;
}

/* ---- the descriptor sets */

static void write_set(VkWriteDescriptorSet *out, VkDescriptorSet set, uint32_t binding,
      uint32_t count, VkDescriptorType type)
{
   out->sType            = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
   out->pNext            = NULL;
   out->dstSet           = set;
   out->dstBinding       = binding;
   out->dstArrayElement  = 0;
   out->descriptorCount  = count;
   out->descriptorType   = type;
   out->pImageInfo       = NULL;
   out->pBufferInfo      = NULL;
   out->pTexelBufferView = NULL;
}

static void write_buffer(VkWriteDescriptorSet *out, VkDescriptorSet set, uint32_t binding,
      VkDescriptorType type, const VkDescriptorBufferInfo *info)
{
   write_set(out, set, binding, 1, type);
   out->pBufferInfo = info;
}

static void write_images(VkWriteDescriptorSet *out, VkDescriptorSet set, uint32_t binding,
      uint32_t count, VkDescriptorType type, const VkDescriptorImageInfo *info)
{
   write_set(out, set, binding, count, type);
   out->pImageInfo = info;
}

static void write_texel_buffers(VkWriteDescriptorSet *out, VkDescriptorSet set,
      uint32_t binding, uint32_t count)
{
   write_set(out, set, binding, count, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER);
   out->pTexelBufferView = s_state.texel_buffers;
}

static VkDescriptorSet new_set(enum vulkan_descriptor_set_layout layout)
{
   return vulkan_allocate_descriptor_set(g_vulkan_objects.set_layouts[layout]);
}

static void bind_sets(uint32_t count, const VkDescriptorSet *sets, uint32_t num_offsets,
      const uint32_t *offsets)
{
   vkCmdBindDescriptorSets(vulkan_command_buffer(), VK_PIPELINE_BIND_POINT_GRAPHICS,
         s_state.pipeline->layout, 0, count, sets, num_offsets, offsets);
}

static void update_gx_sets(void)
{
   VkWriteDescriptorSet writes[NUM_UBO_DESCRIPTOR_SET_BINDINGS + 1 + 2];
   uint32_t num_writes        = 0;
   VkDescriptorSet *sets      = s_state.gx_sets;
   const bool expand          = video_config_vs_line_point_expand(&g_ActiveConfig);
   const bool mv              = g_backend_info.bSupportsMotionVectors;
   const bool gs_ubo          = g_backend_info.bSupportsGeometryShaders || expand;
   const bool vertices        = expand || (g_backend_info.bSupportsDynamicVertexLoader
         && s_state.pipeline->base.config.usage == GFX_PIPELINE_GX_UBER);
   const bool ssbos           = g_backend_info.bSupportsBBox || vertices;
   /* one for each block in the layout (ObjectCache.c), the motion vectors' last: they need the
    * geometry shaders, so theirs is there with it */
   const uint32_t num_offsets = NUM_UBO_DESCRIPTOR_SET_BINDINGS - (mv ? 0 : gs_ubo ? 1 : 2);

   if ((s_state.dirty & DIRTY_GX_UBOS) || sets[0] == VK_NULL_HANDLE)
   {
      uint32_t i;
      sets[0] = new_set(DESCRIPTOR_SET_LAYOUT_STANDARD_UNIFORM_BUFFERS);
      for (i = 0; i < num_offsets; i++)
      {
         /* no shader of ours has the custom block: nothing is there to write */
         if (s_state.gx_ubos[i].range)
            write_buffer(&writes[num_writes++], sets[0], i,
                  VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, &s_state.gx_ubos[i]);
      }
      s_state.dirty = (s_state.dirty & ~DIRTY_GX_UBOS) | DIRTY_SETS;
   }

   if ((s_state.dirty & DIRTY_GX_SAMPLERS) || sets[1] == VK_NULL_HANDLE)
   {
      sets[1] = new_set(DESCRIPTOR_SET_LAYOUT_STANDARD_SAMPLERS);
      write_images(&writes[num_writes++], sets[1], 0, NUM_PIXEL_SAMPLERS,
            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, s_state.textures);
      s_state.dirty = (s_state.dirty & ~DIRTY_GX_SAMPLERS) | DIRTY_SETS;
   }

   if (ssbos && ((s_state.dirty & DIRTY_GX_SSBO) || sets[2] == VK_NULL_HANDLE))
   {
      sets[2] = new_set(DESCRIPTOR_SET_LAYOUT_STANDARD_SHADER_STORAGE_BUFFERS);
      write_buffer(&writes[num_writes++], sets[2], 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            &s_state.ssbo);
      if (g_backend_info.bSupportsDynamicVertexLoader || expand)
         write_buffer(&writes[num_writes++], sets[2], 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
               &s_state.vertex_ssbo);
      s_state.dirty = (s_state.dirty & ~DIRTY_GX_SSBO) | DIRTY_SETS;
   }

   if (num_writes)
      vkUpdateDescriptorSets(g_vulkan.device, num_writes, writes, 0, NULL);

   if (s_state.dirty & DIRTY_SETS)
      bind_sets(ssbos ? NUM_GX_SETS : NUM_GX_SETS - 1, sets, num_offsets, s_state.gx_ubo_offsets);
   else if (s_state.dirty & DIRTY_GX_UBO_OFFSETS)
      bind_sets(1, sets, num_offsets, s_state.gx_ubo_offsets);
   s_state.dirty &= ~(DIRTY_SETS | DIRTY_GX_UBO_OFFSETS);
}

static void update_utility_sets(void)
{
   VkWriteDescriptorSet writes[3];
   uint32_t num_writes   = 0;
   VkDescriptorSet *sets = s_state.utility_sets;

   if ((s_state.dirty & DIRTY_UTILITY_UBO) || sets[0] == VK_NULL_HANDLE)
   {
      sets[0] = new_set(DESCRIPTOR_SET_LAYOUT_UTILITY_UNIFORM_BUFFER);
      write_buffer(&writes[num_writes++], sets[0], 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
            &s_state.utility_ubo);
      s_state.dirty = (s_state.dirty & ~DIRTY_UTILITY_UBO) | DIRTY_SETS;
   }

   if ((s_state.dirty & DIRTY_UTILITY_BINDING) || sets[1] == VK_NULL_HANDLE)
   {
      sets[1] = new_set(DESCRIPTOR_SET_LAYOUT_UTILITY_SAMPLERS);
      write_images(&writes[num_writes++], sets[1], 0, NUM_UTILITY_PIXEL_SAMPLERS,
            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, s_state.textures);
      write_texel_buffers(&writes[num_writes++], sets[1], NUM_UTILITY_PIXEL_SAMPLERS, 1);
      s_state.dirty = (s_state.dirty & ~DIRTY_UTILITY_BINDING) | DIRTY_SETS;
   }

   if (num_writes)
      vkUpdateDescriptorSets(g_vulkan.device, num_writes, writes, 0, NULL);

   if (s_state.dirty & DIRTY_SETS)
      bind_sets(NUM_UTILITY_SETS, sets, 1, &s_state.utility_offset);
   else if (s_state.dirty & DIRTY_UTILITY_OFFSET)
      bind_sets(1, sets, 1, &s_state.utility_offset);
   s_state.dirty &= ~(DIRTY_SETS | DIRTY_UTILITY_OFFSET);
}

static void update_compute_set(VkCommandBuffer command_buffer)
{
   if (s_state.dirty & DIRTY_COMPUTE_BINDING)
   {
      VkWriteDescriptorSet writes[4];
      const VkDescriptorSet set = new_set(DESCRIPTOR_SET_LAYOUT_COMPUTE);
      s_state.compute_set = set;
      write_buffer(&writes[0], set, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
            &s_state.utility_ubo);
      write_images(&writes[1], set, COMPUTE_BINDING_SAMPLERS, NUM_COMPUTE_SAMPLERS,
            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, s_state.textures);
      write_texel_buffers(&writes[2], set, COMPUTE_BINDING_TEXEL_BUFFERS,
            NUM_COMPUTE_TEXEL_BUFFERS);
      write_images(&writes[3], set, COMPUTE_BINDING_IMAGES, NUM_COMPUTE_SAMPLERS,
            VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, s_state.images);
      vkUpdateDescriptorSets(g_vulkan.device, 4, writes, 0, NULL);
      s_state.dirty = (s_state.dirty & ~DIRTY_COMPUTE_BINDING) | DIRTY_COMPUTE_SET;
   }
   if (s_state.dirty & DIRTY_COMPUTE_SET)
   {
      vkCmdBindDescriptorSets(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
            g_vulkan_objects.pipeline_layouts[PIPELINE_LAYOUT_COMPUTE], 0, 1,
            &s_state.compute_set, 1, &s_state.utility_offset);
      s_state.dirty &= ~DIRTY_COMPUTE_SET;
   }
}

/* ---- before a draw and a dispatch */

/* What of the cull mode and depth state differs from what this command buffer has */
static void set_dynamic_state(VkCommandBuffer command_buffer, uint32_t state)
{
   const uint64_t fence   = vulkan_current_fence();
   const uint32_t changed = fence == s_state.dynamic_fence ? state ^ s_state.dynamic_state : ~0u;
   if (!changed)
      return;
   if (changed & VK_DYNAMIC_CULL_MASK)
      vkCmdSetCullModeEXT(command_buffer, state & VK_DYNAMIC_CULL_MASK);
   if (changed & VK_DYNAMIC_DEPTH_TEST)
      vkCmdSetDepthTestEnableEXT(command_buffer, (state & VK_DYNAMIC_DEPTH_TEST) != 0);
   if (changed & VK_DYNAMIC_DEPTH_WRITE)
      vkCmdSetDepthWriteEnableEXT(command_buffer, (state & VK_DYNAMIC_DEPTH_WRITE) != 0);
   if (changed & VK_DYNAMIC_DEPTH_OP_MASK)
      vkCmdSetDepthCompareOpEXT(command_buffer,
            (VkCompareOp)((state & VK_DYNAMIC_DEPTH_OP_MASK) >> VK_DYNAMIC_DEPTH_OP_SHIFT));
   s_state.dynamic_state = state;
   s_state.dynamic_fence = fence;
}

static void set_attachment_blend(VkCommandBuffer command_buffer, uint32_t attachment,
      const VkPipelineColorBlendAttachmentState *state)
{
   VkColorBlendEquationEXT equation;
   equation.srcColorBlendFactor = state->srcColorBlendFactor;
   equation.dstColorBlendFactor = state->dstColorBlendFactor;
   equation.colorBlendOp        = state->colorBlendOp;
   equation.srcAlphaBlendFactor = state->srcAlphaBlendFactor;
   equation.dstAlphaBlendFactor = state->dstAlphaBlendFactor;
   equation.alphaBlendOp        = state->alphaBlendOp;
   vkCmdSetColorBlendEnableEXT(command_buffer, attachment, 1, &state->blendEnable);
   vkCmdSetColorBlendEquationEXT(command_buffer, attachment, 1, &equation);
   vkCmdSetColorWriteMaskEXT(command_buffer, attachment, 1, &state->colorWriteMask);
}

/* The colour attachments' blending, where it differs from what this command buffer has */
static void set_dynamic_blend(VkCommandBuffer command_buffer, uint32_t blend)
{
   const uint64_t fence = vulkan_current_fence();
   VkPipelineColorBlendAttachmentState state;
   if (fence == s_state.dynamic_blend_fence && blend == s_state.dynamic_blend)
      return;
   vulkan_color_blend(&state, blend);
   set_attachment_blend(command_buffer, 0, &state);
   if (blend & VK_DYNAMIC_BLEND_MV_TARGET)
   {
      vulkan_motion_vector_blend(&state, blend, blend);
      set_attachment_blend(command_buffer, 1, &state);
   }
   if (blend & VK_DYNAMIC_BLEND_LOGIC_USED)
   {
      vkCmdSetLogicOpEnableEXT(command_buffer, BS_LOGIC_OP(blend));
      vkCmdSetLogicOpEXT(command_buffer, vulkan_logic_op(BS_LOGIC_MODE(blend)));
   }
   s_state.dynamic_blend       = blend;
   s_state.dynamic_blend_fence = fence;
}

bool vulkan_bind_draw(void)
{
   const vulkan_pipeline_t *pipeline = s_state.pipeline;
   VkCommandBuffer command_buffer;
   if (!pipeline)
      return false;

   /* a clear's render pass may only cover what was cleared */
   if (s_state.render_pass == s_state.framebuffer->clear_pass
         && !vulkan_in_render_area((int32_t)s_state.viewport.x, (int32_t)s_state.viewport.y,
            (uint32_t)s_state.viewport.width, (uint32_t)s_state.viewport.height))
      vulkan_end_render_pass();

   if (pipeline->base.config.usage == GFX_PIPELINE_UTILITY)
      update_utility_sets();
   else
      update_gx_sets();

   vulkan_begin_render_pass();

   command_buffer = vulkan_command_buffer();
   if (s_state.dirty & (DIRTY_VERTEX_BUFFER | DIRTY_INDEX_BUFFER | DIRTY_PIPELINE))
   {
      /* ubershaders that load the vertices themselves need no buffer of them */
      if ((s_state.dirty & DIRTY_VERTEX_BUFFER)
            && (!g_backend_info.bSupportsDynamicVertexLoader
               || pipeline->base.config.usage != GFX_PIPELINE_GX_UBER))
      {
         vkCmdBindVertexBuffers(command_buffer, 0, 1, &s_state.vertex_buffer,
               &s_state.vertex_offset);
         s_state.dirty &= ~DIRTY_VERTEX_BUFFER;
      }
      if (s_state.dirty & DIRTY_INDEX_BUFFER)
         vkCmdBindIndexBuffer(command_buffer, s_state.index_buffer, s_state.index_offset,
               s_state.index_type);
      if (s_state.dirty & DIRTY_PIPELINE)
      {
         vkCmdBindPipeline(command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->pipeline);
         /* a pipeline with the state built in leaves it undefined for the next */
         if (!pipeline->dynamic_state)
            s_state.dynamic_fence = 0;
         if (!pipeline->dynamic_blend)
            s_state.dynamic_blend_fence = 0;
      }
   }

   if (pipeline->dynamic_state)
      set_dynamic_state(command_buffer,
            s_state.has_draw_state ? s_state.draw_state : pipeline->dynamic_state);
   if (pipeline->dynamic_blend)
      set_dynamic_blend(command_buffer, pipeline->mv_bits
            | (s_state.has_draw_state ? s_state.draw_blend : pipeline->dynamic_blend));

   if (s_state.dirty & DIRTY_VIEWPORT)
      vkCmdSetViewport(command_buffer, 0, 1, &s_state.viewport);
   if (s_state.dirty & DIRTY_SCISSOR)
      vkCmdSetScissor(command_buffer, 0, 1, &s_state.scissor);
   s_state.dirty &= ~(DIRTY_INDEX_BUFFER | DIRTY_PIPELINE | DIRTY_VIEWPORT | DIRTY_SCISSOR);
   return true;
}

bool vulkan_bind_dispatch(void)
{
   VkCommandBuffer command_buffer;
   if (!s_state.compute_shader)
      return false;
   vulkan_end_render_pass();
   command_buffer = vulkan_command_buffer();
   if (s_state.dirty & DIRTY_COMPUTE_SHADER)
      vkCmdBindPipeline(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
            s_state.compute_shader->compute_pipeline);
   update_compute_set(command_buffer);
   s_state.dirty &= ~DIRTY_COMPUTE_SHADER;
   return true;
}

bool vulkan_bind_dispatch_in(VkCommandBuffer command_buffer)
{
   if (!s_state.compute_shader)
      return false;
   vkCmdBindPipeline(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
         s_state.compute_shader->compute_pipeline);
   s_state.dirty |= DIRTY_COMPUTE_BINDING;
   update_compute_set(command_buffer);
   s_state.dirty |= DIRTY_COMPUTE_SHADER | DIRTY_COMPUTE_SET;
   return true;
}

void vulkan_execute(bool on_thread, bool wait_for_completion)
{
   vulkan_end_render_pass();
   vulkan_submit(on_thread, wait_for_completion, false);
   vulkan_state_invalidate();
}
