/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* What VideoCommon draws with: the device, its textures, framebuffers, shaders and pipelines,
 * and the performance queries. Each call goes to the backend in use (GfxBackend.h), but for what
 * is VideoCommon's own. Objects are made by it and deleted by it; NULL is let be by every
 * delete. */
#ifndef VIDEOCOMMON_GFX_H
#define VIDEOCOMMON_GFX_H

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>
#include <retro_miscellaneous.h>

#include "Common/CommonTypes.h"
#include "Common/HookableEvent.h"
#include "VideoCommon/GfxBackend.h"
#include "VideoCommon/GfxFormat.h"
#include "VideoCommon/GfxQuery.h"
#include "VideoCommon/GfxRect.h"
#include "VideoCommon/RenderState.h"

RETRO_BEGIN_DECLS

/* The viewport and scissor the game draws with, put back after utility drawing */
struct gfx_viewport_scissor
{
   struct gfx_rect scissor;
   float           x;
   float           y;
   float           width;
   float           height;
   float           near_depth;
   float           far_depth;
};

struct gfx_device
{
   /* what is bound, kept up to date by a backend that binds it itself too */
   struct gfx_framebuffer      *framebuffer;
   const struct gfx_pipeline   *pipeline;
   event_hook_t                 config_changed;
   struct gfx_viewport_scissor  viewport;
};

/* The one in use, NULL without */
extern struct gfx_device *g_gfx;
extern struct gfx_perf_query *g_perf_query;

/* The backend is told of each config change from here on; NULL when there is no memory */
struct gfx_device *gfx_device_new(void);
struct gfx_perf_query *gfx_perf_query_new(void);

static INLINE void gfx_device_delete(struct gfx_device *device)
{
   if (device)
      g_gfx_ops->device_delete(device);
}

static INLINE void gfx_perf_query_delete(struct gfx_perf_query *query)
{
   if (query)
      g_gfx_ops->perf_query_delete(query);
}

/* Binding and drawing */

static INLINE void gfx_set_pipeline(const struct gfx_pipeline *pipeline)
{
   g_gfx_ops->set_pipeline(g_gfx, pipeline);
}

/* The state the draws with the pipeline just set are in, where the backend sets some of it per
 * draw (BackendInfo::uDrawState*Bits): after gfx_set_pipeline, until the next one. */
static INLINE void gfx_set_draw_state(RasterizationState rasterization, DepthState depth,
      BlendingState blending)
{
   g_gfx_ops->set_draw_state(g_gfx, rasterization.hex, depth.hex, blending.hex);
}

static INLINE void gfx_set_texture(u32 index, const struct gfx_texture *texture)
{
   g_gfx_ops->set_texture(g_gfx, index, texture);
}

static INLINE void gfx_set_sampler_state(u32 index, SamplerState state)
{
   struct gfx_sampler_state words;
   words.tm0 = state.tm0.hex;
   words.tm1 = state.tm1.hex;
   g_gfx_ops->set_sampler_state(g_gfx, index, &words);
}

static INLINE void gfx_draw(u32 base_vertex, u32 num_vertices)
{
   g_gfx_ops->draw(g_gfx, base_vertex, num_vertices);
}

static INLINE void gfx_draw_indexed(u32 base_index, u32 num_indices, u32 base_vertex)
{
   g_gfx_ops->draw_indexed(g_gfx, base_index, num_indices, base_vertex);
}

static INLINE void gfx_set_viewport(float x, float y, float width, float height,
      float near_depth, float far_depth)
{
   g_gfx_ops->set_viewport(g_gfx, x, y, width, height, near_depth, far_depth);
}

static INLINE void gfx_set_scissor_rect(const struct gfx_rect *rect)
{
   g_gfx_ops->set_scissor_rect(g_gfx, rect);
}

/* Both cover rect, with the depth's whole range */
void gfx_set_viewport_and_scissor(struct gfx_rect rect);

static INLINE void gfx_set_compute_image_texture(u32 index, struct gfx_texture *texture,
      bool read, bool write)
{
   g_gfx_ops->set_compute_image_texture(g_gfx, index, texture, read, write);
}

