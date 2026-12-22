/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_HIRES_TEXTURES_C_H
#define VIDEOCOMMON_HIRES_TEXTURES_C_H

#include <retro_common_api.h>

#include "Common/PathList.h"

RETRO_BEGIN_DECLS

/* Adds the directories under root_directory for game_id to result, which is then sorted and its
 * repeats dropped */
void video_hires_texture_dirs_with_game_id(const char *root_directory, const char *game_id,
                                           path_list_t *result);

RETRO_END_DECLS

#endif
