/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "VideoBackends/Vulkan/VKTexture.h"

#include "Common/Align.h"
#include "Common/MsgHandler.h"
#include "Common/ObjectPool.h"
#include "VideoBackends/Vulkan/CommandBuffers.h"
#include "VideoBackends/Vulkan/ObjectCache.h"
#include "VideoBackends/Vulkan/StateTracker.h"
#include "VideoBackends/Vulkan/VulkanContext.h"
#include "VideoCommon/DriverDetails.h"
#include "VideoCommon/GfxFormat.h"
#include "VideoCommon/VideoConfigC.h"

/* the textures and framebuffers a game makes in its first minutes, in one chunk of each */
#define TEXTURES_PER_CHUNK 256
#define FRAMEBUFFERS_PER_CHUNK 64

static object_pool_t *s_textures;
static object_pool_t *s_framebuffers;

/* A load lent to its writer: one at a time, as they all go through the upload stream buffer */
static struct
{
   VkBufferImageCopy copy;
   uint32_t size;
} s_lent;

void vulkan_textures_init(void)
{
   if (!s_textures)
      s_textures = object_pool_create(sizeof(vulkan_texture_t), TEXTURES_PER_CHUNK);
   if (!s_framebuffers)
      s_framebuffers = object_pool_create(sizeof(vulkan_framebuffer_t), FRAMEBUFFERS_PER_CHUNK);
}

void vulkan_textures_shutdown(void)
{
   object_pool_destroy(s_textures);
   object_pool_destroy(s_framebuffers);
   s_textures     = NULL;
   s_framebuffers = NULL;
}

void vulkan_name_object(VkObjectType type, uint64_t handle, const char *name, size_t name_len)
{
   /* the driver copies it: it is terminated here, and kept nowhere */
   char buf[128];
   VkDebugUtilsObjectNameInfoEXT info;
   const size_t len = MIN(name_len, sizeof(buf) - 1);
   if (!len || !g_backend_info.bSupportsSettingObjectNames)
      return;
   memcpy(buf, name, len);
   buf[len] = '\0';
   info.sType        = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
   info.pNext        = NULL;
   info.objectType   = type;
   info.objectHandle = handle;
   info.pObjectName  = buf;
   vkSetDebugUtilsObjectNameEXT(g_vulkan.device, &info);
}

VkFormat vulkan_texture_format(uint32_t format)
{
   static const VkFormat formats[GFX_TEXFMT_UNDEFINED + 1] = {
      VK_FORMAT_R8G8B8A8_UNORM,           /* RGBA8 */
      VK_FORMAT_B8G8R8A8_UNORM,           /* BGRA8 */
      VK_FORMAT_A2B10G10R10_UNORM_PACK32, /* RGB10_A2 */
      VK_FORMAT_R16G16B16A16_SFLOAT,      /* RGBA16F */
      VK_FORMAT_BC1_RGBA_UNORM_BLOCK,     /* DXT1 */
      VK_FORMAT_BC2_UNORM_BLOCK,          /* DXT3 */
      VK_FORMAT_BC3_UNORM_BLOCK,          /* DXT5 */
      VK_FORMAT_BC7_UNORM_BLOCK,          /* BPTC */
      VK_FORMAT_R16_UNORM,                /* R16 */
      VK_FORMAT_D16_UNORM,                /* D16 */
      VK_FORMAT_D24_UNORM_S8_UINT,        /* D24_S8 */
      VK_FORMAT_R32_SFLOAT,               /* R32F */
      VK_FORMAT_D32_SFLOAT,               /* D32F */
      VK_FORMAT_D32_SFLOAT_S8_UINT,       /* D32F_S8 */
      VK_FORMAT_R16G16_SFLOAT,            /* RG16F */
      VK_FORMAT_UNDEFINED
   };
   VULKAN_ASSERT(format <= GFX_TEXFMT_UNDEFINED);
   return formats[format];
}

/* What of an image is copied and changes layout: a depth texture's depth, with its stencil */
static VkImageAspectFlags image_aspect(uint32_t format)
{
   if (gfx_format_is_stencil(format))
      return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
   return gfx_format_is_depth(format) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
}

/* What of it is read: the depth without the stencil */
static VkImageAspectFlags view_aspect(uint32_t format)
{
   return gfx_format_is_depth(format) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
}

static bool texture_create_view(const vulkan_texture_t *texture, VkImageViewType type,
      VkImageView *view)
{
   const struct gfx_texture_config *config = &texture->base.config;
   VkImageViewCreateInfo info;
   VkResult res;
   info.sType                           = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
   info.pNext                           = NULL;
   info.flags                           = 0;
   info.image                           = texture->image;
   info.viewType                        = type;
   info.format                          = vulkan_texture_format(config->format);
   info.components.r                    = VK_COMPONENT_SWIZZLE_IDENTITY;
   info.components.g                    = VK_COMPONENT_SWIZZLE_IDENTITY;
   info.components.b                    = VK_COMPONENT_SWIZZLE_IDENTITY;
   info.components.a                    = VK_COMPONENT_SWIZZLE_IDENTITY;
   info.subresourceRange.aspectMask     = view_aspect(config->format);
   info.subresourceRange.baseMipLevel   = 0;
   info.subresourceRange.levelCount     = config->levels;
   info.subresourceRange.baseArrayLayer = 0;
   info.subresourceRange.layerCount     = config->layers;
   res = vkCreateImageView(g_vulkan.device, &info, NULL, view);
   if (res == VK_SUCCESS)
      return true;
   LOG_VULKAN_ERROR(res, "vkCreateImageView failed: ");
   *view = VK_NULL_HANDLE;
   return false;
}

