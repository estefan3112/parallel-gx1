/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DOLPHIN_LIBRETRO_DISKS_H
#define DOLPHIN_LIBRETRO_DISKS_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The discs of the game, and the frontend changing them (its disk control interface) */

/* Hands the frontend the interface */
void libretro_disks_init(void);
/* The disc the frontend asked to start on goes, too */
void libretro_disks_deinit(void);
/* The game's discs are forgotten */
void libretro_disks_reset(void);

/* path is copied in at the end of the list; false out of memory */
bool libretro_disks_append(const char *path);
/* The disc to start on, now the list is known: the one the frontend asked for when its index and
 * path still match the list, else the first. It is the one in the drive from here on, and the
 * request is used up either way. */
unsigned libretro_disks_take_initial(void);

RETRO_END_DECLS

#endif
