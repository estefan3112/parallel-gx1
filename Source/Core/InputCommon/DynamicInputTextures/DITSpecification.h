/* Copyright 2021 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef INPUTCOMMON_DIT_SPECIFICATION_H
#define INPUTCOMMON_DIT_SPECIFICATION_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "InputCommon/DynamicInputTextures/DITData.h"

RETRO_BEGIN_DECLS

/* Reads json_file, a specification 1 dynamic input texture file, adding its textures to
 * *textures (*count of them, realloc'd); the images it names are under base_path. False, with
 * the reason logged, where it is not one: textures read before the fault are kept, as before. */
bool dit_load_specification(const char *json_file, dit_data_t **textures, size_t *count,
                            const char *base_path);

RETRO_END_DECLS

#endif
