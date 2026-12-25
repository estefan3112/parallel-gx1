/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* Writes the game's textures to the dump directory of its ID, each once */
#ifndef VIDEOCOMMON_TEXTURE_DUMPER_H
#define VIDEOCOMMON_TEXTURE_DUMPER_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"

RETRO_BEGIN_DECLS

struct gfx_texture;

/* A level of it, named as a texture pack names it; not where the directory has one of that name */
void texture_dumper_dump(const struct gfx_texture *texture, const char *name, u32 level,
      bool has_arbitrary_mips);
/* Forgets what was dumped */
void texture_dumper_free(void);

RETRO_END_DECLS

#endif
