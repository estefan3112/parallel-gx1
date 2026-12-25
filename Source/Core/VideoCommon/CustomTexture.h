/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* A texture pack's texture, from its files: a DDS or PNG one, and one for each further level */
#ifndef VIDEOCOMMON_CUSTOM_TEXTURE_H
#define VIDEOCOMMON_CUSTOM_TEXTURE_H

#include <stddef.h>

#include <retro_common_api.h>

#include "Common/Buffer.h"
#include "Common/CommonTypes.h"

RETRO_BEGIN_DECLS

/* More than a 32-bit extent can halve to 1x1 */
#define CUSTOM_TEXTURE_MAX_LEVELS 32

struct custom_texture_level
{
   common_buffer_t data;
   u32             format; /* GFX_TEXFMT_* */
   u32             width;
   u32             height;
   u32             row_length; /* in texels */
};

/* Its levels are all of one format, each half the size of the one before */
struct custom_texture
{
   struct custom_texture_level levels[CUSTOM_TEXTURE_MAX_LEVELS];
   u32                         level_count;
   /* of all of them */
   size_t                      bytes;
};

/* The texture whose first level is the file at path, the others next to it (<name>_mip1 and so on);
 * NULL where it is none the backend takes. Any thread. */
struct custom_texture *custom_texture_load(const char *path);
void custom_texture_free(struct custom_texture *texture);

/* Warns where a texture (at path) does not go well with the game's own size */
void custom_texture_check_size(const struct custom_texture *texture, const char *path,
      u32 native_width, u32 native_height);

RETRO_END_DECLS

#endif
