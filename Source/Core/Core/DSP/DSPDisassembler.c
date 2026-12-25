/* Copyright 2008 Dolphin Emulator Project
 * Copyright 2005 Duddie
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/DSP/DSPDisassembler.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <compat/strl.h>
#include <streams/file_stream.h>

#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/RFile.h"

#include "Core/DSP/DSPTables.h"

/* A line as it is put together, cut at its size */
typedef struct dsp_line
{
   char *text;
   size_t length;
} dsp_line_t;

static void dsp_line_add(dsp_line_t *line, const char *format, ...) DOLPHIN_PRINTF_ATTR(2, 3);
static void dsp_line_add(dsp_line_t *line, const char *format, ...)
{
   const size_t room = DSP_DISASSEMBLER_LINE_SIZE - line->length;
   va_list args;
   int n;

   va_start(args, format);
   n = vsnprintf(line->text + line->length, room, format, args);
   va_end(args);
   if (n > 0)
      line->length += (size_t)n < room ? (size_t)n : room - 1;
}

/* An address in the data memory, by name if it is a hardware register's */
static void dsp_line_add_address(dsp_line_t *line, u16 address)
{
   if (address >= pdlabels[0].addr)
      dsp_line_add(line, "%s", pdlabels[address - pdlabels[0].addr].name);
   else
      dsp_line_add(line, "0x%04x", (unsigned)address);
}

static void dsp_line_add_parameters(dsp_line_t *line, const dsp_opcode_t *opc, u16 op1, u16 op2)
{
   unsigned j;

   for (j = 0; j < opc->param_count; j++)
   {
      const dsp_opcode_param_t *param = &opc->params[j];
      u32 val  = (param->loc >= 1 ? op2 : op1) & param->mask;
      u32 type = param->type;

      if (j > 0)
         dsp_line_add(line, ", ");

      if (param->lshift < 0)
         val <<= -param->lshift;
      else
         val >>= param->lshift;

      if ((type & 0xff) == 0x10)
         type &= 0xff00;

      if (type & P_REG)
      {
         /* Check for _D parameter - if so flip. */
         if (type == P_ACC_D || type == P_ACCM_D) /* Used to be P_ACCM_D TODO verify */
            val = (~val & 0x1) | ((type & P_REGS_MASK) >> 8);
         else
            val |= (type & P_REGS_MASK) >> 8;
         type &= ~P_REGS_MASK;
      }

      switch (type)
      {
         case P_REG:
            dsp_line_add(line, "$%s", regnames[val].name);
            break;

         case P_PRG:
            dsp_line_add(line, "@$%s", regnames[val].name);
            break;

         case P_VAL:
         case P_ADDR_I:
         case P_ADDR_D:
            dsp_line_add_address(line, (u16)val);
            break;

         case P_IMM:
            if (param->size == 2)
               dsp_line_add(line, "#0x%04x", (unsigned)val);
            /* LSL, LSR, ASL, ASR: left and right shifts function essentially as a single shift by
             * a 7-bit signed value, but are split into two instructions for clarity. */
            else if (param->mask == 0x003f)
               dsp_line_add(line, "#%d", (val & 0x20) != 0 ? (int)val - 64 : (int)val);
            else
               dsp_line_add(line, "#0x%02x", (unsigned)val);
            break;

         case P_MEM:
            dsp_line_add(line, "@");
            dsp_line_add_address(line, param->size == 2 ? (u16)val : (u16)(s8)val);
            break;

         default:
            common_log(COMMON_LOG_LERROR, COMMON_LOG_DSPLLE, __FILE__, __LINE__,
                  "Unknown parameter type: %x", (unsigned)param->type);
            break;
      }
   }
}

static u16 dsp_read_code(const u8 *code, size_t word)
{
   return (u16)(code[word * 2] << 8 | code[word * 2 + 1]);
}

bool dsp_disassemble(char *text, const u8 *code, size_t size, u16 *pc)
{
   const u16 wrapped_pc    = *pc & 0x7fff;
   const dsp_opcode_t *ext = NULL;
   const dsp_opcode_t *opc;
   dsp_line_t line;
   size_t name;
   u16 op1, op2 = 0;

   line.text   = text;
   line.length = 0;
   text[0]     = '\0';

   if (wrapped_pc >= size)
   {
      dsp_line_add(&line, "; outside memory");
      return false;
   }

   op1 = dsp_read_code(code, wrapped_pc);
   opc = dsp_opcode(op1);

   /* one of seven or eight bits */
   if (((opc->opcode >> 12) == 0x3 && (op1 & 0x007f)) ||
         ((opc->opcode >> 12) > 0x3 && (op1 & 0x00ff)))
      ext = dsp_extended_opcode(op1);

   dsp_line_add(&line, "%04x ", (unsigned)wrapped_pc);

   /* Size 2 - the op has a large immediate. */
   if (opc->size == 2)
   {
      if (wrapped_pc + 1u >= size)
      {
         dsp_line_add(&line, "%04x ???? ; Insufficient data for large immediate", (unsigned)op1);
         *pc += opc->size;
         return false;
      }

      op2 = dsp_read_code(code, wrapped_pc + 1u);
      dsp_line_add(&line, "%04x %04x ", (unsigned)op1, (unsigned)op2);
   }
   else
      dsp_line_add(&line, "%04x      ", (unsigned)op1);

   name = line.length;
   dsp_line_add(&line, "%s%s%s", opc->name, ext ? "'" : "", ext ? ext->name : "");
   for (; name < line.length; name++)
      text[name] = (char)tolower((unsigned char)text[name]);
   name = strlen(opc->name) + (ext ? 1 + strlen(ext->name) : 0);
   if (name < 12)
      dsp_line_add(&line, "%*s", (int)(12 - name), "");

   dsp_line_add_parameters(&line, opc, op1, op2);

   /* Handle opcode extension. */
   if (ext)
   {
      dsp_line_add(&line, opc->param_count > 0 ? " : " : ": ");
      dsp_line_add_parameters(&line, ext, op1, op2);
   }

   if (opc->opcode_mask == 0)
      dsp_line_add(&line, "\t\t; *** UNKNOWN OPCODE ***");

   *pc += opc->size;
   return true;
}

bool dsp_dump_code(const u8 *code, size_t size_in_bytes, u32 crc)
{
   char path[2048];
   char line[DSP_DISASSEMBLER_LINE_SIZE + 1];
   const size_t size = size_in_bytes / 2;
   size_t root;
   RFILE *file;
   u16 pc  = 0;
   bool ok = true;

   snprintf(path, sizeof(path), "%sDSP_UC_%08X", common_file_user_path(D_DUMPDSP_IDX),
         (unsigned)crc);
   root = strlen(path);
   strlcat(path, ".bin", sizeof(path));
   if (!filestream_write_file(path, code, size_in_bytes))
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Can't dump UCode to file '%s'!!", path);
      return false;
   }

   /* The PC wraps at 0x8000 */
   if (!size || size > 0x8000)
      return false;
   dsp_init_opcodes(); /* the HLE has not */

   /* straight from the code into the file, a line at a time */
   path[root] = '\0';
   strlcat(path, ".txt", sizeof(path));
   file = rfile_open(path, "wb");
   if (!file)
      return false;
   while (ok && pc < size)
   {
      size_t length;
      ok             = dsp_disassemble(line, code, size, &pc);
      length         = strlen(line);
      line[length++] = '\n';
      if (!rfile_write(file, line, length))
         ok = false;
   }
   return rfile_close(file) && ok;
}
