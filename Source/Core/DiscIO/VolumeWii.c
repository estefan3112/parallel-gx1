/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DiscIO/VolumeKinds.h"

#include <stdlib.h>
#include <string.h>

#include <crypto/crypto.h>

#include "Common/Logging/LogC.h"
#include "DiscIO/WiiEncryption.h"

/* The disc has 4 tables of partitions, each the count and the offset of its entries, whose words
 * are a partition's offset and its type */
#define PARTITION_TABLES     0x40000
#define NUM_PARTITION_TABLES 4
#define PARTITION_TYPE_GAME  0
/* Of a table: far more than fit any disc, for one that is not right */
#define MAX_TABLE_ENTRIES    0x4000

typedef struct wii_partition
{
   u64 offset;
   u64 data_offset; /* on the disc */
   struct aes_ctx aes;
   bool has_key;
   bool is_tmd_read;
   bool is_fst_read;
   es_blob_t ticket;
   es_blob_t tmd;   /* read when it is asked for */
   disc_fst_t *fst; /* this too; NULL when it could not be */
} wii_partition_t;

typedef struct volume_wii
{
   disc_volume_t base;
   wii_partition_t *partitions; /* by their offsets */
   u32 num_partitions;
   u64 game_partition;
   bool has_hashes;
   bool has_encryption;
   u64 decrypted_block; /* the one in decrypted, by its offset on the disc */
   u8 decrypted[DISC_WII_BLOCK_DATA_SIZE];
   u8 encrypted[WII_BLOCK_SIZE]; /* one that the reader cannot lend */
} volume_wii_t;

#define NO_BLOCK (~(u64)0)

static wii_partition_t *find_partition(const disc_volume_t *volume, u64 offset)
{
   const volume_wii_t *const wii = (const volume_wii_t*)volume;
   u32 i;
   for (i = 0; i < wii->num_partitions; i++)
   {
      if (wii->partitions[i].offset == offset)
         return &wii->partitions[i];
   }
   return NULL;
}

/* What is at offset of the disc into part, left none when it is not all there */
static void read_part(const volume_wii_t *wii, es_blob_t *part, u64 offset, size_t size)
{
   u8 *const data = es_blob_resize(part, size);
   if (data && !disc_blob_read(wii->base.blob, offset, size, data))
      es_blob_free(part);
}

static void load_partition(volume_wii_t *wii, wii_partition_t *partition)
{
   u64 data_offset;
   if (!disc_volume_read_offset(&wii->base, DISC_PARTITION_NONE,
             partition->offset + WII_PARTITION_DATA_OFFSET, &data_offset))
      data_offset = 0;
   partition->data_offset = partition->offset + data_offset;
   read_part(wii, &partition->ticket, partition->offset, sizeof(es_ticket_t));
   if (wii->has_encryption && es_ticket_is_valid(&partition->ticket))
   {
      u8 key[WII_KEY_SIZE];
      es_ticket_title_key(&partition->ticket, es_ticket_is_devkit(&partition->ticket), key);
      partition->has_key = !aes_init(&partition->aes, key, sizeof(key));
   }
}

/* Room for one more at its place; one that is there already is let be */
static void add_partition(volume_wii_t *wii, u32 *room, u64 offset)
{
   u32 at = wii->num_partitions;
   while (at && wii->partitions[at - 1].offset > offset)
      at--;
   if (at && wii->partitions[at - 1].offset == offset)
      return;
   if (wii->num_partitions == *room)
   {
      const u32 new_room           = *room ? *room * 2 : 8;
      wii_partition_t *const grown = (wii_partition_t*)realloc(
            wii->partitions, new_room * sizeof(wii_partition_t));
      if (!grown)
         return;
      wii->partitions = grown;
      *room           = new_room;
   }
   memmove(&wii->partitions[at + 1], &wii->partitions[at],
         (wii->num_partitions - at) * sizeof(wii_partition_t));
   memset(&wii->partitions[at], 0, sizeof(wii_partition_t));
   wii->partitions[at].offset = offset;
   wii->num_partitions++;
}

