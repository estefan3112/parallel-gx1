/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_CONFIG_MANAGER_C_H
#define CORE_CONFIG_MANAGER_C_H

#include <stddef.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The running game's ID into out, cut to size */
void core_config_game_id(char *out, size_t size);
/* The IDs textures are looked up under, most preferred first, each cut to size: 1 or 2 */
unsigned core_config_texture_game_ids(char *first, char *second, size_t size);

RETRO_END_DECLS

#endif
