/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_CONFIG_LOADERS_BASE_CONFIG_LOADER_H
#define CORE_CONFIG_LOADERS_BASE_CONFIG_LOADER_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/Config/Config.h"

RETRO_BEGIN_DECLS

/* Fills the layer of the user's settings from their INI files and the SYSCONF, and writes them
 * back, for common_config_add_layer */
config_layer_loader_t* base_config_loader_new(void);

/* The SYSCONF is the game's from when it starts, and the loader leaves it alone, until it is taken
 * back with what the game changed there */
void sysconf_give_to_guest(void);
void sysconf_take_from_guest(void);
/* The settings a layer has, or for CONFIG_LAYER_META the ones that win, to the SYSCONF, whoever's
 * it is */
void sysconf_save_settings(int layer);

RETRO_END_DECLS

#endif
