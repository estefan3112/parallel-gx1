/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The video backend interface: what VideoCommon asks of the backend in
 * use, as one table of functions the backend fills (g_gfx_ops), and the
 * objects it makes. A backend written in C makes the objects as its own
 * structs with these first. VideoCommon calls it through VideoCommon/Gfx.h.
 *
 * The gfx object, the vertex manager, the bounding box and the queries
 * are VideoCommon's, one of each: their calls take it as self, for a
 * backend whose own object it is. */

#ifndef VIDEOCOMMON_GFX_BACKEND_H
#define VIDEOCOMMON_GFX_BACKEND_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_atomic.h>

#include "VideoCommon/GfxRect.h"
#include "VideoCommon/ShaderBuild.h"

RETRO_BEGIN_DECLS

enum gfx_texture_format
{
   GFX_TEXFMT_RGBA8 = 0,
   GFX_TEXFMT_BGRA8,
   GFX_TEXFMT_RGB10_A2,
   GFX_TEXFMT_RGBA16F,
   GFX_TEXFMT_DXT1,
   GFX_TEXFMT_DXT3,
   GFX_TEXFMT_DXT5,
   GFX_TEXFMT_BPTC,
   GFX_TEXFMT_R16,
   GFX_TEXFMT_D16,
   GFX_TEXFMT_D24_S8,
   GFX_TEXFMT_R32F,
   GFX_TEXFMT_D32F,
   GFX_TEXFMT_D32F_S8,
   GFX_TEXFMT_RG16F,
   GFX_TEXFMT_UNDEFINED
};

/* What a texture is used as, besides being read */
#define GFX_TEXFLAG_RENDER_TARGET (1u << 0)
#define GFX_TEXFLAG_COMPUTE_IMAGE (1u << 1)

enum gfx_texture_type
{
   GFX_TEXTYPE_2D_ARRAY = 0,
   GFX_TEXTYPE_2D,
   GFX_TEXTYPE_CUBE_MAP
};

/* What the CPU does with a staging texture */
enum gfx_staging_type
{
   GFX_STAGING_READBACK = 0, /* reads what the GPU writes */
   GFX_STAGING_UPLOAD,       /* writes what the GPU reads */
   GFX_STAGING_MUTABLE       /* reads and writes, slowly at times */
};

enum gfx_shader_stage
{
   GFX_STAGE_VERTEX = 0,
   GFX_STAGE_GEOMETRY,
   GFX_STAGE_PIXEL,
   GFX_STAGE_COMPUTE
};

enum gfx_pipeline_usage
{
   GFX_PIPELINE_GX = 0,
   GFX_PIPELINE_GX_UBER,
   GFX_PIPELINE_UTILITY
};

struct gfx_texture_config
{
   uint32_t width;
   uint32_t height;
   uint32_t levels;
   uint32_t layers;
   uint32_t samples;
   uint32_t format;  /* enum gfx_texture_format */
   uint32_t flags;   /* GFX_TEXFLAG_* */
   uint8_t  type;    /* enum gfx_texture_type */
   uint8_t  pad[3];  /* zeros: a savestate has them */
};

/* SamplerState: its two words */
struct gfx_sampler_state
{
   uint32_t tm0;
   uint32_t tm1;
};

/* A vertex attribute */
struct gfx_attribute
{
   uint32_t type;    /* ComponentFormat */
   int      components;
   int      offset;
   bool     enable;
   bool     integer;
};

/* What a vertex is laid out as; compared by its bytes, padding and all */
struct gfx_vertex_decl
{
   int                  stride;
   struct gfx_attribute position;
   struct gfx_attribute normals[3];
   struct gfx_attribute colors[2];
   struct gfx_attribute texcoords[8];
   struct gfx_attribute posmtx;
};

struct gfx_texture;
struct gfx_framebuffer;
struct gfx_pipeline;
struct gfx_shader;
struct gfx_staging_texture;
struct gfx_vertex_format;

/* The render states are their words
 * (RenderState.h) */
struct gfx_pipeline_config
{
   const struct gfx_vertex_format *vertex_format;
   const struct gfx_shader        *vertex_shader;
   const struct gfx_shader        *geometry_shader;
   const struct gfx_shader        *pixel_shader;
   uint32_t                        rasterization;
   uint32_t                        depth;
   uint32_t                        blending;
   uint32_t                        framebuffer;
   uint32_t                        usage;  /* enum gfx_pipeline_usage */
};

