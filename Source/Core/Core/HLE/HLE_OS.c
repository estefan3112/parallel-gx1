/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HLE/HLE_OS.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include <encodings/shiftjis.h>

#include "Common/Align.h"
#include "Common/Logging/LogManager.h"
#include "Common/MsgHandler.h"
#include "Common/StringUtil.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/SystemC.h"

/* A wider field, or more precision, than any message shows */
#define MAX_FIELD 4096u

/* ---- The message: length goes on where text is full */

typedef struct message
{
   size_t length;
   char text[COMMON_LOG_TEXT_SIZE];
} message_t;

#define MESSAGE_ROOM (sizeof(((message_t*)0)->text) - 1)

static void put_char(message_t *message, char c)
{
   if (message->length < MESSAGE_ROOM)
      message->text[message->length] = c;
   message->length++;
}

/* The characters since start padded with spaces, to their left, or their right with left */
static void pad_field(message_t *message, size_t start, uint32_t width, bool left)
{
   const size_t size = message->length - start;
   size_t pad;
   if (size >= width)
      return;
   pad = width - size;
   if (start < MESSAGE_ROOM)
   {
      const size_t room   = MESSAGE_ROOM - start;
      const size_t spaces = pad < room ? pad : room;
      if (left)
      {
         if (size < room)
            memset(message->text + start + size, ' ', pad < room - size ? pad : room - size);
      }
      else
      {
         char *const text  = message->text + start;
         const size_t kept = size < room - spaces ? size : room - spaces;
         memmove(text + spaces, text, kept);
         memset(text, ' ', spaces);
      }
   }
   message->length += pad;
}

/* The message ends here, without a new line */
static void finish_message(message_t *message)
{
   if (message->length > MESSAGE_ROOM)
      message->length = MESSAGE_ROOM;
   else if (message->length && message->text[message->length - 1] == '\n')
      message->length--;
   message->text[message->length] = '\0';
}

/* ---- The game's arguments
 *
 * See System V ABI (SVR4) for more details
 *  -> 3-18 Parameter Passing
 *  -> 3-21 Variable Argument Lists
 *  -> 6-6 Required Routines
 * http://refspecs.linux-foundation.org/elf/elfspec_ppc.pdf */

typedef struct arguments
{
   const power_pc_t *ppc;
   const uint32_t *gprs;
   uint32_t gpr;
   uint32_t fpr;
   uint32_t stack;

   /* A va_list's: the registers are read from its save area, not the CPU */
   bool is_va_list;
   bool has_fpr_area;
   uint32_t va_list_address;
   uint32_t reg_save_area;
} arguments_t;

#define LAST_GPR 10
#define LAST_FPR 8

static uint32_t get_gpr(const arguments_t *args, uint32_t gpr)
{
   if (!args->is_va_list)
      return args->gprs[gpr];
   if (gpr < 3 || gpr > LAST_GPR)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_OSHLE, __FILE__, __LINE__,
            "The va_list at %08x doesn't have GPR%u!", (unsigned)args->va_list_address,
            (unsigned)gpr);
      return 0;
   }
   return mmu_host_read_u32(common_align_up_u32(args->reg_save_area + 4 * (gpr - 3), 4));
}

static double get_fpr(const arguments_t *args, uint32_t fpr)
{
   if (!args->is_va_list)
      return ppc_bits_double(args->ppc->ppc_state.ps[fpr].ps0);
   if (!args->has_fpr_area || fpr < 1 || fpr > LAST_FPR)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_OSHLE, __FILE__, __LINE__,
            "The va_list at %08x doesn't have FPR%u!", (unsigned)args->va_list_address,
            (unsigned)fpr);
      return 0.0;
   }
   /* the FPRs follow the eight saved GPRs */
   return mmu_host_read_f64(common_align_up_u32(args->reg_save_area + 4 * 8 + 8 * (fpr - 1), 8));
}

static uint32_t next_u32(arguments_t *args)
{
   uint32_t address;
   if (args->gpr <= LAST_GPR)
      return get_gpr(args, args->gpr++);
   address     = common_align_up_u32(args->stack, 4);
   args->stack = address + 4;
   return mmu_host_read_u32(address);
}

