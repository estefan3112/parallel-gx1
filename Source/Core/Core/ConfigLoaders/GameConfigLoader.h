/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_CONFIG_LOADERS_GAME_CONFIG_LOADER_H
#define CORE_CONFIG_LOADERS_GAME_CONFIG_LOADER_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/Config/Config.h"
#include "Common/IniData.h"

RETRO_BEGIN_DECLS

/* Reads the INI files that go with a game into ini, on top of what it holds, the ones for more
 * games first. global ones are those the core comes with, the others the user's own. */
void game_ini_load(struct ini_data *ini, const char *id, uint16_t revision, bool global);

/* Fills the layer of a game's global or own settings, for common_config_add_layer. */
config_layer_loader_t *game_config_loader_new(const char *id, uint16_t revision, bool global);

RETRO_END_DECLS

#endif
