/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The null video backend: it renders nothing. Its objects are what the
 * backend interface asks for (VideoCommon/GfxBackend.h) and no more; a
 * staging texture keeps its texels in memory so reading one back is
 * reading zeros. */

#include <stdlib.h>
#include <string.h>

#include "VideoBackends/Null/NullGfx.h"
#include "VideoCommon/GfxFormat.h"

/* A staging texture and the memory its texels are mapped at */
struct null_staging_texture
{
   struct gfx_staging_texture base;
   uint8_t                   *texels;
};

static struct gfx_backend_ops s_null_ops;

static bool null_is_headless(const struct gfx_device *self)
{
   (void)self;
   return true;
}

static bool null_supports_utility_drawing(const struct gfx_device *self)
{
   (void)self;
   return false;
}

static struct gfx_texture *null_create_texture(struct gfx_device *self,
      const struct gfx_texture_config *config, const char *name, size_t name_len)
{
   struct gfx_texture *texture = (struct gfx_texture*)malloc(sizeof(*texture));
   (void)self;
   (void)name;
   (void)name_len;
   if (texture)
      texture->config = *config;
   return texture;
}

static void null_texture_delete(struct gfx_texture *texture)
{
   free(texture);
}

static struct gfx_staging_texture *null_create_staging_texture(struct gfx_device *self,
      uint32_t type, const struct gfx_texture_config *config)
{
   struct null_staging_texture *staging;
   size_t stride;
   (void)self;
   staging = (struct null_staging_texture*)calloc(1, sizeof(*staging));
   if (!staging)
      return NULL;
   staging->base.type       = type;
   staging->base.config     = *config;
   staging->base.texel_size = gfx_format_texel_size(config->format);
   stride                   = staging->base.texel_size * config->width;
   staging->texels          = (uint8_t*)calloc(config->height ? config->height : 1,
         stride ? stride : 1);
   if (!staging->texels)
   {
      free(staging);
      return NULL;
   }
   staging->base.map_pointer = (char*)staging->texels;
   staging->base.map_stride  = stride;
   return &staging->base;
}

static void null_staging_delete(struct gfx_staging_texture *staging)
{
   struct null_staging_texture *s = (struct null_staging_texture*)staging;
   free(s->texels);
   free(s);
}

static void null_staging_copy_from_texture(struct gfx_staging_texture *staging,
      const struct gfx_texture *src, const struct gfx_rect *src_rect, uint32_t src_layer,
      uint32_t src_level, const struct gfx_rect *dst_rect)
{
   (void)src;
   (void)src_rect;
   (void)src_layer;
   (void)src_level;
   (void)dst_rect;
   staging->needs_flush = true;
}

static void null_staging_copy_to_texture(struct gfx_staging_texture *staging,
      const struct gfx_rect *src_rect, struct gfx_texture *dst, const struct gfx_rect *dst_rect,
      uint32_t dst_layer, uint32_t dst_level)
{
   (void)src_rect;
   (void)dst;
   (void)dst_rect;
   (void)dst_layer;
   (void)dst_level;
   staging->needs_flush = true;
}

static bool null_staging_map(struct gfx_staging_texture *staging)
{
   (void)staging;
   return true;
}

static void null_staging_flush(struct gfx_staging_texture *staging)
{
   staging->needs_flush = false;
}

static struct gfx_framebuffer *null_create_framebuffer(struct gfx_device *self,
      struct gfx_texture *color, struct gfx_texture *depth)
{
   struct gfx_framebuffer *fb;
   const struct gfx_texture *either = color ? color : depth;
   (void)self;
   if (!gfx_framebuffer_validate(color, depth))
      return NULL;
   fb = (struct gfx_framebuffer*)malloc(sizeof(*fb));
   if (!fb)
      return NULL;
   fb->color_attachment = color;
   fb->depth_attachment = depth;
   fb->mv_attachment    = NULL;
   fb->color_format     = color ? color->config.format : GFX_TEXFMT_UNDEFINED;
   fb->depth_format     = depth ? depth->config.format : GFX_TEXFMT_UNDEFINED;
   fb->width            = either->config.width;
   fb->height           = either->config.height;
   fb->layers           = either->config.layers;
   fb->samples          = either->config.samples;
   return fb;
}