/* An image of memory of its own, the flags, levels, layers, samples, tiling and usage set in info.
 * False, with nothing made, where there is none. */
static bool image_create(const struct gfx_texture_config *config, VkImageCreateInfo *info,
      VkImage *image, vk_heap_alloc_t *alloc)
{
   VkResult res;
   info->sType                 = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
   info->pNext                 = NULL;
   info->imageType             = VK_IMAGE_TYPE_2D;
   info->format                = vulkan_texture_format(config->format);
   info->extent.width          = config->width;
   info->extent.height         = config->height;
   info->extent.depth          = 1;
   info->sharingMode           = VK_SHARING_MODE_EXCLUSIVE;
   info->queueFamilyIndexCount = 0;
   info->pQueueFamilyIndices   = NULL;
   info->initialLayout         = VK_IMAGE_LAYOUT_UNDEFINED;
   res = vk_heap_create_image(&g_vulkan.heap, info, VK_HEAP_DEVICE, image, alloc);
   if (res == VK_SUCCESS)
      return true;
   LOG_VULKAN_ERROR(res, "vk_heap_create_image failed: ");
   *image = VK_NULL_HANDLE;
   return false;
}

vulkan_texture_t *vulkan_texture_create(const struct gfx_texture_config *config, const char *name,
      size_t name_len)
{
   static const VkImageViewType view_types[3] = {
      VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_CUBE
   };
   const bool target = (config->flags & GFX_TEXFLAG_RENDER_TARGET) != 0;
   vulkan_texture_t *texture;
   VkImageCreateInfo info;

   info.flags       = config->type == GFX_TEXTYPE_CUBE_MAP
      ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
   info.mipLevels   = config->levels;
   info.arrayLayers = config->layers;
   info.samples     = (VkSampleCountFlagBits)config->samples;
   info.tiling      = VK_IMAGE_TILING_OPTIMAL;
   info.usage       = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT
      | VK_IMAGE_USAGE_SAMPLED_BIT;
   if (target)
      info.usage |= gfx_format_is_depth(config->format)
         ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
   if (config->flags & GFX_TEXFLAG_COMPUTE_IMAGE)
      info.usage |= VK_IMAGE_USAGE_STORAGE_BIT;

   texture = (vulkan_texture_t*)object_pool_alloc(s_textures, sizeof(*texture));
   if (!texture)
      return NULL;
   texture->base.config = *config;
   texture->view        = VK_NULL_HANDLE;
   texture->view_2d     = VK_NULL_HANDLE;
   texture->layout      = VK_IMAGE_LAYOUT_UNDEFINED;
   texture->compute_use = VULKAN_COMPUTE_NONE;
   texture->drawn_to    = false;
   if (!image_create(config, &info, &texture->image, &texture->alloc))
   {
      object_pool_free(texture);
      return NULL;
   }
   vulkan_name_object(VK_OBJECT_TYPE_IMAGE, (uint64_t)texture->image, name, name_len);
   if (!texture_create_view(texture, view_types[config->type], &texture->view)
         || (config->type == GFX_TEXTYPE_2D_ARRAY && config->layers == 1 && target
            && !texture_create_view(texture, VK_IMAGE_VIEW_TYPE_2D, &texture->view_2d)))
   {
      vulkan_texture_delete(&texture->base);
      return NULL;
   }
   return texture;
}

void vulkan_texture_delete(struct gfx_texture *base)
{
   vulkan_texture_t *texture = (vulkan_texture_t*)base;
   if (!texture)
      return;
   if (texture->view != VK_NULL_HANDLE)
   {
      vulkan_unbind_view(texture->view);
      vulkan_defer_image_view(texture->view);
   }
   if (texture->view_2d != VK_NULL_HANDLE)
      vulkan_defer_image_view(texture->view_2d);
   vulkan_defer_image(texture->image, &texture->alloc);
   object_pool_free(texture);
}

/* ---- layouts */

/* Who uses an image in a layout, and how: as well what has to be done with it before the layout
 * is changed as what waits for the change */
static void layout_use(VkImageLayout layout, VkAccessFlags *access, VkPipelineStageFlags *stage)
{
   switch (layout)
   {
      case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
         *access = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
         *stage  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
         break;
      case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
         *access = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT
            | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
         *stage  = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT
            | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
         break;
      case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
         *access = VK_ACCESS_SHADER_READ_BIT;
         *stage  = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
         break;
      case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
         *access = VK_ACCESS_TRANSFER_READ_BIT;
         *stage  = VK_PIPELINE_STAGE_TRANSFER_BIT;
         break;
      case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
         *access = VK_ACCESS_TRANSFER_WRITE_BIT;
         *stage  = VK_PIPELINE_STAGE_TRANSFER_BIT;
         break;
      default:
         /* contents undefined: nobody */
         *access = 0;
         *stage  = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
         break;
   }
}

