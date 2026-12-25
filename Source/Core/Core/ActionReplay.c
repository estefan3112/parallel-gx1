/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Partial Action Replay code system implementation.
 * Will never be able to support some AR codes - specifically those that patch the running
 * Action Replay engine itself - yes they do exist!!!
 * Action Replay actually is a small virtual machine with a limited number of commands.
 * It probably is Turing complete - but what does that matter when AR codes can write
 * actual PowerPC code...
 *
 * Code Types:
 * (Unconditional) Normal Codes (0): this one has subtypes inside
 * (Conditional) Normal Codes (1 - 7): these just compare values and set the line skip info
 * Zero Codes: any code with no address.  These codes are used to do special operations like memory
 * copy, etc */

#include "Core/ActionReplay.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/IniData.h"
#include "Common/Logging/LogManager.h"
#include "Common/MsgHandler.h"
#include "Core/ARDecrypt.h"
#include "Core/CheatCodes.h"
#include "Core/Config/MainSettings.h"
#include "Core/PatchEngine.h"
#include "Core/PowerPC/MMUC.h"

/* A command: the address's low bits, the size of the data, and what is done */
#define COMMAND_ADDRESS(command) (((command) & 0x01ffffffu) | 0x80000000u)
#define COMMAND_SIZE(command) ((command) >> 25 & 3)
#define COMMAND_TYPE(command) ((command) >> 27 & 7)
#define COMMAND_SUBTYPE(command) ((command) >> 30)

enum
{
   /* Zero Code Types */
   ZCODE_END = 0x00,
   ZCODE_NORM = 0x02,
   ZCODE_ROW = 0x03,
   ZCODE_04 = 0x04,

   /* Conditional Codes */
   CONDITIONAL_EQUAL = 0x01,
   CONDITIONAL_NOT_EQUAL = 0x02,
   CONDITIONAL_LESS_THAN_SIGNED = 0x03,
   CONDITIONAL_GREATER_THAN_SIGNED = 0x04,
   CONDITIONAL_LESS_THAN_UNSIGNED = 0x05,
   CONDITIONAL_GREATER_THAN_UNSIGNED = 0x06,
   CONDITIONAL_AND = 0x07, /* bitwise AND */

   /* Conditional Line Counts: one, two, */
   CONDITIONAL_ALL_LINES_UNTIL = 0x02,
   CONDITIONAL_ALL_LINES = 0x03,

   /* Data Types */
   DATATYPE_8BIT = 0x00,
   DATATYPE_16BIT = 0x01,
   DATATYPE_32BIT = 0x02,
   DATATYPE_32BIT_FLOAT = 0x03,

   /* Normal Code 0 Subtypes */
   SUB_RAM_WRITE = 0x00,
   SUB_WRITE_POINTER = 0x01,
   SUB_ADD_CODE = 0x02
};

/* The CPU thread's: the codes that run, lent */
static const ar_code_t **s_active_codes;
static uint32_t s_num_active_codes;
/* What they do is logged the first time only */
static bool s_was_run;
static bool s_logs;

static const char *const s_size_names[4] = { "8-bit", "16-bit", "32-bit", "32-bit floating" };

/* The bytes the size of a command is */
static unsigned size_bytes(unsigned size)
{
   return size == DATATYPE_8BIT ? 1 : size == DATATYPE_16BIT ? 2 : 4;
}

/* ---- The codes of the INI files */

void ar_code_add_line(ar_code_t *code, uint32_t command, uint32_t value)
{
   ar_line_t *const lines = (ar_line_t*)cheat_codes_grow(code->lines, code->num_lines,
         &code->capacity, sizeof(*lines));
   if (!lines)
      return;
   code->lines                         = lines;
   lines[code->num_lines].command      = command;
   lines[code->num_lines++].value      = value;
}

static void free_code(ar_code_t *code)
{
   free(code->name);
   free(code->lines);
   memset(code, 0, sizeof(*code));
}

