/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_WIDESCREEN_H
#define VIDEOCOMMON_WIDESCREEN_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

struct pointer_wrap;

/* Whether the game's picture is 4:3 or 16:9: a Wii game is told by the console's setting, a
 * GameCube game by the projections it draws with. Other aspect ratios are not told apart. */

void widescreen_init(void);
void widescreen_free(void);
/* Between the two */
bool widescreen_active(void);
void widescreen_do_state(struct pointer_wrap *p);

/* Whether the game seems to be running in widescreen, or is forced to */
bool widescreen_is_game_widescreen(void);

RETRO_END_DECLS

#endif
