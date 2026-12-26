/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_SYMBOL_DB_H
#define COMMON_SYMBOL_DB_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* A generic symbol map, for the CPU's to build on. */

enum symbol_type
{
   SYMBOL_FUNCTION = 0,
   SYMBOL_DATA
};

/* Plain data: the database owns the names and frees them. */
typedef struct symbol
{
   char *name;
   uint32_t function_name_length; /* the stripped function name is the start of name */
   uint32_t address;
   uint32_t size;
   enum symbol_type type;
   bool analyzed;
} symbol_t;

/* Sets the name to a copy of name; keeps the old one when out of memory */
void symbol_rename(symbol_t *symbol, const char *name);
/* Whether the stripped function name, the name up to a '(' or ' ', is name's length chars */
bool symbol_has_function_name(const symbol_t *symbol, const char *function_name,
      size_t length);

/* Symbols sorted by address, with no two at one address; all zeroes is an empty list */
typedef struct symbol_list
{
   symbol_t *symbols;
   uint32_t count;
   uint32_t capacity;
} symbol_list_t;

/* The symbol at address, made with the name, empty but for it, when *inserted; NULL when out of
 * memory. Pointers into the list last until the next insertion or symbol_list_free(). */
symbol_t *symbol_list_find_or_insert(symbol_list_t *list, uint32_t address, const char *name,
      bool *inserted);
/* Where address is, or would be inserted */
uint32_t symbol_list_lower_bound(const symbol_list_t *list, uint32_t address);
void symbol_list_free(symbol_list_t *list);

/* Used by the emulation (CPU) thread alone: boot fills it before that thread runs, and every
 * later reader and writer (HLE, the JIT, the interpreter, the debugger stub) runs on it. All
 * zeroes is an empty database. */
typedef struct symbol_db
{
   symbol_list_t functions;
   char *map_name; /* owned; the map file the symbols came from */
} symbol_db_t;

void symbol_db_init(symbol_db_t *db);
void symbol_db_deinit(symbol_db_t *db);

/* The first symbol at or after index start whose stripped function name is the length chars of
 * function_name, or NULL; *found_index tells where it was */
const symbol_t *symbol_db_find_function_name(const symbol_db_t *db, const char *function_name,
      size_t length, uint32_t start, uint32_t *found_index);

bool symbol_db_is_empty(const symbol_db_t *db);
/* Whether there were symbols to clear */
bool symbol_db_clear(symbol_db_t *db);

RETRO_END_DECLS

#endif
