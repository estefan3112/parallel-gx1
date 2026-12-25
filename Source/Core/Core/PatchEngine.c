/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Supports simple memory patches; the cheats are in ActionReplay.c and GeckoCode.c. */

#include "Core/PatchEngine.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "Common/IniData.h"
#include "Common/Logging/LogManager.h"
#include "Common/Swap.h"
#include "Common/ValueText.h"
#include "Core/ActionReplay.h"
#include "Core/CheatCodes.h"
#include "Core/ConfigManager.h"
#include "Core/GeckoCode.h"
#include "Core/HW/Memmap.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "DolphinLibretro/Cheats.h"
#include "DolphinLibretro/Common/PatchManager.h"

/* One write of a patch: with conditional, made only where the address holds comparand */
typedef struct patch_entry
{
   uint32_t address;
   uint32_t value;
   uint32_t comparand;
   uint8_t size;
   bool conditional;
} patch_entry_t;

/* An OnFrame patch of the game's INI files: its name, without the '$', and its writes */
typedef struct patch
{
   char *name;
   patch_entry_t *entries;
   uint32_t num_entries;
   uint32_t capacity;
   bool enabled;
   /* its writes below the executable are code the game runs */
   bool built_in;
} patch_t;

/* Main memory as the CPU reads it, to check the patches' words against each field: where its
 * data cache is not emulated and the cached view begins at main memory's start, as the
 * console's OS maps it. ram is NULL where the CPU's own reads are needed. */
typedef struct patch_view
{
   const uint8_t *ram;
   uint32_t size;
} patch_view_t;

static patch_t *s_patches;
static uint32_t s_num_patches;
static uint32_t s_patches_capacity;
/* The codes of the title that runs, which those that are on are read from until the frontend turns
 * one on or off in its own lists */
static ar_code_list_t s_ar_codes;
static gecko_code_list_t s_gecko_codes;

void patch_engine_write(uint32_t address, uint32_t value, unsigned size)
{
   const uint32_t last   = address + size - 1;
   power_pc_t *const ppc = core_system_ppc(core_system_instance());

   if (!mmu_host_is_ram_address(address) || (size > 1 && !mmu_host_is_ram_address(last)))
      return;
   switch (size)
   {
      case 1:
         if (mmu_host_read_u8(address) == (uint8_t)value)
            return;
         mmu_host_write_u8((uint8_t)value, address);
         break;
      case 2:
         if (mmu_host_read_u16(address) == (uint16_t)value)
            return;
         mmu_host_write_u16((uint16_t)value, address);
         break;
      default:
         if (mmu_host_read_u32(address) == value)
            return;
         mmu_host_write_u32(value, address);
         break;
   }
   ppc_invalidate_instruction(ppc, address & ~3u);
   if ((last & ~3u) != (address & ~3u))
      ppc_invalidate_instruction(ppc, last & ~3u);
}

/* ---- The patches of the title */

static void free_patch(patch_t *patch)
{
   free(patch->name);
   free(patch->entries);
   memset(patch, 0, sizeof(*patch));
}

/* The patch is one of the title's from here on, and patch is empty, whether it had writes or not */
static void keep_patch(patch_t *patch)
{
   patch_t *const patches = patch->num_entries
      ? (patch_t*)cheat_codes_grow(s_patches, s_num_patches, &s_patches_capacity, sizeof(*patches))
      : NULL;
   if (patches)
   {
      s_patches                = patches;
      patches[s_num_patches++] = *patch;
      memset(patch, 0, sizeof(*patch));
   }
   else
      free_patch(patch);
}

/* A field as a number in C's notation */
static bool parse_number(const char *field, size_t length, uint32_t *number)
{
   char text[32];
   uint64_t value;
   if (length >= sizeof(text))
      return false;
   memcpy(text, field, length);
   text[length] = '\0';
   if (!common_value_parse_unsigned(text, 0, UINT32_MAX, &value))
      return false;
   *number = (uint32_t)value;
   return true;
}