/* The objects, as a backend makes them: these first in its own */

struct gfx_texture
{
   struct gfx_texture_config config;
};

struct gfx_framebuffer
{
   struct gfx_texture *color_attachment;
   struct gfx_texture *depth_attachment;
   uint32_t            color_format;  /* enum gfx_texture_format */
   uint32_t            depth_format;
   uint32_t            width;
   uint32_t            height;
   uint32_t            layers;
   uint32_t            samples;
   /* the motion vectors' target beside the colour, the temporal upscaler's
    * (create_framebuffer_mv); NULL without */
   struct gfx_texture *mv_attachment;
};

struct gfx_pipeline
{
   struct gfx_pipeline_config config;
};

struct gfx_shader
{
   uint32_t stage;  /* enum gfx_shader_stage */
};

struct gfx_staging_texture
{
   uint64_t                  transfer_fence;
   void                     *transfer_sync;
   bool                      persistent_map;
   uint32_t                  type;  /* enum gfx_staging_type */
   struct gfx_texture_config config;
   size_t                    texel_size;
   char                     *map_pointer;
   size_t                    map_stride;
   bool                      needs_flush;
};

struct gfx_vertex_format
{
   struct gfx_vertex_decl decl;
};

/* What pictures are drawn into */
struct gfx_surface_info
{
   uint32_t width;
   uint32_t height;
   float    scale;
   uint32_t format;  /* enum gfx_texture_format */
};

/* Where vertex data is written, and its end */
struct gfx_data_reader
{
   uint8_t *buffer;
   uint8_t *end;
};

/* VideoCommon's own objects, one of each, as the backend is handed them */
struct gfx_device;
struct gfx_vertex_manager;
struct gfx_bounding_box;

/* The queries pending and each group's result
 * (enum gfx_query_group), counted on the GPU thread and read on the CPU one */
#define GFX_PERF_QUERY_GROUPS 3
struct gfx_perf_query
{
   retro_atomic_int_t query_count;
   retro_atomic_int_t results[GFX_PERF_QUERY_GROUPS];
};
/* Generated text (ShaderText.h) */
struct shader_text;

/* Room for a pipeline's cache data: size bytes, or NULL */
typedef uint8_t *(*gfx_cache_reserve_fn)(void *ctx, size_t size);

struct gfx_backend_ops
{
   /* what every draw calls, first */
   void (*set_pipeline)(struct gfx_device *self, const struct gfx_pipeline *pipeline);
   void (*set_draw_state)(struct gfx_device *self, uint32_t rasterization, uint32_t depth,
         uint32_t blending);
   void (*set_texture)(struct gfx_device *self, uint32_t index,
         const struct gfx_texture *texture);
   void (*set_sampler_state)(struct gfx_device *self, uint32_t index,
         const struct gfx_sampler_state *state);
   void (*upload_uniforms)(struct gfx_vertex_manager *self);
   void (*commit_buffer)(struct gfx_vertex_manager *self, uint32_t num_vertices,
         uint32_t vertex_stride, uint32_t num_indices, uint32_t *out_base_vertex,
         uint32_t *out_base_index);
   void (*draw_current_batch)(struct gfx_vertex_manager *self, uint32_t base_index,
         uint32_t num_indices, uint32_t base_vertex);
   void (*draw_indexed)(struct gfx_device *self, uint32_t base_index, uint32_t num_indices,
         uint32_t base_vertex);
   void (*draw)(struct gfx_device *self, uint32_t base_vertex, uint32_t num_vertices);
   void (*reset_buffer)(struct gfx_vertex_manager *self, uint32_t vertex_stride);
   struct gfx_data_reader (*prepare_for_additional_data)(struct gfx_vertex_manager *self,
         uint32_t primitive, uint32_t count, uint32_t stride, bool cullall);
   void (*enable_query)(struct gfx_perf_query *self, uint32_t group);
   void (*disable_query)(struct gfx_perf_query *self, uint32_t group);
   void (*set_viewport)(struct gfx_device *self, float x, float y, float width, float height,
         float near_depth, float far_depth);
   void (*set_scissor_rect)(struct gfx_device *self, const struct gfx_rect *rect);

