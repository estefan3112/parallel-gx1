/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_PPC_SYMBOL_DB_H
#define CORE_POWERPC_PPC_SYMBOL_DB_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Common/SymbolDB.h"

RETRO_BEGIN_DECLS

/* The CPU's symbols, a symbol_db_t: what boot, the map files and the ELF symbols add */

/* A function is analyzed for its size where it is new */
void ppc_symbols_add_known(symbol_db_t *db, u32 address, u32 size, const char *name,
      enum symbol_type type);

/* The symbol starting at address, or else the one address lies in, or NULL */
const symbol_t *ppc_symbols_from_addr(const symbol_db_t *db, u32 address);

/* The active title's map file, where there is one; whether the symbols changed */
bool ppc_symbols_load_map_on_boot(symbol_db_t *db);
/* The symbols of a map file; with bad, every one taken as outside RAM */
bool ppc_symbols_load_map(symbol_db_t *db, const char *filename, bool bad);

RETRO_END_DECLS

#endif
