/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_GRAPHICS_MODS_H
#define VIDEOCOMMON_GRAPHICS_MODS_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "VideoCommon/GXEnums.h"

RETRO_BEGIN_DECLS

struct common_mat44;

/* The running game's graphics mods: what they do to its draws, its copies of the EFB and its
 * projections. The video thread's. */

/* With the video code: loads them where they are on */
void graphics_mods_init(void);
/* As they are turned on */
void graphics_mods_load(void);
void graphics_mods_free(void);

/* The changes to XF's projection, for what draws with textures (their names): whether there are
 * any, and made to matrix */
bool graphics_mods_have_projection(const char *const *textures, u32 num_textures);
void graphics_mods_on_projection(const char *const *textures, u32 num_textures,
      struct common_mat44 *matrix);

/* A copy of the EFB is about to be made, as large as the console sees it: whether it is left out,
 * and the size it is drawn in, which is the caller's where nothing changes it */
bool graphics_mods_before_efb(u32 width, u32 height, TextureFormat format, u32 *scaled_width,
      u32 *scaled_height);
/* A draw with textures of these names is about to be made: whether it is left out */
bool graphics_mods_skip_draw(const char *const *textures, u32 num_textures);
/* A texture of a name is loaded */
void graphics_mods_on_texture_load(const char *name);

RETRO_END_DECLS

#endif