/* A line "address:type:value[:comparand]", type being byte, word or dword */
static bool parse_entry(const char *text, size_t length, patch_entry_t *entry)
{
   static const struct
   {
      const char *name;
      uint8_t size;
   } types[] = { { "byte", 1 }, { "word", 2 }, { "dword", 4 } };
   const char *fields[4];
   size_t lengths[4];
   unsigned count = 0;
   unsigned i;

   while (       count < 4
         && cheat_codes_next_field(&text, &length, ':', &fields[count], &lengths[count]))
      count++;

   memset(entry, 0, sizeof(*entry));
   if (       count < 3 || !parse_number(fields[0], lengths[0], &entry->address)
         || !parse_number(fields[2], lengths[2], &entry->value)
         || (count == 4 && !parse_number(fields[3], lengths[3], &entry->comparand)))
      return false;
   entry->conditional = count == 4;
   for (i = 0; i < sizeof(types) / sizeof(types[0]); i++)
   {
      if (strlen(types[i].name) == lengths[1] && !memcmp(types[i].name, fields[1], lengths[1]))
         entry->size = types[i].size;
   }
   return entry->size != 0;
}

/* The OnFrame patches of one INI file, behind those already read */
static void load_section(const struct ini_data *ini)
{
   const struct ini_section *const lines = ini_data_section_named(ini, "OnFrame");
   patch_t patch;
   size_t i;

   memset(&patch, 0, sizeof(patch));
   for (i = 0; lines && i < lines->num_lines; i++)
   {
      const char *text;
      size_t length;
      patch_entry_t entry;

      if (!ini_section_line(lines, i, true, &text, &length) || !length)
         continue;
      if (text[0] == '$')
      {
         keep_patch(&patch);
         patch.name = cheat_codes_copy_text(text + 1, length - 1);
      }
      else if (patch.name && patch.name[0] && parse_entry(text, length, &entry))
      {
         patch_entry_t *const entries = (patch_entry_t*)cheat_codes_grow(patch.entries,
               patch.num_entries, &patch.capacity, sizeof(*entries));
         if (entries)
         {
            patch.entries                = entries;
            entries[patch.num_entries++] = entry;
         }
      }
   }
   keep_patch(&patch);

   cheat_codes_read_enabled(ini, "OnFrame", s_patches, s_num_patches, sizeof(patch_t),
         offsetof(patch_t, name), offsetof(patch_t, enabled));
}

/* Where a built-in patch keeps code of its own: below the executable, or the high memory a
 * game leaves alone */
static bool is_low_memory(uint32_t address)
{
   return    (address >= PATCH_MANAGER_LOW_MEMORY_BEGIN && address < PATCH_MANAGER_LOW_MEMORY_END)
          || (address >= PATCH_MANAGER_HIGH_MEMORY_BEGIN
                && address < PATCH_MANAGER_HIGH_MEMORY_END);
}

/* Whether the word at an address is a branch into that code: a built-in patch's hook as
 * another version of it, or another of its rates, left it in a savestate */
static bool is_patch_branch(uint32_t address, uint32_t word)
{
   uint32_t offset;
   if ((word >> 26) != 18 || (word & 2))
      return false;
   offset = word & 0x03fffffcu;
   if (offset & 0x02000000u)
      offset -= 0x04000000u;
   return is_low_memory(address + offset);
}

/* The game's built-in patches turned on, behind the INI ones: each write only while its word is
 * the original */
static void load_built_in_patches(const char *game_id)
{
   const patch_manager_game_t *game;
   const uint32_t enabled = patch_manager_selected(game_id, &game);
   unsigned i;

   for (i = 0; enabled && i < game->num_patches && i < 32; i++)
   {
      const patch_manager_patch_t *const source = &game->patches[i];
      patch_t patch;
      unsigned w;

      if (!(enabled & (1u << i)))
         continue;
      memset(&patch, 0, sizeof(patch));
      patch.entries = (patch_entry_t*)malloc(source->num_writes * sizeof(*patch.entries));
      if (!patch.entries)
         continue;
      for (w = 0; w < source->num_writes; w++)
      {
         patch_entry_t *const entry = &patch.entries[w];
         entry->address             = source->writes[w].address;
         entry->value               = source->writes[w].value;
         entry->comparand           = source->writes[w].original;
         entry->size                = 4;
         entry->conditional         = !is_low_memory(entry->address);
      }
      patch.num_entries = source->num_writes;
      patch.capacity    = source->num_writes;
      patch.enabled     = true;
      patch.built_in    = true;
      keep_patch(&patch);
   }
}