static uint64_t next_u64(arguments_t *args)
{
   uint32_t address;
   if (args->gpr % 2 == 0)
      args->gpr++;
   if (args->gpr < LAST_GPR)
   {
      const uint32_t gpr = args->gpr;
      args->gpr += 2;
      return (uint64_t)get_gpr(args, gpr) << 32 | get_gpr(args, gpr + 1);
   }
   address     = common_align_up_u32(args->stack, 8);
   args->stack = address + 8;
   return mmu_host_read_u64(address);
}

static double next_f64(arguments_t *args)
{
   uint32_t address;
   if (args->fpr <= LAST_FPR)
      return get_fpr(args, args->fpr++);
   address     = common_align_up_u32(args->stack, 8);
   args->stack = address + 8;
   return mmu_host_read_f64(address);
}

/* What follows the argument in the register last, or is in the va_list that follows it */
static void init_arguments(arguments_t *args, unsigned last, bool is_va_list)
{
   power_pc_t *const ppc = core_system_ppc(core_system_instance());

   memset(args, 0, sizeof(*args));
   args->ppc  = ppc;
   args->gprs = ppc->ppc_state.gpr;
   if (is_va_list)
   {
      /* svr4_va_list: u8 gpr, u8 fpr, u32 overflow_arg_area, u32 reg_save_area */
      const uint32_t address = args->gprs[last + 1];
      args->is_va_list       = true;
      args->va_list_address  = address;
      args->has_fpr_area     = ppc_cr_bit(&ppc->ppc_state, 6);
      args->gpr              = 3 + (uint32_t)mmu_host_read_u8(address);
      args->fpr              = 1 + (uint32_t)mmu_host_read_u8(address + 1);
      args->stack            = mmu_host_read_u32(address + 4);
      args->reg_save_area    = mmu_host_read_u32(address + 8);
   }
   else
   {
      args->gpr   = last + 1;
      args->fpr   = 1;
      args->stack = args->gprs[1] + 8;
   }
}

/* ---- The game's strings, read where they are */

/* 0 at its end, or where there is no memory */
static char string_char(uint32_t address)
{
   return mmu_host_is_ram_address(address) ? (char)mmu_host_read_u8(address) : '\0';
}

static uint16_t string_char16(uint32_t address)
{
   if (!mmu_host_is_ram_address(address) || !mmu_host_is_ram_address(address + 1))
      return 0;
   return mmu_host_read_u16(address);
}

/* length characters at most */
static void put_string(message_t *message, uint32_t address, uint32_t length)
{
   char c;
   while (length-- && (c = string_char(address++)))
      put_char(message, c);
}

/* UTF-16 as the Shift-JIS a game prints: a character of one unit, or two */
static void put_char16(message_t *message, const uint16_t *units, size_t count)
{
   char utf8[5], sjis[3];
   const size_t utf8_length = common_utf16_to_utf8(utf8, sizeof(utf8), units, count);
   const size_t sjis_length = utf8_to_sjis(sjis, sizeof(sjis), utf8, utf8_length);
   size_t i;
   for (i = 0; i < sjis_length; i++)
      put_char(message, sjis[i]);
}

static void put_string16(message_t *message, uint32_t address, uint32_t length)
{
   while (length)
   {
      uint16_t units[2];
      size_t count = 1;
      units[0]     = string_char16(address);
      if (!units[0])
         break;
      if ((units[0] & 0xfc00) == 0xd800 && length > 1)
      {
         units[1] = string_char16(address + 2);
         if ((units[1] & 0xfc00) == 0xdc00)
            count = 2;
      }
      put_char16(message, units, count);
      address += (uint32_t)count * 2;
      length  -= (uint32_t)count;
   }
}

/* ---- printf */

typedef struct conversion
{
   bool left;
   bool sign;
   bool space;
   bool alternative;
   bool zeroes;
   bool has_width;
   bool has_precision;
   uint32_t width;
   uint32_t precision;
} conversion_t;

