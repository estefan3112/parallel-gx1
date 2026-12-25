/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_GECKO_CODE_H
#define CORE_GECKO_CODE_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

struct ini_data;

typedef struct gecko_line
{
   char *text; /* as written */
   uint32_t words[2];
} gecko_line_t;

/* A Gecko code of the game's INI files: its name and its lines, of which it has one at least */
typedef struct gecko_code
{
   char *name;
   gecko_line_t *lines;
   uint32_t num_lines;
   uint32_t capacity;
   bool enabled;
} gecko_code_t;

/* All zeroes is an empty list */
typedef struct gecko_code_list
{
   gecko_code_t *codes;
   uint32_t count;
   uint32_t capacity;
} gecko_code_list_t;

/* The codes of both files, in place of those the list has */
void gecko_load_codes(gecko_code_list_t *list, const struct ini_data *defaults,
      const struct ini_data *user);
void gecko_free_codes(gecko_code_list_t *list);

/* Whether the code handler runs in the game; without it, Gecko codes do not apply */
void gecko_set_code_handler_enabled(bool enabled);

/* All below on the CPU thread. The enabled codes run from here on, and no others: with cheats
 * turned off, or list NULL, none. They are read where they are, so the list is to stay as it is but
 * for what is enabled. */
void gecko_set_active_codes(const gecko_code_list_t *list);
uint32_t gecko_num_active_codes(void);
/* Has the CPU go through the code handler, which is installed when there are codes, before it goes
 * on */
void gecko_run_code_handler(void);

RETRO_END_DECLS

#endif
