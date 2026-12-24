/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/Boot/Executable.h"

#include <string.h>

#include <crypto/crypto.h>
#include <lrc_hash.h>

#include "Common/Logging/LogC.h"
#include "Common/Swap.h"

/* The header: the offset of each section, then the address of each, then the size of each, all
 * big endian, then where the BSS is and how large, and the entry point */
#define DOL_NUM_TEXT 7
#define DOL_NUM_SECTIONS (DOL_NUM_TEXT + 11)
#define DOL_ENTRY_POINT (DOL_NUM_SECTIONS * 3 * 4 + 8)
#define DOL_HEADER_SIZE (DOL_ENTRY_POINT + 4)

/* An ancast image's header, and what is used of it, all big endian */
#define ANCAST_HEADER_SIZE 0x100
#define ANCAST_MAGIC 0xEFA282D9u
#define ANCAST_ADDRESS (EXECUTABLE_ANCAST_ENTRY - ANCAST_HEADER_SIZE)
#define ANCAST_HEADER_BLOCK_SIZE 0x08
#define ANCAST_SIGNATURE_TYPE 0x20
#define ANCAST_IMAGE_TYPE 0xa4
#define ANCAST_CONSOLE_TYPE 0xa8
#define ANCAST_BODY_SIZE 0xac
#define ANCAST_BODY_HASH 0xb0
#define ANCAST_IMAGE_TYPE_ESPRESSO_WII 0x13
#define ANCAST_CONSOLE_TYPE_DEV 1
#define ANCAST_CONSOLE_TYPE_RETAIL 2

typedef struct dol_section
{
   const uint8_t *data;
   uint32_t address;
   uint32_t size; /* as the header has it, 0 for none */
   /* What is loaded: apploaders and IOS align the size and work from there, so the same is done
    * here. It can read too much, but that is how they do it, and a DOL whose section ends out of
    * bounds then does not load. */
   uint32_t aligned_size;
} dol_section_t;

/* False when it is not all in the file */
static bool dol_get_section(const executable_t *exe, int index, dol_section_t *section)
{
   const uint8_t *const entry = exe->data + index * 4;
   const uint32_t offset      = common_read_be32(entry);
   uint64_t aligned_size;

   section->address      = common_read_be32(entry + DOL_NUM_SECTIONS * 4);
   section->size         = common_read_be32(entry + DOL_NUM_SECTIONS * 8);
   aligned_size          = ((uint64_t)section->size + 31) & ~(uint64_t)31;
   section->aligned_size = (uint32_t)aligned_size;
   section->data         = NULL;
   if (section->size && exe->size < offset + aligned_size)
      return false;
   if (section->size)
      section->data      = exe->data + offset;
   return true;
}

bool dol_parse(executable_t *exe)
{
   int i;
   if (exe->size < DOL_HEADER_SIZE || exe->size > 0xffffffffu)
      return false;

   for (i = 0; i < DOL_NUM_SECTIONS; i++)
   {
      dol_section_t section;
      if (!dol_get_section(exe, i, &section))
         return false;
      if (section.size != section.aligned_size)
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_BOOT, __FILE__, __LINE__,
               "DOL %s section %d size is not aligned to 32 bytes and can cause issues when loaded",
               i < DOL_NUM_TEXT ? "text" : "data", i < DOL_NUM_TEXT ? i : i - DOL_NUM_TEXT);
      /* An ancast image is always in the first data section */
      if (i == DOL_NUM_TEXT && section.size > ANCAST_HEADER_SIZE
            && section.address == ANCAST_ADDRESS && common_read_be32(section.data) == ANCAST_MAGIC)
         exe->is_ancast = true;
   }
   exe->entry_point = common_read_be32(exe->data + DOL_ENTRY_POINT);
   return true;
}

bool dol_is_wii(const executable_t *exe)
{
   int i;
   for (i = 0; i < DOL_NUM_TEXT; i++)
   {
      dol_section_t section;
      if (dol_get_section(exe, i, &section)
            && executable_code_uses_hid4(section.data, section.aligned_size))
         return true;
   }
   return false;
}

