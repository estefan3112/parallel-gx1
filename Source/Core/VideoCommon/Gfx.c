/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/Gfx.h"

#include <stdlib.h>
#include <string.h>

#include "Common/Image.h"
#include "Core/SystemC.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/GeometryShaderManager.h"
#include "VideoCommon/PixelShaderManager.h"
#include "VideoCommon/ShaderCache.h"
#include "VideoCommon/ShaderGenCommon.h"
#include "VideoCommon/StutterStats.h"
#include "VideoCommon/VertexShaderManager.h"
#include "VideoCommon/VideoBackendKind.h"
#include "VideoCommon/VertexManager.h"
#include "VideoCommon/VideoC.h"
#include "VideoCommon/VideoConfigC.h"
#include "VideoCommon/VideoEvents.h"

struct gfx_device *g_gfx = NULL;
struct gfx_perf_query *g_perf_query = NULL;

struct gfx_framebuffer **gfx_device_framebuffer(struct gfx_device *self)
{
   return &self->framebuffer;
}

const struct gfx_pipeline **gfx_device_pipeline(struct gfx_device *self)
{
   return &self->pipeline;
}

static void efb_size(uint32_t *width, uint32_t *height)
{
   *width = fbm_width();
   *height = fbm_height();
}

void gfx_links_fill(struct gfx_links *out)
{
   core_system_t *system = core_system_instance();
   struct pixel_shader_manager *pixel = core_system_pixel_shader_manager(system);
   struct vertex_shader_manager *vertex = core_system_vertex_shader_manager(system);
   struct geometry_shader_manager *geometry = core_system_geometry_shader_manager(system);
   const SamplerState point = sampler_state_point();

   out->pixel.data = &pixel->constants;
   out->pixel.dirty = &pixel->dirty;
   out->pixel.size = sizeof(pixel->constants);
   out->vertex.data = &vertex->constants;
   out->vertex.dirty = &vertex->dirty;
   out->vertex.size = sizeof(vertex->constants);
   out->geometry.data = &geometry->constants;
   out->geometry.dirty = &geometry->dirty;
   out->geometry.size = sizeof(geometry->constants);
   out->point_sampler.tm0 = point.tm0.hex;
   out->point_sampler.tm1 = point.tm1.hex;
   out->max_vertex_bytes = VERTEX_MANAGER_MAX_VERTEX_BYTES;
   out->max_indices = VERTEX_MANAGER_MAX_INDICES;
   out->motion_block_bytes = MV_BLOCK_ROWS * 16;
   out->efb_size = efb_size;
   out->current_vertex_format = vertex_loader_current_format;
}

static void on_config_changed(void *user, void *bits)
{
   g_gfx_ops->on_config_changed((struct gfx_device *)user, *(const u32 *)bits);
}

struct gfx_device *gfx_device_new(void)
{
   struct gfx_device *device = (struct gfx_device *)calloc(1, sizeof(*device));
   if (device)
      event_hook_register(&device->config_changed, &video_events_get()->config_changed_event,
            on_config_changed, device);
   return device;
}

struct gfx_perf_query *gfx_perf_query_new(void)
{
   return (struct gfx_perf_query *)calloc(1, sizeof(struct gfx_perf_query));
}

void gfx_set_viewport_and_scissor(struct gfx_rect rect)
{
   gfx_set_viewport((float)rect.left, (float)rect.top, (float)gfx_rect_width(&rect),
         (float)gfx_rect_height(&rect), 0.0f, 1.0f);
   gfx_set_scissor_rect(&rect);
}

void gfx_set_and_clear_framebuffer(
      struct gfx_framebuffer *framebuffer, const float *color, float depth)
{
   static const float zeros[4] = {0.0f, 0.0f, 0.0f, 0.0f};
   g_gfx_ops->set_and_clear_framebuffer(g_gfx, framebuffer, color ? color : zeros, depth);
}

struct gfx_rect gfx_framebuffer_rect_native(const struct gfx_rect *rect, u32 height)
{
   struct gfx_rect out = *rect;
   if (g_backend_info.bUsesLowerLeftOrigin)
   {
      out.top = (int)height - rect->bottom;
      out.bottom = (int)height - rect->top;
   }
   return out;
}

