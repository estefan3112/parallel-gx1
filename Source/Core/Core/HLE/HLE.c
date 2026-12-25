/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HLE/HLE.h"

#include <stdlib.h>
#include <string.h>

#include "Common/Logging/LogManager.h"
#include "Common/MsgHandler.h"
#include "Common/SymbolDB.h"
#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
#include "Core/GeckoCodeHandler.h"
#include "Core/HLE/HLE_Misc.h"
#include "Core/HLE/HLE_OS.h"
#include "Core/HW/Memmap.h"
#include "Core/PowerPC/PPCSymbolDB.h"
#include "DolphinLibretro/Common/PatchManager.h"

enum hook_flag
{
   HOOK_GENERIC = 0, /* Miscellaneous function */
   HOOK_DEBUG,       /* Debug output function */
   HOOK_FIXED        /* An arbitrary hook mapped to a fixed address instead of a symbol */
};

/* The hooked addresses and their hook indexes, sorted by address */
typedef struct hooked_address
{
   uint32_t address;
   uint32_t index;
} hooked_address_t;

static hooked_address_t *s_hooked;
static uint32_t s_hooked_count;
static uint32_t s_hooked_capacity;

static const struct
{
   const char *name;
   void (*function)(void);
   enum hle_hook_type type;
   enum hook_flag flag;
} s_hooks[] = {
   /* Placeholder: 0 is the "non-existent function" index */
   { "FAKE_TO_SKIP_0", hle_unimplemented_function, HLE_HOOK_REPLACE, HOOK_GENERIC },

   /* Name doesn't matter, installed in boot_up() */
   { "HBReload", hle_hb_reload, HLE_HOOK_REPLACE, HOOK_FIXED },

   /* Debug/OS Support */
   { "OSPanic", hle_os_panic, HLE_HOOK_REPLACE, HOOK_DEBUG },

   /* This needs to be put before vprintf (because vprintf is called indirectly by this) */
   { "JUTWarningConsole_f", hle_debug_print, HLE_HOOK_START, HOOK_DEBUG },

   { "OSReport", hle_debug_print, HLE_HOOK_START, HOOK_DEBUG },
   { "DEBUGPrint", hle_debug_print, HLE_HOOK_START, HOOK_DEBUG },
   { "WUD_DEBUGPrint", hle_debug_print, HLE_HOOK_START, HOOK_DEBUG },
   { "__DSP_debug_printf", hle_debug_print, HLE_HOOK_START, HOOK_DEBUG },
   { "vprintf", hle_debug_vprint, HLE_HOOK_START, HOOK_DEBUG },
   { "printf", hle_debug_print, HLE_HOOK_START, HOOK_DEBUG },
   { "vdprintf", hle_vdprintf, HLE_HOOK_START, HOOK_DEBUG },
   { "dprintf", hle_dprintf, HLE_HOOK_START, HOOK_DEBUG },
   { "vfprintf", hle_vfprintf, HLE_HOOK_START, HOOK_DEBUG },
   { "fprintf", hle_fprintf, HLE_HOOK_START, HOOK_DEBUG },
   { "nlPrintf", hle_debug_print, HLE_HOOK_START, HOOK_DEBUG },
   { "DWC_Printf", hle_debug_print, HLE_HOOK_START, HOOK_DEBUG },
   { "RANK_Printf", hle_debug_print, HLE_HOOK_START, HOOK_DEBUG },
   /* gcc-optimized printf? */
   { "puts", hle_debug_print, HLE_HOOK_START, HOOK_DEBUG },
   /* used for early init things (normally) */
   { "___blank", hle_debug_print, HLE_HOOK_START, HOOK_DEBUG },
   /* used by sysmenu (+more?) */
   { "__write_console", hle_write_console, HLE_HOOK_START, HOOK_DEBUG },

   { "GeckoCodehandler", hle_gecko_code_handler, HLE_HOOK_START, HOOK_FIXED },
   { "GeckoHandlerReturnTrampoline", hle_gecko_return, HLE_HOOK_REPLACE, HOOK_FIXED },
   /* apploader needs OSReport-like function */
   { "AppLoaderReport", hle_debug_print, HLE_HOOK_START, HOOK_FIXED },
   { "PatchManagerTrap", hle_patch_manager_trap, HLE_HOOK_REPLACE, HOOK_FIXED }
};

#define NUM_HOOKS (sizeof(s_hooks) / sizeof(s_hooks[0]))

/* The first slot whose address is not below address */
static uint32_t find_slot(uint32_t address)
{
   uint32_t low  = 0;
   uint32_t high = s_hooked_count;
   while (low < high)
   {
      const uint32_t mid = low + (high - low) / 2;
      if (s_hooked[mid].address < address)
         low = mid + 1;
      else
         high = mid;
   }
   return low;
}

static void set_hook(power_pc_t *ppc, uint32_t address, uint32_t index)
{
   const uint32_t slot = find_slot(address);
   if (slot == s_hooked_count || s_hooked[slot].address != address)
   {
      if (s_hooked_count == s_hooked_capacity)
      {
         const uint32_t capacity = s_hooked_capacity ? s_hooked_capacity * 2 : 256;
         hooked_address_t *const grown =
            (hooked_address_t*)realloc(s_hooked, capacity * sizeof(*grown));
         if (!grown)
            return;
         s_hooked          = grown;
         s_hooked_capacity = capacity;
      }
      memmove(s_hooked + slot + 1, s_hooked + slot, (s_hooked_count - slot) * sizeof(*s_hooked));
      s_hooked[slot].address = address;
      s_hooked_count++;
   }
   s_hooked[slot].index = index;
   ppc_invalidate_instruction(ppc, address);
}

