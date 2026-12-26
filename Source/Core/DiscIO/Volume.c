/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DiscIO/Volume.h"

#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>

#include "Common/StringUtil.h"
#include "Core/Config/MainSettings.h"
#include "DiscIO/VolumeKinds.h"

static const es_blob_t s_no_blob = {NULL, 0};

/* ---- Made and freed */

static bool blob_has_magic(disc_blob_t *blob, u64 offset, u32 magic)
{
   u32 value;
   return disc_blob_read_be32(blob, offset, &value) && value == magic;
}

/* Takes blob; is_cached for its cache in memory, which is only made for a disc */
static disc_volume_t *open_disc(disc_blob_t *blob, bool is_cached)
{
   const bool is_wii = blob && blob_has_magic(blob, DISC_WII_MAGIC_ADDRESS, DISC_WII_MAGIC);
   if (!blob || (!is_wii && !blob_has_magic(blob, DISC_GAMECUBE_MAGIC_ADDRESS,
                                  DISC_GAMECUBE_MAGIC)))
   {
      disc_blob_close(blob);
      return NULL;
   }
   if (is_cached)
      blob = disc_blob_cached(blob, true);
   return is_wii ? volume_wii_new(blob) : volume_gc_new(blob);
}

disc_volume_t *disc_volume_open_disc(const char *path)
{
   return open_disc(disc_blob_open(path), config_get_bool(&MAIN_LOAD_GAME_INTO_MEMORY));
}

disc_volume_t *disc_volume_open_blob(disc_blob_t *blob)
{
   return open_disc(blob, false);
}

disc_volume_t *disc_volume_open_wad(const char *path)
{
   disc_blob_t *const blob = disc_blob_open(path);
   u32 magic;
   /* "Is", or "ib" for boot2's */
   if (blob && disc_blob_read_be32(blob, 2, &magic) && (magic == 0x00204973 || magic == 0x00206962))
      return volume_wad_new(blob);
   disc_blob_close(blob);
   return NULL;
}

void disc_volume_close(disc_volume_t *volume)
{
   if (!volume)
      return;
   switch (volume->kind)
   {
   case DISC_VOLUME_GC:
      volume_gc_free(volume);
      break;
   case DISC_VOLUME_WII:
      volume_wii_free(volume);
      break;
   case DISC_VOLUME_WAD:
      volume_wad_free(volume);
      break;
   }
}

const disc_blob_t *disc_volume_blob(const disc_volume_t *volume)
{
   return volume->blob;
}

/* ---- What it is */

disc_region_t disc_volume_region(const disc_volume_t *volume)
{
   switch (volume->kind)
   {
   case DISC_VOLUME_GC:
      return volume_gc_region((const volume_gc_t*)volume);
   case DISC_VOLUME_WII:
      return volume_wii_region(volume);
   default:
      return es_tmd_is_valid(disc_wad_tmd(volume)) ? es_tmd_region(disc_wad_tmd(volume))
                                                   : DISC_REGION_UNKNOWN;
   }
}

disc_platform_t disc_volume_platform(const disc_volume_t *volume)
{
   switch (volume->kind)
   {
   case DISC_VOLUME_GC:
      return ((const volume_gc_t*)volume)->is_triforce ? DISC_PLATFORM_TRIFORCE
                                                       : DISC_PLATFORM_GAMECUBE_DISC;
   case DISC_VOLUME_WII:
      return DISC_PLATFORM_WII_DISC;
   default:
      return DISC_PLATFORM_WII_WAD;
   }
}

/* The ID that a disc or a partition begins with, 6 characters and a NUL */
static bool read_disc_id(const disc_volume_t *volume, u64 partition, char *id)
{
   unsigned i;
   id[6] = '\0';
   if (disc_volume_platform(volume) == DISC_PLATFORM_TRIFORCE)
      volume_gc_triforce_id((const volume_gc_t*)volume, id);
   else if (!disc_volume_read(volume, partition, 0, 6, (u8*)id))
   {
      id[0] = '\0';
      return false;
   }
   /* We don't want game IDs to contain characters that are unprintable or might cause path
    * traversal. Game IDs normally only contain ASCII uppercase letters and numbers,
    * but GNHE5d contains a lowercase letter, so let's allow all ASCII letters and numbers. */
   for (i = 0; i < 6; i++)
   {
      if (!common_char_is_alnum(id[i]))
         id[i] = '-';
   }
   return true;
}