   /* binding and drawing */
   void (*set_compute_image_texture)(struct gfx_device *self, uint32_t index,
         struct gfx_texture *texture, bool read, bool write);
   void (*unbind_texture)(struct gfx_device *self, const struct gfx_texture *texture);
   void (*set_framebuffer)(struct gfx_device *self, struct gfx_framebuffer *framebuffer);
   void (*set_and_discard_framebuffer)(struct gfx_device *self,
         struct gfx_framebuffer *framebuffer);
   void (*set_and_clear_framebuffer)(struct gfx_device *self,
         struct gfx_framebuffer *framebuffer, const float *color, float depth);
   void (*clear_region)(struct gfx_device *self, const struct gfx_rect *rect, bool color_enable,
         bool alpha_enable, bool z_enable, uint32_t color, uint32_t z);
   void (*dispatch_compute_shader)(struct gfx_device *self, const struct gfx_shader *shader,
         uint32_t groupsize_x, uint32_t groupsize_y, uint32_t groupsize_z, uint32_t groups_x,
         uint32_t groups_y, uint32_t groups_z);
   bool (*decode_texture_ahead)(struct gfx_device *self, const struct gfx_shader *shader,
         uint32_t groupsize_x, uint32_t groupsize_y, uint32_t groups_x, uint32_t groups_y,
         struct gfx_texture *scratch, struct gfx_texture *dst, const struct gfx_rect *rect,
         uint32_t dst_level);
   void (*begin_utility_drawing)(struct gfx_device *self);
   void (*end_utility_drawing)(struct gfx_device *self);
   void (*upload_utility_uniforms)(struct gfx_vertex_manager *self, const void *uniforms,
         uint32_t uniforms_size);
   bool (*upload_texel_buffer)(struct gfx_vertex_manager *self, const void *data,
         uint32_t data_size, uint32_t format, uint32_t *out_offset);
   bool (*upload_texel_buffer_palette)(struct gfx_vertex_manager *self, const void *data,
         uint32_t data_size, uint32_t format, uint32_t *out_offset, const void *palette_data,
         uint32_t palette_size, uint32_t palette_format, uint32_t *out_palette_offset);
   void (*scale_texture)(struct gfx_device *self, struct gfx_framebuffer *dst_framebuffer,
         const struct gfx_rect *dst_rect, const struct gfx_texture *src_texture,
         const struct gfx_rect *src_rect);

   /* the frame */
   bool (*bind_backbuffer)(struct gfx_device *self, const float *clear_color);
   void (*present_backbuffer)(struct gfx_device *self);
   bool (*present_texture)(struct gfx_device *self, const struct gfx_texture *texture,
         uint32_t width, uint32_t height);
   bool (*is_texture_held)(struct gfx_device *self, const struct gfx_texture *texture);
   void (*flush)(struct gfx_device *self);
   void (*wait_for_gpu_idle)(struct gfx_device *self);
   void (*select_left_buffer)(struct gfx_device *self);
   void (*select_right_buffer)(struct gfx_device *self);
   void (*select_main_buffer)(struct gfx_device *self);
   void (*show_image)(struct gfx_device *self, const struct gfx_texture *source_texture,
         const struct gfx_rect *source_rect);
   struct gfx_surface_info (*get_surface_info)(const struct gfx_device *self);
   void (*on_config_changed)(struct gfx_device *self, uint32_t changed_bits);
   bool (*is_headless)(const struct gfx_device *self);
   bool (*supports_utility_drawing)(const struct gfx_device *self);
   bool (*compiles_shaders_on_its_own_threads)(const struct gfx_device *self);

   /* making objects */
   struct gfx_texture *(*create_texture)(struct gfx_device *self,
         const struct gfx_texture_config *config, const char *name, size_t name_len);
   struct gfx_staging_texture *(*create_staging_texture)(struct gfx_device *self,
         uint32_t type, const struct gfx_texture_config *config);
   struct gfx_framebuffer *(*create_framebuffer)(struct gfx_device *self,
         struct gfx_texture *color_attachment, struct gfx_texture *depth_attachment);
   struct gfx_shader *(*create_shader_from_source)(struct gfx_device *self, uint32_t stage,
         struct shader_text *source, const char *name, size_t name_len);
   struct gfx_shader *(*create_shader_from_build)(struct gfx_device *self, uint32_t stage,
         shader_build_fn fn, const void *arg, const char *name, size_t name_len);
   struct gfx_shader *(*create_shader_from_binary)(struct gfx_device *self, uint32_t stage,
         const void *data, size_t length, const char *name, size_t name_len);
   struct gfx_vertex_format *(*create_vertex_format)(struct gfx_device *self,
         const struct gfx_vertex_decl *decl);
   struct gfx_pipeline *(*create_pipeline)(struct gfx_device *self,
         const struct gfx_pipeline_config *config, const void *cache_data,
         size_t cache_data_length);

