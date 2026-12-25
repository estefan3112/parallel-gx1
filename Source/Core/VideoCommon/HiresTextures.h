/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* The texture pack of the running game: the textures that take the place of the game's own, loaded
 * on threads of its own as they are asked for. Of the video thread unless said otherwise. */
#ifndef VIDEOCOMMON_HIRES_TEXTURES_H
#define VIDEOCOMMON_HIRES_TEXTURES_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/PathList.h"

RETRO_BEGIN_DECLS

struct custom_texture;

/* One of the pack's. It stays where it is until the pack is dropped: with the video backend, or
 * after the setting is turned off. */
struct hires_texture;

/* The threads that load them */
void hires_textures_init(void);
void hires_textures_free(void);

/* Any thread: the settings or the game changed. The pack is looked for, or dropped, the next time
 * it is searched or a frame ends. */
void hires_textures_update(void);

/* The pack's texture of a name, given in its parts (TextureInfo.h); NULL when it has none */
struct hires_texture *hires_textures_search(const char *base, const char *texture,
      const char *tlut, const char *format);

bool hires_texture_has_arbitrary_mipmaps(const struct hires_texture *texture);
const char *hires_texture_path(const struct hires_texture *texture);
/* It is in use: those longest out of it go first when memory runs short */
void hires_texture_touch(struct hires_texture *texture);
/* That, and what it is, lent until the frame ends; NULL when it is not loaded, which it is from
 * then on unless it cannot be */
const struct custom_texture *hires_texture_request(struct hires_texture *texture);

/* Any thread: the directories under root_directory that hold game_id's, added to result, which is
 * then sorted and its repeats dropped */
void hires_texture_directories(const char *root_directory, const char *game_id,
      path_list_t *result);

RETRO_END_DECLS

#endif
