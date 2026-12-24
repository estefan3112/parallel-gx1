/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/GCMemcard/GCMemcard.h"

#include <string.h>

#include "Common/Hash.h"
#include "Common/Logging/LogC.h"
#include "Core/HW/GCMemcard/GCMemcardDirectory.h"
#include "Core/HW/GCMemcard/GCMemcardRaw.h"

#define MEMCARD_ERROR(message) \
   common_log(COMMON_LOG_LERROR, COMMON_LOG_EXPANSIONINTERFACE, __FILE__, __LINE__, \
         "Memory card: %s", message)

typedef char memcard_header_data_size_check[sizeof(memcard_header_data_t) == 0x26 ? 1 : -1];
typedef char memcard_header_size_check[sizeof(memcard_header_t) == MEMCARD_BLOCK_SIZE ? 1 : -1];
typedef char memcard_dentry_size_check[sizeof(memcard_dentry_t) == MEMCARD_DENTRY_SIZE ? 1 : -1];
typedef char memcard_dir_size_check[sizeof(memcard_directory_t) == MEMCARD_BLOCK_SIZE ? 1 : -1];
typedef char memcard_bat_size_check[sizeof(memcard_bat_t) == MEMCARD_BLOCK_SIZE ? 1 : -1];

/* The sum of the size bytes at data as big endian halfwords, and that of their complements; either
 * is 0 for 0xffff */
static void memcard_checksums(const void *data, size_t size, u16 *sum_out, u16 *inv_out)
{
   const u8 *const bytes = (const u8*)data;
   const size_t count    = size / 2;
   u32 sum               = 0;
   u16 inv;
   size_t i;
   for (i = 0; i < count; i++)
      sum += common_read_be16(&bytes[i * 2]);
   /* ~x is 0xffff - x */
   inv      = (u16)(0u - (u32)count - sum);
   *sum_out = (u16)sum == 0xffff ? 0 : common_swap16((u16)sum);
   *inv_out = inv == 0xffff ? 0 : common_swap16(inv);
}

/* The checksummed part of each block */
#define HEADER_CHECKSUMS(header, sum, inv) \
   memcard_checksums(header, offsetof(memcard_header_t, checksum), sum, inv)
#define DIRECTORY_CHECKSUMS(directory, sum, inv) \
   memcard_checksums(directory, offsetof(memcard_directory_t, checksum), sum, inv)
#define BAT_CHECKSUMS(bat, sum, inv) \
   memcard_checksums(&(bat)->update_counter, \
         sizeof(memcard_bat_t) - offsetof(memcard_bat_t, update_counter), sum, inv)

void memcard_header_data_init(memcard_header_data_t *data, const CardFlashId flash_id,
      u16 size_mbits, bool shift_jis, u32 rtc_bias, u32 sram_language, u64 format_time)
{
   const common_be64_t format_time_be = common_be64_make(format_time);
   u64 rand                           = format_time;
   int i;

   /* The constants are the SDK's, and what the console expects */
   for (i = 0; i < 12; i++)
   {
      rand            = (rand * 0x41c64e6du + 0x3039u) >> 16;
      data->serial[i] = (u8)(flash_id[i] + (u32)rand);
      rand            = (rand * 0x41c64e6du + 0x3039u) >> 16;
      rand           &= 0x7fffu;
   }
   /* The header is packed: the time is unaligned, so it is copied in, not assigned */
   memcpy(&data->format_time, &format_time_be, sizeof(format_time_be));
   data->sram_bias     = rtc_bias;
   data->sram_language = common_be32_make(sram_language);
   /* 1 works in slot A, 0 in both */
   data->dtv_status    = 0;
   data->device_id     = common_be16_make(0);
   data->size_mbits    = common_be16_make(size_mbits);
   data->encoding      = common_be16_make(shift_jis ? 1 : 0);
}

void memcard_header_format(memcard_header_t *header, const memcard_header_data_t *data)
{
   u16 sum, inv;
   memset(header, 0xff, sizeof(*header));
   header->data = *data;
   HEADER_CHECKSUMS(header, &sum, &inv);
   header->checksum     = sum;
   header->checksum_inv = inv;
}

void memcard_directory_fix_checksums(memcard_directory_t *directory)
{
   u16 sum, inv;
   DIRECTORY_CHECKSUMS(directory, &sum, &inv);
   directory->checksum     = sum;
   directory->checksum_inv = inv;
}

void memcard_directory_format(memcard_directory_t *directory)
{
   memset(directory, 0xff, sizeof(*directory));
   directory->update_counter = common_be16_make(0);
   /* of what is there now */
   directory->checksum       = common_swap16(0xf003);
   directory->checksum_inv   = 0;
}

void memcard_bat_fix_checksums(memcard_bat_t *bat)
{
   u16 sum, inv;
   BAT_CHECKSUMS(bat, &sum, &inv);
   bat->checksum     = sum;
   bat->checksum_inv = inv;
}

