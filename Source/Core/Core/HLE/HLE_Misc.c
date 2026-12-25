/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HLE/HLE_Misc.h"

#include <stddef.h>

#include "Core/GeckoCodeHandler.h"
#include "Core/HW/CPU.h"
#include "Core/HW/DSP.h"
#include "Core/HW/DVD/DVDInterfaceC.h"
#include "Core/HW/Memmap.h"
#include "Core/Host.h"
#include "Core/PowerPC/MMUC.h"
#include "Core/PowerPC/PowerPCC.h"
#include "Core/SystemC.h"
#include "DolphinLibretro/Common/PatchManager.h"

/* If you just want to kill a function, one of the three following are usually appropriate.
 * According to the PPC ABI, the return value is always in r3. */
void hle_unimplemented_function(void)
{
   power_pc_t *const ppc = core_system_ppc(core_system_instance());
   ppc_set_npc(ppc, ppc_get_lr(ppc));
}

void hle_hb_reload(void)
{
   /* There isn't much we can do. Just stop cleanly. */
   cpu_break(core_system_cpu(core_system_instance()));
   host_stop();
}

void hle_gecko_code_handler(void)
{
   /* Work around the codehandler not properly invalidating the icache, but
    * only the first few frames.
    * (Project M uses a conditional to only apply patches after something has
    * been read into memory, or such, so we do the first 5 frames.  More
    * robust alternative would be to actually detect memory writes, but that
    * would be even uglier.) */
   uint32_t frame = mmu_host_read_u32(GECKO_INSTALLER_BASE_ADDRESS) - GECKO_MAGIC_GAMEID;
   if (frame == 5)
      return;
   if (frame > 5)
      frame = 0;
   mmu_host_write_u32(GECKO_MAGIC_GAMEID + frame + 1, GECKO_INSTALLER_BASE_ADDRESS);

   ppc_invalidate_instructions(core_system_ppc(core_system_instance()));
}

/* Because Dolphin messes around with the CPU state instead of patching the game binary, we
 * need a way to branch into the GCH from an arbitrary PC address. Branching is easy, returning
 * back is the hard part. This HLE function acts as a trampoline that restores the original LR, SP,
 * and PC before the magic, invisible BL instruction happened. */
void hle_gecko_return(void)
{
   /* Stack frame is built in GeckoCode.cpp, Gecko::RunCodeHandler. */
   power_pc_t *const ppc = core_system_ppc(core_system_instance());
   uint32_t *const gprs  = ppc_gprs(ppc);
   const uint32_t sp     = gprs[1];
   unsigned i;

   gprs[1] = mmu_host_read_u32(sp + 8);
   ppc_set_npc(ppc, mmu_host_read_u32(sp + 12));
   ppc_set_lr(ppc, mmu_host_read_u32(sp + 16));
   ppc_set_cr(ppc, mmu_host_read_u32(sp + 20));
   for (i = 0; i < 14; i++)
   {
      const uint32_t pair = sp + 24 + i * 16;
      const uint64_t ps0  = mmu_host_read_u64(pair);
      ppc_set_ps(ppc, i, ps0, mmu_host_read_u64(pair + 8));
   }
}

void hle_patch_manager_trap(void)
{
   power_pc_t *const ppc = core_system_ppc(core_system_instance());
   ppc_set_npc(ppc, patch_manager_trap(ppc_gprs(ppc), ppc_get_lr(ppc)));
}

/* The Patch Manager trap's view of the machine */
uint32_t patch_manager_read32(uint32_t address)
{
   return mmu_host_read_u32(address);
}

void patch_manager_write32(uint32_t address, uint32_t value)
{
   mmu_host_write_u32(value, address);
}

uint8_t *patch_manager_main_ram(uint32_t address, uint32_t length)
{
   const memory_manager_t *const memory = core_system_memory(core_system_instance());
   /* main memory's cached and uncached views */
   const uint32_t physical = address & 0x3fffffffu;

   if (       (address >> 30) < 2 || !memory->ram || physical >= memory->ram_size
         || length > memory->ram_size - physical)
      return NULL;
   return memory->ram + physical;
}

uint8_t *patch_manager_aram(uint32_t address, uint32_t length)
{
   const dsp_interface_t *const dsp = core_system_dsp(core_system_instance());

   if (       dsp->aram.wii_mode || !dsp->aram.ptr || address >= dsp->aram.size
         || length > dsp->aram.size - address)
      return NULL;
   return dsp->aram.ptr + address;
}

void patch_manager_main_ram_written(uint32_t address, uint32_t length)
{
   core_system_t *const system = core_system_instance();
   const uint32_t first        = address & ~31u;
   uint32_t line;

   if (!length || !ppc_is_dcache_enabled(core_system_ppc(system)))
      return;
   for (line = first; line - first < length + (address & 31u); line += 32)
      mmu_invalidate_dcache_line(core_system_mmu(system), line);
}

int patch_manager_read_image(uint8_t *to, uint64_t offset, uint32_t length)
{
   return dvdt_read_now(core_system_dvd_thread(core_system_instance()), to, offset, length);
}
