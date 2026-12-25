/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_ACTION_REPLAY_H
#define CORE_ACTION_REPLAY_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

struct ini_data;

typedef struct ar_line
{
   uint32_t command;
   uint32_t value;
} ar_line_t;

/* An Action Replay code of the game's INI files: its name and its decrypted lines, of which it has
 * one at least */
typedef struct ar_code
{
   char *name;
   ar_line_t *lines;
   uint32_t num_lines;
   uint32_t capacity;
   bool enabled;
} ar_code_t;

/* All zeroes is an empty list */
typedef struct ar_code_list
{
   ar_code_t *codes;
   uint32_t count;
   uint32_t capacity;
} ar_code_list_t;

/* The codes of both files, in place of those the list has */
void ar_load_codes(ar_code_list_t *list, const struct ini_data *defaults,
      const struct ini_data *user);
void ar_free_codes(ar_code_list_t *list);
/* One more line behind the code's; dropped when out of memory */
void ar_code_add_line(ar_code_t *code, uint32_t command, uint32_t value);

/* All below on the CPU thread. The enabled codes run from here on, and no others: with cheats
 * turned off, or list NULL, none. They are read where they are, so the list is to stay as it is but
 * for what is enabled. */
void ar_set_active_codes(const ar_code_list_t *list);
uint32_t ar_num_active_codes(void);
/* Runs each of them; one that fails does not run again */
void ar_run_active_codes(void);

RETRO_END_DECLS

#endif
