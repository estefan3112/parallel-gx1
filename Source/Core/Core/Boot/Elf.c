/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/Boot/Executable.h"

#include <string.h>

#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/Swap.h"
#include "Core/PowerPC/PPCSymbolDB.h"

/* A simple ELF loader, good enough for what devkitPPC makes. Everything in the file is big
 * endian. */

/* The header */
#define ELF_TYPE 0x10
#define ELF_ENTRY 0x18
#define ELF_SEGMENTS 0x1c
#define ELF_SECTIONS 0x20
#define ELF_HEADER_SIZE_FIELD 0x28
#define ELF_SEGMENT_SIZE_FIELD 0x2a
#define ELF_NUM_SEGMENTS 0x2c
#define ELF_SECTION_SIZE_FIELD 0x2e
#define ELF_NUM_SECTIONS 0x30
#define ELF_NAMES_SECTION 0x32
#define ELF_HEADER_SIZE 0x34
#define ELF_TYPE_EXECUTABLE 2

/* The table of segments */
#define ELF_SEGMENT_SIZE 0x20
#define ELF_SEGMENT_LOADED 1
#define ELF_SEGMENT_IS_CODE 1

/* The table of sections */
#define ELF_SECTION_SIZE 0x28
#define ELF_SECTION_NULL 0
#define ELF_SECTION_NO_BITS 8

/* A symbol */
#define ELF_SYMBOL_SIZE 0x10
#define ELF_SYMBOL_OBJECT 1
#define ELF_SYMBOL_FUNCTION 2

typedef struct elf_segment
{
   uint32_t type;
   uint32_t offset;
   uint32_t virtual_address;
   uint32_t physical_address;
   uint32_t file_size;
   uint32_t memory_size;
   uint32_t flags;
} elf_segment_t;

typedef struct elf_section
{
   uint32_t name;
   uint32_t type;
   uint32_t offset;
   uint32_t size;
   uint32_t link;
} elf_section_t;

static void elf_get_segment(const executable_t *exe, unsigned index, elf_segment_t *segment)
{
   const uint8_t *const entry = exe->data + common_read_be32(exe->data + ELF_SEGMENTS)
      + index * ELF_SEGMENT_SIZE;
   segment->type             = common_read_be32(entry);
   segment->offset           = common_read_be32(entry + 0x04);
   segment->virtual_address  = common_read_be32(entry + 0x08);
   segment->physical_address = common_read_be32(entry + 0x0c);
   segment->file_size        = common_read_be32(entry + 0x10);
   segment->memory_size      = common_read_be32(entry + 0x14);
   segment->flags            = common_read_be32(entry + 0x18);
}

static void elf_get_section(const executable_t *exe, unsigned index, elf_section_t *section)
{
   const uint8_t *const entry = exe->data + common_read_be32(exe->data + ELF_SECTIONS)
      + index * ELF_SECTION_SIZE;
   section->name   = common_read_be32(entry);
   section->type   = common_read_be32(entry + 0x04);
   section->offset = common_read_be32(entry + 0x10);
   section->size   = common_read_be32(entry + 0x14);
   section->link   = common_read_be32(entry + 0x18);
}

static bool elf_error(const char *what)
{
   common_log(COMMON_LOG_LERROR, COMMON_LOG_BOOT, __FILE__, __LINE__, "Invalid ELF %s.", what);
   return false;
}

static bool elf_has_range(const executable_t *exe, size_t offset, size_t size)
{
   return offset <= exe->size && size <= exe->size - offset;
}

bool elf_parse(executable_t *exe)
{
   /* 32 bits, big endian */
   static const uint8_t magic[6] = { 0x7f, 'E', 'L', 'F', 1, 2 };
   const uint8_t *const header   = exe->data;
   unsigned num_segments;
   unsigned num_sections;
   unsigned names_section;
   unsigned i;

   if (exe->size < ELF_HEADER_SIZE || memcmp(header, magic, sizeof(magic)))
      return elf_error("header");

   num_segments  = common_read_be16(header + ELF_NUM_SEGMENTS);
   num_sections  = common_read_be16(header + ELF_NUM_SECTIONS);
   names_section = common_read_be16(header + ELF_NAMES_SECTION);
   if (common_read_be16(header + ELF_HEADER_SIZE_FIELD) != ELF_HEADER_SIZE
         || (num_segments && common_read_be16(header + ELF_SEGMENT_SIZE_FIELD) != ELF_SEGMENT_SIZE)
         || (num_sections && common_read_be16(header + ELF_SECTION_SIZE_FIELD) != ELF_SECTION_SIZE)
         || !elf_has_range(exe, common_read_be32(header + ELF_SEGMENTS),
            num_segments * ELF_SEGMENT_SIZE)
         || !elf_has_range(exe, common_read_be32(header + ELF_SECTIONS),
            num_sections * ELF_SECTION_SIZE)
         || (names_section && names_section >= num_sections))
      return elf_error("header table");

   for (i = 0; i < num_segments; i++)
   {
      elf_segment_t segment;
      elf_get_segment(exe, i, &segment);
      if (!elf_has_range(exe, segment.offset, segment.file_size)
            || segment.file_size > segment.memory_size)
         return elf_error("program header");
   }
   for (i = 0; i < num_sections; i++)
   {
      elf_section_t section;
      elf_get_section(exe, i, &section);
      if (section.type != ELF_SECTION_NO_BITS && !elf_has_range(exe, section.offset, section.size))
         return elf_error("section header");
   }

   exe->entry_point = common_read_be32(header + ELF_ENTRY);
   return true;
}

