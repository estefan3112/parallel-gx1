/* Copyright 2020 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_CHEAT_CODES_H
#define CORE_CHEAT_CODES_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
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

/* What the readers of the codes share. Room for one more item behind the count there are, of size
 * bytes each: the items, moved where there was none, or NULL, with them as they were. */
void *cheat_codes_grow(void *items, uint32_t count, uint32_t *capacity, size_t size);
/* A terminated copy, from malloc */
char *cheat_codes_copy_text(const char *text, size_t length);
/* The next field of a line, which goes past it; fields are one separator or more apart */
bool cheat_codes_next_field(const char **text, size_t *length, char separator, const char **field,
      size_t *field_length);
/* A field that is all hexadecimal digits, of 32 bits */
bool cheat_codes_parse_hex(const char *field, size_t length, uint32_t *value);

RETRO_END_DECLS

#endif