static INLINE void gfx_unbind_texture(const struct gfx_texture *texture)
{
   g_gfx_ops->unbind_texture(g_gfx, texture);
}

static INLINE void gfx_set_framebuffer(struct gfx_framebuffer *framebuffer)
{
   g_gfx_ops->set_framebuffer(g_gfx, framebuffer);
}

static INLINE void gfx_set_and_discard_framebuffer(struct gfx_framebuffer *framebuffer)
{
   g_gfx_ops->set_and_discard_framebuffer(g_gfx, framebuffer);
}

/* color is RGBA, NULL for all zeros */
void gfx_set_and_clear_framebuffer(struct gfx_framebuffer *framebuffer, const float *color,
      float depth);

/* Clears part of the framebuffer bound; color is ARGB, z 24 bits */
static INLINE void gfx_clear_region(const struct gfx_rect *rect, bool color_enable,
      bool alpha_enable, bool z_enable, u32 color, u32 z)
{
   g_gfx_ops->clear_region(g_gfx, rect, color_enable, alpha_enable, z_enable, color, z);
}

static INLINE void gfx_dispatch_compute_shader(const struct gfx_shader *shader,
      u32 groupsize_x, u32 groupsize_y, u32 groupsize_z, u32 groups_x, u32 groups_y,
      u32 groups_z)
{
   g_gfx_ops->dispatch_compute_shader(g_gfx, shader, groupsize_x, groupsize_y, groupsize_z,
         groups_x, groups_y, groups_z);
}

/* Decodes a texture with shader into scratch (its compute image 0), and copies rect of it into
 * dst's level, ahead of the draws recorded so far, where the backend can: false where it cannot,
 * and the caller records it in order. The bindings it reads are set already. */
static INLINE bool gfx_decode_texture_ahead(const struct gfx_shader *shader, u32 groupsize_x,
      u32 groupsize_y, u32 groups_x, u32 groups_y, struct gfx_texture *scratch,
      struct gfx_texture *dst, const struct gfx_rect *rect, u32 dst_level)
{
   return g_gfx_ops->decode_texture_ahead(g_gfx, shader, groupsize_x, groupsize_y, groups_x,
         groups_y, scratch, dst, rect, dst_level);
}

/* What draws other than the game's goes between: the game's batch is drawn first, and its
 * framebuffer, viewport and scissor are back after */
static INLINE void gfx_begin_utility_drawing(void)
{
   g_gfx_ops->begin_utility_drawing(g_gfx);
}

static INLINE void gfx_end_utility_drawing(void)
{
   g_gfx_ops->end_utility_drawing(g_gfx);
}

/* Draws part of a texture over part of a framebuffer, stretched to fit */
static INLINE void gfx_scale_texture(struct gfx_framebuffer *dst, const struct gfx_rect *dst_rect,
      const struct gfx_texture *src, const struct gfx_rect *src_rect)
{
   g_gfx_ops->scale_texture(g_gfx, dst, dst_rect, src, src_rect);
}

/* rect, its origin at the top left, as a framebuffer of that height has it */
struct gfx_rect gfx_framebuffer_rect_native(const struct gfx_rect *rect, u32 height);

/* The frame */

/* The picture's framebuffer, cleared to black; false when there is none to draw to */
bool gfx_bind_backbuffer(void);

static INLINE void gfx_present_backbuffer(void)
{
   g_gfx_ops->present_backbuffer(g_gfx);
}

/* Presents the top-left width x height of a texture as the picture, in place of
 * gfx_bind_backbuffer, a draw and gfx_present_backbuffer; false when the backend cannot, and
 * nothing was done. */
static INLINE bool gfx_present_texture(const struct gfx_texture *texture, u32 width, u32 height)
{
   return g_gfx_ops->present_texture(g_gfx, texture, width, height);
}

/* Whether a texture given to gfx_present_texture may still be read by whoever shows the
 * pictures; kept alive by the caller until it is not. */
static INLINE bool gfx_is_texture_held(const struct gfx_texture *texture)
{
   return g_gfx_ops->is_texture_held(g_gfx, texture);
}

