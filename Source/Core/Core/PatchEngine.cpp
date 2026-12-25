// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// PatchEngine
// Supports simple memory patches, and has a partial Action Replay implementation
// in ActionReplay.cpp/h.

#include "Core/PatchEngine.h"

#include <cerrno>
#include <cinttypes>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "Common/Align.h"
#include "Common/Assert.h"
#include "Common/IniData.h"
#include "Common/IniData.h"
#include "Common/Swap.h"

#include "Core/ActionReplay.h"
#include "Core/CheatCodes.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/GeckoCode.h"
#include "Core/GeckoCodeConfig.h"
#include "Core/HW/Memmap.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"
#include "Core/SystemC.h"
#include "DolphinLibretro/Common/PatchManager.h"

void ApplyMemoryPatch(u8* value, size_t size, const u32 address, bool store_existing_value)
{
  if (!size)
    return;

  if (!mmu_host_is_ram_address(address))
    return;

  power_pc_t* const power_pc = Core::System::GetInstance().GetPowerPC();

  bool should_invalidate_cache = false;
  for (u32 offset = 0; offset < size; ++offset)
  {
    u8 old_value = mmu_host_read_u8(address + offset);
    if (old_value != value[offset])
    {
      mmu_host_write_u8(value[offset], address + offset);
      should_invalidate_cache = true;
      if (store_existing_value)
        value[offset] = old_value;
    }

    if (((address + offset) % 4) == 3)
    {
      if (should_invalidate_cache)
        ppc_schedule_invalidate_cache_thread_safe(power_pc,
                                                  common_align_down_u32(address + offset, 4));
      should_invalidate_cache = false;
    }
  }
  if (should_invalidate_cache)
  {
    ppc_schedule_invalidate_cache_thread_safe(
        power_pc, common_align_down_u32(address + static_cast<u32>(size) - 1, 4));
  }
}