static uint32_t hook_named(const char *name)
{
   uint32_t i;
   for (i = 1; i < NUM_HOOKS; i++)
   {
      if (!strcmp(s_hooks[i].name, name))
         return i;
   }
   return 0;
}

void hle_patch(core_system_t *system, uint32_t address, const char *name)
{
   const uint32_t index = hook_named(name);
   if (index)
      set_hook(core_system_ppc(system), address, index);
}

void hle_unpatch(core_system_t *system, const char *name)
{
   const uint32_t index = hook_named(name);
   uint32_t kept        = 0;
   uint32_t i;
   for (i = 0; i < s_hooked_count; i++)
   {
      if (s_hooked[i].index == index)
         ppc_invalidate_instruction(core_system_ppc(system), s_hooked[i].address);
      else
         s_hooked[kept++] = s_hooked[i];
   }
   s_hooked_count = kept;
}

static void patch_fixed_functions(core_system_t *system)
{
   uint32_t trap;

   /* MIOS puts patch data in low MEM1 (0x1800-0x3000) for its own use.
    * Overwriting data in this range can cause the IPL to crash when launching games
    * that get patched by MIOS. See https://bugs.dolphin-emu.org/issues/11952 for more info.
    * Not applying the Gecko HLE patches means that Gecko codes will not work under MIOS,
    * but this is better than the alternative of having specific games crash. */
   if (core_system_is_mios())
      return;

   /* HLE jump to loader (homebrew).  Disabled when Gecko is active as it interferes with the code
    * handler */
   if (!config_get_bool(&MAIN_ENABLE_CHEATS))
   {
      hle_patch(system, 0x80001800, "HBReload");
      mem_copy_to_emu(core_system_memory(system), 0x00001804, "STUBHAXX", 8);
   }

   /* Not part of the binary itself, but either we or Gecko OS might insert
    * this, and it doesn't clear the icache properly. */
   hle_patch(system, GECKO_ENTRY_POINT, "GeckoCodehandler");
   /* This has to always be installed even if cheats are not enabled because of the possibility of
    * loading a savestate where PC is inside the code handler while cheats are disabled. */
   hle_patch(system, GECKO_HLE_TRAMPOLINE_ADDRESS, "GeckoHandlerReturnTrampoline");

   /* The Patch Manager's trap, where a patch turned on calls it */
   trap = patch_manager_trap_address(core_game_enter()->id);
   core_game_exit();
   if (trap)
      hle_patch(system, trap, "PatchManagerTrap");
}

void hle_patch_functions(core_system_t *system)
{
   power_pc_t *const ppc           = core_system_ppc(system);
   const symbol_db_t *const symbols = ppc_symbols(ppc);
   uint32_t kept                   = 0;
   uint32_t i;

   /* Remove all hooks that aren't fixed address hooks */
   for (i = 0; i < s_hooked_count; i++)
   {
      if (s_hooks[s_hooked[i].index].flag != HOOK_FIXED)
         ppc_invalidate_instruction(ppc, s_hooked[i].address);
      else
         s_hooked[kept++] = s_hooked[i];
   }
   s_hooked_count = kept;

   for (i = 1; i < NUM_HOOKS; i++)
   {
      const char *const name = s_hooks[i].name;
      uint32_t index         = 0;
      const symbol_t *symbol;

      /* Fixed hooks don't map to symbols */
      if (s_hooks[i].flag == HOOK_FIXED)
         continue;
      while ((symbol = symbol_db_find_function_name(symbols, name, strlen(name), index, &index)))
      {
         uint32_t offset;
         for (offset = 0; offset < symbol->size; offset += 4)
            set_hook(ppc, symbol->address + offset, i);
         common_log(COMMON_LOG_LINFO, COMMON_LOG_OSHLE, __FILE__, __LINE__, "Patching %s %08x",
               name, (unsigned)symbol->address);
         index++;
      }
   }
}

void hle_clear(void)
{
   free(s_hooked);
   s_hooked          = NULL;
   s_hooked_count    = 0;
   s_hooked_capacity = 0;
}

void hle_reload(core_system_t *system)
{
   hle_clear();
   patch_fixed_functions(system);
   hle_patch_functions(system);
}

void hle_execute(uint32_t hook_index)
{
   hook_index &= 0xfffff;
   if (hook_index > 0 && hook_index < NUM_HOOKS)
      s_hooks[hook_index].function();
   else
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "HLE system tried to call an undefined HLE function %u.", (unsigned)hook_index);
}

enum hle_hook_type hle_try_replace_function(const struct symbol_db *symbols, uint32_t address,
      enum ppc_core_mode mode, uint32_t *hook_index)
{
   const uint32_t slot = find_slot(address);
   uint32_t index;

   if (slot == s_hooked_count || s_hooked[slot].address != address)
      return HLE_HOOK_NONE;
   index = s_hooked[slot].index;

   /* Fixed hooks use a fixed address and don't patch the whole function */
   if (s_hooks[index].flag != HOOK_FIXED)
   {
      const symbol_t *symbol;
      if (s_hooks[index].flag == HOOK_DEBUG && mode != PPC_CORE_MODE_INTERPRETER)
         return HLE_HOOK_NONE;
      symbol = ppc_symbols_from_addr(symbols, address);
      if (!symbol || symbol->address != address)
         return HLE_HOOK_NONE;
   }

   *hook_index = index;
   return s_hooks[index].type;
}
