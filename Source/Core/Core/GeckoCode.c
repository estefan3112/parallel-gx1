/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/GeckoCode.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "Common/IniData.h"
#include "Common/Logging/LogManager.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/CheatCodes.h"
#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
#include "Core/GeckoCodeHandler.h"
#include "Core/PowerPC/MMUC.h"
#include "Core/PowerPC/PowerPCC.h"
#include "Core/State.h"
#include "Core/SystemC.h"
#include "DolphinLibretro/Common/PatchManager.h"

/* A line of a code in the game's memory */
#define LINE_SIZE 8u

/* Of the code handler, as savestates have it */
enum
{
   HANDLER_UNINSTALLED = 0,
   HANDLER_INSTALLED,
   HANDLER_FAILED
};

/* All but the second are the CPU thread's: the codes that run, lent */
static uint32_t s_handler_state = HANDLER_UNINSTALLED;
static bool s_is_handler_enabled = true;
static const gecko_code_t **s_active_codes;
static uint32_t s_num_active_codes;

/* ---- The codes of the INI files */

static void free_code(gecko_code_t *code)
{
   uint32_t i;
   for (i = 0; i < code->num_lines; i++)
      free(code->lines[i].text);
   free(code->lines);
   free(code->name);
   memset(code, 0, sizeof(*code));
}

void gecko_free_codes(gecko_code_list_t *list)
{
   uint32_t i;
   for (i = 0; i < list->count; i++)
      free_code(&list->codes[i]);
   free(list->codes);
   memset(list, 0, sizeof(*list));
}

/* The list has the code from here on, and code is empty, whether it had lines or not */
static void keep_code(gecko_code_list_t *list, gecko_code_t *code)
{
   gecko_code_t *const codes = code->name && code->name[0] && code->num_lines
      ? (gecko_code_t*)cheat_codes_grow(list->codes, list->count, &list->capacity, sizeof(*codes))
      : NULL;
   if (codes)
   {
      list->codes          = codes;
      codes[list->count++] = *code;
      memset(code, 0, sizeof(*code));
   }
   else
      free_code(code);
}

/* A line "address data", and anything after that; any other is left out */
static void add_line(gecko_code_t *code, const char *text, size_t length)
{
   const char *const start = text;
   const size_t size       = length;
   gecko_line_t *lines;
   gecko_line_t line;
   unsigned i;

   for (i = 0; i < 2; i++)
   {
      const char *field;
      size_t field_length;
      if (       !cheat_codes_next_field(&text, &length, ' ', &field, &field_length)
            || !cheat_codes_parse_hex(field, field_length, &line.words[i]))
      {
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_ACTIONREPLAY, __FILE__, __LINE__,
               "GeckoCodes: left out of \"%s\", not a line of a code: %.*s",
               code->name ? code->name : "", (int)size, start);
         return;
      }
   }
   lines = (gecko_line_t*)cheat_codes_grow(code->lines, code->num_lines, &code->capacity,
         sizeof(*lines));
   if (!lines)
      return;
   code->lines = lines;
   line.text   = cheat_codes_copy_text(start, size);
   if (line.text)
      lines[code->num_lines++] = line;
}

/* The codes of one INI file, behind those already read */
static void load_section(gecko_code_list_t *list, const struct ini_data *ini)
{
   const struct ini_section *const lines = ini_data_section_named(ini, "Gecko");
   gecko_code_t code;
   size_t i;

   memset(&code, 0, sizeof(code));
   for (i = 0; lines && i < lines->num_lines; i++)
   {
      const char *text;
      size_t length;

      if (!ini_section_line(lines, i, false, &text, &length) || !length)
         continue;
      switch (text[0])
      {
         case '#':
         case '*': /* notes, which nothing reads */
            break;
         case '+':
         case '$':
         {
            /* enabled or disabled code: "+$name [creator]" or "$name [creator]" */
            const bool enabled = text[0] == '+';
            const size_t skip  = enabled && length > 1 ? 2 : 1;
            const char *name   = text + skip;
            const char *end    = (const char*)memchr(name, '[', length - skip);
            if (!end)
               end = text + length;
            while (name < end && (*name == ' ' || *name == '\t'))
               name++;
            while (end > name && (end[-1] == ' ' || end[-1] == '\t'))
               end--;
            keep_code(list, &code);
            code.enabled = enabled;
            code.name    = cheat_codes_copy_text(name, (size_t)(end - name));
            break;
         }
         default:
            add_line(&code, text, length);
            break;
      }
   }
   keep_code(list, &code);

   cheat_codes_read_enabled(ini, "Gecko", list->codes, list->count, sizeof(gecko_code_t),
         offsetof(gecko_code_t, name), offsetof(gecko_code_t, enabled));
}