/* The host's printf format of it for a conversion ("d", or one of PRI*'s) */
static void host_format(char *out, size_t size, const conversion_t *conversion, const char *name)
{
   char width[16], precision[16];
   width[0]     = '\0';
   precision[0] = '\0';
   if (conversion->has_width)
      snprintf(width, sizeof(width), "%u",
            (unsigned)(conversion->width < MAX_FIELD ? conversion->width : MAX_FIELD));
   if (conversion->has_precision)
      snprintf(precision, sizeof(precision), ".%u",
            (unsigned)(conversion->precision < MAX_FIELD ? conversion->precision : MAX_FIELD));
   snprintf(out, size, "%%%s%s%s%s%s%s%s%s", conversion->left ? "-" : "",
         conversion->sign ? "+" : "", conversion->space ? " " : "",
         conversion->alternative ? "#" : "", conversion->zeroes ? "0" : "", width, precision,
         name);
}

/* Formats value by the host's printf, right into the message */
#define PUT_FORMATTED(message, conversion, name, value) \
   do \
   { \
      char format[48]; \
      const size_t at = (message)->length < MESSAGE_ROOM ? (message)->length : MESSAGE_ROOM; \
      int written; \
      host_format(format, sizeof(format), conversion, name); \
      written = snprintf((message)->text + at, sizeof((message)->text) - at, format, value); \
      if (written > 0) \
         (message)->length += (size_t)written; \
   } while (0)

/* A width or a precision at *address, which goes past it: digits, or a * for the next argument.
 * Whether there is one. */
static bool parse_number(uint32_t *address, arguments_t *args, uint32_t *number, bool *negative)
{
   uint32_t value = 0;
   char c         = string_char(*address);

   *negative = false;
   if (c == '*')
   {
      value     = next_u32(args);
      *negative = value >> 31;
      *number   = *negative ? 0u - value : value;
      ++*address;
      return true;
   }
   if (c < '0' || c > '9')
      return false;
   do
   {
      if (value < MAX_FIELD)
         value = value * 10 + (uint32_t)(c - '0');
      c = string_char(++*address);
   } while (c >= '0' && c <= '9');
   *number = value;
   return true;
}