namespace PatchEngine
{
enum
{
  PATCH_8BIT,
  PATCH_16BIT,
  PATCH_32BIT,
};

/* One write of a patch: with conditional, made only where the address holds comparand. */
struct PatchEntry
{
  u32 address;
  u32 value;
  u32 comparand;
  u8 type;
  u8 conditional;
};

/* An OnFrame patch of the game's INI files: its name, without the '$', and its writes. */
struct Patch
{
  char* name;
  PatchEntry* entries;
  u32 num_entries;
  u32 cap_entries;
  bool enabled;
  /* a built-in patch: its writes below the executable are code the game runs */
  bool built_in;
};

static Patch* s_on_frame;
static u32 s_num_on_frame;
static u32 s_cap_on_frame;

static void PatchFree(Patch* patch)
{
  std::free(patch->name);
  std::free(patch->entries);
  std::memset(patch, 0, sizeof(*patch));
}

static void FreePatches()
{
  u32 i;
  for (i = 0; i < s_num_on_frame; i++)
    PatchFree(&s_on_frame[i]);
  std::free(s_on_frame);
  s_on_frame = nullptr;
  s_num_on_frame = 0;
  s_cap_on_frame = 0;
}

/* The patch goes behind the others, which own it from here; dropped when out of memory. */
static void PatchKeep(Patch* patch)
{
  if (s_num_on_frame == s_cap_on_frame)
  {
    const u32 cap = s_cap_on_frame ? s_cap_on_frame * 2 : 16;
    Patch* const grown = static_cast<Patch*>(std::realloc(s_on_frame, cap * sizeof(Patch)));
    if (!grown)
    {
      PatchFree(patch);
      return;
    }
    s_on_frame = grown;
    s_cap_on_frame = cap;
  }
  s_on_frame[s_num_on_frame++] = *patch;
  std::memset(patch, 0, sizeof(*patch));
}

/* A field of a line as an unsigned number in C's notation, the whole field being the number. */
static bool ParseField(const char* field, u32* out)
{
  char* end = nullptr;
  unsigned long long value;
  errno = 0;
  value = std::strtoull(field, &end, 0);
  if (!end || *end != '\0' || errno == ERANGE || value > 0xFFFFFFFFull)
    return false;
  *out = static_cast<u32>(value);
  return true;
}

/* A line "address:type:value[:comparand]", where the first ':' may be a '=', type being byte,
 * word or dword. The fields are split in a copy of the line. */
static bool DeserializeLine(const char* text, size_t len, PatchEntry* entry)
{
  char* const line = static_cast<char*>(std::malloc(len + 1));
  char* fields[4] = {};
  u32 num_fields = 0;
  size_t start = 0;
  bool parsed = false;

  if (!line)
    return false;
  std::memcpy(line, text, len);
  line[len] = '\0';
  {
    char* const equals = static_cast<char*>(std::memchr(line, '=', len));
    if (equals)
      *equals = ':';
  }
  while (start < len)
  {
    char* const colon = static_cast<char*>(std::memchr(line + start, ':', len - start));
    const size_t end = colon ? size_t(colon - line) : len;
    line[end] = '\0';
    if (num_fields < 4)
      fields[num_fields] = line + start;
    num_fields++;
    start = end + 1;
  }

  std::memset(entry, 0, sizeof(*entry));
  if (num_fields >= 3 && ParseField(fields[0], &entry->address) &&
      ParseField(fields[2], &entry->value) &&
      (num_fields < 4 || ParseField(fields[3], &entry->comparand)))
  {
    entry->conditional = num_fields >= 4;
    parsed = true;
    if (!std::strcmp(fields[1], "byte"))
      entry->type = PATCH_8BIT;
    else if (!std::strcmp(fields[1], "word"))
      entry->type = PATCH_16BIT;
    else if (!std::strcmp(fields[1], "dword"))
      entry->type = PATCH_32BIT;
    else
      parsed = false;
  }
  std::free(line);
  return parsed;
}

static void PatchAddEntry(Patch* patch, const PatchEntry* entry)
{
  if (patch->num_entries == patch->cap_entries)
  {
    const u32 cap = patch->cap_entries ? patch->cap_entries * 2 : 8;
    PatchEntry* const grown =
        static_cast<PatchEntry*>(std::realloc(patch->entries, cap * sizeof(PatchEntry)));
    if (!grown)
      return;
    patch->entries = grown;
    patch->cap_entries = cap;
  }
  patch->entries[patch->num_entries++] = *entry;
}

/* The OnFrame patches of one INI file, behind those already read. */
static void LoadPatchSection(const ini_data* ini)
{
  const ini_section* const lines = ini_data_section_named(ini, "OnFrame");
  Patch current = {};
  size_t i;

  for (i = 0; lines && i < lines->num_lines; i++)
  {
    const char* text;
    size_t len;
    if (!ini_section_line(lines, i, true, &text, &len) || !len)
      continue;

    if (text[0] == '$')
    {
      // Take care of the previous code
      if (current.name && current.name[0])
        PatchKeep(&current);
      current.num_entries = 0;

      std::free(current.name);
      current.name = static_cast<char*>(std::malloc(len));
      if (current.name)
      {
        std::memcpy(current.name, text + 1, len - 1);
        current.name[len - 1] = '\0';
      }
    }
    else
    {
      PatchEntry entry;
      if (DeserializeLine(text, len, &entry))
        PatchAddEntry(&current, &entry);
    }
  }

  if (current.name && current.name[0] && current.num_entries)
    PatchKeep(&current);
  PatchFree(&current);

  cheat_codes_read_enabled(ini, "OnFrame", s_on_frame, s_num_on_frame, sizeof(Patch),
                           offsetof(Patch, name), offsetof(Patch, enabled));
}

/* Where a built-in patch keeps code of its own: below the executable, or the high memory a
 * game leaves alone */
static bool IsLowMemory(u32 address)
{
  return (address >= PATCH_MANAGER_LOW_MEMORY_BEGIN && address < PATCH_MANAGER_LOW_MEMORY_END) ||
         (address >= PATCH_MANAGER_HIGH_MEMORY_BEGIN && address < PATCH_MANAGER_HIGH_MEMORY_END);
}

/* Whether the word at an address is a branch into that code: a built-in patch's hook as
 * another version of it, or another of its rates, left it in a savestate */
static bool IsPatchBranch(u32 address, u32 word)
{
  s32 offset;
  if ((word >> 26) != 18 || (word & 2))
    return false;
  offset = static_cast<s32>(word & 0x03FFFFFCu);
  if (offset & 0x02000000)
    offset -= 0x04000000;
  return IsLowMemory(address + static_cast<u32>(offset));
}

/* The game's built-in patches turned on, behind the INI ones: each write only while its word is
 * the original. */
static void LoadBuiltInPatches(const char* game_id)
{
  const patch_manager_game_t* game;
  const uint32_t enabled = patch_manager_selected(game_id, &game);
  unsigned i;

  if (!enabled)
    return;
  for (i = 0; i < game->num_patches && i < 32; i++)
  {
    const patch_manager_patch_t* const source = &game->patches[i];
    Patch patch = {};
    unsigned w;

    if (!(enabled & (1u << i)))
      continue;
    patch.entries =
        static_cast<PatchEntry*>(std::malloc(source->num_writes * sizeof(*patch.entries)));
    if (!patch.entries)
      continue;
    for (w = 0; w < source->num_writes; w++)
    {
      PatchEntry* const entry = &patch.entries[w];
      entry->address = source->writes[w].address;
      entry->value = source->writes[w].value;
      entry->comparand = source->writes[w].original;
      entry->type = PATCH_32BIT;
      entry->conditional = !IsLowMemory(entry->address);
    }
    patch.num_entries = source->num_writes;
    patch.cap_entries = source->num_writes;
    patch.enabled = true;
    patch.built_in = true;
    PatchKeep(&patch);
  }
}

void LoadPatches()
{
  char game_id[CORE_GAME_ID_SIZE];
  ini_data globalIni;
  ini_data localIni;
  u32 enabled_patch_count = 0;
  u32 i;

  ini_data_init(&globalIni);
  ini_data_init(&localIni);
  core_config_load_default_ini(&globalIni);
  core_config_load_user_ini(&localIni);
  LoadPatchSection(&globalIni);
  LoadPatchSection(&localIni);
  core_config_game_id(game_id, sizeof(game_id));
  LoadBuiltInPatches(game_id);

  {
    Gecko::GeckoCodeList gecko_codes = {};
    Gecko::LoadCodes(&globalIni, &localIni, &gecko_codes);
    Gecko::SetActiveCodes(gecko_codes.codes, gecko_codes.count);
    Gecko::FreeCodeList(&gecko_codes);
  }
  ActionReplay::LoadAndApplyCodes(&globalIni, &localIni);
  ini_data_free(&localIni);
  ini_data_free(&globalIni);

  for (i = 0; i < s_num_on_frame; i++)
    enabled_patch_count += s_on_frame[i].enabled ? 1 : 0;
  if (enabled_patch_count > 0)
    Core::DisplayMessage("%u game patch(es) enabled", enabled_patch_count);

  const size_t enabled_cheat_count = ActionReplay::CountEnabledCodes() + Gecko::CountEnabledCodes();
  if (enabled_cheat_count > 0)
    Core::DisplayMessage("%" PRIu64 " cheat(s) enabled", (u64)enabled_cheat_count);
}

/* Whether a function with its stack frame at sp, or one that called it, returns below the
 * executable: each frame begins with the one above it, which holds the return address. */
static bool StackIsInLowMemory(u32 sp)
{
  u32 depth;
  for (depth = 0; depth < 64; depth++)
  {
    u32 above;
    if (!mmu_host_is_ram_address(sp))
      break;
    above = mmu_host_read_u32(sp);
    if (above <= sp || !mmu_host_is_ram_address(above + 4))
      break;
    if (IsLowMemory(mmu_host_read_u32(above + 4)))
      return true;
    sp = above;
  }
  return false;
}

/* The same for a context the console's OS saved: where it resumes, its link register and
 * its stack. */
static bool ContextIsInLowMemory(u32 context)
{
  if (!mmu_host_is_ram_address(context) || !mmu_host_is_ram_address(context + 0x19C))
    return false;
  return IsLowMemory(mmu_host_read_u32(context + 0x198)) ||
         IsLowMemory(mmu_host_read_u32(context + 0x84)) ||
         StackIsInLowMemory(mmu_host_read_u32(context + 4));
}

/* Whether the game is in the code a patch keeps below the executable, or is to return there:
 * the CPU as it is, the context an interrupt left and each of the OS's threads, which begin
 * with their context. */
static bool IsInLowMemory()
{
  const auto& ppc_state = Core::System::GetInstance().GetPPCState();
  u32 thread;
  u32 count;

  if (IsLowMemory(ppc_state.pc) || IsLowMemory(ppc_state.spr[SPR_LR]) ||
      StackIsInLowMemory(ppc_state.gpr[1]))
    return true;
  if (ContextIsInLowMemory(mmu_host_read_u32(0x800000D4)))
    return true;
  thread = mmu_host_read_u32(0x800000DC);
  for (count = 0; count < 64; count++)
  {
    if (!mmu_host_is_ram_address(thread) || !mmu_host_is_ram_address(thread + 0x2FC))
      break;
    if (ContextIsInLowMemory(thread))
      return true;
    thread = mmu_host_read_u32(thread + 0x2FC);
  }
  return false;
}

/* Main memory as the CPU reads it, to check the patches' words against each field: where its
 * data cache is not emulated and the cached view begins at main memory's start, as the
 * console's OS maps it. NULL where the CPU's own reads are needed. */
typedef struct
{
  const u8* ram;
  u32 size;
} PatchView;

static PatchView GetPatchView()
{
  Core::System& system = Core::System::GetInstance();
  const memory_manager_t& memory = system.GetMemory();
  PatchView view;
  u32 word;

  view.ram = NULL;
  view.size = 0;
  if (system.GetPPCState().m_enable_dcache || !memory.ram || memory.ram_size < 4)
    return view;
  std::memcpy(&word, memory.ram, sizeof(word));
  if (common_swap32(word) != mmu_host_read_u32(0x80000000u))
    return view;
  view.ram = memory.ram;
  view.size = memory.ram_size;
  return view;
}

/* Whether a word's address is in the view: main memory through the cached or uncached view */
static bool InPatchView(const PatchView* view, u32 address)
{
  return view->ram && address >> 30 >= 2 && (address & 0x3FFFFFFFu) <= view->size - 4;
}

/* The word at a patch's address, as the CPU reads it */
static u32 ReadPatchWord(const PatchView* view, u32 address)
{
  u32 word;

  if (!InPatchView(view, address))
    return mmu_host_read_u32(address);
  std::memcpy(&word, view->ram + (address & 0x3FFFFFFFu), sizeof(word));
  return common_swap32(word);
}

/* Whether a built-in patch's code below the executable is not the code in memory: a savestate
 * of an earlier version of the patch, or the patch just turned on. */
static bool HasOtherCode(const Patch* patch, const PatchView* view)
{
  u32 e;
  for (e = 0; e < patch->num_entries; e++)
  {
    const PatchEntry* const entry = &patch->entries[e];
    if (!entry->conditional && ReadPatchWord(view, entry->address) != entry->value)
      return true;
  }
  return false;
}

static void ApplyPatches()
{
  const PatchView view = GetPatchView();
  u32 p;
  for (p = 0; p < s_num_on_frame; p++)
  {
    const Patch* const patch = &s_on_frame[p];
    u32 e;
    if (!patch->enabled)
      continue;
    /* The code is changed once the game is out of it: until then the patch is left as it is in
     * memory, whole */
    if (patch->built_in && HasOtherCode(patch, &view) && IsInLowMemory())
      continue;
    for (e = 0; e < patch->num_entries; e++)
    {
      const PatchEntry* const entry = &patch->entries[e];
      const u32 addr = entry->address;
      const u32 value = entry->value;
      const u32 comparand = entry->comparand;
      switch (entry->type)
      {
      case PATCH_8BIT:
        if (!entry->conditional || mmu_host_read_u8(addr) == static_cast<u8>(comparand))
        {
          ApplyMemoryPatch<u8>(static_cast<u8>(value), addr);
        }
        break;
      case PATCH_16BIT:
        if (!entry->conditional || mmu_host_read_u16(addr) == static_cast<u16>(comparand))
        {
          ApplyMemoryPatch<u16>(static_cast<u16>(value), addr);
        }
        break;
      case PATCH_32BIT:
      {
        u32 word;
        if (!entry->conditional && !InPatchView(&view, addr))
        {
          ApplyMemoryPatch<u32>(value, addr);
          break;
        }
        /* A word already patched is left as it is. A hook another version or rate of a
         * built-in patch left is the patch's too. */
        word = ReadPatchWord(&view, addr);
        if (word == value)
          break;
        if (!entry->conditional || word == comparand ||
            (patch->built_in && IsPatchBranch(addr, word)))
          ApplyMemoryPatch<u32>(value, addr);
        break;
      }
      default:
        break;
      }
    }
  }
}

// Requires MSR.DR, MSR.IR
// There's no perfect way to do this, it's just a heuristic.
// We require at least 2 stack frames, if the stack is shallower than that then it won't work.
static bool IsStackValid()
{
  const auto& ppc_state = Core::System::GetInstance().GetPPCState();

  DEBUG_ASSERT(ppc_state.msr.DR && ppc_state.msr.IR);

  // Check the stack pointer
  const u32 SP = ppc_state.gpr[1];
  if (!mmu_host_is_ram_address(SP))
    return false;

  // Read the frame pointer from the stack (find 2nd frame from top), assert that it makes sense
  const u32 next_SP = mmu_host_read_u32(SP);
  if (next_SP <= SP || !mmu_host_is_ram_address(next_SP) || !mmu_host_is_ram_address(next_SP + 4))
  {
    return false;
  }

  // Check the link register makes sense (that it points to a valid IBAT address)
  const u32 address = mmu_host_read_u32(next_SP + 4);
  return mmu_host_is_instruction_ram_address(address) && 0 != mmu_host_read_instruction(address);
}

static void ApplyStartupPatches(Core::System& system)
{
  ASSERT(core_is_cpu_thread());

  const auto& ppc_state = system.GetPPCState();
  if (!ppc_state.msr.DR || !ppc_state.msr.IR)
  {
    DEBUG_LOG(ACTIONREPLAY,
              "Need to retry later. CPU configuration is currently incorrect. PC = %#010x, "
              "MSR = %#010x",
              ppc_state.pc, ppc_state.msr.Hex);
    return;
  }

  ApplyPatches();
}

/* Whether a field has anything to apply: an enabled OnFrame patch, a Gecko
 * code or an Action Replay code. Usually none. */
static bool HasFramePatches()
{
  u32 i;
  for (i = 0; i < s_num_on_frame; i++)
  {
    if (s_on_frame[i].enabled)
      return true;
  }
  return Gecko::CountEnabledCodes() != 0 || ActionReplay::CountEnabledCodes() != 0;
}

void Shutdown()
{
  FreePatches();
  ActionReplay::ApplyCodes(nullptr, 0);
  Gecko::Shutdown();
}

void Reload(Core::System& system)
{
  Shutdown();
  LoadPatches();
  ApplyStartupPatches(system);
}

}  // namespace PatchEngine

bool patch_engine_apply_frame_patches(core_system_t* system)
{
  using namespace PatchEngine;

  // Nothing to apply: done, with no walk of the guest's stack, and no retry every 1000 cycles
  // when it is not in a state to walk (an exception vector, the FIFO player).
  if (!HasFramePatches())
    return true;

  const auto& ppc_state = system->GetPPCState();

  ASSERT(core_is_cpu_thread());

  // Because we're using the VI Interrupt to time this instead of patching the game with a
  // callback hook we can end up catching the game in an exception vector.
  // We deal with this by returning false so that SystemTimers will reschedule us in a few cycles
  // where we can try again after the CPU hopefully returns back to the normal instruction flow.
  if (!ppc_state.msr.DR || !ppc_state.msr.IR || !IsStackValid())
  {
    DEBUG_LOG(ACTIONREPLAY,
              "Need to retry later. CPU configuration is currently incorrect. PC = %#010x, "
              "MSR = %#010x",
              ppc_state.pc, ppc_state.msr.Hex);
    return false;
  }

  ApplyPatches();

  // Run the Gecko code handler
  Gecko::RunCodeHandler();
  ActionReplay::RunAllActive();

  return true;
}