/* The same test as for a DOL. It likely has some false positives and negatives. */
bool elf_is_wii(const executable_t *exe)
{
   const unsigned num_segments = common_read_be16(exe->data + ELF_NUM_SEGMENTS);
   unsigned i;
   for (i = 0; i < num_segments; i++)
   {
      elf_segment_t segment;
      elf_get_segment(exe, i, &segment);
      if ((segment.flags & ELF_SEGMENT_IS_CODE)
            && executable_code_uses_hid4(exe->data + segment.offset, segment.file_size))
         return true;
   }
   return false;
}

bool elf_load(const executable_t *exe, memory_manager_t *memory, bool only_in_mem1)
{
   const unsigned num_segments = common_read_be16(exe->data + ELF_NUM_SEGMENTS);
   const uint32_t mem1_size    = mem_mem1_size_real(memory);
   unsigned i;

   if (common_read_be16(exe->data + ELF_TYPE) != ELF_TYPE_EXECUTABLE)
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Error: Dolphin doesn't know how to load a relocatable elf.");
      return false;
   }

   for (i = 0; i < num_segments; i++)
   {
      elf_segment_t segment;
      uint32_t address;

      elf_get_segment(exe, i, &segment);
      if (segment.type != ELF_SEGMENT_LOADED)
         continue;

      /* The physical address, as a virtual one; some have none and the virtual one is used */
      address = segment.physical_address ? segment.physical_address | 0x80000000u
         : segment.virtual_address;
      if (only_in_mem1 && address >= mem1_size)
         continue;

      mem_copy_to_emu(memory, address, exe->data + segment.offset, segment.file_size);
      /* the BSS */
      mem_memset(memory, address + segment.file_size, 0, segment.memory_size - segment.file_size);
      common_log(COMMON_LOG_LINFO, COMMON_LOG_BOOT, __FILE__, __LINE__,
            "Loadable Segment Copied to %08x, size %08x", (unsigned)address,
            (unsigned)segment.memory_size);
   }
   return true;
}

/* The name at offset in the section of names, or NULL when it is not all there */
static const char *elf_get_name(const executable_t *exe, const elf_section_t *names,
      uint32_t offset)
{
   const char *const name = (const char*)exe->data + names->offset + offset;
   if (names->type == ELF_SECTION_NO_BITS || offset >= names->size
         || !memchr(name, '\0', names->size - offset))
      return NULL;
   return name;
}

static bool elf_find_section(const executable_t *exe, const char *name, elf_section_t *section)
{
   const unsigned num_sections = common_read_be16(exe->data + ELF_NUM_SECTIONS);
   elf_section_t names;
   unsigned i;

   if (!num_sections)
      return false;
   elf_get_section(exe, common_read_be16(exe->data + ELF_NAMES_SECTION), &names);
   for (i = 0; i < num_sections; i++)
   {
      const char *section_name;
      elf_get_section(exe, i, section);
      if (section->type == ELF_SECTION_NULL)
         continue;
      section_name = elf_get_name(exe, &names, section->name);
      if (section_name && !strcmp(section_name, name))
         return true;
   }
   return false;
}

bool elf_load_symbols(const executable_t *exe, symbol_db_t *db)
{
   elf_section_t table;
   elf_section_t names;
   bool found = false;
   uint32_t count;
   uint32_t i;

   if (!elf_find_section(exe, ".symtab", &table))
      return false;
   if (table.link >= common_read_be16(exe->data + ELF_NUM_SECTIONS))
      return elf_error("symbol string table");
   elf_get_section(exe, table.link, &names);
   if (names.type == ELF_SECTION_NO_BITS || table.type == ELF_SECTION_NO_BITS)
      return elf_error("symbol table");

   count = table.size / ELF_SYMBOL_SIZE;
   for (i = 0; i < count; i++)
   {
      const uint8_t *const symbol = exe->data + table.offset + i * ELF_SYMBOL_SIZE;
      const uint32_t address      = common_read_be32(symbol + 0x04);
      const uint32_t size         = common_read_be32(symbol + 0x08);
      const unsigned type         = symbol[0x0c] & 0xf;
      const char *name;

      if (!size)
         continue;
      name = elf_get_name(exe, &names, common_read_be32(symbol));
      if (!name)
         return elf_error("symbol name");
      if (type != ELF_SYMBOL_OBJECT && type != ELF_SYMBOL_FUNCTION)
         continue;
      ppc_symbols_add_known(db, address, size, name,
            type == ELF_SYMBOL_FUNCTION ? SYMBOL_FUNCTION : SYMBOL_DATA);
      found = true;
   }
   return found;
}
