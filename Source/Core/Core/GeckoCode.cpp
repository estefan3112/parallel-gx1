// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/GeckoCode.h"

#include <cstdlib>
#include <cstring>

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"

#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/GeckoCodeHandler.h"
#include "Core/HW/Memmap.h"
#include "Core/Host.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/State.h"
#include "Core/System.h"
#include "DolphinLibretro/Common/PatchManager.h"

namespace Gecko
{
static constexpr u32 CODE_SIZE = 8;
static_assert(GECKO_CODE_HANDLER_SIZE <=
              GECKO_INSTALLER_END_ADDRESS - GECKO_INSTALLER_BASE_ADDRESS - CODE_SIZE);

enum class Installation
{
  Uninstalled,
  Installed,
  Failed
};

static Installation s_code_handler_installed = Installation::Uninstalled;
static bool s_code_handler_enabled = true;
/* The currently active codes: each one's name and where its words start among
 * s_active_words, which holds two per line, address then data. */
struct ActiveCode
{
  char* name;
  u32 first_word;
  u32 num_words;
};
static ActiveCode* s_active_codes;
static u32 s_num_active_codes;
static u32* s_active_words;

static void FreeActiveCodes()
{
  u32 i;
  for (i = 0; i < s_num_active_codes; i++)
    std::free(s_active_codes[i].name);
  std::free(s_active_codes);
  std::free(s_active_words);
  s_active_codes = nullptr;
  s_num_active_codes = 0;
  s_active_words = nullptr;
}

size_t CountEnabledCodes()
{
  if (!config_get_bool(&MAIN_ENABLE_CHEATS))
    return 0;
  return s_num_active_codes;
}

void SetActiveCodes(const GeckoCode* gcodes, size_t count)
{
  FreeActiveCodes();
  if (config_get_bool(&MAIN_ENABLE_CHEATS))
  {
    size_t num_codes = 0;
    size_t num_words = 0;
    size_t i;
    for (i = 0; i < count; i++)
    {
      if (!gcodes[i].enabled)
        continue;
      num_codes++;
      num_words += size_t(gcodes[i].num_lines) * 2;
    }
    if (num_codes)
    {
      s_active_codes = static_cast<ActiveCode*>(std::calloc(num_codes, sizeof(ActiveCode)));
      s_active_words = static_cast<u32*>(std::malloc((num_words ? num_words : 1) * sizeof(u32)));
      if (!s_active_codes || !s_active_words)
      {
        FreeActiveCodes();
      }
      else
      {
        u32 word = 0;
        for (i = 0; i < count; i++)
        {
          const GeckoCode* const code = &gcodes[i];
          ActiveCode* const active = &s_active_codes[s_num_active_codes++];
          u32 l;
          if (!code->enabled)
          {
            s_num_active_codes--;
            continue;
          }
          if (code->name)
          {
            const size_t len = std::strlen(code->name);
            active->name = static_cast<char*>(std::malloc(len + 1));
            if (active->name)
              std::memcpy(active->name, code->name, len + 1);
          }
          active->first_word = word;
          active->num_words = code->num_lines * 2;
          for (l = 0; l < code->num_lines; l++)
          {
            s_active_words[word++] = code->lines[l].address;
            s_active_words[word++] = code->lines[l].data;
          }
        }
      }
    }
  }

  s_code_handler_installed = Installation::Uninstalled;
}

// Emulation thread only, like everything touching the active codes.
// NOTE: Refer to "codehandleronly.s" from Gecko OS.
static Installation InstallCodeHandlerLocked()
{
  // The code of the built-in patches turned on begins here in the handler's memory
  const u32 patch_code_address = patch_manager_low_memory(core_game_enter()->id);
  core_game_exit();
  u8 mmio_addr = 0xCC;
  if (Core::System::GetInstance().IsWii())
  {
    mmio_addr = 0xCD;
  }

  // A patch whose code is where the handler or its first code goes leaves the codes out
  if (patch_code_address &&
      patch_code_address < GECKO_INSTALLER_BASE_ADDRESS + GECKO_CODE_HANDLER_SIZE + 2 * CODE_SIZE)
  {
    NOTICE_LOG(ACTIONREPLAY, "GeckoCodes: left out, a built-in patch has its code at %08x",
               patch_code_address);
    return Installation::Failed;
  }

  // Install the code handler
  {
    u8* const dest = mem_get_pointer_for_range(&Core::System::GetInstance().GetMemory(),
                                               GECKO_INSTALLER_BASE_ADDRESS, GECKO_CODE_HANDLER_SIZE);
    if (!dest)
      return Installation::Failed;
    memcpy(dest, gecko_code_handler, GECKO_CODE_HANDLER_SIZE);
  }
  const u32 data_size = GECKO_CODE_HANDLER_SIZE;

  // Patch the code handler to the current system type (Gamecube/Wii)
  for (u32 h = 0; h < data_size; h += 4)
  {
    // Patch MMIO address
    if (mmu_host_read_u32(GECKO_INSTALLER_BASE_ADDRESS + h) == (0x3f000000u | ((mmio_addr ^ 1) << 8)))
    {
      NOTICE_LOG(ACTIONREPLAY, "Patching MMIO access at %08x", GECKO_INSTALLER_BASE_ADDRESS + h);
      mmu_host_write_u32(0x3f000000u | mmio_addr << 8, GECKO_INSTALLER_BASE_ADDRESS + h);
    }
  }

  const u32 codelist_base_address =
      GECKO_INSTALLER_BASE_ADDRESS + data_size - CODE_SIZE;
  // The list ends where the code of the built-in patches turned on begins
  const u32 codelist_end_address = patch_code_address ? patch_code_address : GECKO_INSTALLER_END_ADDRESS;

  // Write a magic value to 'gameid' (codehandleronly does not actually read this).
  // This value will be read back and modified over time by hle_gecko_code_handler.
  mmu_host_write_u32(GECKO_MAGIC_GAMEID, GECKO_INSTALLER_BASE_ADDRESS);

  // Create GCT in memory
  mmu_host_write_u32(0x00d0c0de, codelist_base_address);
  mmu_host_write_u32(0x00d0c0de, codelist_base_address + 4);

  // Each code is 8 bytes (2 words) wide. There is a starter code and an end code.
  const u32 start_address = codelist_base_address + CODE_SIZE;
  const u32 end_address = codelist_end_address - CODE_SIZE;
  u32 next_address = start_address;

  // NOTE: Only active codes are in the list
  for (u32 c = 0; c < s_num_active_codes; c++)
  {
    const ActiveCode* const active_code = &s_active_codes[c];
    const u32 size = active_code->num_words / 2 * CODE_SIZE;
    // If the code is not going to fit in the space we have left then we have to skip it
    if (u64(next_address) + size > end_address)
    {
      NOTICE_LOG(ACTIONREPLAY,
                 "Too many GeckoCodes! Ran out of storage space in Game RAM. Could "
                 "not write: \"%s\". Need %u bytes, only %u remain.",
                 active_code->name ? active_code->name : "", size, end_address - next_address);
      continue;
    }

    for (u32 w = 0; w < active_code->num_words; w += 2)
    {
      mmu_host_write_u32(s_active_words[active_code->first_word + w], next_address);
      mmu_host_write_u32(s_active_words[active_code->first_word + w + 1], next_address + 4);
      next_address += CODE_SIZE;
    }
  }

  WARN_LOG(ACTIONREPLAY, "GeckoCodes: Using %u of %u bytes", next_address - start_address,
           end_address - start_address);

  // Stop code. Tells the handler that this is the end of the list.
  mmu_host_write_u32(0xF0000000, next_address);
  mmu_host_write_u32(0x00000000, next_address + 4);
  mmu_host_write_u32(0, GECKO_HLE_TRAMPOLINE_ADDRESS);

  // Turn on codes
  mmu_host_write_u8(1, GECKO_INSTALLER_BASE_ADDRESS + 7);

  // Invalidate the icache and any asm codes
  auto& ppc_state = Core::System::GetInstance().GetPPCState();
  auto& memory = Core::System::GetInstance().GetMemory();
  jit_interface_t* const jit_interface = Core::System::GetInstance().GetJitInterface();
  for (u32 j = 0; j < (GECKO_INSTALLER_END_ADDRESS - GECKO_INSTALLER_BASE_ADDRESS); j += 32)
  {
    ppc_icache_invalidate(&ppc_state.iCache, memory, jit_interface, GECKO_INSTALLER_BASE_ADDRESS + j);
  }
  return Installation::Installed;
}

// Gecko needs to participate in the savestate system because the handler is embedded within the
// game directly. The PC may be inside the code handler in the save state and the handler built
// into another core build may be different resulting in the PC pointing at a different instruction
// and then the game malfunctions or crashes. [Also, self-modifying codes will break since the
// modifications will be reset]
void Shutdown()
{
  FreeActiveCodes();
  s_code_handler_installed = Installation::Uninstalled;
}

void SetCodeHandlerEnabled(bool enabled)
{
  s_code_handler_enabled = enabled;
}

void RunCodeHandler()
{
  if (!s_code_handler_enabled || !config_get_bool(&MAIN_ENABLE_CHEATS))
    return;

  // Emulation thread only; the codes are never touched elsewhere.
  {
    if (s_code_handler_installed != Installation::Installed)
    {
      // Don't spam retry if the install failed. The corrupt / missing disk file is not likely to be
      // fixed within 1 frame of the last error.
      if (!s_num_active_codes || s_code_handler_installed == Installation::Failed)
        return;
      s_code_handler_installed = InstallCodeHandlerLocked();

      // A warning was already issued for the install failing
      if (s_code_handler_installed != Installation::Installed)
        return;
    }
  }

  auto& ppc_state = Core::System::GetInstance().GetPPCState();

  // We always do this to avoid problems with the stack since we're branching in random locations.
  // Even with function call return hooks (PC == LR), hand coded assembler won't necessarily
  // follow the ABI. [Volatile FPR, GPR, CR may not be volatile]
  // The codehandler will STMW all of the GPR registers, but we need to fix the Stack's Red
  // Zone, the LR, PC (return address) and the volatile floating point registers.
  // Build a function call stack frame.
  u32 SFP = ppc_state.gpr[1];                     // Stack Frame Pointer
  ppc_state.gpr[1] -= 256;                        // Stack's Red Zone
  ppc_state.gpr[1] -= 16 + 2 * 14 * sizeof(u64);  // Our stack frame
                                                  // (hle_gecko_return)
  ppc_state.gpr[1] -= 8;                          // Fake stack frame for codehandler
  ppc_state.gpr[1] &= 0xFFFFFFF0;                 // Align stack to 16bytes
  u32 SP = ppc_state.gpr[1];                      // Stack Pointer
  mmu_host_write_u32(SP + 8, SP);
  // SP + 4 is reserved for the codehandler to save LR to the stack.
  mmu_host_write_u32(SFP, SP + 8);  // Real stack frame
  mmu_host_write_u32(ppc_state.pc, SP + 12);
  mmu_host_write_u32(LR(ppc_state), SP + 16);
  mmu_host_write_u32(ppc_state.cr.Get(), SP + 20);
  // Registers FPR0->13 are volatile
  for (u32 i = 0; i < 14; ++i)
  {
    mmu_host_write_u64(ppc_state.ps[i].PS0AsU64(), SP + 24 + 2 * i * sizeof(u64));
    mmu_host_write_u64(ppc_state.ps[i].PS1AsU64(), SP + 24 + (2 * i + 1) * sizeof(u64));
  }
  DEBUG_LOG(ACTIONREPLAY,
            "GeckoCodes: Initiating phantom branch-and-link. "
            "PC = %#010x, SP = %#010x, SFP = %#010x",
            ppc_state.pc, SP, SFP);
  LR(ppc_state) = GECKO_HLE_TRAMPOLINE_ADDRESS;
  ppc_state.pc = ppc_state.npc = GECKO_ENTRY_POINT;
}

}  // namespace Gecko

void gecko_do_state(pointer_wrap_t* p)
{
  POINTER_WRAP_DO(p, Gecko::s_code_handler_installed);
  // FIXME: The active codes list will disagree with the embedded GCT
}
