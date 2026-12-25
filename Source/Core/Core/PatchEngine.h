/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_PATCH_ENGINE_H
#define CORE_PATCH_ENGINE_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

/* The game's memory patches, those of its INI files and the built-in ones, and its cheats. All of
 * this is the CPU thread's, or before there is one. */

/* None, from here on */
void patch_engine_shutdown(void);
/* Those of the title that runs now, in place of the last one's */
void patch_engine_reload(core_system_t *system);
/* Once a field: the patches and cheats that are on. False where the CPU is in no state for them
 * now, and it is to be tried again soon. */
bool patch_engine_apply_frame_patches(core_system_t *system);

/* The low size bytes of value, 1, 2 or 4, written to memory where they are not there yet, and the
 * instructions there are read anew. Not outside of RAM. */
void patch_engine_write(uint32_t address, uint32_t value, unsigned size);

RETRO_END_DECLS

#endif