void gecko_load_codes(gecko_code_list_t *list, const struct ini_data *defaults,
      const struct ini_data *user)
{
   gecko_free_codes(list);
   load_section(list, defaults);
   load_section(list, user);
}

/* ---- Those that run */

void gecko_set_active_codes(const gecko_code_list_t *list)
{
   uint32_t count = 0;
   uint32_t i;

   free(s_active_codes);
   s_active_codes     = NULL;
   s_num_active_codes = 0;
   s_handler_state    = HANDLER_UNINSTALLED;
   if (!list || !config_get_bool(&MAIN_ENABLE_CHEATS))
      return;

   for (i = 0; i < list->count; i++)
      count += list->codes[i].enabled;
   if (!count)
      return;
   s_active_codes = (const gecko_code_t**)malloc(count * sizeof(*s_active_codes));
   if (!s_active_codes)
      return;
   for (i = 0; i < list->count; i++)
   {
      if (list->codes[i].enabled)
         s_active_codes[s_num_active_codes++] = &list->codes[i];
   }
}

uint32_t gecko_num_active_codes(void)
{
   return s_num_active_codes;
}

void gecko_set_code_handler_enabled(bool enabled)
{
   s_is_handler_enabled = enabled;
}

/* NOTE: Refer to "codehandleronly.s" from Gecko OS. */
static uint32_t install_handler(power_pc_t *ppc)
{
   /* A list without codes is in its last words */
   const uint32_t list         = GECKO_INSTALLER_BASE_ADDRESS + GECKO_CODE_HANDLER_SIZE - LINE_SIZE;
   const uint32_t start        = list + LINE_SIZE;
   /* The code of the built-in patches turned on begins here in the handler's memory */
   const uint32_t patch_memory = patch_manager_low_memory(core_game_enter()->id);
   const uint32_t end          = (patch_memory ? patch_memory : GECKO_INSTALLER_END_ADDRESS)
      - LINE_SIZE;
   uint32_t next               = start;
   uint32_t i;
   core_game_exit();

   /* A patch whose code is where the handler or its first code goes leaves the codes out */
   if (patch_memory && end < start + LINE_SIZE)
   {
      common_log(COMMON_LOG_LNOTICE, COMMON_LOG_ACTIONREPLAY, __FILE__, __LINE__,
            "GeckoCodes: left out, a built-in patch has its code at %08x", (unsigned)patch_memory);
      return HANDLER_FAILED;
   }
   if (!mmu_host_is_ram_address(GECKO_INSTALLER_BASE_ADDRESS))
      return HANDLER_FAILED;

   for (i = 0; i < GECKO_CODE_HANDLER_SIZE - LINE_SIZE; i += 4)
      mmu_host_write_u32(common_read_be32(gecko_code_handler + i),
            GECKO_INSTALLER_BASE_ADDRESS + i);
   /* A magic value for 'gameid' (codehandleronly does not actually read this).
    * This value will be read back and modified over time by hle_gecko_code_handler. */
   mmu_host_write_u32(GECKO_MAGIC_GAMEID, GECKO_INSTALLER_BASE_ADDRESS);
   /* Turn on codes */
   mmu_host_write_u8(1, GECKO_INSTALLER_BASE_ADDRESS + 7);

   mmu_host_write_u32(0x00d0c0de, list);
   mmu_host_write_u32(0x00d0c0de, list + 4);
   for (i = 0; i < s_num_active_codes; i++)
   {
      const gecko_code_t *const code = s_active_codes[i];
      uint32_t l;
      /* If the code is not going to fit in the space we have left then we have to skip it */
      if (code->num_lines > (end - next) / LINE_SIZE)
      {
         common_log(COMMON_LOG_LNOTICE, COMMON_LOG_ACTIONREPLAY, __FILE__, __LINE__,
               "Too many GeckoCodes! Ran out of storage space in Game RAM. Could "
               "not write: \"%s\". Need %u lines, only %u remain.", code->name,
               (unsigned)code->num_lines, (unsigned)((end - next) / LINE_SIZE));
         continue;
      }
      for (l = 0; l < code->num_lines; l++, next += LINE_SIZE)
      {
         mmu_host_write_u32(code->lines[l].words[0], next);
         mmu_host_write_u32(code->lines[l].words[1], next + 4);
      }
   }
   /* Tells the handler that this is the end of the list */
   mmu_host_write_u32(0xf0000000, next);
   mmu_host_write_u32(0x00000000, next + 4);
   common_log(COMMON_LOG_LWARNING, COMMON_LOG_ACTIONREPLAY, __FILE__, __LINE__,
         "GeckoCodes: Using %u of %u bytes", (unsigned)(next - start), (unsigned)(end - start));

   for (i = GECKO_INSTALLER_BASE_ADDRESS; i < GECKO_INSTALLER_END_ADDRESS; i += 32)
      ppc_invalidate_instruction(ppc, i);
   return HANDLER_INSTALLED;
}

