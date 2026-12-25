/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HLE_HLE_H
#define CORE_HLE_HLE_H

#include <stdint.h>

#include <retro_common_api.h>

#include "Core/PowerPC/PowerPCC.h"
#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

struct symbol_db;

/* Functions of the game that the core emulates. All of this is the CPU thread's. */
enum hle_hook_type
{
   HLE_HOOK_NONE = 0,
   HLE_HOOK_START,  /* Hook the beginning of the function and execute the function afterwards */
   HLE_HOOK_REPLACE /* Replace the function with the HLE version */
};

/* Hooks the functions the CPU's symbols name, in place of those it hooked before */
void hle_patch_functions(core_system_t *system);
void hle_clear(void);
/* Every hook anew: those at fixed addresses, and hle_patch_functions */
void hle_reload(core_system_t *system);

/* The instruction at address is the start of the function of that name from here on */
void hle_patch(core_system_t *system, uint32_t address, const char *name);
/* No instruction is, any more */
void hle_unpatch(core_system_t *system, const char *name);

/* How the CPU, run in this mode, is to take the function starting at address, and for any but
 * HLE_HOOK_NONE, what to give hle_execute for it */
enum hle_hook_type hle_try_replace_function(const struct symbol_db *symbols, uint32_t address,
      enum ppc_core_mode mode, uint32_t *hook_index);
/* The JITs' code calls it too */
void hle_execute(uint32_t hook_index);

RETRO_END_DECLS

#endif
