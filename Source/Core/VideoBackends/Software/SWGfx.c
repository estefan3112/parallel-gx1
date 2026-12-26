/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoBackends/Software/SWGfx.h"

#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "VideoBackends/Software/Rasterizer.h"
#include "VideoBackends/Software/SWBoundingBox.h"
#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/Gfx.h"
#include "VideoCommon/GfxFormat.h"
#include "VideoCommon/VideoBackend.h"
#include "VideoCommon/VideoBackendKind.h"
#include "VideoCommon/VideoConfigC.h"
#include "DolphinLibretro/Common/GlobalsC.h"

/* A texel in a texture's memory */
#define SW_TEXEL 4u
#define SW_MAX_LEVELS 16

struct sw_texture
{
   struct gfx_texture base;
   /* Every layer's levels, one after the other */
   uint8_t *data;
   size_t   layer_size;
   size_t   level_offsets[SW_MAX_LEVELS];
};

static struct gfx_backend_ops s_sw_ops;

/* The frame handed to the frontend; grown, never shrunk */
static uint32_t *s_picture;
static size_t    s_picture_capacity;

uint8_t *sw_texture_data(const struct gfx_texture *texture, uint32_t layer, uint32_t level)
{
   const struct sw_texture *sw = (const struct sw_texture*)texture;
   return sw->data + layer * sw->layer_size + sw->level_offsets[level];
}

static size_t level_stride(const struct gfx_texture_config *config, uint32_t level)
{
   return gfx_format_stride(config->format, MAX(config->width >> level, 1u));
}

static struct gfx_texture *sw_create_texture(struct gfx_device *self,
      const struct gfx_texture_config *config, const char *name, size_t name_len)
{
   struct sw_texture *texture;
   uint32_t level;
   (void)self;
   (void)name;
   (void)name_len;

   if (config->levels > SW_MAX_LEVELS)
      return NULL;
   texture = (struct sw_texture*)calloc(1, sizeof(*texture));
   if (!texture)
      return NULL;

   texture->base.config = *config;
   for (level = 0; level < config->levels; level++)
   {
      texture->level_offsets[level] = texture->layer_size;
      texture->layer_size += (size_t)MAX(config->width >> level, 1u)
         * MAX(config->height >> level, 1u) * SW_TEXEL;
   }
   texture->data = (uint8_t*)calloc(config->layers, texture->layer_size);
   if (!texture->data)
   {
      free(texture);
      return NULL;
   }
   return &texture->base;
}

static void sw_texture_delete(struct gfx_texture *texture)
{
   free(((struct sw_texture*)texture)->data);
   free(texture);
}

/* Rows of texels from one image to another */
static void copy_texels(const struct gfx_texture_config *src_config, const uint8_t *src,
      const struct gfx_rect *src_rect, uint32_t src_level,
      const struct gfx_texture_config *dst_config, uint8_t *dst,
      const struct gfx_rect *dst_rect, uint32_t dst_level)
{
   const size_t texel = gfx_format_texel_size(src_config->format);
   const size_t src_stride = level_stride(src_config, src_level);
   const size_t dst_stride = level_stride(dst_config, dst_level);
   const size_t row = (size_t)gfx_rect_width(src_rect) * texel;
   int y;

   src += (size_t)src_rect->top * src_stride + (size_t)src_rect->left * texel;
   dst += (size_t)dst_rect->top * dst_stride + (size_t)dst_rect->left * texel;
   for (y = gfx_rect_height(src_rect); y > 0; y--)
   {
      memcpy(dst, src, row);
      src += src_stride;
      dst += dst_stride;
   }
}

static void sw_texture_copy_rectangle(struct gfx_texture *texture, const struct gfx_texture *src,
      const struct gfx_rect *src_rect, uint32_t src_layer, uint32_t src_level,
      const struct gfx_rect *dst_rect, uint32_t dst_layer, uint32_t dst_level)
{
   copy_texels(&src->config, sw_texture_data(src, src_layer, src_level), src_rect, src_level,
         &texture->config, sw_texture_data(texture, dst_layer, dst_level), dst_rect, dst_level);
}

static void sw_texture_load(struct gfx_texture *texture, uint32_t level, uint32_t width,
      uint32_t height, uint32_t row_length, const uint8_t *buffer, size_t buffer_size,
      uint32_t layer)
{
   uint8_t *data = sw_texture_data(texture, layer, level);
   uint32_t y;
   (void)buffer_size;
   for (y = 0; y < height; y++)
      memcpy(data + (size_t)width * y * SW_TEXEL, buffer + (size_t)row_length * y * SW_TEXEL,
            width * SW_TEXEL);
}

