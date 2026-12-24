/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOBACKENDS_VULKAN_STATE_TRACKER_H
#define VIDEOBACKENDS_VULKAN_STATE_TRACKER_H

/* What the draws and dispatches are made with, put into the command buffer where it differs from
 * what that has already, and the render pass they are in */

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "VideoBackends/Vulkan/VKPipeline.h"
#include "VideoBackends/Vulkan/VKShader.h"
#include "VideoBackends/Vulkan/VKTexture.h"

RETRO_BEGIN_DECLS

/* Makes what stands in where nothing is bound; the object cache and command buffers are there */
bool vulkan_state_create(void);
/* Also where there is none */
void vulkan_state_destroy(void);

void vulkan_set_vertex_buffer(VkBuffer buffer, VkDeviceSize offset, uint32_t size);
void vulkan_set_index_buffer(VkBuffer buffer, VkDeviceSize offset, VkIndexType type);
/* Not within a render pass */
void vulkan_set_render_target(vulkan_framebuffer_t *framebuffer);
void vulkan_bind_pipeline(const vulkan_pipeline_t *pipeline);
/* The state the draws with the pipeline bound are in, as vulkan_draw_state makes it, in place of
 * what the pipeline was built with: until the next vulkan_bind_pipeline */
void vulkan_bind_draw_state(uint32_t state, uint32_t blend);
void vulkan_bind_compute_shader(const vulkan_shader_t *shader);
void vulkan_bind_gx_uniforms(enum vulkan_uniform_buffer_binding index, VkBuffer buffer,
      uint32_t offset, uint32_t size);
void vulkan_bind_utility_uniforms(VkBuffer buffer, uint32_t offset, uint32_t size);
/* Textures and images: VK_NULL_HANDLE for none */
void vulkan_bind_texture(uint32_t index, VkImageView view);
void vulkan_bind_image(uint32_t index, VkImageView view);
void vulkan_bind_sampler(uint32_t index, VkSampler sampler);
/* The bounding box */
void vulkan_bind_storage_buffer(VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size);
void vulkan_bind_texel_buffer(uint32_t index, VkBufferView view);
/* Wherever it is bound, what stands in for nothing is bound instead */
void vulkan_unbind_view(VkImageView view);

void vulkan_bind_viewport(const VkViewport *viewport);
void vulkan_bind_scissor(const VkRect2D *scissor);

/* For the next command buffer, which has none of it: all is bound again before the next draw */
void vulkan_state_invalidate(void);

/* The render pass on the target set: the next draw begins it again where it was ended, and it may
 * be ended where there is none */
bool vulkan_in_render_pass(void);
void vulkan_begin_render_pass(void);
/* What the target held is not kept */
void vulkan_begin_discard_render_pass(void);
void vulkan_begin_clear_render_pass(const VkRect2D *area, const VkClearValue *values,
      uint32_t num_values);
void vulkan_end_render_pass(void);
/* Ends it only where it began with a clear */
void vulkan_end_clear_render_pass(void);
/* Whether what is drawn there is within what the render pass draws to */
bool vulkan_in_render_area(int32_t x, int32_t y, uint32_t width, uint32_t height);

/* Puts what changed into the command buffer. False where there is nothing to draw with. */
bool vulkan_bind_draw(void);
bool vulkan_bind_dispatch(void);
/* A dispatch's, in command_buffer, which runs before the one all else goes into: there it is
 * bound again before the next dispatch */
bool vulkan_bind_dispatch_in(VkCommandBuffer command_buffer);

/* Ends the render pass and submits what was recorded, on the submission thread where there is one
 * and on_thread is set; the state goes on in the next command buffer */
void vulkan_execute(bool on_thread, bool wait_for_completion);

RETRO_END_DECLS

#endif