static INLINE void gfx_flush(void)
{
   g_gfx_ops->flush(g_gfx);
}

static INLINE void gfx_wait_for_gpu_idle(void)
{
   g_gfx_ops->wait_for_gpu_idle(g_gfx);
}

static INLINE void gfx_select_left_buffer(void)
{
   g_gfx_ops->select_left_buffer(g_gfx);
}

static INLINE void gfx_select_right_buffer(void)
{
   g_gfx_ops->select_right_buffer(g_gfx);
}

static INLINE void gfx_select_main_buffer(void)
{
   g_gfx_ops->select_main_buffer(g_gfx);
}

static INLINE void gfx_show_image(const struct gfx_texture *texture, const struct gfx_rect *rect)
{
   g_gfx_ops->show_image(g_gfx, texture, rect);
}

static INLINE struct gfx_surface_info gfx_get_surface_info(void)
{
   return g_gfx_ops->get_surface_info(g_gfx);
}

static INLINE bool gfx_is_headless(void)
{
   return g_gfx_ops->is_headless(g_gfx);
}

static INLINE bool gfx_supports_utility_drawing(void)
{
   return g_gfx_ops->supports_utility_drawing(g_gfx);
}

static INLINE bool gfx_compiles_shaders_on_its_own_threads(void)
{
   return g_gfx_ops->compiles_shaders_on_its_own_threads(g_gfx);
}

/* A texture's config, and what is worked out from it */

static INLINE struct gfx_texture_config gfx_texture_config_make(u32 width, u32 height,
      u32 levels, u32 layers, u32 samples, u32 format, u32 flags, u32 type)
{
   struct gfx_texture_config config;
   config.width   = width;
   config.height  = height;
   config.levels  = levels;
   config.layers  = layers;
   config.samples = samples;
   config.format  = format;
   config.flags   = flags;
   config.type    = (uint8_t)type;
   config.pad[0]  = 0;
   config.pad[1]  = 0;
   config.pad[2]  = 0;
   return config;
}

static INLINE bool gfx_texture_config_equal(const struct gfx_texture_config *a,
      const struct gfx_texture_config *b)
{
   return a->width == b->width && a->height == b->height && a->levels == b->levels
      && a->layers == b->layers && a->samples == b->samples && a->format == b->format
      && a->flags == b->flags && a->type == b->type;
}

/* The whole of a level */
static INLINE struct gfx_rect gfx_texture_config_rect(const struct gfx_texture_config *config,
      u32 level)
{
   return gfx_rect_make(0, 0, (int)MAX(config->width >> level, 1u),
         (int)MAX(config->height >> level, 1u));
}

/* Bytes a row of a level takes */
static INLINE u32 gfx_texture_config_stride(const struct gfx_texture_config *config, u32 level)
{
   return gfx_format_stride(config->format, MAX(config->width >> level, 1u));
}

/* Textures. name is for the graphics debuggers, NULL for none. */

struct gfx_texture *gfx_create_texture(const struct gfx_texture_config *config,
      const char *name);

static INLINE void gfx_texture_delete(struct gfx_texture *texture)
{
   if (texture)
      g_gfx_ops->texture_delete(texture);
}

static INLINE void gfx_texture_copy_rectangle(struct gfx_texture *dst,
      const struct gfx_texture *src, const struct gfx_rect *src_rect, u32 src_layer,
      u32 src_level, const struct gfx_rect *dst_rect, u32 dst_layer, u32 dst_level)
{
   g_gfx_ops->texture_copy_rectangle(dst, src, src_rect, src_layer, src_level, dst_rect,
         dst_layer, dst_level);
}

/* A multisampled texture's rect, averaged into this one */
static INLINE void gfx_texture_resolve(struct gfx_texture *dst, const struct gfx_texture *src,
      const struct gfx_rect *rect, u32 layer, u32 level)
{
   g_gfx_ops->texture_resolve(dst, src, rect, layer, level);
}