/* The staging texture's texels are mapped all along */
static struct gfx_staging_texture *sw_create_staging_texture(struct gfx_device *self,
      uint32_t type, const struct gfx_texture_config *config)
{
   struct gfx_staging_texture *staging =
      (struct gfx_staging_texture*)calloc(1, sizeof(*staging));
   (void)self;
   if (!staging)
      return NULL;
   staging->type        = type;
   staging->config      = *config;
   staging->texel_size  = gfx_format_texel_size(config->format);
   staging->map_stride  = staging->texel_size * config->width;
   staging->map_pointer = (char*)calloc(config->height, staging->map_stride);
   if (!staging->map_pointer)
   {
      free(staging);
      return NULL;
   }
   return staging;
}

static void sw_staging_delete(struct gfx_staging_texture *staging)
{
   free(staging->map_pointer);
   free(staging);
}

static void sw_staging_copy_from_texture(struct gfx_staging_texture *staging,
      const struct gfx_texture *src, const struct gfx_rect *src_rect, uint32_t src_layer,
      uint32_t src_level, const struct gfx_rect *dst_rect)
{
   copy_texels(&src->config, sw_texture_data(src, src_layer, src_level), src_rect, src_level,
         &staging->config, (uint8_t*)staging->map_pointer, dst_rect, 0);
   staging->needs_flush = true;
}

static void sw_staging_copy_to_texture(struct gfx_staging_texture *staging,
      const struct gfx_rect *src_rect, struct gfx_texture *dst, const struct gfx_rect *dst_rect,
      uint32_t dst_layer, uint32_t dst_level)
{
   copy_texels(&staging->config, (const uint8_t*)staging->map_pointer, src_rect, 0,
         &dst->config, sw_texture_data(dst, dst_layer, dst_level), dst_rect, dst_level);
   staging->needs_flush = true;
}

static bool sw_staging_map(struct gfx_staging_texture *staging)
{
   (void)staging;
   return true;
}

static void sw_staging_flush(struct gfx_staging_texture *staging)
{
   staging->needs_flush = false;
}

static struct gfx_framebuffer *sw_create_framebuffer(struct gfx_device *self,
      struct gfx_texture *color, struct gfx_texture *depth)
{
   const struct gfx_texture *either = color ? color : depth;
   struct gfx_framebuffer *framebuffer;
   (void)self;

   if (!gfx_framebuffer_validate(color, depth))
      return NULL;
   framebuffer = (struct gfx_framebuffer*)calloc(1, sizeof(*framebuffer));
   if (!framebuffer)
      return NULL;
   framebuffer->color_attachment = color;
   framebuffer->depth_attachment = depth;
   framebuffer->color_format     = color ? color->config.format : GFX_TEXFMT_UNDEFINED;
   framebuffer->depth_format     = depth ? depth->config.format : GFX_TEXFMT_UNDEFINED;
   framebuffer->width            = either->config.width;
   framebuffer->height           = either->config.height;
   framebuffer->layers           = either->config.layers;
   framebuffer->samples          = either->config.samples;
   return framebuffer;
}

/* A shader of its stage, whatever it was made of: none runs */
static struct gfx_shader *sw_shader(uint32_t stage)
{
   struct gfx_shader *shader = (struct gfx_shader*)malloc(sizeof(*shader));
   if (shader)
      shader->stage = stage;
   return shader;
}

static struct gfx_shader *sw_create_shader_from_source(struct gfx_device *self, uint32_t stage,
      struct shader_text *source, const char *name, size_t name_len)
{
   (void)self;
   (void)source;
   (void)name;
   (void)name_len;
   return sw_shader(stage);
}

static struct gfx_shader *sw_create_shader_from_build(struct gfx_device *self, uint32_t stage,
      shader_build_fn fn, const void *arg, const char *name, size_t name_len)
{
   (void)self;
   (void)fn;
   (void)arg;
   (void)name;
   (void)name_len;
   return sw_shader(stage);
}

static struct gfx_shader *sw_create_shader_from_binary(struct gfx_device *self, uint32_t stage,
      const void *data, size_t length, const char *name, size_t name_len)
{
   (void)self;
   (void)data;
   (void)length;
   (void)name;
   (void)name_len;
   return sw_shader(stage);
}

static struct gfx_vertex_format *sw_create_vertex_format(struct gfx_device *self,
      const struct gfx_vertex_decl *decl)
{
   struct gfx_vertex_format *format = (struct gfx_vertex_format*)malloc(sizeof(*format));
   (void)self;
   if (format)
      format->decl = *decl;
   return format;
}