bool gfx_bind_backbuffer(void)
{
   static const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
   return g_gfx_ops->bind_backbuffer(g_gfx, black);
}

static size_t name_length(const char *name)
{
   return name ? strlen(name) : 0;
}

struct gfx_texture *gfx_create_texture(const struct gfx_texture_config *config, const char *name)
{
   return g_gfx_ops->create_texture(g_gfx, config, name ? name : "", name_length(name));
}

struct gfx_shader *gfx_create_shader_from_source(
      u32 stage, struct shader_text *source, const char *name)
{
   struct gfx_shader *shader;
   STUTTER_MARK(t);
   shader = g_gfx_ops->create_shader_from_source(
         g_gfx, stage, source, name ? name : "", name_length(name));
   STUTTER_SINCE(STUTTER_SHADER_CREATE, t);
   return shader;
}

struct gfx_shader *gfx_create_shader_from_build(
      u32 stage, shader_build_fn fn, const void *arg, const char *name)
{
   struct gfx_shader *shader;
   STUTTER_MARK(t);
   shader = g_gfx_ops->create_shader_from_build(
         g_gfx, stage, fn, arg, name ? name : "", name_length(name));
   STUTTER_SINCE(STUTTER_SHADER_CREATE, t);
   return shader;
}

struct gfx_shader *gfx_create_shader_from_binary(
      u32 stage, const void *data, size_t length, const char *name)
{
   return g_gfx_ops->create_shader_from_binary(
         g_gfx, stage, data, length, name ? name : "", name_length(name));
}

struct gfx_pipeline *gfx_create_pipeline(
      const struct gfx_pipeline_config *config, const void *cache_data, size_t cache_data_length)
{
   struct gfx_pipeline *pipeline;
   STUTTER_MARK(t);
   pipeline = g_gfx_ops->create_pipeline(g_gfx, config, cache_data, cache_data_length);
   STUTTER_SINCE(STUTTER_PIPELINE_CREATE, t);
   return pipeline;
}

bool gfx_texture_save(const struct gfx_texture *texture, const char *path, u32 level)
{
   const struct gfx_rect rect = gfx_texture_config_rect(&texture->config, level);
   const struct gfx_texture_config config = gfx_texture_config_make(
         (u32)rect.right, (u32)rect.bottom, 1, 1, 1, GFX_TEXFMT_RGBA8, 0, GFX_TEXTYPE_2D_ARRAY);
   struct gfx_staging_texture *staging;
   bool saved = false;

   /* A compressed texture would have to be drawn to an RGBA8 one first, and floats cannot be
    * copied to it */
   if (gfx_format_is_compressed(texture->config.format)
         || texture->config.format == GFX_TEXFMT_RGBA16F || level >= texture->config.levels)
      return false;

   /* A staging texture made for the one download: this is not a path taken often */
   staging = gfx_create_staging_texture(GFX_STAGING_READBACK, &config);
   if (!staging)
      return false;

   gfx_staging_copy_from_texture(staging, texture, &rect, 0, level, &rect);
   gfx_staging_flush(staging);
   if (gfx_staging_map(staging))
      saved = common_save_png(path, (const uint8_t *)staging->map_pointer, config.width,
            config.height, (uint32_t)staging->map_stride);
   gfx_staging_delete(staging);
   return saved;
}

bool gfx_staging_prepare(struct gfx_staging_texture *staging)
{
   if (staging->needs_flush)
   {
      if (staging->map_pointer)
         gfx_staging_unmap(staging);
      gfx_staging_flush(staging);
   }
   return staging->map_pointer || gfx_staging_map(staging);
}

/* A mapped texel */
static char *staging_texel(const struct gfx_staging_texture *staging, u32 x, u32 y)
{
   return staging->map_pointer + y * staging->map_stride + x * staging->texel_size;
}

/* A texel is 4 bytes in every format read here: one move, not a call */
static void copy_texel(void *dst, const void *src, size_t size)
{
   if (size == 4)
      memcpy(dst, src, 4);
   else
      memcpy(dst, src, size);
}

void gfx_staging_read_texels(
      struct gfx_staging_texture *staging, const struct gfx_rect *rect, void *out, u32 out_stride)
{
   const int height = gfx_rect_height(rect);
   const size_t row = MIN(gfx_rect_width(rect) * staging->texel_size, staging->map_stride);
   const char *src;
   char *dst = (char *)out;
   int y;