static void null_framebuffer_delete(struct gfx_framebuffer *framebuffer)
{
   free(framebuffer);
}

/* A shader of its stage, whatever it was made of */
static struct gfx_shader *null_shader(uint32_t stage)
{
   struct gfx_shader *shader = (struct gfx_shader*)malloc(sizeof(*shader));
   if (shader)
      shader->stage = stage;
   return shader;
}

static struct gfx_shader *null_create_shader_from_source(struct gfx_device *self,
      uint32_t stage, struct shader_code *source, const char *name, size_t name_len)
{
   (void)self;
   (void)source;
   (void)name;
   (void)name_len;
   return null_shader(stage);
}

static struct gfx_shader *null_create_shader_from_build(struct gfx_device *self, uint32_t stage,
      shader_build_fn fn, const void *arg, const char *name, size_t name_len)
{
   (void)self;
   (void)fn;
   (void)arg;
   (void)name;
   (void)name_len;
   return null_shader(stage);
}

static struct gfx_shader *null_create_shader_from_binary(struct gfx_device *self,
      uint32_t stage, const void *data, size_t length, const char *name, size_t name_len)
{
   (void)self;
   (void)data;
   (void)length;
   (void)name;
   (void)name_len;
   return null_shader(stage);
}

static void null_shader_delete(struct gfx_shader *shader)
{
   free(shader);
}

static struct gfx_pipeline *null_create_pipeline(struct gfx_device *self,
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

static void null_pipeline_delete(struct gfx_pipeline *pipeline)
{
   free(pipeline);
}

static struct gfx_vertex_format *null_create_vertex_format(struct gfx_device *self,
      const struct gfx_vertex_decl *decl)
{
   struct gfx_vertex_format *format = (struct gfx_vertex_format*)malloc(sizeof(*format));
   (void)self;
   if (format)
      format->decl = *decl;
   return format;
}

static void null_vertex_format_delete(struct gfx_vertex_format *format)
{
   free(format);
}

/* a batch is drawn as nothing, not by VideoCommon's own drawing */
static void null_draw_current_batch(struct gfx_vertex_manager *self, uint32_t base_index,
      uint32_t num_indices, uint32_t base_vertex)
{
   (void)self;
   (void)base_index;
   (void)num_indices;
   (void)base_vertex;
}

void null_gfx_install(void)
{
   s_null_ops                                = gfx_default_ops;
   s_null_ops.is_headless                    = null_is_headless;
   s_null_ops.supports_utility_drawing       = null_supports_utility_drawing;
   s_null_ops.create_texture                 = null_create_texture;
   s_null_ops.texture_delete                 = null_texture_delete;
   s_null_ops.create_staging_texture         = null_create_staging_texture;
   s_null_ops.staging_delete                 = null_staging_delete;
   s_null_ops.staging_copy_from_texture      = null_staging_copy_from_texture;
   s_null_ops.staging_copy_to_texture        = null_staging_copy_to_texture;
   s_null_ops.staging_map                    = null_staging_map;
   s_null_ops.staging_flush                  = null_staging_flush;
   s_null_ops.create_framebuffer             = null_create_framebuffer;
   s_null_ops.framebuffer_delete             = null_framebuffer_delete;
   s_null_ops.create_shader_from_source      = null_create_shader_from_source;
   s_null_ops.create_shader_from_build       = null_create_shader_from_build;
   s_null_ops.create_shader_from_binary      = null_create_shader_from_binary;
   s_null_ops.shader_delete                  = null_shader_delete;
   s_null_ops.create_pipeline                = null_create_pipeline;
   s_null_ops.pipeline_delete                = null_pipeline_delete;
   s_null_ops.create_vertex_format           = null_create_vertex_format;
   s_null_ops.vertex_format_delete           = null_vertex_format_delete;
   s_null_ops.draw_current_batch             = null_draw_current_batch;
   g_gfx_ops                                 = &s_null_ops;
}