void ar_free_codes(ar_code_list_t *list)
{
   uint32_t i;
   for (i = 0; i < list->count; i++)
      free_code(&list->codes[i]);
   free(list->codes);
   memset(list, 0, sizeof(*list));
}

/* The list has the code from here on, and code is empty, whether it had lines or not */
static void keep_code(ar_code_list_t *list, ar_code_t *code)
{
   ar_code_t *const codes = code->name && code->num_lines
      ? (ar_code_t*)cheat_codes_grow(list->codes, list->count, &list->capacity, sizeof(*codes))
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

/* The encrypted lines of a code, kept until it ends: they are decrypted together */
typedef struct encrypted_lines
{
   char *text;
   uint32_t count;
   uint32_t capacity;
} encrypted_lines_t;

/* The lines read since the code's name; those encrypted are a code of their own, with that name */
static void finish_code(ar_code_list_t *list, ar_code_t *code, encrypted_lines_t *encrypted)
{
   ar_code_t decrypted;
   memset(&decrypted, 0, sizeof(decrypted));
   if (encrypted->count)
   {
      decrypted.name = code->name
         ? cheat_codes_copy_text(code->name, strlen(code->name)) : NULL;
      ar_decrypt_code(encrypted->text, encrypted->count, &decrypted);
      encrypted->count = 0;
   }
   keep_code(list, code);
   keep_code(list, &decrypted);
}

/* "XXXXXXXX XXXXXXXX", decrypted */
static bool parse_decrypted_line(const char *text, size_t length, ar_line_t *line)
{
   const char *fields[3];
   size_t lengths[3];
   return     cheat_codes_next_field(&text, &length, ' ', &fields[0], &lengths[0])
           && cheat_codes_next_field(&text, &length, ' ', &fields[1], &lengths[1])
           && !cheat_codes_next_field(&text, &length, ' ', &fields[2], &lengths[2])
           && lengths[0] == 8 && lengths[1] == 8
           && cheat_codes_parse_hex(fields[0], 8, &line->command)
           && cheat_codes_parse_hex(fields[1], 8, &line->value);
}

/* "XXXX-XXXX-XXXXX", encrypted, without its dashes behind the others */
static bool add_encrypted_line(const char *text, size_t length, encrypted_lines_t *encrypted)
{
   char *lines;
   if (length != AR_ENCRYPTED_LINE_SIZE + 2 || text[4] != '-' || text[9] != '-'
         || memchr(text, '-', 4) || memchr(text + 5, '-', 4) || memchr(text + 10, '-', 5))
      return false;
   lines = (char*)cheat_codes_grow(encrypted->text, encrypted->count, &encrypted->capacity,
         AR_ENCRYPTED_LINE_SIZE);
   if (lines)
   {
      char *const line = lines + encrypted->count++ * AR_ENCRYPTED_LINE_SIZE;
      encrypted->text  = lines;
      memcpy(line, text, 4);
      memcpy(line + 4, text + 5, 4);
      memcpy(line + 8, text + 10, 5);
   }
   return true;
}

/* The codes of one INI file, behind those already read */
static void load_section(ar_code_list_t *list, const struct ini_data *ini)
{
   const struct ini_section *const lines = ini_data_section_named(ini, "ActionReplay");
   encrypted_lines_t encrypted;
   ar_code_t code;
   size_t i;

   memset(&encrypted, 0, sizeof(encrypted));
   memset(&code, 0, sizeof(code));
   for (i = 0; lines && i < lines->num_lines; i++)
   {
      const char *text;
      size_t length;
      ar_line_t line;

      if (!ini_section_line(lines, i, true, &text, &length) || !length)
         continue;
      if (text[0] == '$')
      {
         finish_code(list, &code, &encrypted);
         code.name = cheat_codes_copy_text(text + 1, length - 1);
      }
      else if (parse_decrypted_line(text, length, &line))
         ar_code_add_line(&code, line.command, line.value);
      else if (!add_encrypted_line(text, length, &encrypted))
         common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
               "Action Replay Error: invalid AR code line: %.*s", (int)length, text);
   }
   finish_code(list, &code, &encrypted);
   free(encrypted.text);

   cheat_codes_read_enabled(ini, "ActionReplay", list->codes, list->count, sizeof(ar_code_t),
         offsetof(ar_code_t, name), offsetof(ar_code_t, enabled));
}