void disc_volume_game_id(const disc_volume_t *volume, uint64_t partition, char *out, size_t size)
{
   char id[ES_GAME_ID_SIZE] = "";
   if (volume->kind != DISC_VOLUME_WAD)
      read_disc_id(volume, partition, id);
   else if (es_tmd_is_valid(disc_wad_tmd(volume)))
      es_tmd_game_id(disc_wad_tmd(volume), id);
   strlcpy(out, id, size);
}

void disc_volume_gametdb_id(const disc_volume_t *volume, uint64_t partition, char *out,
      size_t size)
{
   if (volume->kind == DISC_VOLUME_WAD)
   {
      char id[ES_GAME_ID_SIZE] = "";
      if (es_tmd_is_valid(disc_wad_tmd(volume)))
         es_tmd_gametdb_id(disc_wad_tmd(volume), id);
      strlcpy(out, id, size);
      return;
   }
   /* Datel discs for the GameCube can have one of two different game IDs:
    *
    * 1: GNHE5d. (Yes, with a lowercase d.) This game ID is used not only for
    * all kinds of Datel discs, but also for the licensed release NHL Hitz 2002.
    *
    * 2: DTLX01. This game ID is used for a few late Datel releases. Both Action Replay
    * and FreeLoader are known to have been released under this game ID.
    *
    * Since no game ID used for Datel discs uniquely represents one product,
    * never use the game ID of a Datel disc for looking up the title or cover art. */
   if (volume->kind == DISC_VOLUME_GC && disc_volume_is_datel(volume))
      strlcpy(out, "", size);
   else
      disc_volume_game_id(volume, partition, out, size);
}

bool disc_volume_revision(const disc_volume_t *volume, uint64_t partition, uint16_t *revision)
{
   u8 value;
   if (volume->kind == DISC_VOLUME_WAD)
   {
      if (!es_tmd_is_valid(disc_wad_tmd(volume)))
         return false;
      *revision = es_tmd_title_version(disc_wad_tmd(volume));
      return true;
   }
   if (!disc_volume_read(volume, partition, 7, 1, &value))
      return false;
   *revision = value;
   return true;
}

uint32_t disc_volume_memory_size(const disc_volume_t *volume)
{
   /* Simulated memory size is a 32-bit unsigned integer in the `bi2.bin` file at offset `0x04`.
    * Apploader reads this and "simulates" a smaller memory size. Originally useful for simulating
    * 24 MiB of memory on devkits with 48 MiB. */
   u32 size;
   return volume->kind != DISC_VOLUME_WAD &&
                   disc_volume_read_be32(volume, disc_volume_game_partition(volume),
                         DISC_BI2_ADDRESS + 4, &size)
              ? size
              : 0;
}

uint32_t disc_volume_num_partitions(const disc_volume_t *volume)
{
   return volume->kind == DISC_VOLUME_WII ? volume_wii_num_partitions(volume) : 0;
}

uint64_t disc_volume_partition(const disc_volume_t *volume, uint32_t index)
{
   return volume->kind == DISC_VOLUME_WII ? volume_wii_partition(volume, index)
                                          : DISC_PARTITION_NONE;
}

uint64_t disc_volume_game_partition(const disc_volume_t *volume)
{
   return volume->kind == DISC_VOLUME_WII ? volume_wii_game_partition(volume)
                                          : DISC_PARTITION_NONE;
}

bool disc_volume_title_id(const disc_volume_t *volume, uint64_t partition, uint64_t *title_id)
{
   const es_blob_t *ticket;
   if (volume->kind == DISC_VOLUME_WAD)
      return volume_wad_title_id(volume, title_id);
   ticket = disc_volume_ticket(volume, partition);
   if (!es_ticket_is_valid(ticket))
      return false;
   *title_id = es_ticket_title_id(ticket);
   return true;
}

const es_blob_t *disc_volume_tmd(const disc_volume_t *volume, uint64_t partition)
{
   const es_blob_t *tmd = NULL;
   if (volume->kind == DISC_VOLUME_WII)
      tmd = volume_wii_tmd(volume, partition);
   else if (volume->kind == DISC_VOLUME_WAD)
      tmd = disc_wad_tmd(volume);
   return tmd ? tmd : &s_no_blob;
}

