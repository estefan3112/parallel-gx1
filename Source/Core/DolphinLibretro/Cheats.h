/* SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DOLPHIN_LIBRETRO_CHEATS_H
#define DOLPHIN_LIBRETRO_CHEATS_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The game's Action Replay and Gecko codes, for the frontend to turn on and off. The frontend's
 * thread's, with the CPU thread at rest for all but the first two. */

/* Those of the running game's INI files */
void libretro_cheats_load(void);
/* The codes as a cheat file of RetroArch's, named after the game, beside the system directory:
 * unless there is one */
void libretro_cheats_write_file(const char *game, size_t length);

/* No code is on */
void libretro_cheats_reset(void);
/* The code whose text is the cheat file's */
void libretro_cheats_set(const char *code, bool enabled);
/* The CPU thread's, as a title begins: the codes the frontend turned on, where this is their game;
 * false when it turned none on or off, and those its INI files turn on are to be used */
bool libretro_cheats_apply(void);
/* The game is gone */
void libretro_cheats_free(void);

RETRO_END_DECLS

#endif
