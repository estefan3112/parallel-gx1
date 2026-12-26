/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_VIDEO_C_H
#define VIDEOCOMMON_VIDEO_C_H

/* The video code that is C++ still, for C */

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/GXEnums.h"

RETRO_BEGIN_DECLS

struct common_mat44;
struct gfx_data_reader;
struct gfx_framebuffer;
struct gfx_pipeline;
struct gfx_shader;
struct gfx_vertex_decl;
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
/* Vertices of a primitive (IndexGenerator.h) on their way: where @count of them go, @stride bytes
 * each. With @cull_all they are not to be drawn, and stay in the CPU's memory. */
u8 *vertex_manager_prepare_for_vertices(u32 primitive, u32 count, u32 stride, bool cull_all);
/* They are to be drawn after all: where they go then */
u8 *vertex_manager_disable_cull_all(u32 stride);
/* They are there, @count of them after all, with the indices of the primitive */
void vertex_manager_add_vertices(u32 primitive, u32 count, u32 stride);
/* Whether anything gathered is to be drawn */
bool vertex_manager_has_sendable_vertices(void);
/* Whether nothing is seen of the @count vertices at @vertices, for triangles and quads */
bool vertex_manager_are_all_vertices_culled(const struct gfx_vertex_decl *decl, u32 primitive,
      const u8 *vertices, u32 count);
/* The CPU is about to wait for what was drawn */
void vertex_manager_on_cpu_efb_access(void);
/* Utility drawing's constants, and its vertices, with indices or NULL */
void vertex_manager_upload_utility_uniforms(const void *uniforms, u32 size);
void vertex_manager_upload_utility_vertices(const void *vertices, u32 stride, u32 num_vertices,
      const u16 *indices, u32 num_indices, u32 *out_base_vertex, u32 *out_base_index);
/* Data for shaders to read, in elements of a TexelBufferFormat, where it starts in *out_offset;
 * with a palette behind it. False where there is no room. */
bool vertex_manager_upload_texel_buffer(const void *data, u32 size, u32 format, u32 *out_offset);
bool vertex_manager_upload_texel_buffer_palette(const void *data, u32 size, u32 format,
      u32 *out_offset, const void *palette, u32 palette_size, u32 palette_format,
      u32 *out_palette_offset);
/* Whether an upload waits for the GPU to make room, or fails */
void vertex_manager_set_texel_upload_waits(bool waits);
/* A copy of the EFB is on its way to RAM */
void vertex_manager_on_efb_copy_to_ram(void);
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
/* For copies of the EFB to a texture and to RAM; NULL, as with the ones below, where it failed to
 * build */
const struct gfx_pipeline *shader_cache_efb_copy_to_vram_pipeline(EFBCopyFormat format);
const struct gfx_pipeline *shader_cache_efb_copy_to_ram_pipeline(EFBCopyFormat format);
/* Look a texture up in a palette, and take the texels of one format for those of another */
const struct gfx_pipeline *shader_cache_palette_conversion_pipeline(TLUTFormat format);
const struct gfx_pipeline *shader_cache_texture_reinterpret_pipeline(TextureFormat from,
      TextureFormat to);
/* Decodes a texture, with a palette of the format given, or NULL for none */
const struct gfx_shader *shader_cache_texture_decoding_shader(TextureFormat format,
      const TLUTFormat *palette_format);

/* The graphics mods' changes to XF's projection, for what draws with textures (their names):
 * whether there are any, and made to matrix */
bool graphics_mods_have_projection(const char *const *textures, u32 num_textures);
void graphics_mods_on_projection(const char *const *textures, u32 num_textures,
      struct common_mat44 *matrix);

/* Those changes to a copy of the EFB that is about to be made, as large as the console sees it:
 * whether it is left out, and the size it is drawn in */
bool graphics_mods_before_efb(u32 width, u32 height, TextureFormat format, u32 *scaled_width,
      u32 *scaled_height);
/* A texture of a name is loaded */
void graphics_mods_on_texture_load(const char *name);

/* The frames the game showed */
int presenter_frame_count(void);
/* How many times the native EFB's size fits the picture's */
u32 presenter_auto_integral_scale(void);

RETRO_END_DECLS

#endif