void ar_load_codes(ar_code_list_t *list, const struct ini_data *defaults,
      const struct ini_data *user)
{
   ar_free_codes(list);
   load_section(list, defaults);
   load_section(list, user);
}

/* ---- Those that run */

void ar_set_active_codes(const ar_code_list_t *list)
{
   uint32_t count = 0;
   uint32_t i;

   free(s_active_codes);
   s_active_codes     = NULL;
   s_num_active_codes = 0;
   s_was_run          = false;
   if (!list || !config_get_bool(&MAIN_ENABLE_CHEATS))
      return;

   for (i = 0; i < list->count; i++)
      count += list->codes[i].enabled;
   if (!count)
      return;
   s_active_codes = (const ar_code_t**)malloc(count * sizeof(*s_active_codes));
   if (!s_active_codes)
      return;
   for (i = 0; i < list->count; i++)
   {
      if (list->codes[i].enabled)
         s_active_codes[s_num_active_codes++] = &list->codes[i];
   }
}

uint32_t ar_num_active_codes(void)
{
   return s_num_active_codes;
}

static void log_info(const char *format, ...)
#if defined(__MINGW32__)
   __attribute__((format(__MINGW_PRINTF_FORMAT, 1, 2)))
#elif defined(__GNUC__)
   __attribute__((format(printf, 1, 2)))
#endif
   ;
static void log_info(const char *format, ...)
{
   char message[256];
   va_list args;

   if (!s_logs)
      return;
   va_start(args, format);
   vsnprintf(message, sizeof(message), format, args);
   va_end(args);
   common_log(COMMON_LOG_LINFO, COMMON_LOG_ACTIONREPLAY, __FILE__, __LINE__, "%s", message);
}

/* A code that can not run: false */
static bool fail(const ar_code_t *code, const char *what, uint32_t value)
{
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         "Action Replay Error: %s: %08x (%s)", what, (unsigned)value, code->name);
   return false;
}

static uint32_t read_value(uint32_t address, unsigned size)
{
   return size == DATATYPE_8BIT ? mmu_host_read_u8(address)
      : size == DATATYPE_16BIT ? mmu_host_read_u16(address) : mmu_host_read_u32(address);
}

static void write_value(uint32_t address, uint32_t value, unsigned size)
{
   const unsigned bytes = size_bytes(size);
   patch_engine_write(address, value, bytes);
   log_info("Wrote %0*x to address %08x", (int)bytes * 2,
         (unsigned)(bytes < 4 ? value & ((1u << bytes * 8) - 1) : value), (unsigned)address);
}

/* The data of a write of less than 32 bits has a count above the value, which is how often it is
 * written again, or how far from a pointer it goes */
static uint32_t data_count(uint32_t data, unsigned size)
{
   return size == DATATYPE_8BIT ? data >> 8 : size == DATATYPE_16BIT ? data >> 16 : 0;
}

static void write_and_fill(uint32_t address, uint32_t data, unsigned size)
{
   const unsigned bytes = size_bytes(size);
   const uint32_t count = data_count(data, size);
   uint32_t i;
   for (i = 0; i <= count; i++)
      write_value(address + i * bytes, data, size);
}

/* Increments or decrements a value in memory */
static void add_to_value(uint32_t address, uint32_t data, unsigned size)
{
   uint32_t value = read_value(address, size);
   if (size == DATATYPE_32BIT_FLOAT)
   {
      /* data contains an (unsigned?) integer value */
      float number;
      memcpy(&number, &value, sizeof(number));
      number += (float)data;
      memcpy(&value, &number, sizeof(value));
   }
   else
      value += data;
   write_value(address, value, size);
}