   /* the objects' own */
   void (*texture_delete)(struct gfx_texture *texture);
   void (*texture_copy_rectangle)(struct gfx_texture *texture, const struct gfx_texture *src,
         const struct gfx_rect *src_rect, uint32_t src_layer, uint32_t src_level,
         const struct gfx_rect *dst_rect, uint32_t dst_layer, uint32_t dst_level);
   void (*texture_resolve)(struct gfx_texture *texture, const struct gfx_texture *src,
         const struct gfx_rect *rect, uint32_t layer, uint32_t level);
   void (*texture_load)(struct gfx_texture *texture, uint32_t level, uint32_t width,
         uint32_t height, uint32_t row_length, const uint8_t *buffer, size_t buffer_size,
         uint32_t layer);
   uint8_t *(*texture_lend_load)(struct gfx_texture *texture, uint32_t level, uint32_t width,
         uint32_t height, uint32_t row_length, size_t size, uint32_t layer);
   void (*texture_commit_load)(struct gfx_texture *texture);
   void (*texture_finished_rendering)(struct gfx_texture *texture);
   void (*staging_delete)(struct gfx_staging_texture *staging);
   void (*staging_copy_from_texture)(struct gfx_staging_texture *staging,
         const struct gfx_texture *src, const struct gfx_rect *src_rect, uint32_t src_layer,
         uint32_t src_level, const struct gfx_rect *dst_rect);
   void (*staging_copy_to_texture)(struct gfx_staging_texture *staging,
         const struct gfx_rect *src_rect, struct gfx_texture *dst,
         const struct gfx_rect *dst_rect, uint32_t dst_layer, uint32_t dst_level);
   bool (*staging_map)(struct gfx_staging_texture *staging);
   void (*staging_unmap)(struct gfx_staging_texture *staging);
   void (*staging_flush)(struct gfx_staging_texture *staging);
   void (*framebuffer_delete)(struct gfx_framebuffer *framebuffer);
   void (*shader_delete)(struct gfx_shader *shader);
   const uint8_t *(*shader_get_binary)(const struct gfx_shader *shader, size_t *size);
   void (*pipeline_delete)(struct gfx_pipeline *pipeline);
   size_t (*pipeline_write_cache_data)(const struct gfx_pipeline *pipeline,
         gfx_cache_reserve_fn reserve, void *ctx);
   bool (*pipeline_is_ready)(const struct gfx_pipeline *pipeline);
   bool (*pipeline_is_building)(const struct gfx_pipeline *pipeline);
   void (*vertex_format_delete)(struct gfx_vertex_format *format);

   /* VideoCommon's objects' own */
   void (*device_delete)(struct gfx_device *self);
   void (*vertex_manager_delete)(struct gfx_vertex_manager *self);
   bool (*vertex_manager_initialize)(struct gfx_vertex_manager *self);
   void (*bounding_box_delete)(struct gfx_bounding_box *self);
   bool (*bounding_box_initialize)(struct gfx_bounding_box *self);
   void (*bounding_box_read)(struct gfx_bounding_box *self, uint32_t index, uint32_t length,
         int32_t *values);
   void (*bounding_box_write)(struct gfx_bounding_box *self, uint32_t index,
         const int32_t *values, uint32_t length);
   void (*perf_query_delete)(struct gfx_perf_query *self);
   bool (*perf_query_initialize)(struct gfx_perf_query *self);
   void (*reset_query)(struct gfx_perf_query *self);
   uint32_t (*get_query_result)(struct gfx_perf_query *self, uint32_t type);
   void (*flush_results)(struct gfx_perf_query *self);
   bool (*is_flushed)(const struct gfx_perf_query *self);