void gecko_run_code_handler(void)
{
   power_pc_t *const ppc = core_system_ppc(core_system_instance());
   uint32_t *const gprs  = ppc_gprs(ppc);
   const uint32_t above  = gprs[1];
   uint32_t sp;
   unsigned i;

   if (!s_num_active_codes || !s_is_handler_enabled)
      return;
   /* An install that failed is not tried again */
   if (s_handler_state != HANDLER_INSTALLED && s_handler_state != HANDLER_FAILED)
      s_handler_state = install_handler(ppc);
   if (s_handler_state != HANDLER_INSTALLED)
      return;

   /* We always do this to avoid problems with the stack since we're branching in random locations.
    * Even with function call return hooks (PC == LR), hand coded assembler won't necessarily
    * follow the ABI. [Volatile FPR, GPR, CR may not be volatile]
    * The codehandler will STMW all of the GPR registers, but we need to fix the Stack's Red
    * Zone, the LR, PC (return address) and the volatile floating point registers.
    * Build a function call stack frame: past the red zone, ours, which hle_gecko_return reads, and
    * a fake one for the code handler, on 16 bytes. */
   sp      = (above - 256 - (16 + 14 * 16) - 8) & ~15u;
   gprs[1] = sp;
   mmu_host_write_u32(sp + 8, sp);
   /* sp + 4 is reserved for the codehandler to save LR to the stack. */
   mmu_host_write_u32(above, sp + 8); /* Real stack frame */
   mmu_host_write_u32(ppc_get_pc(ppc), sp + 12);
   mmu_host_write_u32(ppc_get_lr(ppc), sp + 16);
   mmu_host_write_u32(ppc_get_cr(ppc), sp + 20);
   /* Registers FPR0->13 are volatile */
   for (i = 0; i < 14; i++)
   {
      uint64_t ps[2];
      ppc_get_ps(ppc, i, ps);
      mmu_host_write_u64(ps[0], sp + 24 + i * 16);
      mmu_host_write_u64(ps[1], sp + 32 + i * 16);
   }
   ppc_set_lr(ppc, GECKO_HLE_TRAMPOLINE_ADDRESS);
   ppc_set_pc(ppc, GECKO_ENTRY_POINT);
   ppc_set_npc(ppc, GECKO_ENTRY_POINT);
}

/* Gecko needs to participate in the savestate system because the handler is embedded within the
 * game directly. The PC may be inside the code handler in the save state and the handler built
 * into another core build may be different resulting in the PC pointing at a different instruction
 * and then the game malfunctions or crashes. [Also, self-modifying codes will break since the
 * modifications will be reset] */
void gecko_do_state(pointer_wrap_t *p)
{
   POINTER_WRAP_DO(p, s_handler_state);
   /* FIXME: The active codes list will disagree with the embedded GCT */
}
