/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/IOS/IosKernel.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/FileUtil.h"
#include "Common/Logging/LogManager.h"
#include "Common/SymbolDB.h"
#include "Core/Config/MainSettings.h"
#include "Core/DSPEmulator.h"
#include "Core/HLE/HLE.h"
#include "Core/HW/DSP.h"
#include "Core/HW/DVD/DVDInterfaceC.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/SystemTimers.h"
#include "Core/HW/Wiimote.h"
#include "Core/PowerPC/PPCSymbolDB.h"
#include "Core/PowerPC/PowerPC.h"

#define ADDRESS_INIT_SEMAPHORE 0x30f8

static void reinit_hardware(core_system_t *system)
{
   memory_manager_t *const memory = core_system_memory(system);
   dsp_interface_t *const dsp     = core_system_dsp(system);

   core_system_set_is_wii(false);

   /* IOS clears mem2 and overwrites it with pseudo-random data (for security). */
   memset(memory->exram, 0, memory->exram_size_real);
   /* MIOS appears to only reset the DI and the PPC.
    * HACK However, resetting DI will reset the DTK config, which is set by the system menu
    * (and not by MIOS), causing games that use DTK to break.  Perhaps MIOS doesn't actually
    * reset DI fully, in such a way that the DTK config isn't cleared? */
   ppc_reset(core_system_ppc(system));
   wiimotes_reset();
   /* Note: this is specific to Dolphin and is required because we initialised it in Wii mode. */
   dspi_reinit(dsp, config_get_bool(&MAIN_DSP_HLE));
   dsp_emu_initialize(dsp->dsp_emulator, false, config_get_bool(&MAIN_DSP_THREAD));

   st_change_ppc_clock(core_system_timers(system), ST_MODE_GC);
}

/* Symbols for the IPL, if there are any */
static void load_symbols(core_system_t *system)
{
   symbol_db_t *const symbols       = &core_system_ppc(system)->symbol_db;
   const char *const maps_directory = common_file_user_path(D_MAPS_IDX);
   const size_t size                = strlen(maps_directory) + sizeof("mios-ipl.map");
   char *const path                 = (char*)malloc(size);

   symbol_db_clear(symbols);
   if (!path)
      return;
   snprintf(path, size, "%smios-ipl.map", maps_directory);
   if (ppc_symbols_load_map(symbols, path, false))
   {
      hle_clear();
      hle_patch_functions(system);
   }
   free(path);
}

void ios_load_mios(core_system_t *system)
{
   memory_manager_t *const memory = core_system_memory(system);
   power_pc_t *const ppc          = core_system_ppc(system);
   enum ppc_core_mode core_mode;

   mem_write_u32(memory, 0x00000000, ADDRESS_INIT_SEMAPHORE);
   mem_write_u32(memory, 0x09142001, 0x3180);

   reinit_hardware(system);
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_IOS, __FILE__, __LINE__, "Reinitialised hardware.");

   load_symbols(system);

   core_mode = ppc_mode(ppc);
   ppc_set_mode(ppc, PPC_CORE_MODE_INTERPRETER);

   ppc->ppc_state.pc      = 0x3400;
   ppc->ppc_state.msr.Hex = 0;
   ppc_msr_updated(ppc);

   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_IOS, __FILE__, __LINE__,
         "Loaded MIOS and bootstrapped PPC.");

   /* IOS writes 0 to 0x30f8 before bootstrapping the PPC. Once started, the IPL eventually writes
    * 0xdeadbeef there, then waits for it to be cleared by IOS before continuing. */
   while (mem_read_u32(memory, ADDRESS_INIT_SEMAPHORE) != 0xdeadbeef)
      ppc_single_step(ppc);
   ppc_set_mode(ppc, core_mode);

   mem_write_u32(memory, 0x00000000, ADDRESS_INIT_SEMAPHORE);
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_IOS, __FILE__, __LINE__, "IPL ready.");
   core_system_set_is_mios(true);
   dvdi_update_running_game_metadata(core_system_dvd_interface(system), NULL);
   core_on_title_directly_booted(system);
}