/* Fills a level from size bytes of texels, their rows row_length texels apart */
static INLINE void gfx_texture_load(struct gfx_texture *texture, u32 level, u32 width,
      u32 height, u32 row_length, const u8 *texels, size_t size, u32 layer)
{
   g_gfx_ops->texture_load(texture, level, width, height, row_length, texels, size, layer);
}

/* The memory such a load is read from, lent to be written in place, then committed; NULL where
 * the backend lends none, and gfx_texture_load is to be called instead */
static INLINE u8 *gfx_texture_lend_load(struct gfx_texture *texture, u32 level, u32 width,
      u32 height, u32 row_length, size_t size, u32 layer)
{
   return g_gfx_ops->texture_lend_load(texture, level, width, height, row_length, size, layer);
}

static INLINE void gfx_texture_commit_load(struct gfx_texture *texture)
{
   g_gfx_ops->texture_commit_load(texture);
}

/* It was drawn to, and is read from next */
static INLINE void gfx_texture_finished_rendering(struct gfx_texture *texture)
{
   g_gfx_ops->texture_finished_rendering(texture);
}

/* Writes a level to a PNG; not a compressed texture's, or one in floats */
bool gfx_texture_save(const struct gfx_texture *texture, const char *path, u32 level);

/* Staging textures: memory the CPU reads or writes and the GPU copies from or to. type is an
 * enum gfx_staging_type. */

static INLINE struct gfx_staging_texture *gfx_create_staging_texture(u32 type,
      const struct gfx_texture_config *config)
{
   return g_gfx_ops->create_staging_texture(g_gfx, type, config);
}

static INLINE void gfx_staging_delete(struct gfx_staging_texture *staging)
{
   if (staging)
      g_gfx_ops->staging_delete(staging);
}

static INLINE void gfx_staging_copy_from_texture(struct gfx_staging_texture *staging,
      const struct gfx_texture *src, const struct gfx_rect *src_rect, u32 src_layer,
      u32 src_level, const struct gfx_rect *dst_rect)
{
   g_gfx_ops->staging_copy_from_texture(staging, src, src_rect, src_layer, src_level, dst_rect);
}

static INLINE void gfx_staging_copy_to_texture(struct gfx_staging_texture *staging,
      const struct gfx_rect *src_rect, struct gfx_texture *dst, const struct gfx_rect *dst_rect,
      u32 dst_layer, u32 dst_level)
{
   g_gfx_ops->staging_copy_to_texture(staging, src_rect, dst, dst_rect, dst_layer, dst_level);
}

/* Until it is unmapped, map_pointer and map_stride are where its texels are */
static INLINE bool gfx_staging_map(struct gfx_staging_texture *staging)
{
   return g_gfx_ops->staging_map(staging);
}

static INLINE void gfx_staging_unmap(struct gfx_staging_texture *staging)
{
   g_gfx_ops->staging_unmap(staging);
}

/* Waits until the copies are done */
static INLINE void gfx_staging_flush(struct gfx_staging_texture *staging)
{
   g_gfx_ops->staging_flush(staging);
}

/* Maps it with its copies done, where it is not already */
bool gfx_staging_prepare(struct gfx_staging_texture *staging);
/* Copy texels out or in, mapping it for that */
void gfx_staging_read_texels(struct gfx_staging_texture *staging, const struct gfx_rect *rect,
      void *out, u32 out_stride);
void gfx_staging_read_texel(struct gfx_staging_texture *staging, u32 x, u32 y, void *out);
void gfx_staging_write_texel(struct gfx_staging_texture *staging, u32 x, u32 y, const void *in);
/* Whether the GPU is done with what it was last copied by, without waiting */
bool gfx_staging_transfer_done(const struct gfx_staging_texture *staging);

/* Framebuffers: drawn to instead of the attachments, which outlive it */

static INLINE struct gfx_framebuffer *gfx_create_framebuffer(struct gfx_texture *color,
      struct gfx_texture *depth)
{
   return g_gfx_ops->create_framebuffer(g_gfx, color, depth);
}

/* With motion vectors beside the colour; NULL where the backend draws none */
static INLINE struct gfx_framebuffer *gfx_create_framebuffer_mv(struct gfx_texture *color,
      struct gfx_texture *depth, struct gfx_texture *motion_vectors)
{
   if (!g_gfx_ops->create_framebuffer_mv)
      return NULL;
   return g_gfx_ops->create_framebuffer_mv(g_gfx, color, depth, motion_vectors);
}