static void read_partition_table(volume_wii_t *wii, u32 *room, unsigned table)
{
   disc_blob_t *const blob = wii->base.blob;
   u32 count, i;
   u64 entries;

   if (!disc_blob_read_be32(blob, PARTITION_TABLES + table * 8, &count) ||
         !disc_volume_read_offset(
               &wii->base, DISC_PARTITION_NONE, PARTITION_TABLES + table * 8 + 4, &entries))
      return;
   for (i = 0; i < count && i < MAX_TABLE_ENTRIES; i++)
   {
      u64 offset;
      u32 type;
      if (!disc_volume_read_offset(&wii->base, DISC_PARTITION_NONE, entries + i * 8, &offset) ||
            !disc_blob_read_be32(blob, entries + i * 8 + 4, &type))
         continue;
      if (type == PARTITION_TYPE_GAME && wii->game_partition == DISC_PARTITION_NONE)
         wii->game_partition = offset;
      add_partition(wii, room, offset);
   }
}

disc_volume_t *volume_wii_new(disc_blob_t *blob)
{
   volume_wii_t *const wii = (volume_wii_t*)calloc(1, sizeof(*wii));
   u32 room                = 0;
   u32 i;
   u8 flag;

   if (!wii)
   {
      disc_blob_close(blob);
      return NULL;
   }
   wii->base.kind       = DISC_VOLUME_WII;
   wii->base.blob       = blob;
   wii->game_partition  = DISC_PARTITION_NONE;
   wii->decrypted_block = NO_BLOCK;
   wii->has_hashes      = disc_blob_read_u8(blob, 0x60, &flag) && !flag;
   wii->has_encryption  = disc_blob_read_u8(blob, 0x61, &flag) && !flag;
   if (wii->has_encryption && !wii->has_hashes)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_DISCIO, __FILE__, __LINE__,
            "Wii disc has encryption but no hashes! This probably won't work well");

   for (i = 0; i < NUM_PARTITION_TABLES; i++)
      read_partition_table(wii, &room, i);
   for (i = 0; i < wii->num_partitions; i++)
      load_partition(wii, &wii->partitions[i]);
   return &wii->base;
}

void volume_wii_free(disc_volume_t *volume)
{
   volume_wii_t *const wii = (volume_wii_t*)volume;
   u32 i;
   for (i = 0; i < wii->num_partitions; i++)
   {
      es_blob_free(&wii->partitions[i].ticket);
      es_blob_free(&wii->partitions[i].tmd);
      disc_fst_free(wii->partitions[i].fst);
   }
   free(wii->partitions);
   disc_blob_close(volume->blob);
   free(wii);
}

disc_region_t volume_wii_region(const disc_volume_t *volume)
{
   u32 region;
   if (!disc_blob_read_be32(volume->blob, WII_REGION_DATA_ADDRESS, &region) ||
         region > DISC_REGION_NTSC_K)
      return DISC_REGION_UNKNOWN;
   return (disc_region_t)region;
}

uint32_t volume_wii_num_partitions(const disc_volume_t *volume)
{
   return ((const volume_wii_t*)volume)->num_partitions;
}

uint64_t volume_wii_partition(const disc_volume_t *volume, uint32_t index)
{
   const volume_wii_t *const wii = (const volume_wii_t*)volume;
   return index < wii->num_partitions ? wii->partitions[index].offset : DISC_PARTITION_NONE;
}

uint64_t volume_wii_game_partition(const disc_volume_t *volume)
{
   return ((const volume_wii_t*)volume)->game_partition;
}

const es_blob_t *volume_wii_ticket(const disc_volume_t *volume, u64 partition)
{
   const wii_partition_t *const found = find_partition(volume, partition);
   return found ? &found->ticket : NULL;
}

const es_blob_t *volume_wii_tmd(const disc_volume_t *volume, u64 partition)
{
   wii_partition_t *const found = find_partition(volume, partition);
   u32 size;
   u64 offset;

   if (!found || found->is_tmd_read)
      return found ? &found->tmd : NULL;
   found->is_tmd_read = true;
   if (!disc_blob_read_be32(volume->blob, partition + WII_PARTITION_TMD_SIZE, &size) ||
         !disc_volume_read_offset(
               volume, DISC_PARTITION_NONE, partition + WII_PARTITION_TMD_OFFSET, &offset))
      return &found->tmd;
   /* This check is normally done by ES in ES_DiVerify, but that would happen too late
    * (after allocating the buffer), so we do the check here. */
   if (es_tmd_is_valid_size(size))
      read_part((const volume_wii_t*)volume, &found->tmd, partition + offset, size);
   else
      common_log(COMMON_LOG_LERROR, COMMON_LOG_DISCIO, __FILE__, __LINE__, "Invalid TMD size");
   return &found->tmd;
}

