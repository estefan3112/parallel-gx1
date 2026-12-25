/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* Which textures the console's texture memory would hold still */
#ifndef VIDEOCOMMON_TMEM_H
#define VIDEOCOMMON_TMEM_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;

void tmem_init(void);
void tmem_do_state(struct pointer_wrap *p);

/* A texture unit's register at a BP address (TEX_UNIT_OF_ADDRESS) changed to value */
void tmem_configuration_changed(u32 bp_address, u32 value);
/* The game invalidated texture memory: all of it, whatever part it named */
void tmem_invalidate(void);

/* The unit has a texture of blocks_wide by blocks_high from now on */
void tmem_bind(u32 unit, u32 blocks_wide, u32 blocks_high, bool is_mipmapped, bool is_32_bit);
/* All those a draw uses (a bit for each unit) are bound: the ones over each other are not cached */
void tmem_finalize_binds(u32 used_textures);

/* Whether the unit's texture is all held still, and whether its registers are as they were bound */
bool tmem_is_cached(u32 unit);
bool tmem_is_valid(u32 unit);

RETRO_END_DECLS

#endif
