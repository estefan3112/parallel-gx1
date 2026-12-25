/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/PPCSymbolDB.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Core/ConfigManager.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PPCAnalyst.h"
#include "Core/SystemC.h"

#define INST_BLR 0x4e800020u

static void add_symbol(symbol_list_t *list, u32 address, u32 size, const char *name,
      enum symbol_type type)
{
   bool inserted;
   symbol_t *const symbol = symbol_list_find_or_insert(list, address, name, &inserted);
   if (!symbol)
      return;
   symbol->type = type;

   if (!inserted)
   {
      /* already got it, let's just update name & size to be sure. */
      symbol_rename(symbol, name);
      symbol->size = size;
      return;
   }

   symbol->address = address;
   if (type == SYMBOL_FUNCTION)
   {
      ppc_analyze_function(address, symbol, size);
      /* Do not truncate symbol when a size is expected */
      if (!size || symbol->size == size)
         return;
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_SYMBOLS, __FILE__, __LINE__,
            "Analysed symbol (%s) size mismatch, %u expected but %u computed", name,
            (unsigned)size, (unsigned)symbol->size);
   }
   symbol->size = size;
}

void ppc_symbols_add_known(symbol_db_t *db, u32 address, u32 size, const char *name,
      enum symbol_type type)
{
   add_symbol(&db->functions, address, size, name, type);
}

const symbol_t *ppc_symbols_from_addr(const symbol_db_t *db, u32 address)
{
   const symbol_list_t *const list = &db->functions;
   const u32 index                 = symbol_list_lower_bound(list, address);

   if (index < list->count && list->symbols[index].address == address)
      return &list->symbols[index];
   if (index > 0)
   {
      const symbol_t *const symbol = &list->symbols[index - 1];
      if (address >= symbol->address && address < symbol->address + symbol->size)
         return symbol;
   }
   return NULL;
}

bool ppc_symbols_load_map_on_boot(symbol_db_t *db)
{
   const char *const directory = common_file_user_path(D_MAPS_IDX);
   const char *const game_id   = g_core_config.symbol_map_id;
   const size_t size           = strlen(directory) + strlen(game_id) + sizeof(".map");
   char *const filename        = (char*)malloc(size);
   bool changed;

   if (!filename)
      return symbol_db_clear(db);
   snprintf(filename, size, "%s%s.map", directory, game_id);

   if (!common_file_exists(filename))
      changed = symbol_db_clear(db);
   /* If the map is already loaded (such as restarting the same game), skip reloading. */
   else if (!symbol_db_is_empty(db) && db->map_name && !strcmp(filename, db->map_name))
      changed = false;
   else
      changed = ppc_symbols_load_map(db, filename, false) || symbol_db_clear(db);

   free(filename);
   return changed;
}

/* ---- Map files */

