/* Copyright 2020 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_CHEAT_CODES_H
#define CORE_CHEAT_CODES_H

#include <stddef.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

struct ini_data;

/* The codes a game's INI file names in section_Enabled are turned on, then those it names in
 * section_Disabled are turned off; a code is named by a "$name" line. The codes are count structs
 * of stride bytes, each holding its name (a char*, which may be NULL) at name_offset and whether it
 * is on (a bool) at enabled_offset. */
void cheat_codes_read_enabled(const struct ini_data *ini, const char *section, void *codes,
      size_t count, size_t stride, size_t name_offset,
      size_t enabled_offset);

RETRO_END_DECLS

#endif