static struct gfx_pipeline *sw_create_pipeline(struct gfx_device *self,
      const struct gfx_pipeline_config *config, const void *cache_data,
      size_t cache_data_length)
{
   struct gfx_pipeline *pipeline = (struct gfx_pipeline*)malloc(sizeof(*pipeline));
   (void)self;
   (void)cache_data;
   (void)cache_data_length;
   if (pipeline)
      pipeline->config = *config;
   return pipeline;
}

/* The "best" scissor rect, set as the viewport or scissor changes, is only the signal here: the
 * rasterizer draws in every one the registers make, which a few games need, so the parameter is
 * ignored */
static void sw_set_scissor_rect(struct gfx_device *self, const struct gfx_rect *rect)
{
   (void)self;
   (void)rect;
   sw_rasterizer_set_scissor();
}

static void sw_clear_region(struct gfx_device *self, const struct gfx_rect *rect,
      bool color_enable, bool alpha_enable, bool z_enable, uint32_t color, uint32_t z)
{
   (void)self;
   (void)rect;
   (void)color_enable;
   (void)alpha_enable;
   (void)z_enable;
   (void)color;
   (void)z;
   sw_clear_efb();
}

/* Whether a rect is all in an image */
static bool rect_inside(const struct gfx_rect *rect, uint32_t width, uint32_t height)
{
   return rect->left >= 0 && rect->right <= (int)width && rect->top >= 0
      && rect->bottom <= (int)height;
}

/* The nearest texel for each */
static void sw_scale_texture(struct gfx_device *self, struct gfx_framebuffer *dst_framebuffer,
      const struct gfx_rect *dst_rect, const struct gfx_texture *src_texture,
      const struct gfx_rect *src_rect)
{
   const uint32_t src_width = src_texture->config.width;
   const uint32_t dst_width = dst_framebuffer->width;
   const uint8_t *src = sw_texture_data(src_texture, 0, 0);
   uint8_t *dst = sw_texture_data(dst_framebuffer->color_attachment, 0, 0);
   const int width = gfx_rect_width(dst_rect);
   const int height = gfx_rect_height(dst_rect);
   const double x_ratio = gfx_rect_width(src_rect) / (double)width;
   const double y_ratio = gfx_rect_height(src_rect) / (double)height;
   int x, y;
   (void)self;

   if (!rect_inside(src_rect, src_width, src_texture->config.height)
         || !rect_inside(dst_rect, dst_width, dst_framebuffer->height))
      return;

   for (y = 0; y < height; y++)
   {
      const uint8_t *src_row = src + ((size_t)(src_rect->top + (int)(y * y_ratio + 0.5))
         * src_width + src_rect->left) * SW_TEXEL;
      uint8_t *dst_texel =
         dst + ((size_t)(dst_rect->top + y) * dst_width + dst_rect->left) * SW_TEXEL;
      for (x = 0; x < width; x++, dst_texel += SW_TEXEL)
         memcpy(dst_texel, src_row + (size_t)(int)(x * x_ratio + 0.5) * SW_TEXEL, SW_TEXEL);
   }
}

static void sw_show_image(struct gfx_device *self, const struct gfx_texture *texture,
      const struct gfx_rect *rect)
{
   const int tex_width = (int)texture->config.width;
   struct gfx_rect shown = *rect;
   const uint8_t *src;
   uint32_t *dst;
   size_t texels;
   int width, height, x, y;
   (void)self;

   gfx_rect_clamp(&shown, 0, 0, tex_width, (int)texture->config.height);
   width = gfx_rect_width(&shown);
   height = gfx_rect_height(&shown);
   if (width <= 0 || height <= 0)
      return;

   texels = (size_t)width * height;
   if (s_picture_capacity < texels)
   {
      uint32_t *grown = (uint32_t*)realloc(s_picture, texels * sizeof(*grown));
      if (!grown)
         return;
      s_picture = grown;
      s_picture_capacity = texels;
   }

   src = sw_texture_data(texture, 0, 0)
      + ((size_t)shown.top * tex_width + shown.left) * SW_TEXEL;
   dst = s_picture;
   for (y = 0; y < height; y++, src += (size_t)tex_width * SW_TEXEL)
   {
      const uint8_t *s = src;
      for (x = 0; x < width; x++, s += SW_TEXEL)
         *dst++ = ((uint32_t)s[0] << 16) | ((uint32_t)s[1] << 8) | s[2];
   }

   libretro_video_cb(s_picture, (unsigned)width, (unsigned)height,
         (size_t)width * sizeof(*s_picture));
}