static bool is_whitespace(char c)
{
   return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/* The text without the whitespace around it, cut off in place */
static char *trim(char *text)
{
   size_t end = strlen(text);
   while (end && is_whitespace(text[end - 1]))
      end--;
   text[end] = '\0';
   while (is_whitespace(*text))
      text++;
   return text;
}

static bool ends_with(const char *text, const char *end)
{
   const size_t length     = strlen(text);
   const size_t end_length = strlen(end);
   return length >= end_length && !strcmp(text + length - end_length, end);
}

static bool is_hex_word(const char *word, size_t length)
{
   size_t i;
   for (i = 0; i < length; i++)
   {
      const char c = word[i];
      if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
         return false;
   }
   return length > 0;
}

/* Some entries in the table have a function name followed by " (entry of " followed by a
 * container name, followed by ")"; the name becomes "<container>::<name>", keeping what
 * follows the entry part, usually the object names. */
static void parse_entry_of(char *name, size_t size)
{
   static const char entry_of[] = " (entry of ";
   char container[512];
   char joined[512];
   char *const entry = strstr(name, entry_of);
   const char *rest;
   char *end;

   if (!entry)
      return;
   rest = entry + sizeof(entry_of) - 1;
   if (sscanf(rest, "%511s", container) != 1)
      return;
   /* Skip sections, those start with a dot, e.g. (entry of .text) */
   end = strchr(container, ')');
   if (!end || *container == '.')
      return;

   rest += strlen(container);
   memmove(entry, rest, strlen(rest) + 1);
   *end = '\0';
   snprintf(joined, sizeof(joined), "%s::%s", container, name);
   snprintf(name, size, "%s", joined);
}

/* The name can come after an alignment */
static void parse_alignment(char *name)
{
   char buffer[512];
   int alignment;
   if (*name != ' ' && !(*name >= '0' && *name <= '9'))
      return;
   snprintf(buffer, sizeof(buffer), "%s", trim(name));
   sscanf(buffer, "%i %511[^\r\n]", &alignment, name);
}

/* Two columns are used by the map file of a Korean game, three are commonly used, and four are used
 * by a few games:
 *    80004000 zz_80004000_
 *
 *    Starting        Virtual
 *    address  Size   address
 *    -----------------------
 *
 *    Starting        Virtual  File
 *    address  Size   address  offset
 *    ---------------------------------
 * The latter two have an optional alignment. 0 when the line is not one of the table's. */
static int count_columns(const char *line)
{
   const char *words[4];
   size_t lengths[4];
   int count = 0;

   while (count < 4)
   {
      while (*line == ' ' || *line == '\t')
         line++;
      if (!*line)
         break;
      words[count]   = line;
      lengths[count] = strcspn(line, " \t");
      line          += lengths[count++];
   }

   if (count < 1 || lengths[0] != 8 || !is_hex_word(words[0], lengths[0]))
      return 0;
   if (count < 3 || !is_hex_word(words[1], lengths[1]) || !is_hex_word(words[2], lengths[2]))
      return 2;
   return count >= 4 && lengths[3] == 8 && is_hex_word(words[3], lengths[3]) ? 4 : 3;
}

/* Whether what is before the function and its last instruction are returns */
static bool is_between_returns(u32 address, u32 size)
{
   mmu_t *const mmu            = core_system_mmu(core_system_instance());
   mmu_read_instruction_t read = mmu_try_read_instruction(mmu, address - 4);
   if (!read.valid || read.hex != INST_BLR)
      return false;
   read = mmu_try_read_instruction(mmu, address + size - 4);
   return read.valid && read.hex == INST_BLR;
}

/* What is read of a map file */
typedef struct map_reader
{
   symbol_list_t functions;
   char section[256];
   int columns;
   int num_good;
   int num_bad;
   bool bad;
} map_reader_t;

static void read_symbol(map_reader_t *reader, const char *line)
{
   const bool is_function      = !strcmp(reader->section, ".text")
      || !strcmp(reader->section, ".init");
   const enum symbol_type type = is_function ? SYMBOL_FUNCTION : SYMBOL_DATA;
   unsigned address = 0, size = 0, vaddress = 0, offset = 0;
   char name[512];
   char *text;
   bool good;

   name[0] = '\0';
   if (reader->columns == 2)
   {
      sscanf(line, "%08x %511[^\r\n]", &address, name);
      vaddress = address;
   }
   else
   {
      if (reader->columns == 4)
         sscanf(line, "%08x %08x %08x %08x %511[^\r\n]", &address, &size, &vaddress, &offset,
               name);
      else
         sscanf(line, "%08x %08x %08x %511[^\r\n]", &address, &size, &vaddress, name);
      /* some entries have no alignment, but are an entry of something else. The symbol maps
       * Dolphin saves have both. */
      parse_alignment(name);
      parse_entry_of(name, sizeof(name));
   }
   if (!name[0])
      return;

   /* The object name is after a tab */
   text = strchr(name, '\t');
   if (text)
      *text = '\0';
   text = trim(name);

   /* Data can have any length, functions are whole */
   if (is_function)
      good = (!reader->bad && mmu_host_is_instruction_ram_address(vaddress)
            && mmu_host_is_instruction_ram_address(vaddress + size - 4))
         || is_between_returns(vaddress, size);
   else
      good = !reader->bad && mmu_host_is_ram_address(vaddress)
         && mmu_host_is_ram_address(vaddress + size - 1);
   if (!good)
   {
      reader->num_bad++;
      return;
   }
   reader->num_good++;
   /* notes, which the debugger drew, are not kept */
   if (strcmp(reader->section, ".note") != 0)
      add_symbol(&reader->functions, vaddress, size, text, type);
}

/* TODO - Handle/Write a parser for:
 *  - Memory map
 *  - Link map
 *  - Linker generated symbols */
static void read_line(map_reader_t *reader, char *line)
{
   char *const text = trim(line);
   char word[256];

   if (strlen(line) < 3 || sscanf(text, "%255s", word) != 1 || !strcmp(word, "UNUSED"))
      return;

   /* Support CodeWarrior and Dolphin map */
   if (       ends_with(text, " section layout") || !strcmp(word, ".text")
         || !strcmp(word, ".init"))
   {
      memcpy(reader->section, word, strlen(word) + 1);
      return;
   }

   /* The table's header, and a link map:
    *  1] __start(func, weak) found in os.a __start.c
    *   2] __init_registers(func, local) found in os.a __start.c
    *    3] _stack_addr found as linker generated symbol */
   if (       !strcmp(word, "Starting") || !strcmp(word, "address")
         || !strcmp(word, "-----------------------") || ends_with(word, "]"))
      return;
   if (!reader->section[0])
      return;

   if (!reader->columns)
      reader->columns = count_columns(text);
   if (reader->columns)
      read_symbol(reader, text);
}

/* The use case for handling bad map files is when you have a game with a map file on the disc,
 * but you can't tell whether that map file is for the particular release version used in that
 * game, or when you know that the map file is not for that build, but perhaps half the functions
 * in the map file are still at the correct locations. Which are both common situations. It will
 * load any function names and addresses that have a BLR before the start and at the end, but
 * ignore any that don't, and then tell you how many were good and how many it ignored. That way
 * you either find out it is all good and use it, find out it is partly good and use the good
 * part, or find out that only a handful of functions lined up by coincidence and then you can
 * clear the symbols. In the future I want to make it smarter, so it checks that there are no BLRs
 * in the middle of the function (by checking the code length), and also make it cope with added
 * functions in the middle or work based on the order of the functions and their approximate
 * length. Currently that process has to be done manually and is very tedious.
 * The use case for separate handling of map files that aren't bad is that you usually want to
 * also load names that aren't functions(if included in the map file) without them being rejected
 * as invalid.
 * You can see discussion about these kinds of issues here :
 * https://forums.oculus.com/viewtopic.php?f=42&t=11241&start=580
 *
 * This one can load both leftover map files on game discs and CodeWarrior-style map files. */
bool ppc_symbols_load_map(symbol_db_t *db, const char *filename, bool bad)
{
   const size_t name_size = strlen(filename) + 1;
   common_line_reader_t file;
   map_reader_t reader;
   const char *text;
   char *map_name;
   size_t length;

   if (!common_line_reader_open(&file, filename))
      return false;

   memset(&reader, 0, sizeof(reader));
   reader.bad = bad;
   while (common_line_reader_next(&file, &text, &length))
   {
      /* no more than 510 characters of a line */
      char line[512];
      length = MIN(length, sizeof(line) - 2);
      memcpy(line, text, length);
      line[length] = '\0';
      read_line(&reader, line);
   }
   common_line_reader_close(&file);

   /* a copy first: it can be the name there is */
   map_name = (char*)malloc(name_size);
   if (map_name)
      memcpy(map_name, filename, name_size);
   free(db->map_name);
   db->map_name = map_name;
   symbol_list_free(&db->functions);
   db->functions = reader.functions;

   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_SYMBOLS, __FILE__, __LINE__,
         "%d symbols loaded, %d symbols ignored.", reader.num_good, reader.num_bad);
   return true;
}