   if (!gfx_staging_prepare(staging))
      return;

   src = staging_texel(staging, (u32)rect->left, (u32)rect->top);

   /* Optimal path: same dimensions, same stride. */
   if (rect->left == 0 && (u32)rect->right == staging->config.width
         && staging->map_stride == out_stride)
   {
      memcpy(dst, src, staging->map_stride * height);
      return;
   }

   for (y = 0; y < height; y++)
   {
      memcpy(dst, src, row);
      src += staging->map_stride;
      dst += out_stride;
   }
}

void gfx_staging_read_texel(struct gfx_staging_texture *staging, u32 x, u32 y, void *out)
{
   if (gfx_staging_prepare(staging) && x < staging->config.width && y < staging->config.height)
      copy_texel(out, staging_texel(staging, x, y), staging->texel_size);
}

void gfx_staging_write_texel(struct gfx_staging_texture *staging, u32 x, u32 y, const void *in)
{
   if (gfx_staging_prepare(staging) && x < staging->config.width && y < staging->config.height)
      copy_texel(staging_texel(staging, x, y), in, staging->texel_size);
}

#ifdef HAVE_DEKO3D
bool deko_transfer_done(uint64_t fence);
#endif
#ifdef HAS_VULKAN
bool vulkan_is_fence_done(uint64_t fence);
#endif
#ifdef _WIN32
bool dx12_fence_value_done(uint64_t value);
#endif
#ifdef HAS_OPENGL
bool ogl_sync_done(void *sync);
#endif

bool gfx_staging_transfer_done(const struct gfx_staging_texture *staging)
{
   switch (g_video_backend_kind)
   {
#ifdef HAVE_DEKO3D
      case VIDEO_BACKEND_DEKO3D:
         return deko_transfer_done(staging->transfer_fence);
#endif
#ifdef HAS_VULKAN
      case VIDEO_BACKEND_VULKAN:
         return vulkan_is_fence_done(staging->transfer_fence);
#endif
#ifdef _WIN32
      /* only Direct3D 12's upload memory stays mapped */
      case VIDEO_BACKEND_D3D12:
         return dx12_fence_value_done(staging->transfer_fence);
#endif
#ifdef HAS_OPENGL
      case VIDEO_BACKEND_OGL:
         return ogl_sync_done(staging->transfer_sync);
#endif
      default:
         return true;
   }
}

/* The backend interface's defaults: what a backend that does not do something itself gets
 * (GfxBackend.h) */

static void gfx_default_set_pipeline(struct gfx_device *self, const struct gfx_pipeline *pipeline)
{
   (void)self;
   (void)pipeline;
}

static void gfx_default_set_draw_state(
      struct gfx_device *self, uint32_t rasterization, uint32_t depth, uint32_t blending)
{
   (void)self;
   (void)rasterization;
   (void)depth;
   (void)blending;
}

static void gfx_default_set_texture(
      struct gfx_device *self, uint32_t index, const struct gfx_texture *texture)
{
   (void)self;
   (void)index;
   (void)texture;
}

static void gfx_default_set_sampler_state(
      struct gfx_device *self, uint32_t index, const struct gfx_sampler_state *state)
{
   (void)self;
   (void)index;
   (void)state;
}

static void gfx_default_upload_uniforms(struct gfx_vertex_manager *self)
{
   (void)self;
}

static void gfx_default_commit_buffer(struct gfx_vertex_manager *self, uint32_t num_vertices,
      uint32_t vertex_stride, uint32_t num_indices, uint32_t *out_base_vertex,
      uint32_t *out_base_index)
{
   (void)self;
   (void)num_vertices;
   (void)vertex_stride;
   (void)num_indices;
   *out_base_vertex = 0;
   *out_base_index = 0;
}

static void gfx_default_draw_indexed(
      struct gfx_device *self, uint32_t base_index, uint32_t num_indices, uint32_t base_vertex)
{
   (void)self;
   (void)base_index;
   (void)num_indices;
   (void)base_vertex;
}

static void gfx_default_draw(struct gfx_device *self, uint32_t base_vertex, uint32_t num_vertices)
{
   (void)self;
   (void)base_vertex;
   (void)num_vertices;
}