/* The conversion after a % at address. Where the next character of the format is. */
static uint32_t put_conversion(message_t *message, uint32_t address, arguments_t *args)
{
   enum { LENGTH_NONE, LENGTH_HH, LENGTH_H, LENGTH_L, LENGTH_LL } length = LENGTH_NONE;
   const size_t start   = message->length;
   const uint32_t first = address;
   conversion_t conversion;
   bool negative;
   char c;

   memset(&conversion, 0, sizeof(conversion));
   for (;; address++)
   {
      c = string_char(address);
      if (c == '-')
         conversion.left = true;
      else if (c == '+')
         conversion.sign = true;
      else if (c == ' ')
         conversion.space = true;
      else if (c == '#')
         conversion.alternative = true;
      else if (c == '0')
         conversion.zeroes = true;
      else
         break;
   }
   conversion.has_width = parse_number(&address, args, &conversion.width, &negative);
   if (negative)
      conversion.left = true;
   if (string_char(address) == '.')
   {
      address++;
      parse_number(&address, args, &conversion.precision, &negative);
      /* A negative one is as if there were none; without a number it is 0 */
      conversion.has_precision = !negative;
   }

   c = string_char(address);
   if (c == 'h' || c == 'l' || c == 'L')
   {
      const char next = string_char(++address);
      if (next == c && c != 'L')
      {
         length = c == 'h' ? LENGTH_HH : LENGTH_LL;
         address++;
      }
      else if (c != 'L') /* a long double is a double's size here */
         length = c == 'h' ? LENGTH_H : LENGTH_L;
      c = string_char(address);
   }

   switch (c)
   {
      case 's':
      {
         const uint32_t string = next_u32(args);
         const uint32_t size   = conversion.has_precision ? conversion.precision : UINT32_MAX;
         /* This is a bit of a mess... wchar_t could be 16 bits or 32 bits per character depending
          * on the software. Retail software seems usually to use 16 bits and homebrew 32 bits, but
          * that's really just a guess. Ideally we can figure out a way to autodetect this, but if
          * not we should probably just expose a setting for it in the debugger somewhere. For now
          * we just assume 16 bits. */
         if (length == LENGTH_L)
            put_string16(message, string, size);
         else
            put_string(message, string, size);
         pad_field(message, start, conversion.width, conversion.left);
         break;
      }
      case 'c':
      {
         const uint32_t value = next_u32(args);
         if (length == LENGTH_L)
         {
            /* Same problem as with wide strings here. */
            const uint16_t unit = (uint16_t)value;
            put_char16(message, &unit, 1);
         }
         else
            put_char(message, (char)value);
         pad_field(message, start, conversion.width, conversion.left);
         break;
      }
      case 'd':
      case 'i':
         conversion.alternative = false;
         if (length == LENGTH_LL)
            PUT_FORMATTED(message, &conversion, PRId64, (int64_t)next_u64(args));
         else
         {
            int32_t value = (int32_t)next_u32(args);
            if (length == LENGTH_H)
               value = (int16_t)value;
            else if (length == LENGTH_HH)
               value = (int8_t)value;
            PUT_FORMATTED(message, &conversion, PRId32, value);
         }
         break;
      case 'o':
      case 'x':
      case 'X':
      case 'u':
         if (c == 'u')
            conversion.alternative = false;
         if (length == LENGTH_LL)
            PUT_FORMATTED(message, &conversion,
                  c == 'o' ? PRIo64 : c == 'u' ? PRIu64 : c == 'X' ? PRIX64 : PRIx64,
                  next_u64(args));
         else
         {
            uint32_t value = next_u32(args);
            if (length == LENGTH_H)
               value = (uint16_t)value;
            else if (length == LENGTH_HH)
               value = (uint8_t)value;
            PUT_FORMATTED(message, &conversion,
                  c == 'o' ? PRIo32 : c == 'u' ? PRIu32 : c == 'X' ? PRIX32 : PRIx32, value);
         }
         break;
      case 'f':
      case 'F':
      case 'e':
      case 'E':
      case 'a':
      case 'A':
      case 'g':
      case 'G':
      {
         char name[2];
         name[0] = c;
         name[1] = '\0';
         PUT_FORMATTED(message, &conversion, name, next_f64(args));
         break;
      }
      case 'n':
         /* %n doesn't output anything, and the actual PPC function will take care of the memory
          * write: only its argument is passed */
         next_u32(args);
         break;
      case 'p':
         conversion.alternative   = false;
         conversion.has_precision = false;
         PUT_FORMATTED(message, &conversion, PRIx32, next_u32(args));
         break;
      default:
         /* not a conversion: it is printed as it is, up to where the format ends */
         put_char(message, '%');
         if (c)
            address++;
         put_string(message, first, address - first);
         return address;
   }
   return address + 1;
}

/* The message of the format string in the register, and what follows it or its va_list */
static void format_message(message_t *message, unsigned reg, bool is_va_list)
{
   arguments_t args;
   uint32_t address;
   char c;

   init_arguments(&args, reg, is_va_list);
   message->length = 0;
   address         = args.gprs[reg];
   while ((c = string_char(address)))
   {
      address++;
      if (c == '%' && string_char(address) == '%')
         address++;
      else if (c == '%')
      {
         address = put_conversion(message, address, &args);
         continue;
      }
      put_char(message, c);
   }
}

/* ---- What the game calls */

static bool is_logged(void)
{
   return common_log_is_enabled(COMMON_LOG_OSREPORT_HLE, COMMON_LOG_LNOTICE);
}

static void log_message(message_t *message)
{
   const power_pc_t *const ppc = core_system_ppc(core_system_instance());
   common_log_text_t text;

   finish_message(message);
   text = common_sjis_to_utf8_text(message->text, message->length);
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_OSREPORT_HLE, __FILE__, __LINE__, "%08x->%08x| %s",
         (unsigned)LR(ppc->ppc_state), (unsigned)ppc->ppc_state.pc, text.str);
}