static void load_patches(void)
{
   char game_id[CORE_GAME_ID_SIZE];
   struct ini_data defaults, user;
   uint32_t enabled = 0;
   uint32_t i;

   ini_data_init(&defaults);
   ini_data_init(&user);
   core_config_load_default_ini(&defaults);
   core_config_load_user_ini(&user);
   load_section(&defaults);
   load_section(&user);
   gecko_load_codes(&s_gecko_codes, &defaults, &user);
   ar_load_codes(&s_ar_codes, &defaults, &user);
   ini_data_free(&user);
   ini_data_free(&defaults);

   core_config_game_id(game_id, sizeof(game_id));
   load_built_in_patches(game_id);
   if (!libretro_cheats_apply())
   {
      gecko_set_active_codes(&s_gecko_codes);
      ar_set_active_codes(&s_ar_codes);
   }

   for (i = 0; i < s_num_patches; i++)
      enabled += s_patches[i].enabled;
   if (enabled)
      core_display_message("%u game patch(es) enabled", (unsigned)enabled);
   enabled = ar_num_active_codes() + gecko_num_active_codes();
   if (enabled)
      core_display_message("%u cheat(s) enabled", (unsigned)enabled);
}

void patch_engine_shutdown(void)
{
   uint32_t i;
   ar_set_active_codes(NULL);
   gecko_set_active_codes(NULL);
   ar_free_codes(&s_ar_codes);
   gecko_free_codes(&s_gecko_codes);
   for (i = 0; i < s_num_patches; i++)
      free_patch(&s_patches[i]);
   free(s_patches);
   s_patches          = NULL;
   s_num_patches      = 0;
   s_patches_capacity = 0;
}

/* ---- What they write */

/* Whether a function with its stack frame at sp, or one that called it, returns below the
 * executable: each frame begins with the one above it, which holds the return address */
static bool is_stack_in_low_memory(uint32_t sp)
{
   unsigned depth;
   for (depth = 0; depth < 64; depth++)
   {
      uint32_t above;
      if (!mmu_host_is_ram_address(sp))
         break;
      above = mmu_host_read_u32(sp);
      if (above <= sp || !mmu_host_is_ram_address(above + 4))
         break;
      if (is_low_memory(mmu_host_read_u32(above + 4)))
         return true;
      sp = above;
   }
   return false;
}

/* The same for a context the console's OS saved: where it resumes, its link register and
 * its stack */
static bool is_context_in_low_memory(uint32_t context)
{
   if (!mmu_host_is_ram_address(context) || !mmu_host_is_ram_address(context + 0x19c))
      return false;
   return    is_low_memory(mmu_host_read_u32(context + 0x198))
          || is_low_memory(mmu_host_read_u32(context + 0x84))
          || is_stack_in_low_memory(mmu_host_read_u32(context + 4));
}

/* Whether the game is in the code a patch keeps below the executable, or is to return there:
 * the CPU as it is, the context an interrupt left and each of the OS's threads, which begin
 * with their context */
static bool is_in_low_memory(power_pc_t *ppc)
{
   uint32_t thread;
   unsigned count;

   if (       is_low_memory(ppc->ppc_state.pc) || is_low_memory(LR(ppc->ppc_state))
         || is_stack_in_low_memory(ppc->ppc_state.gpr[1])
         || is_context_in_low_memory(mmu_host_read_u32(0x800000d4)))
      return true;
   thread = mmu_host_read_u32(0x800000dc);
   for (count = 0; count < 64; count++)
   {
      if (!mmu_host_is_ram_address(thread) || !mmu_host_is_ram_address(thread + 0x2fc))
         break;
      if (is_context_in_low_memory(thread))
         return true;
      thread = mmu_host_read_u32(thread + 0x2fc);
   }
   return false;
}

static patch_view_t get_view(core_system_t *system)
{
   const memory_manager_t *const memory = core_system_memory(system);
   patch_view_t view;

   view.ram  = NULL;
   view.size = 0;
   if (       !core_system_ppc(system)->ppc_state.m_enable_dcache && memory->ram
         && memory->ram_size >= 4
         && common_read_be32(memory->ram) == mmu_host_read_u32(0x80000000u))
   {
      view.ram  = memory->ram;
      view.size = memory->ram_size;
   }
   return view;
}

/* The word at a patch's address, as the CPU reads it: from the view for main memory through the
 * cached or uncached view; false where there is no RAM */
static bool read_word(const patch_view_t *view, uint32_t address, uint32_t *word)
{
   if (view->ram && address >> 30 >= 2 && (address & 0x3fffffffu) <= view->size - 4)
      *word = common_read_be32(view->ram + (address & 0x3fffffffu));
   else if (mmu_host_is_ram_address(address))
      *word = mmu_host_read_u32(address);
   else
      return false;
   return true;
}

