/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DOLPHIN_LIBRETRO_SETTINGS_H
#define DOLPHIN_LIBRETRO_SETTINGS_H

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The emulator's settings, from the core's options */

/* A game loads: all of them. game_card is the path of its own memory card, NULL for the shared
 * one. */
void libretro_settings_load(const char *game_card);
/* The frontend granted a context, or none: what goes by it */
void libretro_settings_load_for_context(void);
/* The controllers are there: what goes by the frontend's microphone */
void libretro_settings_load_microphones(void);
/* The CPU's and the console's clocks, as the options and the game's patches have them, for this
 * run */
void libretro_settings_apply_clocks(void);

/* retro_run: the options that changed, of those that need nothing but their setting changed */
void libretro_settings_update(void);

RETRO_END_DECLS

#endif