void memcard_bat_format(memcard_bat_t *bat, u16 size_mbits)
{
   memset(bat, 0, sizeof(*bat));
   bat->free_blocks          = common_be16_make((u16)MEMCARD_FREE_BLOCKS(size_mbits));
   bat->last_allocated_block = common_be16_make(MEMCARD_SYSTEM_BLOCKS - 1);
   memcard_bat_fix_checksums(bat);
}

void memcard_format(u8 *card, const memcard_header_data_t *data)
{
   const u16 size_mbits = common_be16_get(data->size_mbits);
   memcard_header_format((memcard_header_t*)card, data);
   memcard_directory_format((memcard_directory_t*)&card[MEMCARD_BLOCK_SIZE * 1]);
   memcard_directory_format((memcard_directory_t*)&card[MEMCARD_BLOCK_SIZE * 2]);
   memcard_bat_format((memcard_bat_t*)&card[MEMCARD_BLOCK_SIZE * 3], size_mbits);
   memcard_bat_format((memcard_bat_t*)&card[MEMCARD_BLOCK_SIZE * 4], size_mbits);
}

u16 memcard_bat_next(const memcard_bat_t *bat, u16 block)
{
   if (block < MEMCARD_SYSTEM_BLOCKS || block > 4091)
      return 0;
   return common_be16_get(bat->map[block - MEMCARD_SYSTEM_BLOCKS]);
}

u16 memcard_bat_assign(memcard_bat_t *bat, u16 count)
{
   const u16 free_blocks = common_be16_get(bat->free_blocks);
   const u16 first       = common_be16_get(bat->last_allocated_block) + 1;
   u16 block             = first;
   if (count > free_blocks)
      return 0xffff;
   for (; block - first + 1 < count; block++)
      bat->map[block - MEMCARD_SYSTEM_BLOCKS] = common_be16_make(block + 1);
   bat->map[block - MEMCARD_SYSTEM_BLOCKS] = common_be16_make(0xffff);
   bat->last_allocated_block = common_be16_make(block);
   bat->free_blocks          = common_be16_make(free_blocks - count);
   return first;
}

/* The two serial numbers of a card that saves are locked with */
static void memcard_lock_serials(const memcard_header_t *header, u32 *serial1, u32 *serial2)
{
   u32 words[8];
   memcpy(words, header, sizeof(words));
   *serial1 = words[0] ^ words[2] ^ words[4] ^ words[6];
   *serial2 = words[1] ^ words[3] ^ words[5] ^ words[7];
}

#define NAME_IS(entry, name) (!memcmp((entry)->filename, name, sizeof(name)))

void memcard_lock_save(const memcard_header_t *header, const memcard_dentry_t *entry, u8 *data,
      u32 blocks)
{
   u32 serial1, serial2;

   if (NAME_IS(entry, "f_zero.dat") && blocks == 4)
   {
      u16 checksum = 0xffff;
      u32 i;
      int bit;
      memcard_lock_serials(header, &serial1, &serial2);
      serial1 = common_swap32(serial1);
      serial2 = common_swap32(serial2);
      common_write_be16(&data[0x2066], (u16)(serial1 >> 16));
      common_write_be16(&data[0x7580], (u16)(serial2 >> 16));
      common_write_be16(&data[0x2060], (u16)serial1);
      common_write_be16(&data[0x2200], (u16)serial2);
      for (i = 2; i < 0x8000; i++)
      {
         checksum ^= data[i];
         for (bit = 0; bit < 8; bit++)
            checksum = (u16)((checksum >> 1) ^ (checksum & 1 ? 0x8408 : 0));
      }
      common_write_be16(data, (u16)~checksum);
   }
   else if (blocks >= 2)
   {
      const u8 *end;
      u32 checksum;
      if (NAME_IS(entry, "PSO_SYSTEM"))
         end = &data[0x2164];
      else if (NAME_IS(entry, "PSO3_SYSTEM"))
         end = &data[0x2174];
      else
         return;
      memcard_lock_serials(header, &serial1, &serial2);
      memcpy(&data[0x2158], &serial1, sizeof(serial1));
      memcpy(&data[0x215c], &serial2, sizeof(serial2));
      /* a CRC-32 that starts from a value of the game's */
      checksum = common_swap32(common_crc32_update(~0xdebb20e3u, &data[0x204c],
               (size_t)(end - &data[0x204c])));
      memcpy(&data[0x2048], &checksum, sizeof(checksum));
   }
}

static bool memcard_directory_is_valid(const memcard_directory_t *directory)
{
   u16 sum, inv;
   DIRECTORY_CHECKSUMS(directory, &sum, &inv);
   return sum == directory->checksum && inv == directory->checksum_inv;
}

static bool memcard_bat_is_valid(const memcard_bat_t *bat, u16 size_mbits)
{
   const u32 blocks = MEMCARD_FREE_BLOCKS(size_mbits);
   u32 free_blocks  = 0;
   u16 sum, inv;
   u32 i;
   BAT_CHECKSUMS(bat, &sum, &inv);
   if (sum != bat->checksum || inv != bat->checksum_inv)
      return false;
   for (i = 0; i < blocks; i++)
      free_blocks += bat->map[i].raw == 0;
   return free_blocks == common_be16_get(bat->free_blocks);
}

