/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/Debugger/Debugger_SymbolMap.h"

#include <string.h>

#include "Common/CommonTypes.h"
#include "Common/Logging/LogC.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PPCSymbolDB.h"
#include "Core/PowerPC/PowerPC.h"

/* Returns true if the address is not a valid RAM address or NULL. */
static bool is_stack_bottom(u32 addr)
{
   return !addr || !mmu_host_is_ram_address(addr);
}

/* The name of the symbol holding addr, or " --- " */
static const char *get_description(const symbol_db_t *symbols, u32 addr)
{
   const symbol_t *symbol = ppc_symbols_from_addr(symbols, addr);
   return symbol && symbol->name ? symbol->name : " --- ";
}

void debugger_print_callstack(core_system_t *system, int type, int level)
{
   const power_pc_t *ppc      = core_system_ppc(system);
   const ppc_state_t *state   = &ppc->ppc_state;
   const symbol_db_t *symbols = &ppc->symbol_db;
   const char *lr_desc        = get_description(symbols, LR(*state));
   u32 addr;
   int count;

   common_log(level, type, __FILE__, __LINE__, "== STACK TRACE - SP = %08x ==", state->gpr[1]);

   if (LR(*state) == 0)
      common_log(level, type, __FILE__, __LINE__, " LR = 0 - this is bad");

   if (strcmp(lr_desc, get_description(symbols, state->pc)) != 0)
      common_log(level, type, __FILE__, __LINE__, " * %s  [ LR = %08x ]", lr_desc, LR(*state));

   if (is_stack_bottom(state->gpr[1]))
      return;

   addr = mmu_host_read_u32(state->gpr[1]); /* SP */

   /* Walk the stack chain */
   for (count = 0; !is_stack_bottom(addr + 4) && count < 20; ++count)
   {
      const u32 func_addr   = mmu_host_read_u32(addr + 4);
      const char *func_desc = get_description(symbols, func_addr);
      if (!*func_desc || !strcmp(func_desc, "Invalid"))
         func_desc = "(unknown)";
      common_log(level, type, __FILE__, __LINE__, " * %s [ addr = %08x ]", func_desc, func_addr);

      if (is_stack_bottom(addr))
         break;

      addr = mmu_host_read_u32(addr);
   }
}
