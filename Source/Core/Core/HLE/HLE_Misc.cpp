// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HLE/HLE_Misc.h"

#include "Common/CommonTypes.h"
#include "Core/Core.h"
#include "Core/GeckoCode.h"
#include "Core/HW/CPU.h"
#include "Core/HW/DSP.h"
#include "Core/HW/DVD/DVDThread.h"
#include "Core/HW/Memmap.h"
#include "Core/Host.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"
#include "DolphinLibretro/Common/PatchManager.h"

namespace HLE_Misc
{
// If you just want to kill a function, one of the three following are usually appropriate.
// According to the PPC ABI, the return value is always in r3.
void UnimplementedFunction()
{
  auto& system = Core::System::GetInstance();
  auto& ppc_state = system.GetPPCState();
  ppc_state.npc = LR(ppc_state);
}

void HBReload()
{
  // There isn't much we can do. Just stop cleanly.
  auto& system = Core::System::GetInstance();
  cpu_break(&system.GetCPU());
  Host_Message(HostMessageID::WMUserStop);
}

void GeckoCodeHandlerICacheFlush()
{
  auto& system = Core::System::GetInstance();
  auto& ppc_state = system.GetPPCState();
  jit_interface_t* const jit_interface = system.GetJitInterface();

  // Work around the codehandler not properly invalidating the icache, but
  // only the first few frames.
  // (Project M uses a conditional to only apply patches after something has
  // been read into memory, or such, so we do the first 5 frames.  More
  // robust alternative would be to actually detect memory writes, but that
  // would be even uglier.)
  u32 gch_gameid = mmu_host_read_u32(Gecko::INSTALLER_BASE_ADDRESS);
  if (gch_gameid - Gecko::MAGIC_GAMEID == 5)
  {
    return;
  }
  else if (gch_gameid - Gecko::MAGIC_GAMEID > 5)
  {
    gch_gameid = Gecko::MAGIC_GAMEID;
  }
  mmu_host_write_u32(gch_gameid + 1, Gecko::INSTALLER_BASE_ADDRESS);

  ppc_icache_reset(&ppc_state.iCache, jit_interface);
}

// Because Dolphin messes around with the CPU state instead of patching the game binary, we
// need a way to branch into the GCH from an arbitrary PC address. Branching is easy, returning
// back is the hard part. This HLE function acts as a trampoline that restores the original LR, SP,
// and PC before the magic, invisible BL instruction happened.
void GeckoReturnTrampoline()
{
  auto& system = Core::System::GetInstance();
  auto& ppc_state = system.GetPPCState();

  // Stack frame is built in GeckoCode.cpp, Gecko::RunCodeHandler.
  const u32 SP = ppc_state.gpr[1];
  ppc_state.gpr[1] = mmu_host_read_u32(SP + 8);
  ppc_state.npc = mmu_host_read_u32(SP + 12);
  LR(ppc_state) = mmu_host_read_u32(SP + 16);
  ppc_state.cr.Set(mmu_host_read_u32(SP + 20));
  for (int i = 0; i < 14; ++i)
  {
    ppc_state.ps[i].SetBoth(mmu_host_read_u64(SP + 24 + 2 * i * sizeof(u64)),
                            mmu_host_read_u64(SP + 24 + (2 * i + 1) * sizeof(u64)));
  }
}

void PatchManagerTrap()
{
  auto& ppc_state = Core::System::GetInstance().GetPPCState();
  ppc_state.npc = patch_manager_trap(ppc_state.gpr, LR(ppc_state));
}
}  // namespace HLE_Misc

/* The Patch Manager trap's view of the machine */
extern "C" uint32_t patch_manager_read32(uint32_t address)
{
  return mmu_host_read_u32(address);
}

extern "C" void patch_manager_write32(uint32_t address, uint32_t value)
{
  mmu_host_write_u32(value, address);
}

extern "C" uint8_t* patch_manager_main_ram(uint32_t address, uint32_t length)
{
  const memory_manager_t& memory = Core::System::GetInstance().GetMemory();
  /* main memory's cached and uncached views */
  const uint32_t physical = address & 0x3FFFFFFFu;

  if ((address >> 30) < 2 || !memory.ram || physical >= memory.ram_size ||
      length > memory.ram_size - physical)
    return NULL;
  return memory.ram + physical;
}

extern "C" uint8_t* patch_manager_aram(uint32_t address, uint32_t length)
{
  const dsp_interface_t& dsp = Core::System::GetInstance().GetDSP();

  if (dsp.aram.wii_mode || !dsp.aram.ptr || address >= dsp.aram.size ||
      length > dsp.aram.size - address)
    return NULL;
  return dsp.aram.ptr + address;
}

extern "C" void patch_manager_main_ram_written(uint32_t address, uint32_t length)
{
  auto& system = Core::System::GetInstance();
  uint32_t line;

  if (!system.GetPPCState().m_enable_dcache || !length)
    return;
  for (line = address & ~31u; line - (address & ~31u) < length + (address & 31u); line += 32)
    mmu_invalidate_dcache_line(&system.GetMMU(), line);
}

extern "C" int patch_manager_read_image(uint8_t* to, uint64_t offset, uint32_t length)
{
  return dvdt_read_now(&Core::System::GetInstance().GetDVDThread(), to, offset, length) ? 1 : 0;
}