static void gfx_default_enable_query(struct gfx_perf_query *self, uint32_t group)
{
   (void)self;
   (void)group;
}

static void gfx_default_disable_query(struct gfx_perf_query *self, uint32_t group)
{
   (void)self;
   (void)group;
}

static void gfx_default_set_viewport(struct gfx_device *self, float x, float y, float width,
      float height, float near_depth, float far_depth)
{
   (void)self;
   (void)x;
   (void)y;
   (void)width;
   (void)height;
   (void)near_depth;
   (void)far_depth;
}

static void gfx_default_set_scissor_rect(struct gfx_device *self, const struct gfx_rect *rect)
{
   (void)self;
   (void)rect;
}

static void gfx_default_set_compute_image_texture(
      struct gfx_device *self, uint32_t index, struct gfx_texture *texture, bool read, bool write)
{
   (void)self;
   (void)index;
   (void)texture;
   (void)read;
   (void)write;
}

static void gfx_default_unbind_texture(struct gfx_device *self, const struct gfx_texture *texture)
{
   (void)self;
   (void)texture;
}

static void gfx_default_set_framebuffer(
      struct gfx_device *self, struct gfx_framebuffer *framebuffer)
{
   self->framebuffer = framebuffer;
}

static void gfx_default_set_and_discard_framebuffer(
      struct gfx_device *self, struct gfx_framebuffer *framebuffer)
{
   self->framebuffer = framebuffer;
}

static void gfx_default_set_and_clear_framebuffer(
      struct gfx_device *self, struct gfx_framebuffer *framebuffer, const float *color, float depth)
{
   (void)color;
   (void)depth;
   self->framebuffer = framebuffer;
}

static void gfx_default_clear_region(struct gfx_device *self, const struct gfx_rect *rect,
      bool color_enable, bool alpha_enable, bool z_enable, uint32_t color, uint32_t z)
{
   /* A generic fallback for what backends don't clear themselves: a quad drawn */
   float uniforms[8] = {0.0f};
   (void)self;

   gfx_begin_utility_drawing();

   uniforms[0] = (float)((color >> 16) & 0xff) / 255.0f;
   uniforms[1] = (float)((color >> 8) & 0xff) / 255.0f;
   uniforms[2] = (float)(color & 0xff) / 255.0f;
   uniforms[3] = (float)((color >> 24) & 0xff) / 255.0f;
   uniforms[4] = (float)(z & 0xffffff) / 16777216.0f;
   if (!g_backend_info.bSupportsReversedDepthRange)
      uniforms[4] = 1.0f - uniforms[4];
   vertex_manager_upload_utility_uniforms(uniforms, sizeof(uniforms));

   gfx_set_pipeline(fbm_clear_pipeline(color_enable, alpha_enable, z_enable));
   gfx_set_viewport_and_scissor(*rect);
   gfx_draw(0, 3);
   gfx_end_utility_drawing();
}

static void gfx_default_dispatch_compute_shader(struct gfx_device *self,
      const struct gfx_shader *shader, uint32_t groupsize_x, uint32_t groupsize_y,
      uint32_t groupsize_z, uint32_t groups_x, uint32_t groups_y, uint32_t groups_z)
{
   (void)self;
   (void)shader;
   (void)groupsize_x;
   (void)groupsize_y;
   (void)groupsize_z;
   (void)groups_x;
   (void)groups_y;
   (void)groups_z;
}

static bool gfx_default_decode_texture_ahead(struct gfx_device *self,
      const struct gfx_shader *shader, uint32_t groupsize_x, uint32_t groupsize_y,
      uint32_t groups_x, uint32_t groups_y, struct gfx_texture *scratch, struct gfx_texture *dst,
      const struct gfx_rect *rect, uint32_t dst_level)
{
   (void)self;
   (void)shader;
   (void)groupsize_x;
   (void)groupsize_y;
   (void)groups_x;
   (void)groups_y;
   (void)scratch;
   (void)dst;
   (void)rect;
   (void)dst_level;
   return false;
}

static void gfx_default_begin_utility_drawing(struct gfx_device *self)
{
   (void)self;
   vertex_manager_flush();
}