bool memcard_image_open(memcard_image_t *image, const u8 *data, u64 size)
{
   const memcard_header_t *const header = (const memcard_header_t*)data;
   const memcard_directory_t *const directories =
      (const memcard_directory_t*)&data[MEMCARD_BLOCK_SIZE];
   const memcard_bat_t *const bats = (const memcard_bat_t*)&data[MEMCARD_BLOCK_SIZE * 3];
   const u64 size_mbits            = size / (MEMCARD_BLOCK_SIZE * MEMCARD_MBIT_BLOCKS);
   bool directory_valid[2], bat_valid[2];
   u16 sum, inv;
   u32 i;

   if (size % (MEMCARD_BLOCK_SIZE * MEMCARD_MBIT_BLOCKS)
         || size_mbits < MEMCARD_MBITS_59 || size_mbits > MEMCARD_MBITS_2043
         || (size_mbits & (size_mbits - 1)))
   {
      MEMCARD_ERROR("no card has the size of the file");
      return false;
   }

   HEADER_CHECKSUMS(header, &sum, &inv);
   if (common_be16_get(header->data.size_mbits) != size_mbits
         || sum != header->checksum || inv != header->checksum_inv)
   {
      MEMCARD_ERROR("the header is damaged");
      return false;
   }

   /* To the console a card with two of these four damaged is, even with a good one of each left.
    * It copies the good one over a single damaged one, and has the same two in use then as here.
    * Of two good ones the first counts, unless the other has the higher counter. */
   for (i = 0; i < 2; i++)
   {
      directory_valid[i] = memcard_directory_is_valid(&directories[i]);
      bat_valid[i]       = memcard_bat_is_valid(&bats[i], (u16)size_mbits);
   }
   if (directory_valid[0] + directory_valid[1] + bat_valid[0] + bat_valid[1] < 3)
   {
      MEMCARD_ERROR("the directory and the block map are damaged");
      return false;
   }
   i = !directory_valid[0] || (directory_valid[1]
         && MEMCARD_COUNTER(&directories[1]) > MEMCARD_COUNTER(&directories[0]));
   image->directory = &directories[i];
   i = !bat_valid[0] || (bat_valid[1] && MEMCARD_COUNTER(&bats[1]) > MEMCARD_COUNTER(&bats[0]));
   image->bat       = &bats[i];
   image->data      = data;
   image->blocks    = (u32)size_mbits * MEMCARD_MBIT_BLOCKS;

   /* Each save has as many blocks in the map as in the directory */
   for (i = 0; i < MEMCARD_DIRLEN; i++)
   {
      const memcard_dentry_t *const entry = &image->directory->entries[i];
      u16 block                           = common_be16_get(entry->first_block);
      u32 left                            = common_be16_get(entry->block_count);
      if (MEMCARD_DENTRY_IS_FREE(entry))
         continue;
      while (left && block && block != 0xffff)
      {
         block = memcard_bat_next(image->bat, block);
         left--;
      }
      if (left || block != 0xffff || !common_be16_get(entry->block_count))
      {
         MEMCARD_ERROR("the directory and the block map do not agree");
         return false;
      }
   }
   return true;
}

const memcard_dentry_t *memcard_image_save(const memcard_image_t *image, u32 index)
{
   const memcard_dentry_t *const entry = &image->directory->entries[index];
   u32 left                            = common_be16_get(entry->block_count);
   u16 block                           = common_be16_get(entry->first_block);
   if (MEMCARD_DENTRY_IS_FREE(entry))
      return NULL;
   for (; left; left--)
   {
      if (block < MEMCARD_SYSTEM_BLOCKS || block >= image->blocks)
         return NULL;
      block = memcard_bat_next(image->bat, block);
   }
   return entry;
}

/* The kinds of cards */

void memory_card_read(memory_card_t *card, u32 address, u32 length, u8 *dest)
{
   if (card->is_folder)
      gci_memcard_read(card, address, length, dest);
   else
      raw_memcard_read(card, address, length, dest);
}

void memory_card_write(memory_card_t *card, u32 address, u32 length, const u8 *src)
{
   if (card->is_folder)
      gci_memcard_write(card, address, length, src);
   else
      raw_memcard_write(card, address, length, src);
}

void memory_card_clear_block(memory_card_t *card, u32 address)
{
   if (card->is_folder)
      gci_memcard_clear_block(card, address);
   else
      raw_memcard_clear_block(card, address);
}

void memory_card_clear_all(memory_card_t *card)
{
   /* a folder's saves stay */
   if (!card->is_folder)
      raw_memcard_clear_all(card);
}

void memory_card_do_state(memory_card_t *card, struct pointer_wrap *p)
{
   if (card->is_folder)
      gci_memcard_do_state(card, p);
   else
      raw_memcard_do_state(card, p);
}

void memory_card_free(memory_card_t *card)
{
   if (!card)
      return;
   if (card->is_folder)
      gci_memcard_free(card);
   else
      raw_memcard_free(card);
}