static bool run_normal_code(const ar_code_t *code, uint32_t command, uint32_t data)
{
   const uint32_t address = COMMAND_ADDRESS(command);
   const unsigned size    = COMMAND_SIZE(command);

   switch (COMMAND_SUBTYPE(command))
   {
      case SUB_RAM_WRITE:
         log_info("%s RAM write and fill", s_size_names[size]);
         write_and_fill(address, data, size);
         return true;
      case SUB_WRITE_POINTER:
      {
         const uint32_t pointer = mmu_host_read_u32(address);
         log_info("%s write to the pointer %08x at %08x", s_size_names[size], (unsigned)pointer,
               (unsigned)address);
         write_value(pointer + data_count(data, size) * size_bytes(size), data, size);
         return true;
      }
      case SUB_ADD_CODE:
         log_info("%s add of %08x", s_size_names[size], (unsigned)data);
         add_to_value(address, data, size);
         return true;
      default:
         /* code not yet implemented - TODO
          * u32 new_addr = (addr & 0x01FFFFFF) | 0x80000000;
          * u8  mcode_type = (data & 0xFF0000) >> 16;
          * u8  mcode_count = (data & 0xFF00) >> 8;
          * u8  mcode_number = data & 0xFF; */
         return fail(code, "Master Code and Write To CCXXXXXX not implemented\n"
               "Master codes are not needed. Do not use master codes.", command);
   }
}

static bool compare_values(uint32_t value, uint32_t data, unsigned type)
{
   switch (type)
   {
      case CONDITIONAL_EQUAL:
         return value == data;
      case CONDITIONAL_NOT_EQUAL:
         return value != data;
      case CONDITIONAL_LESS_THAN_SIGNED:
         return (int32_t)value < (int32_t)data;
      case CONDITIONAL_GREATER_THAN_SIGNED:
         return (int32_t)value > (int32_t)data;
      case CONDITIONAL_LESS_THAN_UNSIGNED:
         return value < data;
      case CONDITIONAL_GREATER_THAN_UNSIGNED:
         return value > data;
      default:
         return (value & data) != 0;
   }
}

static bool is_condition_met(uint32_t command, uint32_t data)
{
   static const char *const names[8] = {
      "", "equal to", "not equal to", "less than (signed)", "greater than (signed)",
      "less than (unsigned)", "greater than (unsigned)", "and"
   };
   const uint32_t address = COMMAND_ADDRESS(command);
   const unsigned size    = COMMAND_SIZE(command);
   const uint32_t value   = read_value(address, size);
   const bool met         = compare_values(value,
         size == DATATYPE_8BIT ? data & 0xff : size == DATATYPE_16BIT ? data & 0xffff : data,
         COMMAND_TYPE(command));
   log_info("If %08x at %08x %s %08x: %s", (unsigned)value, (unsigned)address,
         names[COMMAND_TYPE(command)], (unsigned)data, met ? "yes" : "no");
   return met;
}

/* This needs more testing */
static void fill_and_slide(uint32_t first, uint32_t value, uint32_t data)
{
   const unsigned size         = COMMAND_SIZE(first);
   const uint32_t address_step = (uint32_t)(int32_t)(int16_t)data * size_bytes(size);
   const uint32_t value_step   = (uint32_t)(int32_t)(int8_t)(data >> 24);
   uint32_t address            = COMMAND_ADDRESS(first);
   unsigned count              = data >> 16 & 0xff;

   log_info("%s fill and slide, %u times", s_size_names[size], count);
   while (count--)
   {
      write_value(address, value, size);
      address += address_step;
      value   += value_step;
   }
}

/* kenobi's "memory copy" Z-code. Requires an additional master code
 * on a real AR device. Documented here:
 * https://github.com/dolphin-emu/dolphin/wiki/GameCube-Action-Replay-Code-Types#type-z4-size-3--memory-copy
 */
