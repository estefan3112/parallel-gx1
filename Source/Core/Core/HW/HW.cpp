// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/HW.h"

#include "Common/PointerWrap.h"

#include "Core/Config/MainSettings.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/HW/AudioInterface.h"
#include "Core/HW/CPU.h"
#include "Core/HW/DSP.h"
#include "Core/HW/DVD/DVDInterface.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/HSP/HSP.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/MemoryInterface.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/SI/SI.h"
#include "Core/HW/SystemTimers.h"
#include "Core/HW/VideoInterface.h"
#include "Core/HW/WII_IPC.h"
#include "Core/IOS/IOS.h"
#include "Core/State.h"
#include "Core/System.h"

namespace HW
{
void Init(Core::System& system, const sram_t* override_sram)
{
  ct_init(&system.GetCoreTiming());
  st_pre_init(&system.GetSystemTimers());


  // Init the whole Hardware
  ai_init(&system.GetAudioInterface());
  vi_init(&system.GetVideoInterface());
  si_init(&system.GetSerialInterface());
  pi_init(&system.GetProcessorInterface());
  // Needs to be initialized before Memory
  exi_init(&system.GetExpansionInterface(), override_sram);
  hsp_init(&system.GetHSP());
  mem_init(&system.GetMemory());
  mi_init(&system.GetMemoryInterface());
  dspi_init(&system.GetDSP(), config_get_bool(&Config::MAIN_DSP_HLE));
  dvdi_init(&system.GetDVDInterface());
  gp_fifo_init(&system.GetGPFifo());
  cpu_init(&system.GetCPU(),
           static_cast<enum cpu_core_kind>(config_get_int(&Config::MAIN_CPU_CORE)));
  st_init(&system.GetSystemTimers());

  if (system.IsWii())
  {
    wii_ipc_init(&system.GetWiiIPC());
    IOS::HLE::Init(system);  // Depends on Memory
  }

  mem_init_mmio(&system.GetMemory(), system);
}

void Shutdown(Core::System& system)
{
  // IOS should always be shut down regardless of IsWii because it can be running in GC mode (MIOS).
  IOS::HLE::Shutdown(system);  // Depends on Memory

  st_shutdown(&system.GetSystemTimers());
  cpu_shutdown(&system.GetCPU());
  dvdi_shutdown(&system.GetDVDInterface());
  dspi_shutdown(&system.GetDSP());
  mi_init(&system.GetMemoryInterface());
  mem_shutdown(&system.GetMemory());
  hsp_shutdown(&system.GetHSP());
  exi_shutdown(&system.GetExpansionInterface());
  si_shutdown(&system.GetSerialInterface());

  ct_shutdown(&system.GetCoreTiming());
}

void DoState(Core::System& system, pointer_wrap_t* p)
{
  mem_do_state(&system.GetMemory(), p);
  pointer_wrap_do_marker(p, "Memory");
  POINTER_WRAP_DO(p, system.GetMemoryInterface());
  pointer_wrap_do_marker(p, "MemoryInterface");
  vi_do_state(&system.GetVideoInterface(), p);
  pointer_wrap_do_marker(p, "VideoInterface");
  si_do_state(&system.GetSerialInterface(), p);
  pointer_wrap_do_marker(p, "SerialInterface");
  pi_do_state(&system.GetProcessorInterface(), p);
  pointer_wrap_do_marker(p, "ProcessorInterface");
  dspi_do_state(&system.GetDSP(), p);
  pointer_wrap_do_marker(p, "DSP");
  dvdi_do_state(&system.GetDVDInterface(), p);
  pointer_wrap_do_marker(p, "DVDInterface");
  gp_fifo_do_state(&system.GetGPFifo(), p);
  pointer_wrap_do_marker(p, "GPFifo");
  exi_do_state(&system.GetExpansionInterface(), p);
  pointer_wrap_do_marker(p, "ExpansionInterface");
  ai_do_state(&system.GetAudioInterface(), p);
  pointer_wrap_do_marker(p, "AudioInterface");
  hsp_do_state(&system.GetHSP(), p);
  pointer_wrap_do_marker(p, "HSP");

  if (system.IsWii())
  {
    wii_ipc_do_state(&system.GetWiiIPC(), p);
    pointer_wrap_do_marker(p, "IOS");
    system.GetIOS()->DoState(p);
    pointer_wrap_do_marker(p, "IOS::HLE");
  }

  pointer_wrap_do_marker(p, "WIIHW");
}
}  // namespace HW