static void gfx_default_end_utility_drawing(struct gfx_device *self)
{
   /* Reset framebuffer. Pipeline will be reset at next draw. */
   const struct gfx_viewport_scissor *vp = &self->viewport;
   fbm_bind();
   /* Reset our viewport and scissor to the last stored value */
   gfx_set_viewport(vp->x, vp->y, vp->width, vp->height, vp->near_depth, vp->far_depth);
   gfx_set_scissor_rect(&vp->scissor);
}

static void gfx_default_upload_utility_uniforms(
      struct gfx_vertex_manager *self, const void *uniforms, uint32_t uniforms_size)
{
   (void)self;
   (void)uniforms;
   (void)uniforms_size;
}

static bool gfx_default_upload_texel_buffer(struct gfx_vertex_manager *self, const void *data,
      uint32_t data_size, uint32_t format, uint32_t *out_offset)
{
   (void)self;
   (void)data;
   (void)data_size;
   (void)format;
   (void)out_offset;
   return false;
}

static bool gfx_default_upload_texel_buffer_palette(struct gfx_vertex_manager *self,
      const void *data, uint32_t data_size, uint32_t format, uint32_t *out_offset,
      const void *palette_data, uint32_t palette_size, uint32_t palette_format,
      uint32_t *out_palette_offset)
{
   (void)self;
   (void)data;
   (void)data_size;
   (void)format;
   (void)out_offset;
   (void)palette_data;
   (void)palette_size;
   (void)palette_format;
   (void)out_palette_offset;
   return false;
}

static void gfx_default_scale_texture(struct gfx_device *self,
      struct gfx_framebuffer *dst_framebuffer, const struct gfx_rect *dst_rect,
      const struct gfx_texture *src_texture, const struct gfx_rect *src_rect)
{
   /* The shader needs to know the source rectangle. */
   const struct gfx_rect src = gfx_framebuffer_rect_native(src_rect, src_texture->config.height);
   const float rcp_width = 1.0f / src_texture->config.width;
   const float rcp_height = 1.0f / src_texture->config.height;
   float uniforms[4];
   (void)self;

   gfx_begin_utility_drawing();

   uniforms[0] = src.left * rcp_width;
   uniforms[1] = src.top * rcp_height;
   uniforms[2] = gfx_rect_width(&src) * rcp_width;
   uniforms[3] = gfx_rect_height(&src) * rcp_height;
   vertex_manager_upload_utility_uniforms(uniforms, sizeof(uniforms));

   /* Discard if we're overwriting the whole thing. */
   if ((u32)gfx_rect_width(dst_rect) == dst_framebuffer->width
         && (u32)gfx_rect_height(dst_rect) == dst_framebuffer->height)
      gfx_set_and_discard_framebuffer(dst_framebuffer);
   else
      gfx_set_framebuffer(dst_framebuffer);

   gfx_set_viewport_and_scissor(gfx_framebuffer_rect_native(dst_rect, dst_framebuffer->height));
   gfx_set_pipeline(shader_cache_copy_rgba8_pipeline(dst_framebuffer->layers > 1));
   gfx_set_texture(0, src_texture);
   gfx_set_sampler_state(0, sampler_state_linear());
   gfx_draw(0, 3);
   gfx_end_utility_drawing();
   if (dst_framebuffer->color_attachment)
      gfx_texture_finished_rendering(dst_framebuffer->color_attachment);
}

static bool gfx_default_bind_backbuffer(struct gfx_device *self, const float *clear_color)
{
   (void)self;
   (void)clear_color;
   return true;
}

static void gfx_default_present_backbuffer(struct gfx_device *self)
{
   (void)self;
}

static bool gfx_default_present_texture(
      struct gfx_device *self, const struct gfx_texture *texture, uint32_t width, uint32_t height)
{
   (void)self;
   (void)texture;
   (void)width;
   (void)height;
   return false;
}

static bool gfx_default_is_texture_held(struct gfx_device *self, const struct gfx_texture *texture)
{
   (void)self;
   (void)texture;
   return false;
}

static void gfx_default_flush(struct gfx_device *self)
{
   (void)self;
}

static void gfx_default_wait_for_gpu_idle(struct gfx_device *self)
{
   (void)self;
}

static void gfx_default_select_left_buffer(struct gfx_device *self)
{
   (void)self;
}

static void gfx_default_select_right_buffer(struct gfx_device *self)
{
   (void)self;
}

static void gfx_default_select_main_buffer(struct gfx_device *self)
{
   (void)self;
}

