/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The EFB: the framebuffer the game draws into, at the internal resolution, and the CPU's reads
 * and writes of it. There is one, of the video thread. Coordinates are the native EFB's (640 by
 * 528) unless said otherwise; a scaled one is a texel's. */
#ifndef VIDEOCOMMON_FRAMEBUFFER_MANAGER_H
#define VIDEOCOMMON_FRAMEBUFFER_MANAGER_H

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "Common/HookableEvent.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/Gfx.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;

#define NUM_EFB_REINTERPRET_TYPES 6
#define FBM_LEND_SLOTS 6

struct fbm_poke_vertex;
struct fbm_cache_tile;

/* The CPU's copy of the EFB's colour or depth, read back a tile at a time; at native
 * resolution. The tiles are left to right, then top to bottom. */
struct fbm_cache
{
   /* what the EFB is drawn to on its way there, where it cannot be copied straight */
   struct gfx_texture         *texture;
   struct gfx_framebuffer     *framebuffer;
   struct gfx_pipeline        *copy_pipeline;
   struct gfx_staging_texture *readback;
   struct fbm_cache_tile      *tiles;
   u32                         tiles_capacity;
   bool                        out_of_date;
   bool                        has_active_tiles;
   bool                        needs_refresh;
   bool                        needs_flush;
};

/* A depth and motion vectors texture the EFB draws to. framebuffers[0] draws to the colour
 * texture the EFB was made with, [1] to the one it swaps with to convert. */
struct fbm_lend_slot
{
   struct gfx_texture     *depth;
   struct gfx_texture     *motion_vectors;
   struct gfx_framebuffer *framebuffers[2];
   u32                     generation;
};

struct fbm_pokes
{
   /* room for a batch once the game pokes */
   struct fbm_poke_vertex *vertices;
   u32                     count;
   struct gfx_pipeline    *pipeline;
};

struct framebuffer_manager
{
   /* read through the functions below */
   struct gfx_texture     *color;
   struct gfx_texture     *depth;
   struct gfx_texture     *motion_vectors;
   struct gfx_framebuffer *framebuffer;
   u32                     scale;
   /* the EFB's format as the game last set it */
   PixelFormat             pixel_format;

   /* what it swaps with to change the pixel format, over the same depth */
   struct gfx_texture     *convert_color;
   struct gfx_framebuffer *convert_framebuffer;
   struct gfx_pipeline    *convert_pipelines[NUM_EFB_REINTERPRET_TYPES];

   /* single sampled, and the depth in a format that can be read back */
   struct gfx_texture     *resolved_color;
   struct gfx_texture     *resolved_depth;
   struct gfx_framebuffer *resolve_color_framebuffer;
   struct gfx_framebuffer *resolve_depth_framebuffer;
   struct gfx_pipeline    *resolve_color_pipeline;
   struct gfx_pipeline    *resolve_depth_pipeline;

   /* draws what a savestate held */
   struct gfx_pipeline *restore_pipeline;
   /* by whether the colour, the alpha and the depth are written */
   struct gfx_pipeline *clear_pipelines[2][2][2];

   /* The ring of lent depth and motion vectors; slot 0 is the EFB's first */
   struct fbm_lend_slot lend[FBM_LEND_SLOTS];
   u32                  lend_slots;
   u32                  lend_current;
   /* the EFB's colour is the one it swapped to (framebuffers[1]) */
   bool                 color_swapped;

   /* the CPU's access. A tile's width and height; 0 for one tile as large as the EFB */
   u32              tile_size;
   u32              tiles_wide;
   u32              num_tiles;
   struct fbm_cache color_cache;
   struct fbm_cache depth_cache;

   struct gfx_vertex_format *poke_vertex_format;
   struct fbm_pokes          color_pokes;
   struct fbm_pokes          depth_pokes;

   event_hook_t end_of_frame;
};

extern struct framebuffer_manager g_fbm;

/* The EFB's textures and pipelines for a scale, EFB_SCALE_AUTO_INTEGRAL for the picture's; false
 * where the backend makes none, and what it did make is freed by fbm_free */