void hle_os_panic(void)
{
   power_pc_t *const ppc = core_system_ppc(core_system_instance());
   message_t error, message;

   format_message(&error, 3, false);
   format_message(&message, 5, false);
   finish_message(&error);
   finish_message(&message);

   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         "OSPanic: %s: %s", error.text, message.text);
   common_log(COMMON_LOG_LERROR, COMMON_LOG_OSREPORT_HLE, __FILE__, __LINE__,
         "%08x->%08x| OSPanic: %s: %s", (unsigned)LR(ppc->ppc_state), (unsigned)ppc->ppc_state.pc,
         error.text, message.text);

   ppc->ppc_state.npc = LR(ppc->ppc_state);
}

static void debug_print(bool is_va_list)
{
   const uint32_t *const gprs = core_system_ppc(core_system_instance())->ppc_state.gpr;
   message_t message;
   unsigned reg = 3;

   if (!is_logged())
      return;
   if (mmu_host_is_ram_address(gprs[3]))
   {
      /* Is gpr3 pointing to a pointer (including NULL) rather than an ASCII string */
      const uint32_t pointer = mmu_host_read_u32(gprs[3]);
      if (pointer == 0 || mmu_host_is_ram_address(pointer))
      {
         /* ___blank(void *this, const char *fmt, ...);
          * ___blank(void *this, int log_type, const char *fmt, ...); */
         reg = mmu_host_is_ram_address(gprs[4]) ? 4 : 5;
      }
      /* else ___blank(const char *fmt, ...); */
   }
   else
      reg = 4; /* ___blank(int log_type, const char *fmt, ...); */

   format_message(&message, reg, is_va_list);
   log_message(&message);
}

void hle_debug_print(void)
{
   debug_print(false);
}

void hle_debug_vprint(void)
{
   debug_print(true);
}

void hle_write_console(void)
{
   const uint32_t *const gprs = core_system_ppc(core_system_instance())->ppc_state.gpr;
   message_t message;

   if (!is_logged())
      return;
   format_message(&message, 4, false);
   if (mmu_host_is_ram_address(gprs[5]))
   {
      const uint32_t size = mmu_host_read_u32(gprs[5]);
      if (size > message.length)
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_OSREPORT_HLE, __FILE__, __LINE__,
               "__write_console uses an invalid size of %#010x", (unsigned)size);
      else if (size == 0)
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_OSREPORT_HLE, __FILE__, __LINE__,
               "__write_console uses a size of zero");
      else
         message.length = size;
   }
   else
      common_log(COMMON_LOG_LERROR, COMMON_LOG_OSREPORT_HLE, __FILE__, __LINE__,
            "__write_console uses an unreachable size pointer");
   log_message(&message);
}

static void print_to(int fd, bool is_va_list)
{
   message_t message;
   if ((fd != 1 && fd != 2) || !is_logged())
      return;
   format_message(&message, 4, is_va_list);
   log_message(&message);
}

void hle_dprintf(void)
{
   print_to((int32_t)core_system_ppc(core_system_instance())->ppc_state.gpr[3], false);
}

void hle_vdprintf(void)
{
   print_to((int32_t)core_system_ppc(core_system_instance())->ppc_state.gpr[3], true);
}

/* The structure FILE is implementation defined.
 * Both libogc and Dolphin SDK seem to store the fd as a short at FILE+0xE. On RVL SDK it seems
 * stored at FILE+0x2. */
static int file_fd(void)
{
   const uint32_t file = core_system_ppc(core_system_instance())->ppc_state.gpr[3];
   int fd;
   if (!mmu_host_is_ram_address(file) || !mmu_host_is_ram_address(file + 0xf))
      return -1;
   fd = (int16_t)mmu_host_read_u16(file + 0xe);
   return fd == 1 || fd == 2 ? fd : (int16_t)mmu_host_read_u16(file + 0x2);
}

void hle_fprintf(void)
{
   print_to(file_fd(), false);
}

void hle_vfprintf(void)
{
   print_to(file_fd(), true);
}