static void gfx_default_show_image(struct gfx_device *self,
      const struct gfx_texture *source_texture, const struct gfx_rect *source_rect)
{
   (void)self;
   (void)source_texture;
   (void)source_rect;
}

static struct gfx_surface_info gfx_default_get_surface_info(const struct gfx_device *self)
{
   struct gfx_surface_info info;
   (void)self;
   info.width = 0;
   info.height = 0;
   info.scale = 0.0f;
   info.format = GFX_TEXFMT_RGBA8;
   return info;
}

static void gfx_default_on_config_changed(struct gfx_device *self, uint32_t changed_bits)
{
   (void)self;
   /* If there's any shader changes, wait for the GPU to finish before destroying anything. */
   if (changed_bits & (CONFIG_CHANGE_BIT_HOST_CONFIG | CONFIG_CHANGE_BIT_MULTISAMPLES))
   {
      gfx_wait_for_gpu_idle();
      gfx_set_pipeline(NULL);
   }
}

static bool gfx_default_is_headless(const struct gfx_device *self)
{
   (void)self;
   return true;
}

static bool gfx_default_supports_utility_drawing(const struct gfx_device *self)
{
   (void)self;
   return true;
}

static bool gfx_default_compiles_shaders_on_its_own_threads(const struct gfx_device *self)
{
   (void)self;
   return false;
}

static struct gfx_texture *gfx_default_create_texture(struct gfx_device *self,
      const struct gfx_texture_config *config, const char *name, size_t name_len)
{
   (void)self;
   (void)config;
   (void)name;
   (void)name_len;
   return NULL;
}

static struct gfx_staging_texture *gfx_default_create_staging_texture(
      struct gfx_device *self, uint32_t type, const struct gfx_texture_config *config)
{
   (void)self;
   (void)type;
   (void)config;
   return NULL;
}

static struct gfx_framebuffer *gfx_default_create_framebuffer(struct gfx_device *self,
      struct gfx_texture *color_attachment, struct gfx_texture *depth_attachment)
{
   (void)self;
   (void)color_attachment;
   (void)depth_attachment;
   return NULL;
}

static struct gfx_shader *gfx_default_create_shader_from_source(struct gfx_device *self,
      uint32_t stage, struct shader_text *source, const char *name, size_t name_len)
{
   (void)self;
   (void)stage;
   (void)source;
   (void)name;
   (void)name_len;
   return NULL;
}

static struct gfx_shader *gfx_default_create_shader_from_build(struct gfx_device *self,
      uint32_t stage, shader_build_fn fn, const void *arg, const char *name, size_t name_len)
{
   (void)self;
   (void)stage;
   (void)fn;
   (void)arg;
   (void)name;
   (void)name_len;
   return NULL;
}

static struct gfx_shader *gfx_default_create_shader_from_binary(struct gfx_device *self,
      uint32_t stage, const void *data, size_t length, const char *name, size_t name_len)
{
   (void)self;
   (void)stage;
   (void)data;
   (void)length;
   (void)name;
   (void)name_len;
   return NULL;
}

static struct gfx_vertex_format *gfx_default_create_vertex_format(
      struct gfx_device *self, const struct gfx_vertex_decl *decl)
{
   (void)self;
   (void)decl;
   return NULL;
}

static struct gfx_pipeline *gfx_default_create_pipeline(struct gfx_device *self,
      const struct gfx_pipeline_config *config, const void *cache_data, size_t cache_data_length)
{
   (void)self;
   (void)config;
   (void)cache_data;
   (void)cache_data_length;
   return NULL;
}

static void gfx_default_texture_delete(struct gfx_texture *texture)
{
   free(texture);
}

static void gfx_default_texture_copy_rectangle(struct gfx_texture *texture,
      const struct gfx_texture *src, const struct gfx_rect *src_rect, uint32_t src_layer,
      uint32_t src_level, const struct gfx_rect *dst_rect, uint32_t dst_layer, uint32_t dst_level)
{
   (void)texture;
   (void)src;
   (void)src_rect;
   (void)src_layer;
   (void)src_level;
   (void)dst_rect;
   (void)dst_layer;
   (void)dst_level;
}