static bool copy_memory(const ar_code_t *code, uint32_t first, uint32_t command, uint32_t data)
{
   uint32_t to          = first & ~0x06000000u;
   uint32_t from        = COMMAND_ADDRESS(command);
   const uint32_t count = data & 0x7fff;
   uint32_t i;

   if (data & 0xff0000)
      return fail(code, "Invalid value in Memory Copy", data & ~0x7fffu);
   if (data >> 24)
   {
      to   = mmu_host_read_u32(to);
      from = mmu_host_read_u32(from);
   }
   log_info("Memory copy of %u bytes from %08x to %08x", (unsigned)count, (unsigned)from,
         (unsigned)to);
   for (i = 0; i < count; i++)
      patch_engine_write(to + i, mmu_host_read_u8(from + i), 1);
   return true;
}

/* The mechanism is different than what the real AR uses, so there may be compatibility problems. */
static bool run_code(const ar_code_t *code)
{
   /* the line that begins a fill or a copy, which the next one ends */
   uint32_t first = 0;
   /* after a conditional code: how many lines to skip, or -1 for all until an endif */
   int skipped = 0;
   uint32_t i;

   log_info("Code Name: %s", code->name);
   log_info("Number of codes: %u", (unsigned)code->num_lines);

   for (i = 0; i < code->num_lines; i++)
   {
      const uint32_t command = code->lines[i].command;
      const uint32_t data    = code->lines[i].value;

      if (skipped)
      {
         log_info("Line skipped");
         if (skipped > 0)
            skipped--;
         else if (command == 0 && data == 0x40000000) /* the endif line */
            skipped = 0;
         continue;
      }

      log_info("--- Running Code: %08x %08x ---", (unsigned)command, (unsigned)data);

      if (first)
      {
         if (COMMAND_SIZE(first) != 3)
            fill_and_slide(first, command, data);
         else if (!copy_memory(code, first, command, data))
            return false;
         first = 0;
      }
      else if (command >= 0x00002000 && command < 0x00003000)
         return fail(code, "This action replay simulator does not support codes that modify "
               "Action Replay itself.", command);
      else if (command == 0)
      {
         switch (data >> 29)
         {
            case ZCODE_END:
               log_info("ZCode: End Of Codes");
               return true;
            case ZCODE_NORM:
               /* TODO: the "00000000 40000000"(end if) codes fall into this case, I don't think
                * that is correct. Set register 1BB4 to 0 */
               log_info("ZCode: Normal execution of codes");
               break;
            case ZCODE_ROW:
               /* Executes all codes in the same row. Todo: Set register 1BB4 to 1 */
               return fail(code, "Zero 3 code not supported", data);
            case ZCODE_04:
               first = data;
               break;
            default:
               return fail(code, "Zero code unknown to Dolphin", data >> 29);
         }
      }
      else if (COMMAND_TYPE(command) == 0)
      {
         if (!run_normal_code(code, command, data))
            return false;
      }
      else if (!is_condition_met(command, data))
      {
         const unsigned subtype = COMMAND_SUBTYPE(command);
         if (subtype == CONDITIONAL_ALL_LINES)
            return true;
         /* One or two, or until a "00000000 40000000" line is reached */
         skipped = subtype == CONDITIONAL_ALL_LINES_UNTIL ? -1 : (int)subtype + 1;
      }
   }
   return true;
}

void ar_run_active_codes(void)
{
   uint32_t kept = 0;
   uint32_t i;

   if (!s_num_active_codes || !config_get_bool(&MAIN_ENABLE_CHEATS))
      return;
   s_logs = !s_was_run && common_log_is_enabled(COMMON_LOG_ACTIONREPLAY, COMMON_LOG_LINFO);
   for (i = 0; i < s_num_active_codes; i++)
   {
      if (run_code(s_active_codes[i]))
         s_active_codes[kept++] = s_active_codes[i];
   }
   s_num_active_codes = kept;
   s_was_run          = true;
}
