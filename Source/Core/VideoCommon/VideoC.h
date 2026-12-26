/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_VIDEO_C_H
#define VIDEOCOMMON_VIDEO_C_H

/* What the CPU asks of the video code, and the video code that is C++ still */

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/GXEnums.h"

RETRO_BEGIN_DECLS

struct common_mat44;
struct gfx_vertex_format;
struct pointer_wrap;

/* The CPU thread: a field to show at @ticks. @fb_width in pixels, @fb_stride in bytes */
void video_output_xfb(u32 xfb_addr, u32 fb_width, u32 fb_stride, u32 fb_height, u64 ticks);

/* The CPU thread: a performance counter (GFX_QUERY_*), and a side of the bounding box */
u32 video_query_result(u32 type);
u16 video_bounding_box(u32 side);

/* The CPU thread, or with it parked: in dual core the GPU's thread does it, and this waits */
void video_do_state(struct pointer_wrap *p);

/* The format of the vertices being loaded, NULL before any */
const struct gfx_vertex_format *vertex_loader_current_format(void);

/* The graphics mods' changes to XF's projection, for what draws with textures (their names):
 * whether there are any, and made to matrix */
bool graphics_mods_have_projection(const char *const *textures, u32 num_textures);
void graphics_mods_on_projection(const char *const *textures, u32 num_textures,
      struct common_mat44 *matrix);

/* Those changes to a copy of the EFB that is about to be made, as large as the console sees it:
 * whether it is left out, and the size it is drawn in */
bool graphics_mods_before_efb(u32 width, u32 height, TextureFormat format, u32 *scaled_width,
      u32 *scaled_height);
/* A draw with textures of these names is about to be made: whether it is left out */
bool graphics_mods_skip_draw(const char *const *textures, u32 num_textures);
/* A texture of a name is loaded */
void graphics_mods_on_texture_load(const char *name);
/* With the video code, the running game's mods where they are on; and as they are turned on */
bool graphics_mods_init(void);
void graphics_mods_load(void);
void graphics_mods_free(void);

RETRO_END_DECLS

#endif