static struct gfx_surface_info sw_get_surface_info(const struct gfx_device *self)
{
   struct gfx_surface_info info;
   (void)self;
   info.width  = 640;
   info.height = 528;
   info.scale  = 1.0f;
   info.format = GFX_TEXFMT_RGBA8;
   return info;
}

static bool sw_is_headless(const struct gfx_device *self)
{
   (void)self;
   return false;
}

static bool sw_supports_utility_drawing(const struct gfx_device *self)
{
   (void)self;
   return false;
}

static void sw_device_delete(struct gfx_device *self)
{
   free(s_picture);
   s_picture = NULL;
   s_picture_capacity = 0;
   gfx_default_ops.device_delete(self);
}

/* The rasterizer counts as it draws: nothing to start, stop or wait for. */
static void sw_reset_query(struct gfx_perf_query *self)
{
   (void)self;
   sw_reset_queries();
}

static uint32_t sw_get_query_result(struct gfx_perf_query *self, uint32_t type)
{
   (void)self;
   return sw_query_result(type);
}

void sw_gfx_install(void)
{
   s_sw_ops                             = gfx_default_ops;
   s_sw_ops.draw_current_batch          = sw_draw_current_batch;
   s_sw_ops.prepare_for_additional_data = sw_prepare_for_additional_data;
   s_sw_ops.set_scissor_rect            = sw_set_scissor_rect;
   s_sw_ops.clear_region                = sw_clear_region;
   s_sw_ops.scale_texture               = sw_scale_texture;
   s_sw_ops.show_image                  = sw_show_image;
   s_sw_ops.get_surface_info            = sw_get_surface_info;
   s_sw_ops.is_headless                 = sw_is_headless;
   s_sw_ops.supports_utility_drawing    = sw_supports_utility_drawing;
   s_sw_ops.create_texture              = sw_create_texture;
   s_sw_ops.create_staging_texture      = sw_create_staging_texture;
   s_sw_ops.create_framebuffer          = sw_create_framebuffer;
   s_sw_ops.create_shader_from_source   = sw_create_shader_from_source;
   s_sw_ops.create_shader_from_build    = sw_create_shader_from_build;
   s_sw_ops.create_shader_from_binary   = sw_create_shader_from_binary;
   s_sw_ops.create_vertex_format        = sw_create_vertex_format;
   s_sw_ops.create_pipeline             = sw_create_pipeline;
   s_sw_ops.texture_delete              = sw_texture_delete;
   s_sw_ops.texture_copy_rectangle      = sw_texture_copy_rectangle;
   s_sw_ops.texture_load                = sw_texture_load;
   s_sw_ops.staging_delete              = sw_staging_delete;
   s_sw_ops.staging_copy_from_texture   = sw_staging_copy_from_texture;
   s_sw_ops.staging_copy_to_texture     = sw_staging_copy_to_texture;
   s_sw_ops.staging_map                 = sw_staging_map;
   s_sw_ops.staging_flush               = sw_staging_flush;
   s_sw_ops.device_delete               = sw_device_delete;
   s_sw_ops.bounding_box_read           = sw_bounding_box_read;
   s_sw_ops.bounding_box_write          = sw_bounding_box_write;
   s_sw_ops.reset_query                 = sw_reset_query;
   s_sw_ops.get_query_result            = sw_get_query_result;
   g_gfx_ops                            = &s_sw_ops;
   g_video_backend_kind                 = VIDEO_BACKEND_SOFTWARE;
}

static void sw_fill_info(void)
{
   g_backend_info.api_type = API_TYPE_NOTHING;
   g_backend_info.MaxTextureSize = 16384;
   g_backend_info.bSupportsDualSourceBlend = true;
   g_backend_info.bSupportsEarlyZ = true;
   g_backend_info.bSupportsLogicOp = true;
   g_backend_info.bSupportsBBox = true;
   g_backend_info.bSupportsPartialMultisampleResolve = true;
   g_backend_info.AAModes = backend_aa_mode_bit(1);
}

static bool sw_init(float backbuffer_scale)
{
   struct gfx_device *gfx;
   struct gfx_perf_query *perf_query;
   (void)backbuffer_scale;

   sw_rasterizer_init();
   sw_gfx_install();
   gfx = gfx_device_new();
   perf_query = gfx_perf_query_new();
   return video_backend_init_shared(gfx, perf_query, bounding_box_new());
}

const struct video_backend g_software_backend = {
   VIDEO_BACKEND_SOFTWARE, "Software Renderer", sw_fill_info, sw_init,
   video_backend_shutdown_shared
};