bool fbm_init(int efb_scale);
void fbm_free(void);
/* The scale changed */
void fbm_recreate(int efb_scale);
/* What the shaders are made for changed */
void fbm_recompile_shaders(void);

/* The formats it is made in; the CPU reads the depth as the last */
u32 fbm_color_format(void);
u32 fbm_depth_format(void);
u32 fbm_depth_copy_format(void);

static INLINE u32 fbm_width(void)
{
   return g_fbm.color->config.width;
}

static INLINE u32 fbm_height(void)
{
   return g_fbm.color->config.height;
}

static INLINE u32 fbm_layers(void)
{
   return g_fbm.color->config.layers;
}

/* A framebuffer state for what draws into it */
FramebufferState fbm_framebuffer_state(void);

/* A native coordinate or size as a scaled one */
static INLINE int fbm_scale(int native)
{
   return native * (int)g_fbm.scale;
}

float fbm_scale_xf(float x);
float fbm_scale_yf(float y);
struct gfx_rect fbm_scale_rect(const struct gfx_rect *rect);

static INLINE void fbm_bind(void)
{
   gfx_set_framebuffer(g_fbm.framebuffer);
}

/* The temporal upscaler's depth and motion vectors are lent with the picture drawn over them, not
 * copied: the EFB draws the next one over another of a ring of them. None while the motion
 * vectors are not drawn.
 *
 * At a copy from the EFB's top-left corner whose clear after clears the motion vectors (with the
 * colour or the depth): lends the depth and motion vectors drawn so far (their slot and
 * generation), and the EFB goes on over a slot not in busy (a bit for each slot a picture still
 * shown or handed on was lent). Its depth is kept where the copy (rect) leaves it out, or
 * everywhere when the clear does not clear it (depth_cleared). False: nothing lent. */
bool fbm_lend(const struct gfx_rect *rect, bool depth_cleared, u32 busy, s8 *slot,
      u32 *generation);
/* What was lent in the slot of that generation; false when it is drawn over again since */
bool fbm_lent(s8 slot, u32 generation, struct gfx_texture **depth,
      struct gfx_texture **motion_vectors);

/* The EFB's textures as single sampled ones, up to date in the scaled region: themselves where
 * they are. as_r32f: the depth in a format it can be copied from. */
struct gfx_texture *fbm_resolve_color(const struct gfx_rect *region);
struct gfx_texture *fbm_resolve_depth(const struct gfx_rect *region, bool as_r32f);

/* Has the pixels' bits mean what they do in another format. The framebuffer changes: it is to be
 * bound again. */
bool fbm_reinterpret_pixels(EFBReinterpretType type);

/* color is ARGB, z 24 bits */
void fbm_clear(const struct gfx_rect *rect, bool color_enable, bool alpha_enable, bool z_enable,
      u32 color, u32 z, PixelFormat pixel_format);

static INLINE const struct gfx_pipeline *fbm_clear_pipeline(bool color, bool alpha, bool z)
{
   return g_fbm.clear_pipelines[color][alpha][z];
}

/* The CPU's reads, which wait for the GPU where the tile is not read back yet */
u32 fbm_peek_color(u32 x, u32 y);
float fbm_peek_depth(u32 x, u32 y);
void fbm_set_tile_size(u32 size);
/* The EFB was drawn to: what was read back is no longer it, at once or, where the settings defer
 * it, from the next fbm_invalidate_peeks */
void fbm_flag_peeks_out_of_date(void);
/* forced: whether it was flagged or not */
void fbm_invalidate_peeks(bool forced);
/* Starts reading back the tiles the game read lately, ahead of its asking */
void fbm_refresh_peeks(void);

/* The CPU's writes, drawn a batch at a time */
void fbm_poke_color(u32 x, u32 y, u32 color);
void fbm_poke_depth(u32 x, u32 y, float depth);
void fbm_flush_pokes(void);

void fbm_do_state(struct pointer_wrap *p);

RETRO_END_DECLS

#endif