/* The same of an image a compute shader uses */
static VkAccessFlags compute_access(enum vulkan_compute_use use)
{
   return (use != VULKAN_COMPUTE_WRITE ? VK_ACCESS_SHADER_READ_BIT : 0)
      | (use != VULKAN_COMPUTE_READ ? VK_ACCESS_SHADER_WRITE_BIT : 0);
}

static void last_use(const vulkan_texture_t *texture, VkAccessFlags *access,
      VkPipelineStageFlags *stage)
{
   if (texture->compute_use == VULKAN_COMPUTE_NONE)
   {
      layout_use(texture->layout, access, stage);
      return;
   }
   *access = compute_access(texture->compute_use);
   *stage  = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
}

/* A barrier between two uses of the whole image, whose layout it changes from what it is */
static void texture_barrier(const vulkan_texture_t *texture, VkCommandBuffer command_buffer,
      VkImageLayout layout, VkAccessFlags src_access, VkAccessFlags dst_access,
      VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage)
{
   const struct gfx_texture_config *config = &texture->base.config;
   VkImageMemoryBarrier barrier;
   barrier.sType                           = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
   barrier.pNext                           = NULL;
   barrier.srcAccessMask                   = src_access;
   barrier.dstAccessMask                   = dst_access;
   barrier.oldLayout                       = texture->layout;
   barrier.newLayout                       = layout;
   barrier.srcQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
   barrier.dstQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
   barrier.image                           = texture->image;
   barrier.subresourceRange.aspectMask     = image_aspect(config->format);
   barrier.subresourceRange.baseMipLevel   = 0;
   barrier.subresourceRange.levelCount     = config->levels;
   barrier.subresourceRange.baseArrayLayer = 0;
   barrier.subresourceRange.layerCount     = config->layers;
   vkCmdPipelineBarrier(command_buffer, src_stage, dst_stage, 0, 0, NULL, 0, NULL, 1, &barrier);
}

void vulkan_texture_transition(vulkan_texture_t *texture, VkCommandBuffer command_buffer,
      VkImageLayout layout)
{
   VkAccessFlags src_access, dst_access;
   VkPipelineStageFlags src_stage, dst_stage;
   if (texture->layout == layout)
      return;
   last_use(texture, &src_access, &src_stage);
   if (layout == VK_IMAGE_LAYOUT_GENERAL)
   {
      dst_access = 0;
      dst_stage  = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
   }
   else
      layout_use(layout, &dst_access, &dst_stage);
   texture_barrier(texture, command_buffer, layout, src_access, dst_access, src_stage, dst_stage);
   texture->layout      = layout;
   texture->compute_use = VULKAN_COMPUTE_NONE;
   texture->drawn_to    = false;
}