const es_blob_t *disc_volume_ticket(const disc_volume_t *volume, uint64_t partition)
{
   const es_blob_t *ticket = NULL;
   if (volume->kind == DISC_VOLUME_WII)
      ticket = volume_wii_ticket(volume, partition);
   else if (volume->kind == DISC_VOLUME_WAD)
      ticket = volume_wad_ticket(volume);
   return ticket ? ticket : &s_no_blob;
}

const disc_fst_t *disc_volume_fst(const disc_volume_t *volume, uint64_t partition)
{
   switch (volume->kind)
   {
   case DISC_VOLUME_GC:
      return ((const volume_gc_t*)volume)->fst;
   case DISC_VOLUME_WII:
      return volume_wii_fst(volume, partition);
   default:
      return NULL;
   }
}

bool disc_volume_is_datel(const disc_volume_t *volume)
{
   char id[7];
   u64 dol_offset;
   if (volume->kind == DISC_VOLUME_WII)
      return volume_wii_game_partition(volume) == DISC_PARTITION_NONE;
   if (volume->kind == DISC_VOLUME_WAD)
      return false;
   return (read_disc_id(volume, DISC_PARTITION_NONE, id) && !strcmp(id, "DTLX01")) ||
          !disc_volume_dol(volume, DISC_PARTITION_NONE, &dol_offset, NULL);
}

bool disc_volume_is_directory(const disc_volume_t *volume)
{
   return volume->blob->is_directory;
}

uint64_t disc_volume_data_size(const disc_volume_t *volume, bool *accurate)
{
   *accurate = volume->blob->is_accurate;
   return volume->blob->size;
}

bool disc_volume_has_large_blocks(const disc_volume_t *volume)
{
   return volume->blob->block_size > 0x200000;
}

bool disc_volume_has_wii_hashes(const disc_volume_t *volume)
{
   return volume->kind == DISC_VOLUME_WII && volume_wii_has_hashes(volume);
}

uint64_t disc_volume_raw_offset(const disc_volume_t *volume, uint64_t partition, uint64_t offset)
{
   return volume->kind == DISC_VOLUME_WII ? volume_wii_raw_offset(volume, partition, offset)
                                          : offset;
}

/* ---- Reads */

bool disc_volume_read(const disc_volume_t *volume, uint64_t partition, uint64_t offset,
      uint64_t length, uint8_t *data)
{
   if (partition == DISC_PARTITION_NONE)
      return disc_blob_read(volume->blob, offset, length, data);
   return volume->kind == DISC_VOLUME_WII &&
          volume_wii_read(volume, partition, offset, length, data);
}

bool disc_volume_read_be32(const disc_volume_t *volume, uint64_t partition, uint64_t offset,
      uint32_t *value)
{
   u8 bytes[4];
   if (!disc_volume_read(volume, partition, offset, sizeof(bytes), bytes))
      return false;
   *value = common_read_be32(bytes);
   return true;
}

bool disc_volume_read_offset(const disc_volume_t *volume, uint64_t partition, uint64_t offset,
      uint64_t *value)
{
   u32 words;
   if (!disc_volume_read_be32(volume, partition, offset, &words))
      return false;
   *value = (u64)words << (volume->kind == DISC_VOLUME_WII ? 2 : 0);
   return true;
}

/* Whether the bytes are on the disc as they are, and where */
static bool plain_offset(const disc_volume_t *volume, u64 partition, u64 offset, u64 length,
      u64 *raw_offset)
{
   *raw_offset = offset;
   return partition == DISC_PARTITION_NONE ||
          (volume->kind == DISC_VOLUME_WII &&
                volume_wii_plain_offset(volume, partition, offset, length, raw_offset));
}

const uint8_t *disc_volume_view(const disc_volume_t *volume, uint64_t partition, uint64_t offset,
      uint64_t length)
{
   u64 raw_offset;
   return plain_offset(volume, partition, offset, length, &raw_offset)
              ? disc_blob_view(volume->blob, raw_offset, length)
              : NULL;
}

void disc_volume_prefetch(const disc_volume_t *volume, uint64_t partition, uint64_t offset,
      uint64_t length)
{
   u64 raw_offset;
   if (plain_offset(volume, partition, offset, length, &raw_offset))
      disc_blob_prefetch(volume->blob, raw_offset, length);
}