static INLINE void gfx_framebuffer_delete(struct gfx_framebuffer *framebuffer)
{
   if (framebuffer)
      g_gfx_ops->framebuffer_delete(framebuffer);
}

static INLINE struct gfx_rect gfx_framebuffer_rect(const struct gfx_framebuffer *framebuffer)
{
   return gfx_rect_make(0, 0, (int)framebuffer->width, (int)framebuffer->height);
}

/* Shaders, stage an enum gfx_shader_stage, and pipelines. A name as a texture's. */

struct gfx_shader *gfx_create_shader_from_source(u32 stage, struct shader_text *source,
      const char *name);
/* A stage fn builds by calls, compiled for the backend; arg is fn's. */
struct gfx_shader *gfx_create_shader_from_build(u32 stage, shader_build_fn fn, const void *arg,
      const char *name);
/* From what gfx_shader_get_binary returned, of the same backend and driver */
struct gfx_shader *gfx_create_shader_from_binary(u32 stage, const void *data, size_t length,
      const char *name);

static INLINE void gfx_shader_delete(struct gfx_shader *shader)
{
   if (shader)
      g_gfx_ops->shader_delete(shader);
}

/* Lent for as long as the shader lives; NULL where the backend has none */
static INLINE const u8 *gfx_shader_get_binary(const struct gfx_shader *shader, size_t *size)
{
   return g_gfx_ops->shader_get_binary(shader, size);
}

/* cache_data as gfx_pipeline_write_cache_data gave it, NULL for none */
struct gfx_pipeline *gfx_create_pipeline(const struct gfx_pipeline_config *config,
      const void *cache_data, size_t cache_data_length);

static INLINE void gfx_pipeline_delete(struct gfx_pipeline *pipeline)
{
   if (pipeline)
      g_gfx_ops->pipeline_delete(pipeline);
}

static INLINE size_t gfx_pipeline_write_cache_data(const struct gfx_pipeline *pipeline,
      gfx_cache_reserve_fn reserve, void *ctx)
{
   return g_gfx_ops->pipeline_write_cache_data(pipeline, reserve, ctx);
}

/* Whether it can be drawn with, and whether it is still to be: neither once it failed */
static INLINE bool gfx_pipeline_is_ready(const struct gfx_pipeline *pipeline)
{
   return g_gfx_ops->pipeline_is_ready(pipeline);
}

static INLINE bool gfx_pipeline_is_building(const struct gfx_pipeline *pipeline)
{
   return g_gfx_ops->pipeline_is_building(pipeline);
}

/* What vertices are laid out as */

static INLINE struct gfx_vertex_format *gfx_create_vertex_format(
      const struct gfx_vertex_decl *decl)
{
   return g_gfx_ops->create_vertex_format(g_gfx, decl);
}

static INLINE void gfx_vertex_format_delete(struct gfx_vertex_format *format)
{
   if (format)
      g_gfx_ops->vertex_format_delete(format);
}

/* The performance queries: a group's (enum gfx_query_group) are counted from enable to disable,
 * and read as a type (enum gfx_query_type) of the pixel engine's */

static INLINE void gfx_enable_query(u32 group)
{
   g_gfx_ops->enable_query(g_perf_query, group);
}

static INLINE void gfx_disable_query(u32 group)
{
   g_gfx_ops->disable_query(g_perf_query, group);
}

static INLINE void gfx_reset_query(void)
{
   g_gfx_ops->reset_query(g_perf_query);
}

static INLINE u32 gfx_get_query_result(u32 type)
{
   return g_gfx_ops->get_query_result(g_perf_query, type);
}

static INLINE void gfx_flush_query_results(void)
{
   g_gfx_ops->flush_results(g_perf_query);
}

static INLINE bool gfx_is_query_flushed(void)
{
   return g_gfx_ops->is_flushed(g_perf_query);
}

RETRO_END_DECLS

#endif
