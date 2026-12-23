// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/MIOS.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/FileUtil.h"
#include "Common/Logging/Log.h"

#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/DSPEmulator.h"
#include "Core/HLE/HLE.h"
#include "Core/HW/DSP.h"
#include "Core/HW/DVD/DVDInterface.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/SystemTimers.h"
#include "Core/HW/Wiimote.h"
#include "Core/Host.h"
#include "Core/PowerPC/PPCSymbolDB.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"
#include "Core/SystemC.h"

namespace IOS::HLE::MIOS
{
static void ReinitHardware(Core::System& system)
{
  system.SetIsWii(false);

  // IOS clears mem2 and overwrites it with pseudo-random data (for security).
  auto& memory = system.GetMemory();
  std::memset(memory.exram, 0, memory.exram_size_real);
  // MIOS appears to only reset the DI and the PPC.
  // HACK However, resetting DI will reset the DTK config, which is set by the system menu
  // (and not by MIOS), causing games that use DTK to break.  Perhaps MIOS doesn't actually
  // reset DI fully, in such a way that the DTK config isn't cleared?
  // dvdi_reset_drive(&system.GetDVDInterface(), true);
  ppc_reset(system.GetPowerPC());
  Wiimote::ResetAllWiimotes();
  // Note: this is specific to Dolphin and is required because we initialised it in Wii mode.
  dsp_interface_t* const dsp = &system.GetDSP();
  dspi_reinit(dsp, config_get_bool(&MAIN_DSP_HLE));
  dsp_emu_initialize(dsp->dsp_emulator, system.IsWii(), config_get_bool(&MAIN_DSP_THREAD));

  st_change_ppc_clock(&system.GetSystemTimers(), ST_MODE_GC);
}

constexpr u32 ADDRESS_INIT_SEMAPHORE = 0x30f8;

bool Load(Core::System& system)
{
  auto& memory = system.GetMemory();

  ASSERT(core_is_cpu_thread());

  mem_write_u32(&memory, 0x00000000, ADDRESS_INIT_SEMAPHORE);
  mem_write_u32(&memory, 0x09142001, 0x3180);

  ReinitHardware(system);
  NOTICE_LOG(IOS, "Reinitialised hardware.");

  power_pc_t* const power_pc = system.GetPowerPC();
  auto& ppc_symbol_db = power_pc->symbol_db;

  // Load symbols for the IPL if they exist.
  symbol_db_clear(&ppc_symbol_db);

  const char* const maps_directory = common_file_user_path(D_MAPS_IDX);
  const size_t map_path_size = strlen(maps_directory) + sizeof("mios-ipl.map");
  char* const map_path = static_cast<char*>(std::malloc(map_path_size));
  if (map_path)
  {
    snprintf(map_path, map_path_size, "%smios-ipl.map", maps_directory);
    if (ppc_symbols_load_map(&ppc_symbol_db, map_path, false))
    {
      ::HLE::Clear();
      ::HLE::PatchFunctions(system);
    }
    std::free(map_path);
  }

  const PowerPC::CoreMode core_mode = ppc_mode(power_pc);
  ppc_set_mode(power_pc, PowerPC::CoreMode::Interpreter);

  PowerPC::PowerPCState& ppc_state = power_pc->ppc_state;
  ppc_state.msr.Hex = 0;
  ppc_state.pc = 0x3400;
  ppc_msr_updated(power_pc);

  NOTICE_LOG(IOS, "Loaded MIOS and bootstrapped PPC.");

  // IOS writes 0 to 0x30f8 before bootstrapping the PPC. Once started, the IPL eventually writes
  // 0xdeadbeef there, then waits for it to be cleared by IOS before continuing.
  while (mem_read_u32(&memory, ADDRESS_INIT_SEMAPHORE) != 0xdeadbeef)
    ppc_single_step(power_pc);
  ppc_set_mode(power_pc, core_mode);

  mem_write_u32(&memory, 0x00000000, ADDRESS_INIT_SEMAPHORE);
  NOTICE_LOG(IOS, "IPL ready.");
  system.SetIsMIOS(true);
  dvdi_update_running_game_metadata(&system.GetDVDInterface(), NULL);
  SConfig::OnTitleDirectlyBooted();
  return true;
}
}  // namespace IOS::HLE::MIOS