   /* A framebuffer with a second colour target, the temporal upscaler's
    * motion vectors (FramebufferState::motion_vectors); NULL where the
    * backend draws none (g_backend_info.bSupportsMotionVectors) */
   struct gfx_framebuffer *(*create_framebuffer_mv)(struct gfx_device *self,
         struct gfx_texture *color_attachment, struct gfx_texture *depth_attachment,
         struct gfx_texture *mv_attachment);
   /* The draw's motion vector block (VideoCommon/ShaderGenCommon.h), lent:
    * size bytes of the memory the GPU reads it from, written in place, then
    * committed, which binds it for the draw. NULL where the backend draws no
    * motion vectors. */
   float (*(*map_motion_vectors)(struct gfx_vertex_manager *self, uint32_t size))[4];
   void (*commit_motion_vectors)(struct gfx_vertex_manager *self, uint32_t size);
};

/* The backend in use's, set before its objects are made; with none, the
 * defaults (gfx_default_ops), which do nothing or VideoCommon's own. */
extern const struct gfx_backend_ops *g_gfx_ops;

/* What VideoCommon records of what is bound, which a backend that binds
 * it itself keeps up to date: the slots it is kept in */
struct gfx_framebuffer **gfx_device_framebuffer(struct gfx_device *self);
const struct gfx_pipeline **gfx_device_pipeline(struct gfx_device *self);
/* Where the vertex manager writes vertices (base, cur, end) and indices,
 * set by a backend's reset_buffer to its own memory */
void gfx_vertex_manager_set_buffer(struct gfx_vertex_manager *self, uint8_t *base,
      uint8_t *cur, uint8_t *end, uint16_t *indices);
/* Whether a texel buffer upload with no room waits for the GPU to make it,
 * or fails: a texture decoded on the CPU instead is sooner there */
bool gfx_vertex_manager_waits(const struct gfx_vertex_manager *self);
/* Marks every stage's constants to be uploaded again */
void gfx_vertex_manager_invalidate_constants(void);
extern const struct gfx_backend_ops gfx_default_ops;

/* A stage's constants, where VideoCommon keeps them, and whether they
 * changed since they were last uploaded */
struct gfx_stage_constants
{
   const void *data;
   bool       *dirty;
   uint32_t    size;
};

/* What a backend written in C reads where VideoCommon keeps it */
struct gfx_links
{
   struct gfx_stage_constants pixel;
   struct gfx_stage_constants vertex;
   struct gfx_stage_constants geometry;
   struct gfx_sampler_state   point_sampler;
   /* the most a batch is: reset_buffer makes room for it */
   uint32_t                   max_vertex_bytes;
   uint32_t                   max_indices;
   /* a draw's motion vector block (map_motion_vectors) */
   uint32_t                   motion_block_bytes;
   /* the EFB drawn into, which the queries' counts are scaled from */
   void                     (*efb_size)(uint32_t *width, uint32_t *height);
   /* the format of the vertices being loaded, NULL before any */
   const struct gfx_vertex_format *(*current_vertex_format)(void);
};

/* What vertices, indices, constants and texel buffers are streamed through */
#define GFX_VERTEX_STREAM_SIZE  (48u * 1024u * 1024u)
#define GFX_INDEX_STREAM_SIZE   (8u * 1024u * 1024u)
#define GFX_UNIFORM_STREAM_SIZE (64u * 1024u * 1024u)
#define GFX_TEXEL_STREAM_SIZE   (16u * 1024u * 1024u)

void gfx_links_fill(struct gfx_links *out);

/* A frame output (DolphinLibretro/Output.h), which a device draws its pictures into;
 * NULL is let be by gfx_output_delete alone */
struct gfx_framebuffer *gfx_output_acquire(void *output);
void gfx_output_present(void *output);
bool gfx_output_present_texture(void *output, const struct gfx_texture *texture,
      uint32_t width, uint32_t height);
/* The depth and motion vectors drawn with the texture gfx_output_present_texture hands on next,
 * lent from place lend of the EFB's ring (FramebufferManager, Upscaler.h) and kept as they are as
 * long as the texture is: handed over beside it to the temporal upscaler. Given just before it;
 * without, the picture has none. */
void gfx_output_lend_next(const struct gfx_texture *depth,
      const struct gfx_texture *motion_vectors, int lend);
bool gfx_output_is_texture_held(void *output, const struct gfx_texture *texture);
void gfx_output_delete(void *output);
/* get_surface_info of a device drawing into output, NULL for none */
struct gfx_surface_info gfx_output_surface_info(const void *output, float scale);

RETRO_END_DECLS

#endif