const disc_fst_t *volume_wii_fst(const disc_volume_t *volume, u64 partition)
{
   wii_partition_t *const found = find_partition(volume, partition);
   if (!found)
      return NULL;
   if (!found->is_fst_read)
   {
      found->is_fst_read = true;
      found->fst         = disc_fst_read(volume, partition);
   }
   return found->fst;
}

bool volume_wii_has_hashes(const disc_volume_t *volume)
{
   return ((const volume_wii_t*)volume)->has_hashes;
}

u64 volume_wii_raw_offset(const disc_volume_t *volume, u64 partition, u64 offset)
{
   const wii_partition_t *const found = find_partition(volume, partition);
   if (!found)
      return offset;
   if (!volume_wii_has_hashes(volume))
      return found->data_offset + offset;
   return found->data_offset + offset / DISC_WII_BLOCK_DATA_SIZE * WII_BLOCK_SIZE +
          offset % DISC_WII_BLOCK_DATA_SIZE;
}

bool volume_wii_plain_offset(const disc_volume_t *volume, u64 partition, u64 offset, u64 length,
      u64 *raw_offset)
{
   const volume_wii_t *const wii = (const volume_wii_t*)volume;
   const u32 in_block            = (u32)(offset % DISC_WII_BLOCK_DATA_SIZE);
   if (wii->has_hashes && (wii->has_encryption || length > DISC_WII_BLOCK_DATA_SIZE - in_block))
      return false;
   if (!find_partition(volume, partition))
      return false;
   *raw_offset = volume_wii_raw_offset(volume, partition, offset);
   if (wii->has_hashes)
      *raw_offset += WII_BLOCK_HASHES_SIZE;
   return true;
}

/* A block's data, whose IV is the last bytes of the hashes before it, as they are encrypted */
static bool read_encrypted_block(volume_wii_t *wii, const struct aes_ctx *aes, u64 block, u8 *out)
{
   const u8 *in = disc_blob_view(wii->base.blob, block, WII_BLOCK_SIZE);
   u8 iv[WII_KEY_SIZE];
   if (!in)
   {
      if (!disc_blob_read(wii->base.blob, block, WII_BLOCK_SIZE, wii->encrypted))
         return false;
      in = wii->encrypted;
   }
   memcpy(iv, in + WII_BLOCK_IV_OFFSET, sizeof(iv));
   aes_cbc_decrypt(aes, iv, in + WII_BLOCK_HASHES_SIZE, out, DISC_WII_BLOCK_DATA_SIZE);
   return true;
}

bool volume_wii_read(const disc_volume_t *volume, u64 partition, u64 offset, u64 length, u8 *data)
{
   volume_wii_t *const wii            = (volume_wii_t*)volume;
   disc_blob_t *const blob            = volume->blob;
   const wii_partition_t *const found = find_partition(volume, partition);

   if (!found || length > ~(u64)0 - offset)
      return false;
   if (!wii->has_hashes)
      return disc_blob_read(blob, found->data_offset + offset, length, data);
   if (wii->has_encryption)
   {
      if (blob->ops->has_decrypted &&
            blob->ops->has_decrypted(blob, found->data_offset, offset, length))
         return blob->ops->read_decrypted(blob, found->data_offset, offset, length, data);
      if (!found->has_key)
         return false;
   }

   while (length)
   {
      const u64 block    = found->data_offset + offset / DISC_WII_BLOCK_DATA_SIZE * WII_BLOCK_SIZE;
      const u32 in_block = (u32)(offset % DISC_WII_BLOCK_DATA_SIZE);
      const u32 left     = DISC_WII_BLOCK_DATA_SIZE - in_block;
      const u32 n        = length < left ? (u32)length : left;

      if (!wii->has_encryption)
      {
         if (!disc_blob_read(blob, block + WII_BLOCK_HASHES_SIZE + in_block, n, data))
            return false;
      }
      /* a whole block goes straight to the caller, a part through the one kept */
      else if (n == DISC_WII_BLOCK_DATA_SIZE && wii->decrypted_block != block)
      {
         if (!read_encrypted_block(wii, &found->aes, block, data))
            return false;
      }
      else
      {
         if (wii->decrypted_block != block)
         {
            wii->decrypted_block = NO_BLOCK;
            if (!read_encrypted_block(wii, &found->aes, block, wii->decrypted))
               return false;
            wii->decrypted_block = block;
         }
         memcpy(data, wii->decrypted + in_block, n);
      }
      offset += n;
      data += n;
      length -= n;
   }
   return true;
}
