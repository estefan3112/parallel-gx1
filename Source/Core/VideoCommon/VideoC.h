/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_VIDEO_C_H
#define VIDEOCOMMON_VIDEO_C_H

/* The video code that is C++ still, for C */

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"

RETRO_BEGIN_DECLS

struct common_mat44;
struct gfx_data_reader;
struct gfx_framebuffer;
struct gfx_pipeline;
struct gfx_shader;
struct gfx_texture;
struct gfx_texture_config;
struct gfx_vertex_format;
struct gfx_vertex_manager;
struct pointer_wrap;

/* Runs the commands from @src up to @end, as far as whole ones go; @cycles, where given, the
 * GPU's time they took. Returns where the first one not run starts. */
u8 *opcode_decoder_run_fifo(u8 *src, u8 *end, u32 *cycles);
/* The deterministic GPU thread's preprocessing pass over them */
u8 *opcode_decoder_preprocess_fifo(u8 *src, u8 *end);
/* The preprocessing pass starts from the state the GPU is in */
void opcode_decoder_start_preprocessing(void);

/* The FIFO is empty, and more is unlikely soon: what was gathered is drawn, and the EFB copies
 * the CPU reads are renewed */
void video_fifo_ran_dry(void);

/* The CPU thread: a field to show at @ticks. @fb_width in pixels, @fb_stride in bytes */
void video_output_xfb(u32 xfb_addr, u32 fb_width, u32 fb_stride, u32 fb_height, u64 ticks);

/* The CPU thread, or with it parked: in dual core the GPU's thread does it, and this waits */
void video_do_state(struct pointer_wrap *p);

/* The vertex manager: what it gathered of the game's is drawn */
void vertex_manager_flush(void);
/* The CPU is about to wait for what was drawn */
void vertex_manager_on_cpu_efb_access(void);
/* Utility drawing's constants, and its vertices, with indices or NULL */
void vertex_manager_upload_utility_uniforms(const void *uniforms, u32 size);
void vertex_manager_upload_utility_vertices(const void *vertices, u32 stride, u32 num_vertices,
      const u16 *indices, u32 num_indices, u32 *out_base_vertex, u32 *out_base_index);
/* The most a batch is */
#define VERTEX_MANAGER_MAX_VERTEX_BYTES (1u << 24)
#define VERTEX_MANAGER_MAX_INDICES (1u << 18)
/* What a backend that does not do it itself gets (GfxBackend.h) */
void vertex_manager_default_draw_current_batch(struct gfx_vertex_manager *self, uint32_t base_index,
      uint32_t num_indices, uint32_t base_vertex);
void vertex_manager_default_reset_buffer(struct gfx_vertex_manager *self, uint32_t vertex_stride);
struct gfx_data_reader vertex_manager_default_prepare_for_additional_data(
      struct gfx_vertex_manager *self, uint32_t primitive, uint32_t count, uint32_t stride,
      bool cullall);
void vertex_manager_default_delete(struct gfx_vertex_manager *self);
bool vertex_manager_default_initialize(struct gfx_vertex_manager *self);

/* The format of the vertices being loaded, NULL before any */
const struct gfx_vertex_format *vertex_loader_current_format(void);

/* The shader cache's shaders for utility drawing: its own, lent */
const struct gfx_shader *shader_cache_screen_quad_vertex_shader(void);
const struct gfx_shader *shader_cache_texture_copy_vertex_shader(void);
const struct gfx_shader *shader_cache_texture_copy_pixel_shader(void);
const struct gfx_shader *shader_cache_color_pixel_shader(void);
/* For drawing both eyes' layers, passing on a texture coordinate or a color */
const struct gfx_shader *shader_cache_texcoord_geometry_shader(void);
const struct gfx_shader *shader_cache_color_geometry_shader(void);
/* Copies a texture to an RGBA8 one, both layers of it when stereo */
const struct gfx_pipeline *shader_cache_copy_rgba8_pipeline(bool stereo);

/* A texture in a savestate, as config has it. Loaded, it comes with a framebuffer where it is a
 * render target, both the caller's; NULL where it could not be. */
void texture_cache_serialize_texture(struct gfx_texture *texture,
      const struct gfx_texture_config *config, struct pointer_wrap *p);
struct gfx_texture *texture_cache_deserialize_texture(struct pointer_wrap *p,
      struct gfx_framebuffer **framebuffer);

/* The graphics mods' changes to XF's projection, for what draws with textures (their names):
 * whether there are any, and made to matrix */
bool graphics_mods_have_projection(const char *const *textures, u32 num_textures);
void graphics_mods_on_projection(const char *const *textures, u32 num_textures,
      struct common_mat44 *matrix);

/* How many times the native EFB's size fits the picture's */
u32 presenter_auto_integral_scale(void);

RETRO_END_DECLS

#endif
