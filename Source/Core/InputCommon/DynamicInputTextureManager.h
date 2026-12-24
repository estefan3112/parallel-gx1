/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef INPUTCOMMON_DYNAMIC_INPUT_TEXTURE_MANAGER_H
#define INPUTCOMMON_DYNAMIC_INPUT_TEXTURE_MANAGER_H

#include <stddef.h>

#include <retro_common_api.h>

#include "InputCommon/DynamicInputTextures/DITConfiguration.h"

RETRO_BEGIN_DECLS

struct ini_data;

/* The running game's dynamic input texture packs; all zeroes is none */
typedef struct dit_manager
{
   dit_configuration_t *configs;
   size_t count;
} dit_manager_t;

/* Reads the packs for the running game, dropping those read before */
void dit_manager_load(dit_manager_t *manager);
void dit_manager_free(dit_manager_t *manager);
/* Writes the textures the controllers' mapping in file makes into the hires textures folder */
void dit_manager_generate(const dit_manager_t *manager, const struct ini_data *file,
                          const char *const *controller_names, size_t controller_count);

RETRO_END_DECLS

#endif
