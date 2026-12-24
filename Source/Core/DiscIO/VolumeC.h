/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DISCIO_VOLUME_C_H
#define DISCIO_VOLUME_C_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "DiscIO/Enums.h"

RETRO_BEGIN_DECLS

/* A disc or a WAD, for C: it is a DiscIO::Volume (Volume.h) */
typedef struct disc_volume disc_volume_t;

/* The disc or the WAD at path, closed with disc_volume_close; NULL when it is not one */
disc_volume_t *disc_volume_open_disc(const char *path);
disc_volume_t *disc_volume_open_wad(const char *path);
/* NULL is let be */
void disc_volume_close(disc_volume_t *volume);

disc_region_t disc_volume_region(const disc_volume_t *volume);
disc_platform_t disc_volume_platform(const disc_volume_t *volume);
/* Into out, cut to size */
void disc_volume_game_id(const disc_volume_t *volume, char *out, size_t size);

RETRO_END_DECLS

#endif