/* Whether a built-in patch's code below the executable is not the code in memory: a savestate
 * of an earlier version of the patch, or the patch just turned on */
static bool has_other_code(const patch_t *patch, const patch_view_t *view)
{
   uint32_t i;
   for (i = 0; i < patch->num_entries; i++)
   {
      const patch_entry_t *const entry = &patch->entries[i];
      uint32_t word;
      if (       !entry->conditional && read_word(view, entry->address, &word)
            && word != entry->value)
         return true;
   }
   return false;
}

static void apply_entry(const patch_t *patch, const patch_entry_t *entry, const patch_view_t *view)
{
   const uint32_t address = entry->address;
   if (entry->size == 4)
   {
      /* A word already patched is left as it is. A hook another version or rate of a
       * built-in patch left is the patch's too. */
      uint32_t word;
      if (       !read_word(view, address, &word) || word == entry->value
            || (entry->conditional && word != entry->comparand
                  && !(patch->built_in && is_patch_branch(address, word))))
         return;
   }
   else if (entry->conditional)
   {
      if (!mmu_host_is_ram_address(address))
         return;
      if (entry->size == 1 ? mmu_host_read_u8(address) != (uint8_t)entry->comparand
            : mmu_host_read_u16(address) != (uint16_t)entry->comparand)
         return;
   }
   patch_engine_write(address, entry->value, entry->size);
}

static void apply_patches(core_system_t *system)
{
   const patch_view_t view = get_view(system);
   uint32_t i, e;
   for (i = 0; i < s_num_patches; i++)
   {
      const patch_t *const patch = &s_patches[i];
      /* The code is changed once the game is out of it: until then the patch is left as it is in
       * memory, whole */
      if (       !patch->enabled || (patch->built_in && has_other_code(patch, &view)
               && is_in_low_memory(core_system_ppc(system))))
         continue;
      for (e = 0; e < patch->num_entries; e++)
         apply_entry(patch, &patch->entries[e], &view);
   }
}

/* There's no perfect way to do this, it's just a heuristic.
 * We require at least 2 stack frames, if the stack is shallower than that then it won't work. */
static bool is_stack_valid(power_pc_t *ppc)
{
   const uint32_t sp = ppc->ppc_state.gpr[1];
   uint32_t above, address;

   if (!mmu_host_is_ram_address(sp))
      return false;
   /* Read the frame pointer from the stack (find 2nd frame from top), assert that it makes sense */
   above = mmu_host_read_u32(sp);
   if (above <= sp || !mmu_host_is_ram_address(above) || !mmu_host_is_ram_address(above + 4))
      return false;
   /* Check the link register makes sense (that it points to a valid IBAT address) */
   address = mmu_host_read_u32(above + 4);
   return mmu_host_is_instruction_ram_address(address) && mmu_host_read_instruction(address);
}

/* Whether a field has anything to apply. Usually none. */
static bool has_frame_patches(void)
{
   uint32_t i;
   for (i = 0; i < s_num_patches; i++)
   {
      if (s_patches[i].enabled)
         return true;
   }
   return gecko_num_active_codes() || ar_num_active_codes();
}

/* Whether both its data and its instructions are at translated addresses, as the game's are but in
 * an exception's first instructions */
static bool is_translating(const power_pc_t *ppc)
{
   return ppc->ppc_state.msr.DR && ppc->ppc_state.msr.IR;
}

void patch_engine_reload(core_system_t *system)
{
   patch_engine_shutdown();
   load_patches();
   if (is_translating(core_system_ppc(system)))
      apply_patches(system);
}

bool patch_engine_apply_frame_patches(core_system_t *system)
{
   power_pc_t *const ppc = core_system_ppc(system);

   /* Nothing to apply: done, with no walk of the guest's stack, and no retry every 1000 cycles
    * when it is not in a state to walk (an exception vector, the FIFO player). */
   if (!has_frame_patches())
      return true;

   /* Because we're using the VI Interrupt to time this instead of patching the game with a
    * callback hook we can end up catching the game in an exception vector.
    * We deal with this by returning false so that SystemTimers will reschedule us in a few cycles
    * where we can try again after the CPU hopefully returns back to the normal instruction flow. */
   if (!is_translating(ppc) || !is_stack_valid(ppc))
      return false;

   apply_patches(system);
   gecko_run_code_handler();
   ar_run_active_codes();
   return true;
}
