/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/Boot/Executable.h"

#include <string.h>

#include "Common/Swap.h"

bool executable_open_memory(executable_t *exe, executable_kind_t kind, const uint8_t *data,
      size_t size)
{
   memset(exe, 0, sizeof(*exe));
   exe->data = data;
   exe->size = data ? size : 0;
   if (kind == EXECUTABLE_ELF ? elf_parse(exe) : dol_parse(exe))
      exe->kind = kind;
   return exe->kind != EXECUTABLE_NONE;
}

bool executable_open(executable_t *exe, executable_kind_t kind, const char *path)
{
   rfile_loan_t file;
   if (!rfile_loan_begin(&file, path))
   {
      memset(exe, 0, sizeof(*exe));
      return false;
   }
   executable_open_memory(exe, kind, file.data, (size_t)file.size);
   exe->file = file;
   return exe->kind != EXECUTABLE_NONE;
}

void executable_close(executable_t *exe)
{
   rfile_loan_end(&exe->file);
   memset(exe, 0, sizeof(*exe));
}

bool executable_is_wii(const executable_t *exe)
{
   switch (exe->kind)
   {
      case EXECUTABLE_DOL:
         return dol_is_wii(exe);
      case EXECUTABLE_ELF:
         return elf_is_wii(exe);
      default:
         break;
   }
   return false;
}

bool executable_load(const executable_t *exe, memory_manager_t *memory, bool only_in_mem1)
{
   switch (exe->kind)
   {
      case EXECUTABLE_DOL:
         return dol_load(exe, memory, only_in_mem1);
      case EXECUTABLE_ELF:
         return elf_load(exe, memory, only_in_mem1);
      default:
         break;
   }
   return false;
}

bool executable_load_symbols(const executable_t *exe, symbol_db_t *db)
{
   return exe->kind == EXECUTABLE_ELF && elf_load_symbols(exe, db);
}

bool executable_code_uses_hid4(const uint8_t *code, size_t size)
{
   /* mfspr rX, HID4, its register masked out; both swapped once instead of every word */
   const uint32_t pattern = common_swap32(0x7c13fba6);
   const uint32_t mask    = common_swap32(0xfc1fffff);
   size_t i;
   for (i = 0; i + 4 <= size; i += 4)
   {
      uint32_t word;
      memcpy(&word, code + i, sizeof(word));
      if ((word & mask) == pattern)
         return true;
   }
   return false;
}