static void gfx_default_texture_resolve(struct gfx_texture *texture, const struct gfx_texture *src,
      const struct gfx_rect *rect, uint32_t layer, uint32_t level)
{
   (void)texture;
   (void)src;
   (void)rect;
   (void)layer;
   (void)level;
}

static void gfx_default_texture_load(struct gfx_texture *texture, uint32_t level, uint32_t width,
      uint32_t height, uint32_t row_length, const uint8_t *buffer, size_t buffer_size,
      uint32_t layer)
{
   (void)texture;
   (void)level;
   (void)width;
   (void)height;
   (void)row_length;
   (void)buffer;
   (void)buffer_size;
   (void)layer;
}

static uint8_t *gfx_default_texture_lend_load(struct gfx_texture *texture, uint32_t level,
      uint32_t width, uint32_t height, uint32_t row_length, size_t size, uint32_t layer)
{
   (void)texture;
   (void)level;
   (void)width;
   (void)height;
   (void)row_length;
   (void)size;
   (void)layer;
   return NULL;
}

static void gfx_default_texture_commit_load(struct gfx_texture *texture)
{
   (void)texture;
}

static void gfx_default_texture_finished_rendering(struct gfx_texture *texture)
{
   (void)texture;
}

static void gfx_default_staging_delete(struct gfx_staging_texture *staging)
{
   free(staging);
}

static void gfx_default_staging_copy_from_texture(struct gfx_staging_texture *staging,
      const struct gfx_texture *src, const struct gfx_rect *src_rect, uint32_t src_layer,
      uint32_t src_level, const struct gfx_rect *dst_rect)
{
   (void)staging;
   (void)src;
   (void)src_rect;
   (void)src_layer;
   (void)src_level;
   (void)dst_rect;
}

static void gfx_default_staging_copy_to_texture(struct gfx_staging_texture *staging,
      const struct gfx_rect *src_rect, struct gfx_texture *dst, const struct gfx_rect *dst_rect,
      uint32_t dst_layer, uint32_t dst_level)
{
   (void)staging;
   (void)src_rect;
   (void)dst;
   (void)dst_rect;
   (void)dst_layer;
   (void)dst_level;
}

static bool gfx_default_staging_map(struct gfx_staging_texture *staging)
{
   (void)staging;
   return false;
}

static void gfx_default_staging_unmap(struct gfx_staging_texture *staging)
{
   (void)staging;
}

static void gfx_default_staging_flush(struct gfx_staging_texture *staging)
{
   (void)staging;
}

static void gfx_default_framebuffer_delete(struct gfx_framebuffer *framebuffer)
{
   free(framebuffer);
}

static void gfx_default_shader_delete(struct gfx_shader *shader)
{
   free(shader);
}

static const uint8_t *gfx_default_shader_get_binary(const struct gfx_shader *shader, size_t *size)
{
   (void)shader;
   *size = 0;
   return NULL;
}

static void gfx_default_pipeline_delete(struct gfx_pipeline *pipeline)
{
   free(pipeline);
}

static size_t gfx_default_pipeline_write_cache_data(
      const struct gfx_pipeline *pipeline, gfx_cache_reserve_fn reserve, void *ctx)
{
   (void)pipeline;
   (void)reserve;
   (void)ctx;
   return 0;
}

static bool gfx_default_pipeline_is_ready(const struct gfx_pipeline *pipeline)
{
   (void)pipeline;
   return true;
}

static bool gfx_default_pipeline_is_building(const struct gfx_pipeline *pipeline)
{
   (void)pipeline;
   return false;
}

static void gfx_default_vertex_format_delete(struct gfx_vertex_format *format)
{
   free(format);
}

static void gfx_default_device_delete(struct gfx_device *self)
{
   event_hook_remove(&self->config_changed);
   free(self);
}

static void gfx_default_bounding_box_delete(struct gfx_bounding_box *self)
{
   free(self);
}

static bool gfx_default_bounding_box_initialize(struct gfx_bounding_box *self)
{
   (void)self;
   return true;
}

static void gfx_default_bounding_box_read(
      struct gfx_bounding_box *self, uint32_t index, uint32_t length, int32_t *values)
{
   (void)self;
   (void)index;
   memset(values, 0, sizeof(*values) * length);
}

static void gfx_default_bounding_box_write(
      struct gfx_bounding_box *self, uint32_t index, const int32_t *values, uint32_t length)
{
   (void)self;
   (void)index;
   (void)values;
   (void)length;
}