static bool dol_ancast_error(const char *what, uint32_t value)
{
   common_log(COMMON_LOG_LERROR, COMMON_LOG_BOOT, __FILE__, __LINE__, "Ancast: Invalid %s: 0x%x",
         what, (unsigned)value);
   return false;
}

/* What the Espresso's boot ROM would do on a real console */
static bool dol_load_ancast(const dol_section_t *section, memory_manager_t *memory)
{
   static const uint8_t retail_key[16] = {
      0x2e, 0xfe, 0x8a, 0xbc, 0xed, 0xbb, 0x7b, 0xaa,
      0xe3, 0xc0, 0xed, 0x92, 0xfa, 0x29, 0xf8, 0x66
   };
   static const uint8_t dev_key[16] = {
      0x26, 0xaf, 0xf4, 0xbb, 0xac, 0x88, 0xbb, 0x76,
      0x9d, 0xfc, 0x54, 0xdd, 0x56, 0xd8, 0xef, 0xbd
   };
   uint8_t iv[AES_BLOCK_SIZE] = {
      0x59, 0x6d, 0x5a, 0x9a, 0xd7, 0x05, 0xf9, 0x4f,
      0xe1, 0x58, 0x02, 0x6f, 0xea, 0xa7, 0xb8, 0x87
   };
   const uint8_t *const header      = section->data;
   const uint8_t *const body        = header + ANCAST_HEADER_SIZE;
   const uint32_t header_block_size = common_read_be32(header + ANCAST_HEADER_BLOCK_SIZE);
   const uint32_t signature_type    = common_read_be32(header + ANCAST_SIGNATURE_TYPE);
   const uint32_t image_type        = common_read_be32(header + ANCAST_IMAGE_TYPE);
   const uint32_t console_type      = common_read_be32(header + ANCAST_CONSOLE_TYPE);
   const uint32_t body_size         = common_read_be32(header + ANCAST_BODY_SIZE);
   struct aes_ctx ctx;
   uint8_t digest[20];
   uint8_t *out;

   if (header_block_size != 0x20)
      return dol_ancast_error("header block size", header_block_size);
   /* a PPC image, for Wii mode */
   if (signature_type != 1)
      return dol_ancast_error("signature type", signature_type);
   if (image_type != ANCAST_IMAGE_TYPE_ESPRESSO_WII)
      return dol_ancast_error("image type", image_type);
   if (body_size > section->size - ANCAST_HEADER_SIZE)
      return dol_ancast_error("body size", body_size);

   SHA1Digest(body, body_size, digest);
   if (memcmp(digest, header + ANCAST_BODY_HASH, sizeof(digest)))
      return dol_ancast_error("body hash", common_read_be32(digest));

   if (console_type != ANCAST_CONSOLE_TYPE_DEV && console_type != ANCAST_CONSOLE_TYPE_RETAIL)
      return dol_ancast_error("console type", console_type);
   if (aes_init(&ctx, console_type == ANCAST_CONSOLE_TYPE_DEV ? dev_key : retail_key, 16))
      return false;

   /* The body is decrypted straight into emulated memory, behind its header */
   out = mem_get_pointer_for_range(memory, section->address + ANCAST_HEADER_SIZE, body_size);
   if (!out || body_size % AES_BLOCK_SIZE)
      return false;
   aes_cbc_decrypt(&ctx, iv, body, out, body_size);
   mem_copy_to_emu(memory, section->address, header, ANCAST_HEADER_SIZE);
   return true;
}

bool dol_load(const executable_t *exe, memory_manager_t *memory, bool only_in_mem1)
{
   const uint32_t mem1_size = mem_mem1_size_real(memory);
   dol_section_t section;
   int i;

   if (exe->is_ancast)
   {
      dol_get_section(exe, DOL_NUM_TEXT, &section);
      return dol_load_ancast(&section, memory);
   }

   for (i = 0; i < DOL_NUM_SECTIONS; i++)
   {
      dol_get_section(exe, i, &section);
      if (section.size
            && (!only_in_mem1 || (uint32_t)(section.address + section.aligned_size) < mem1_size))
         mem_copy_to_emu(memory, section.address, section.data, section.aligned_size);
   }
   return true;
}