/* ---- What the disc has on it */

bool disc_volume_file_at(const disc_volume_t *volume, uint64_t partition, uint64_t offset,
      uint64_t *file_offset, uint32_t *file_size, char *path, size_t path_size)
{
   disc_fst_t *const fst = (disc_fst_t*)disc_volume_fst(volume, partition);
   const u32 file        = fst ? disc_fst_find_offset(fst, offset) : 0;
   if (!file)
      return false;
   *file_offset = disc_fst_file_offset(fst, file);
   *file_size   = disc_fst_file_size(fst, file);
   disc_fst_path(fst, file, path, path_size);
   return true;
}

bool disc_volume_dol(const disc_volume_t *volume, uint64_t partition, uint64_t *offset,
      uint32_t *size)
{
   /* 7 segments of code and 11 of data, by the offsets, the addresses and the sizes of each */
   enum { DOL_SEGMENTS = 18, DOL_SIZES = 0x90 / 4, DOL_WORDS = DOL_SIZES + DOL_SEGMENTS };
   u8 header[DOL_WORDS * 4];
   unsigned i;

   /* A Datel disc has 0 for the offset, which its apploader does not use */
   if (volume->kind == DISC_VOLUME_WAD ||
         !disc_volume_read_offset(volume, partition, 0x420, offset) || !*offset)
      return false;
   if (!size)
      return true;
   if (!disc_volume_read(volume, partition, *offset, sizeof(header), header))
      return false;
   *size = 0;
   for (i = 0; i < DOL_SEGMENTS; i++)
   {
      const u32 end = common_read_be32(header + i * 4) +
                      common_read_be32(header + (DOL_SIZES + i) * 4);
      if (end > *size)
         *size = end;
   }
   return true;
}

static u64 max_u64(u64 a, u64 b)
{
   return a > b ? a : b;
}

static u64 partition_biggest_offset(const disc_volume_t *volume, u64 partition, u64 biggest)
{
   const disc_fst_t *const fst = disc_volume_fst(volume, partition);
   u64 offset, size;
   u32 dol_size;

   if (partition != DISC_PARTITION_NONE)
      biggest = max_u64(biggest, disc_volume_raw_offset(volume, partition, DISC_HEADER_SIZE));
   if (disc_volume_dol(volume, partition, &offset, &dol_size))
      biggest = max_u64(biggest, disc_volume_raw_offset(volume, partition, offset + dol_size));
   if (disc_volume_read_offset(volume, partition, 0x424, &offset) &&
         disc_volume_read_offset(volume, partition, 0x428, &size))
      biggest = max_u64(biggest, disc_volume_raw_offset(volume, partition, offset + size));
   if (fst)
   {
      u64 end = 0;
      u32 i;
      for (i = 1; i < disc_fst_num_entries(fst); i++)
      {
         if (!disc_fst_is_directory(fst, i))
            end = max_u64(end, disc_fst_file_offset(fst, i) + disc_fst_file_size(fst, i));
      }
      biggest = max_u64(biggest, disc_volume_raw_offset(volume, partition, end));
   }
   return biggest;
}

uint64_t disc_volume_biggest_offset(const disc_volume_t *volume)
{
   const u32 num_partitions = disc_volume_num_partitions(volume);
   bool has_any             = false;
   u64 biggest =
         disc_volume_platform(volume) == DISC_PLATFORM_GAMECUBE_DISC ? 0x460 : 0x50000;
   u32 i;

   /* If a partition doesn't seem to contain any valid data, skip it.
    * This can happen when certain programs that create WBFS files scrub the entirety of
    * the Masterpiece partitions in Super Smash Bros. Brawl without removing them from
    * the partition table. https://bugs.dolphin-emu.org/issues/8733 */
   for (i = 0; i < num_partitions; i++)
   {
      const u64 partition = disc_volume_partition(volume, i);
      u32 magic;
      if (disc_volume_read_be32(volume, partition, DISC_WII_MAGIC_ADDRESS, &magic) &&
            magic == DISC_WII_MAGIC)
      {
         biggest = partition_biggest_offset(volume, partition, biggest);
         has_any = true;
      }
   }
   return has_any ? biggest : partition_biggest_offset(volume, DISC_PARTITION_NONE, biggest);
}