static void gfx_default_perf_query_delete(struct gfx_perf_query *self)
{
   free(self);
}

static bool gfx_default_perf_query_initialize(struct gfx_perf_query *self)
{
   (void)self;
   return true;
}

static void gfx_default_reset_query(struct gfx_perf_query *self)
{
   (void)self;
}

static uint32_t gfx_default_get_query_result(struct gfx_perf_query *self, uint32_t type)
{
   (void)self;
   (void)type;
   return 0;
}

static void gfx_default_flush_results(struct gfx_perf_query *self)
{
   (void)self;
}

static bool gfx_default_is_flushed(const struct gfx_perf_query *self)
{
   (void)self;
   return true;
}

const struct gfx_backend_ops gfx_default_ops = {
      gfx_default_set_pipeline, gfx_default_set_draw_state, gfx_default_set_texture,
      gfx_default_set_sampler_state, gfx_default_upload_uniforms, gfx_default_commit_buffer,
      vertex_manager_default_draw_current_batch, gfx_default_draw_indexed, gfx_default_draw,
      vertex_manager_default_reset_buffer, vertex_manager_default_prepare_for_additional_data,
      gfx_default_enable_query, gfx_default_disable_query, gfx_default_set_viewport,
      gfx_default_set_scissor_rect, gfx_default_set_compute_image_texture,
      gfx_default_unbind_texture, gfx_default_set_framebuffer,
      gfx_default_set_and_discard_framebuffer, gfx_default_set_and_clear_framebuffer,
      gfx_default_clear_region, gfx_default_dispatch_compute_shader,
      gfx_default_decode_texture_ahead, gfx_default_begin_utility_drawing,
      gfx_default_end_utility_drawing, gfx_default_upload_utility_uniforms,
      gfx_default_upload_texel_buffer, gfx_default_upload_texel_buffer_palette,
      gfx_default_scale_texture, gfx_default_bind_backbuffer, gfx_default_present_backbuffer,
      gfx_default_present_texture, gfx_default_is_texture_held, gfx_default_flush,
      gfx_default_wait_for_gpu_idle, gfx_default_select_left_buffer,
      gfx_default_select_right_buffer, gfx_default_select_main_buffer, gfx_default_show_image,
      gfx_default_get_surface_info, gfx_default_on_config_changed, gfx_default_is_headless,
      gfx_default_supports_utility_drawing, gfx_default_compiles_shaders_on_its_own_threads,
      gfx_default_create_texture, gfx_default_create_staging_texture,
      gfx_default_create_framebuffer, gfx_default_create_shader_from_source,
      gfx_default_create_shader_from_build, gfx_default_create_shader_from_binary,
      gfx_default_create_vertex_format, gfx_default_create_pipeline, gfx_default_texture_delete,
      gfx_default_texture_copy_rectangle, gfx_default_texture_resolve, gfx_default_texture_load,
      gfx_default_texture_lend_load, gfx_default_texture_commit_load,
      gfx_default_texture_finished_rendering, gfx_default_staging_delete,
      gfx_default_staging_copy_from_texture, gfx_default_staging_copy_to_texture,
      gfx_default_staging_map, gfx_default_staging_unmap, gfx_default_staging_flush,
      gfx_default_framebuffer_delete, gfx_default_shader_delete, gfx_default_shader_get_binary,
      gfx_default_pipeline_delete, gfx_default_pipeline_write_cache_data,
      gfx_default_pipeline_is_ready, gfx_default_pipeline_is_building,
      gfx_default_vertex_format_delete, gfx_default_device_delete, vertex_manager_default_delete,
      vertex_manager_default_initialize, gfx_default_bounding_box_delete,
      gfx_default_bounding_box_initialize, gfx_default_bounding_box_read,
      gfx_default_bounding_box_write, gfx_default_perf_query_delete,
      gfx_default_perf_query_initialize, gfx_default_reset_query, gfx_default_get_query_result,
      gfx_default_flush_results, gfx_default_is_flushed, NULL, /* create_framebuffer_mv */
      NULL,                                                    /* map_motion_vectors */
      NULL                                                     /* commit_motion_vectors */
};

const struct gfx_backend_ops *g_gfx_ops = &gfx_default_ops;
