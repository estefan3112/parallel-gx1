/* Copyright 2018 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_SHADER_CACHE_H
#define VIDEOCOMMON_SHADER_CACHE_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/GXEnums.h"
#include "VideoCommon/GXPipelineTypes.h"
#include "VideoCommon/RenderState.h"
#include "VideoCommon/VideoConfigC.h"

RETRO_BEGIN_DECLS

struct gfx_pipeline;
struct gfx_shader;

/* Every shader and pipeline the core draws with, but post-processing's: the ones for the game's
 * draws, compiled as they are asked for or ahead of that, and kept on disk from one run to the
 * next, and those for utility drawing. Everything is the video thread's to call. What it hands
 * out is its own, lent until the next reload. */

/* The state draws with a GX pipeline are in, where the backend sets some of it per draw
 * (BackendInfo::uDrawState*Bits) */
struct gx_draw_state
{
   RasterizationState rasterization;
   DepthState         depth;
   BlendingState      blending;
};

/* At startup: with every shader for utility drawing compiled, or false. Freed whether or not it
 * did. */
bool shader_cache_init(void);
void shader_cache_free(void);
/* What the game's draws are known to use: read from disk, or compiled */
void shader_cache_load(void);
/* No more is compiled. What was may go unwritten, but that is better than keeping the shutdown
 * waiting for all of it. */
void shader_cache_shutdown(void);

/* What the shaders are made for, with g_ActiveConfig's mono depth; reloaded after it is set */
void shader_cache_set_host_config(const ShaderHostConfig *host_config);
/* Makes every shader and pipeline again */
void shader_cache_reload(void);
/* Until the compiler has finished what it has in hand */
void shader_cache_wait(void);

/* Whether pipelines can build on threads of their own: without, asking for one in the background
 * builds it on the spot all the same */
bool shader_cache_can_compile_in_background(void);

/* The pipeline for the game's draws, built on the spot where it is not there; NULL when it failed.
 * *draw_state is the state its draws are in, for gfx_set_draw_state. */
const struct gfx_pipeline *shader_cache_pipeline(
      const struct gx_pipeline_uid *uid, struct gx_draw_state *draw_state);
const struct gfx_pipeline *shader_cache_uber_pipeline(
      const struct gx_uber_pipeline_uid *uid, struct gx_draw_state *draw_state);
/* Without waiting for it: false, it compiles in the background; true, *pipeline is it, NULL when
 * it failed */
bool shader_cache_pipeline_async(const struct gx_pipeline_uid *uid,
      struct gx_draw_state *draw_state, const struct gfx_pipeline **pipeline);

/* Shaders for utility drawing */
const struct gfx_shader *shader_cache_screen_quad_vertex_shader(void);
const struct gfx_shader *shader_cache_texture_copy_vertex_shader(void);
const struct gfx_shader *shader_cache_texture_copy_pixel_shader(void);
const struct gfx_shader *shader_cache_color_pixel_shader(void);
/* For drawing both eyes' layers, passing on a texture coordinate or a color */
const struct gfx_shader *shader_cache_texcoord_geometry_shader(void);
const struct gfx_shader *shader_cache_color_geometry_shader(void);
/* Copies a texture to an RGBA8 one, both layers of it when stereo */
const struct gfx_pipeline *shader_cache_copy_rgba8_pipeline(bool stereo);
/* For a copy of the EFB to a texture drawn in format (efb_copy_drawn_format), its uniforms saying
 * the rest (efb_copy_flags): the one built for the format, or, until it is, queued to be, the one
 * for every format */
const struct gfx_pipeline *shader_cache_efb_copy_to_vram_pipeline(EFBCopyFormat format);
/* For one to RAM; NULL, as with the ones below, where it failed to build */
const struct gfx_pipeline *shader_cache_efb_copy_to_ram_pipeline(EFBCopyFormat format);
/* Look a texture up in a palette, and take the texels of one format for those of another */
const struct gfx_pipeline *shader_cache_palette_conversion_pipeline(TLUTFormat format);
const struct gfx_pipeline *shader_cache_texture_reinterpret_pipeline(TextureFormat from,
      TextureFormat to);
/* Decodes a texture, with a palette of the format given, or NULL for none */
const struct gfx_shader *shader_cache_texture_decoding_shader(TextureFormat format,
      const TLUTFormat *palette_format);

RETRO_END_DECLS

#endif