void vulkan_texture_transition_compute(vulkan_texture_t *texture, VkCommandBuffer command_buffer,
      enum vulkan_compute_use use)
{
   const VkImageLayout layout = use == VULKAN_COMPUTE_READ
      ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
   VkAccessFlags src_access;
   VkPipelineStageFlags src_stage;
   VULKAN_ASSERT(use != VULKAN_COMPUTE_NONE);
   if (texture->compute_use == use)
      return;
   last_use(texture, &src_access, &src_stage);
   texture_barrier(texture, command_buffer, layout, src_access, compute_access(use), src_stage,
         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
   texture->layout      = layout;
   texture->compute_use = use;
   texture->drawn_to    = false;
}

/* Before a render pass that draws to it: after the one that did before, if any since it is in
 * the layout for it */
static void texture_before_pass(vulkan_texture_t *texture, VkCommandBuffer command_buffer)
{
   VULKAN_ASSERT(texture->layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
         || texture->layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
   if (!texture->drawn_to)
   {
      texture->drawn_to = true;
      return;
   }
   if (texture->layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
      texture_barrier(texture, command_buffer, texture->layout,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
   else
      texture_barrier(texture, command_buffer, texture->layout,
            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
            | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT,
            VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT);
}

/* ---- copies */

static void subresource_set(VkImageSubresourceLayers *out, VkImageAspectFlags aspect,
      uint32_t level, uint32_t layer)
{
   out->aspectMask     = aspect;
   out->mipLevel       = level;
   out->baseArrayLayer = layer;
   out->layerCount     = 1;
}

/* Where a rectangle begins, and its size */
static void rect_offset(VkOffset3D *out, const struct gfx_rect *rect)
{
   out->x = rect->left;
   out->y = rect->top;
   out->z = 0;
}

static void rect_extent(VkExtent3D *out, const struct gfx_rect *rect)
{
   out->width  = (uint32_t)gfx_rect_width(rect);
   out->height = (uint32_t)gfx_rect_height(rect);
   out->depth  = 1;
}

/* Whether a rectangle is in a picture of the size config has */
static bool rect_in(const struct gfx_rect *rect, const struct gfx_texture_config *config)
{
   return rect->left >= 0 && (uint32_t)rect->right <= config->width
      && rect->top >= 0 && (uint32_t)rect->bottom <= config->height;
}

static bool rect_same_size(const struct gfx_rect *a, const struct gfx_rect *b)
{
   return gfx_rect_width(a) == gfx_rect_width(b) && gfx_rect_height(a) == gfx_rect_height(b);
}

static void vk_texture_copy_rectangle(struct gfx_texture *base, const struct gfx_texture *src_base,
      const struct gfx_rect *src_rect, uint32_t src_layer, uint32_t src_level,
      const struct gfx_rect *dst_rect, uint32_t dst_layer, uint32_t dst_level)
{
   vulkan_texture_t *texture       = (vulkan_texture_t*)base;
   vulkan_texture_t *src           = (vulkan_texture_t*)src_base;
   const VkImageLayout src_layout  = src->layout;
   const VkImageAspectFlags aspect = image_aspect(base->config.format);
   VkCommandBuffer command_buffer;
   VkImageCopy copy;

   VULKAN_ASSERT((uint32_t)gfx_rect_width(src_rect) <= src_base->config.width
         && (uint32_t)gfx_rect_height(src_rect) <= src_base->config.height);
   VULKAN_ASSERT((uint32_t)gfx_rect_width(dst_rect) <= base->config.width
         && (uint32_t)gfx_rect_height(dst_rect) <= base->config.height);

   subresource_set(&copy.srcSubresource, aspect, src_level, src_layer);
   subresource_set(&copy.dstSubresource, aspect, dst_level, dst_layer);
   rect_offset(&copy.srcOffset, src_rect);
   rect_offset(&copy.dstOffset, dst_rect);
   rect_extent(&copy.extent, src_rect);

   vulkan_end_render_pass();
   command_buffer = vulkan_command_buffer();
   vulkan_texture_transition(src, command_buffer, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
   vulkan_texture_transition(texture, command_buffer, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
   vkCmdCopyImage(command_buffer, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         texture->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
   /* this one is put back by texture_finished_rendering */
   vulkan_texture_transition(src, command_buffer, src_layout);
}

static void vk_texture_resolve(struct gfx_texture *base, const struct gfx_texture *src_base,
      const struct gfx_rect *rect, uint32_t layer, uint32_t level)
{
   vulkan_texture_t *texture      = (vulkan_texture_t*)base;
   vulkan_texture_t *src          = (vulkan_texture_t*)src_base;
   const VkImageLayout src_layout = src->layout;
   VkCommandBuffer command_buffer;
   VkImageResolve resolve;

   subresource_set(&resolve.srcSubresource, VK_IMAGE_ASPECT_COLOR_BIT, level, layer);
   resolve.dstSubresource = resolve.srcSubresource;
   rect_offset(&resolve.srcOffset, rect);
   resolve.dstOffset      = resolve.srcOffset;
   rect_extent(&resolve.extent, rect);

   vulkan_end_render_pass();
   command_buffer = vulkan_command_buffer();
   vulkan_texture_transition(src, command_buffer, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
   vulkan_texture_transition(texture, command_buffer, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
   vkCmdResolveImage(command_buffer, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         texture->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &resolve);
   vulkan_texture_transition(src, command_buffer, src_layout);
}

/* ---- loads: in the command buffer that runs before the draws, so no render pass ends for one */

/* What a load copies, no more than the level has; where from is still to be said */
static void load_copy(const struct gfx_texture_config *config, VkBufferImageCopy *out,
      uint32_t level, uint32_t width, uint32_t height, uint32_t row_length, uint32_t layer)
{
   out->bufferOffset       = 0;
   out->bufferRowLength    = row_length;
   out->bufferImageHeight  = 0;
   out->imageOffset.x      = 0;
   out->imageOffset.y      = 0;
   out->imageOffset.z      = 0;
   subresource_set(&out->imageSubresource, VK_IMAGE_ASPECT_COLOR_BIT, level, layer);
   out->imageExtent.width  = MAX(1u, MIN(width, config->width >> level));
   out->imageExtent.height = MAX(1u, MIN(height, config->height >> level));
   out->imageExtent.depth  = 1;
}

/* The copy from upload memory, the image in the layout for it. With the last level the texture is
 * done, most likely: it is made ready to be read here, as it cannot be in a render pass. */
static void load_from_buffer(vulkan_texture_t *texture, VkBuffer buffer,
      const VkBufferImageCopy *copy)
{
   const struct gfx_texture_config *config = &texture->base.config;
   const VkCommandBuffer command_buffer    = vulkan_init_command_buffer();
   vkCmdCopyBufferToImage(command_buffer, buffer, texture->image,
         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, copy);
   if (copy->imageSubresource.mipLevel == config->levels - 1
         && copy->imageSubresource.baseArrayLayer == config->layers - 1)
      vulkan_texture_transition(texture, command_buffer,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

/* Room in the upload stream buffer; false where the GPU has yet to copy from what is there, which
 * is not waited for */
static bool load_reserve(size_t size)
{
   return size <= STAGING_TEXTURE_UPLOAD_THRESHOLD
      && vulkan_stream_buffer_reserve(&g_vulkan_objects.texture_upload, (uint32_t)size,
            (uint32_t)g_vulkan.info.buffer_image_granularity, false);
}

static void vk_texture_load(struct gfx_texture *base, uint32_t level, uint32_t width,
      uint32_t height, uint32_t row_length, const uint8_t *data, size_t data_size, uint32_t layer)
{
   vulkan_texture_t *texture      = (vulkan_texture_t*)base;
   vulkan_stream_buffer_t *stream = &g_vulkan_objects.texture_upload;
   const uint32_t block_size      = gfx_format_block_size(base->config.format);
   vulkan_staging_buffer_t own;
   VkBufferImageCopy copy;
   uint32_t size;
   (void)data_size;

   load_copy(&base->config, &copy, level, width, height, row_length, layer);
   /* the rows that lie outside of the level are left out */
   size = gfx_format_stride(base->config.format, row_length)
      * ((copy.imageExtent.height + block_size - 1) / block_size);

   /* What was there is not kept, but the GPU may still read it for an earlier frame: the barrier
    * is from what it was, not from an undefined layout */
   vulkan_texture_transition(texture, vulkan_init_command_buffer(),
         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
   if (load_reserve(size))
   {
      copy.bufferOffset = stream->offset;
      memcpy(vulkan_stream_buffer_pointer(stream), data, size);
      vulkan_stream_buffer_commit(stream, size);
      load_from_buffer(texture, stream->buffer, &copy);
      return;
   }

   /* a buffer of its own, which goes once the GPU has copied from it */
   if (!vulkan_staging_buffer_init(&own, STAGING_BUFFER_TYPE_UPLOAD, size,
            VK_BUFFER_USAGE_TRANSFER_SRC_BIT))
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Failed to allocate staging texture for large texture upload.");
      return;
   }
   memcpy(own.map, data, size);
   vulkan_staging_buffer_flush(&own);
   load_from_buffer(texture, own.buffer, &copy);
   vulkan_staging_buffer_free(&own);
}

static uint8_t *vk_texture_lend_load(struct gfx_texture *base, uint32_t level, uint32_t width,
      uint32_t height, uint32_t row_length, size_t size, uint32_t layer)
{
   const vulkan_stream_buffer_t *stream = &g_vulkan_objects.texture_upload;
   if (!load_reserve(size))
      return NULL;
   vulkan_texture_transition((vulkan_texture_t*)base, vulkan_init_command_buffer(),
         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
   load_copy(&base->config, &s_lent.copy, level, width, height, row_length, layer);
   s_lent.copy.bufferOffset = stream->offset;
   s_lent.size              = (uint32_t)size;
   return vulkan_stream_buffer_pointer(stream);
}

static void vk_texture_commit_load(struct gfx_texture *base)
{
   vulkan_stream_buffer_t *stream = &g_vulkan_objects.texture_upload;
   vulkan_stream_buffer_commit(stream, s_lent.size);
   load_from_buffer((vulkan_texture_t*)base, stream->buffer, &s_lent.copy);
}

static void vk_texture_finished_rendering(struct gfx_texture *base)
{
   vulkan_texture_t *texture = (vulkan_texture_t*)base;
   if (texture->layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
      return;
   vulkan_end_render_pass();
   vulkan_texture_transition(texture, vulkan_command_buffer(),
         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

/* ---- staging textures */

/* An image with the rows as the CPU has them. False where there are none of its format. */
static bool linear_image_create(const struct gfx_texture_config *config, VkImage *image,
      vk_heap_alloc_t *alloc)
{
   VkImageFormatProperties properties;
   VkImageCreateInfo info;
   VkResult res;
   info.flags       = 0;
   info.mipLevels   = 1;
   info.arrayLayers = 1;
   info.samples     = VK_SAMPLE_COUNT_1_BIT;
   info.tiling      = VK_IMAGE_TILING_LINEAR;
   info.usage       = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
   res = vkGetPhysicalDeviceImageFormatProperties(g_vulkan.physical_device,
         vulkan_texture_format(config->format), VK_IMAGE_TYPE_2D, info.tiling, info.usage, 0,
         &properties);
   if (res != VK_SUCCESS)
   {
      LOG_VULKAN_ERROR(res, "Linear images are not supported for the staging texture: ");
      return false;
   }
   return image_create(config, &info, image, alloc);
}

static struct gfx_staging_texture *vk_create_staging_texture(struct gfx_device *self,
      uint32_t type, const struct gfx_texture_config *config)
{
   const size_t stride = gfx_format_stride(config->format, config->width);
   VkBufferUsageFlags usage = 0;
   vulkan_staging_texture_t *staging;
   (void)self;

   staging = (vulkan_staging_texture_t*)calloc(1, sizeof(*staging));
   if (!staging)
      return NULL;
   if (type != GFX_STAGING_UPLOAD)
      usage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
   if (type != GFX_STAGING_READBACK)
      usage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
   if (!vulkan_staging_buffer_init(&staging->buffer,
            type == GFX_STAGING_UPLOAD ? STAGING_BUFFER_TYPE_UPLOAD : STAGING_BUFFER_TYPE_READBACK,
            stride * config->height, usage))
   {
      free(staging);
      return NULL;
   }
   if (type == GFX_STAGING_READBACK && config->samples == 1
         && driver_has_bug(DRIVER_BUG_SLOW_OPTIMAL_IMAGE_TO_BUFFER_COPY)
         && !linear_image_create(config, &staging->linear_image, &staging->linear_alloc))
      staging->linear_image = VK_NULL_HANDLE;

   staging->base.type           = type;
   staging->base.config         = *config;
   staging->base.texel_size     = gfx_format_texel_size(config->format);
   /* mapped for as long as it lives */
   staging->base.map_pointer    = staging->buffer.map;
   staging->base.map_stride     = stride;
   staging->base.persistent_map = type == GFX_STAGING_UPLOAD;
   return &staging->base;
}

static void vk_staging_delete(struct gfx_staging_texture *base)
{
   vulkan_staging_texture_t *staging = (vulkan_staging_texture_t*)base;
   if (!staging)
      return;
   vulkan_staging_buffer_free(&staging->buffer);
   if (staging->linear_image != VK_NULL_HANDLE)
      vulkan_defer_image(staging->linear_image, &staging->linear_alloc);
   free(staging);
}

/* The part of the buffer a rectangle of the staging texture is */
static void staging_copy(const struct gfx_staging_texture *staging, const struct gfx_rect *rect,
      VkBufferImageCopy *out)
{
   out->bufferOffset      = (VkDeviceSize)rect->top * staging->map_stride
      + (VkDeviceSize)rect->left * staging->texel_size;
   out->bufferRowLength   = staging->config.width;
   out->bufferImageHeight = 0;
}

/* The copy is in the command buffer that is recorded: the GPU has yet to make it */
static void staging_copied(struct gfx_staging_texture *staging)
{
   staging->needs_flush    = true;
   staging->transfer_fence = vulkan_current_fence();
}

static void linear_image_barrier(const vulkan_staging_texture_t *staging,
      VkCommandBuffer command_buffer, VkImageAspectFlags aspect, VkAccessFlags src_access,
      VkImageLayout old_layout, VkImageLayout new_layout)
{
   VkImageMemoryBarrier barrier;
   barrier.sType                           = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
   barrier.pNext                           = NULL;
   barrier.srcAccessMask                   = src_access;
   barrier.dstAccessMask                   = VK_ACCESS_TRANSFER_WRITE_BIT
      | VK_ACCESS_TRANSFER_READ_BIT;
   barrier.oldLayout                       = old_layout;
   barrier.newLayout                       = new_layout;
   barrier.srcQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
   barrier.dstQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
   barrier.image                           = staging->linear_image;
   barrier.subresourceRange.aspectMask     = aspect;
   barrier.subresourceRange.baseMipLevel   = 0;
   barrier.subresourceRange.levelCount     = 1;
   barrier.subresourceRange.baseArrayLayer = 0;
   barrier.subresourceRange.layerCount     = 1;
   vkCmdPipelineBarrier(command_buffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &barrier);
}

/* The proprietary Qualcomm driver makes a temporary image for each copy from an image into a
 * buffer, slowly: with one that is kept in between it makes none */
static void copy_to_linear_image(const vulkan_staging_texture_t *staging,
      VkCommandBuffer command_buffer, const vulkan_texture_t *src, const struct gfx_rect *src_rect,
      const VkImageSubresourceLayers *src_sub, const struct gfx_rect *dst_rect)
{
   VkImageBlit blit;
   linear_image_barrier(staging, command_buffer, src_sub->aspectMask, 0,
         VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
   blit.srcSubresource  = *src_sub;
   subresource_set(&blit.dstSubresource, src_sub->aspectMask, 0, 0);
   blit.srcOffsets[0].x = src_rect->left;
   blit.srcOffsets[0].y = src_rect->top;
   blit.srcOffsets[0].z = 0;
   blit.srcOffsets[1].x = src_rect->right;
   blit.srcOffsets[1].y = src_rect->bottom;
   blit.srcOffsets[1].z = 1;
   blit.dstOffsets[0].x = 0;
   blit.dstOffsets[0].y = 0;
   blit.dstOffsets[0].z = 0;
   blit.dstOffsets[1].x = gfx_rect_width(dst_rect);
   blit.dstOffsets[1].y = gfx_rect_height(dst_rect);
   blit.dstOffsets[1].z = 1;
   vkCmdBlitImage(command_buffer, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         staging->linear_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
         VK_FILTER_NEAREST);
   linear_image_barrier(staging, command_buffer, src_sub->aspectMask,
         VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
}

static void vk_staging_copy_from_texture(struct gfx_staging_texture *base,
      const struct gfx_texture *src_base, const struct gfx_rect *src_rect, uint32_t src_layer,
      uint32_t src_level, const struct gfx_rect *dst_rect)
{
   vulkan_staging_texture_t *staging = (vulkan_staging_texture_t*)base;
   vulkan_texture_t *src             = (vulkan_texture_t*)src_base;
   const VkImageLayout src_layout    = src->layout;
   VkImage image                     = src->image;
   VkCommandBuffer command_buffer;
   VkBufferImageCopy copy;

   VULKAN_ASSERT(base->type != GFX_STAGING_UPLOAD);
   VULKAN_ASSERT(rect_same_size(src_rect, dst_rect));
   VULKAN_ASSERT(rect_in(src_rect, &src_base->config) && rect_in(dst_rect, &base->config));

   vulkan_end_render_pass();
   command_buffer = vulkan_command_buffer();
   vulkan_texture_transition(src, command_buffer, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

   staging_copy(base, dst_rect, &copy);
   subresource_set(&copy.imageSubresource, view_aspect(src_base->config.format), src_level,
         src_layer);
   rect_offset(&copy.imageOffset, src_rect);
   rect_extent(&copy.imageExtent, src_rect);
   if (staging->linear_image != VK_NULL_HANDLE)
   {
      copy_to_linear_image(staging, command_buffer, src, src_rect, &copy.imageSubresource,
            dst_rect);
      image = staging->linear_image;
      subresource_set(&copy.imageSubresource, copy.imageSubresource.aspectMask, 0, 0);
      copy.imageOffset.x = 0;
      copy.imageOffset.y = 0;
   }
   vkCmdCopyImageToBuffer(command_buffer, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         staging->buffer.buffer, 1, &copy);
   vulkan_texture_transition(src, command_buffer, src_layout);
   staging_copied(base);
}

static void vk_staging_copy_to_texture(struct gfx_staging_texture *base,
      const struct gfx_rect *src_rect, struct gfx_texture *dst_base,
      const struct gfx_rect *dst_rect, uint32_t dst_layer, uint32_t dst_level)
{
   vulkan_staging_texture_t *staging = (vulkan_staging_texture_t*)base;
   vulkan_texture_t *dst             = (vulkan_texture_t*)dst_base;
   const VkImageLayout dst_layout    = dst->layout;
   VkCommandBuffer command_buffer;
   VkBufferImageCopy copy;

   VULKAN_ASSERT(base->type != GFX_STAGING_READBACK);
   VULKAN_ASSERT(rect_same_size(src_rect, dst_rect));
   VULKAN_ASSERT(rect_in(src_rect, &base->config) && rect_in(dst_rect, &dst_base->config));

   vulkan_staging_buffer_flush(&staging->buffer);
   vulkan_end_render_pass();
   command_buffer = vulkan_command_buffer();
   vulkan_texture_transition(dst, command_buffer, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

   staging_copy(base, src_rect, &copy);
   subresource_set(&copy.imageSubresource, VK_IMAGE_ASPECT_COLOR_BIT, dst_level, dst_layer);
   rect_offset(&copy.imageOffset, dst_rect);
   rect_extent(&copy.imageExtent, dst_rect);
   vkCmdCopyBufferToImage(command_buffer, staging->buffer.buffer, dst->image,
         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
   vulkan_texture_transition(dst, command_buffer, dst_layout);
   staging_copied(base);
}

static bool vk_staging_map(struct gfx_staging_texture *staging)
{
   (void)staging;
   return true; /* always */
}

static void vk_staging_unmap(struct gfx_staging_texture *staging)
{
   (void)staging;
}

static void vk_staging_flush(struct gfx_staging_texture *staging)
{
   if (!staging->needs_flush)
      return;
   if (vulkan_current_fence() == staging->transfer_fence)
      vulkan_execute(false, true);
   else
      vulkan_wait_fence(staging->transfer_fence);
   if (staging->type != GFX_STAGING_UPLOAD)
      vulkan_staging_buffer_invalidate(&((vulkan_staging_texture_t*)staging)->buffer);
   staging->needs_flush = false;
}

/* ---- framebuffers */

/* An attachment's part in one: its view after those before it */
static VkFormat framebuffer_attach(const struct gfx_texture *texture, VkImageView *views,
      uint32_t *count)
{
   if (!texture)
      return VK_FORMAT_UNDEFINED;
   views[(*count)++] = ((const vulkan_texture_t*)texture)->view;
   return vulkan_texture_format(texture->config.format);
}

vulkan_framebuffer_t *vulkan_framebuffer_create(struct gfx_texture *color,
      struct gfx_texture *depth, struct gfx_texture *motion)
{
   const struct gfx_texture_config *config;
   vulkan_framebuffer_t *framebuffer;
   VkFramebufferCreateInfo info;
   VkImageView views[3];
   uint32_t count = 0;
   VkFormat color_format, depth_format, motion_format;
   VkRenderPass load, discard, clear;
   VkResult res;

   if (!gfx_framebuffer_validate(color, depth))
      return NULL;
   config = color ? &color->config : &depth->config;
   if (motion && (!color || motion->config.width != config->width
            || motion->config.height != config->height
            || motion->config.samples != config->samples))
      return NULL;

   /* in the order the render pass lists them */
   color_format  = framebuffer_attach(color, views, &count);
   depth_format  = framebuffer_attach(depth, views, &count);
   motion_format = framebuffer_attach(motion, views, &count);
   load    = vulkan_get_render_pass(color_format, depth_format, motion_format, config->samples,
         VK_ATTACHMENT_LOAD_OP_LOAD);
   discard = vulkan_get_render_pass(color_format, depth_format, motion_format, config->samples,
         VK_ATTACHMENT_LOAD_OP_DONT_CARE);
   clear   = vulkan_get_render_pass(color_format, depth_format, motion_format, config->samples,
         VK_ATTACHMENT_LOAD_OP_CLEAR);
   if (load == VK_NULL_HANDLE || discard == VK_NULL_HANDLE || clear == VK_NULL_HANDLE)
      return NULL;

   framebuffer = (vulkan_framebuffer_t*)object_pool_alloc(s_framebuffers, sizeof(*framebuffer));
   if (!framebuffer)
      return NULL;
   info.sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
   info.pNext           = NULL;
   info.flags           = 0;
   info.renderPass      = load;
   info.attachmentCount = count;
   info.pAttachments    = views;
   info.width           = config->width;
   info.height          = config->height;
   info.layers          = config->layers;
   res = vkCreateFramebuffer(g_vulkan.device, &info, NULL, &framebuffer->fb);
   if (res != VK_SUCCESS)
   {
      LOG_VULKAN_ERROR(res, "vkCreateFramebuffer failed: ");
      object_pool_free(framebuffer);
      return NULL;
   }
   framebuffer->base.color_attachment = color;
   framebuffer->base.depth_attachment = depth;
   framebuffer->base.mv_attachment    = motion;
   framebuffer->base.color_format     = color ? color->config.format : GFX_TEXFMT_UNDEFINED;
   framebuffer->base.depth_format     = depth ? depth->config.format : GFX_TEXFMT_UNDEFINED;
   framebuffer->base.width            = config->width;
   framebuffer->base.height           = config->height;
   framebuffer->base.layers           = config->layers;
   framebuffer->base.samples          = config->samples;
   framebuffer->load_pass             = load;
   framebuffer->discard_pass          = discard;
   framebuffer->clear_pass            = clear;
   return framebuffer;
}

static struct gfx_framebuffer *vk_create_framebuffer(struct gfx_device *self,
      struct gfx_texture *color, struct gfx_texture *depth)
{
   vulkan_framebuffer_t *framebuffer = vulkan_framebuffer_create(color, depth, NULL);
   (void)self;
   return framebuffer ? &framebuffer->base : NULL;
}

static struct gfx_framebuffer *vk_create_framebuffer_mv(struct gfx_device *self,
      struct gfx_texture *color, struct gfx_texture *depth, struct gfx_texture *motion)
{
   vulkan_framebuffer_t *framebuffer = vulkan_framebuffer_create(color, depth, motion);
   (void)self;
   return framebuffer ? &framebuffer->base : NULL;
}

void vulkan_framebuffer_delete(struct gfx_framebuffer *framebuffer)
{
   if (!framebuffer)
      return;
   vulkan_defer_framebuffer(((vulkan_framebuffer_t*)framebuffer)->fb);
   object_pool_free(framebuffer);
}

static void attachment_prepare(struct gfx_texture *base, VkCommandBuffer command_buffer,
      VkImageLayout layout)
{
   vulkan_texture_t *texture = (vulkan_texture_t*)base;
   if (!texture)
      return;
   vulkan_unbind_view(texture->view);
   vulkan_texture_transition(texture, command_buffer, layout);
}

void vulkan_framebuffer_prepare(vulkan_framebuffer_t *framebuffer)
{
   const VkCommandBuffer command_buffer = vulkan_command_buffer();
   attachment_prepare(framebuffer->base.color_attachment, command_buffer,
         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
   attachment_prepare(framebuffer->base.depth_attachment, command_buffer,
         VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
   attachment_prepare(framebuffer->base.mv_attachment, command_buffer,
         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
}

void vulkan_framebuffer_before_pass(vulkan_framebuffer_t *framebuffer)
{
   const VkCommandBuffer command_buffer = vulkan_command_buffer();
   const struct gfx_framebuffer *base   = &framebuffer->base;
   if (base->color_attachment)
      texture_before_pass((vulkan_texture_t*)base->color_attachment, command_buffer);
   if (base->depth_attachment)
      texture_before_pass((vulkan_texture_t*)base->depth_attachment, command_buffer);
   if (base->mv_attachment)
      texture_before_pass((vulkan_texture_t*)base->mv_attachment, command_buffer);
}

void vulkan_framebuffer_clear(vulkan_framebuffer_t *framebuffer, const VkRect2D *rect,
      const VkClearValue *color, const VkClearValue *depth)
{
   VkClearValue values[3];
   uint32_t count = 0;
   if (framebuffer->base.color_attachment)
      values[count++] = *color;
   if (framebuffer->base.depth_attachment)
      values[count++] = *depth;
   if (framebuffer->base.mv_attachment)
   {
      values[count].color.float32[0] = 0.0f;
      values[count].color.float32[1] = 0.0f;
      values[count].color.float32[2] = 0.0f;
      values[count].color.float32[3] = 0.0f;
      count++;
   }
   vulkan_begin_clear_render_pass(rect, values, count);
}

/* ---- the interface */

static struct gfx_texture *vk_create_texture(struct gfx_device *self,
      const struct gfx_texture_config *config, const char *name, size_t name_len)
{
   vulkan_texture_t *texture = vulkan_texture_create(config, name, name_len);
   (void)self;
   return texture ? &texture->base : NULL;
}

void vulkan_texture_fill_ops(struct gfx_backend_ops *ops)
{
   ops->create_texture             = vk_create_texture;
   ops->create_staging_texture     = vk_create_staging_texture;
   ops->create_framebuffer         = vk_create_framebuffer;
   if (g_backend_info.bSupportsMotionVectors)
      ops->create_framebuffer_mv   = vk_create_framebuffer_mv;
   ops->texture_delete             = vulkan_texture_delete;
   ops->texture_copy_rectangle     = vk_texture_copy_rectangle;
   ops->texture_resolve            = vk_texture_resolve;
   ops->texture_load               = vk_texture_load;
   ops->texture_lend_load          = vk_texture_lend_load;
   ops->texture_commit_load        = vk_texture_commit_load;
   ops->texture_finished_rendering = vk_texture_finished_rendering;
   ops->staging_delete             = vk_staging_delete;
   ops->staging_copy_from_texture  = vk_staging_copy_from_texture;
   ops->staging_copy_to_texture    = vk_staging_copy_to_texture;
   ops->staging_map                = vk_staging_map;
   ops->staging_unmap              = vk_staging_unmap;
   ops->staging_flush              = vk_staging_flush;
   ops->framebuffer_delete         = vulkan_framebuffer_delete;
}
