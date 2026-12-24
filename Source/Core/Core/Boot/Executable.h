/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_BOOT_EXECUTABLE_H
#define CORE_BOOT_EXECUTABLE_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/RFile.h"
#include "Common/SymbolDB.h"
#include "Core/HW/MemmapC.h"

RETRO_BEGIN_DECLS

/* The programs the emulated CPU can start with: a DOL or an ELF, read where it lies */

typedef enum executable_kind
{
   EXECUTABLE_NONE = 0, /* not a valid one */
   EXECUTABLE_DOL,
   EXECUTABLE_ELF
} executable_kind_t;

typedef struct executable
{
   executable_kind_t kind;
   const uint8_t *data; /* lent, from the file or the caller */
   size_t size;
   rfile_loan_t file; /* where there is one */
   uint32_t entry_point;
   bool is_ancast; /* a DOL that is a signed image of the Wii U's Wii mode */
} executable_t;

/* Where an ancast image is started, past its header */
#define EXECUTABLE_ANCAST_ENTRY 0x81330100u

/* Whether it is a valid one of that kind; executable_close afterwards in either case */
bool executable_open(executable_t *exe, executable_kind_t kind, const char *path);
/* The same for the size bytes at data, which stay there until the close */
bool executable_open_memory(executable_t *exe, executable_kind_t kind, const uint8_t *data,
      size_t size);
void executable_close(executable_t *exe);

/* Whether it uses what only a Wii's CPU has */
bool executable_is_wii(const executable_t *exe);
/* Puts it in memory. only_in_mem1 leaves out what is not to go there. */
bool executable_load(const executable_t *exe, memory_manager_t *memory, bool only_in_mem1);
/* Whether it has symbols, added to db then */
bool executable_load_symbols(const executable_t *exe, symbol_db_t *db);

/* The two kinds' own (Dol.c, Elf.c), for the above */
bool dol_parse(executable_t *exe);
bool dol_is_wii(const executable_t *exe);
bool dol_load(const executable_t *exe, memory_manager_t *memory, bool only_in_mem1);
bool elf_parse(executable_t *exe);
bool elf_is_wii(const executable_t *exe);
bool elf_load(const executable_t *exe, memory_manager_t *memory, bool only_in_mem1);
bool elf_load_symbols(const executable_t *exe, symbol_db_t *db);
/* Whether PowerPC code moves something from HID4, which a GameCube has not */
bool executable_code_uses_hid4(const uint8_t *code, size_t size);

RETRO_END_DECLS

#endif
