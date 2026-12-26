/* Copyright 2020 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DiscIO/WiiEncryption.h"

#include <stdlib.h>
#include <string.h>

#include <crypto/crypto.h>
#include <lrc_hash.h>

#include "Common/ParallelFor.h"
#include "DiscIO/Volume.h"

#define NUM_H0    31
#define H0_CHUNK  0x400
#define SUBGROUP  8 /* blocks, that have the same H1 */
#define HASH_SIZE 20

typedef struct wii_hashes
{
   u8 h0[NUM_H0][HASH_SIZE]; /* of the block's data */
   u8 padding_0[20];
   u8 h1[SUBGROUP][HASH_SIZE]; /* of the h0 of the subgroup's blocks */
   u8 padding_1[32];
   u8 h2[WII_BLOCKS_PER_GROUP / SUBGROUP][HASH_SIZE]; /* of the h1 of the group's subgroups */
   u8 padding_2[32];
} wii_hashes_t;

typedef char wii_hashes_size_is_right[sizeof(wii_hashes_t) == WII_BLOCK_HASHES_SIZE ? 1 : -1];

/* What the threads that hash and encrypt a group's blocks take */
typedef struct group_job
{
   const u8 *data;
   wii_hashes_t *hashes;
   u8 *out;
   struct aes_ctx aes;
} group_job_t;

/* H0 hashes of one block, and that block's entry in the H1 table of its subgroup. */
static void hash_block(void *context, size_t i)
{
   const group_job_t *const job = (const group_job_t*)context;
   wii_hashes_t *const own      = &job->hashes[i];
   SHA1DigestMany(job->data + i * DISC_WII_BLOCK_DATA_SIZE, H0_CHUNK, H0_CHUNK, NUM_H0,
         &own->h0[0][0]);
   SHA1Digest(&own->h0[0][0], sizeof(own->h0), job->hashes[i - i % SUBGROUP].h1[i % SUBGROUP]);
}

static void encrypt_block(void *context, size_t i)
{
   const group_job_t *const job = (const group_job_t*)context;
   u8 *const out                = job->out + i * WII_BLOCK_SIZE;
   u8 iv[WII_KEY_SIZE]          = {0};
   aes_cbc_encrypt(&job->aes, iv, (const u8*)&job->hashes[i], out, WII_BLOCK_HASHES_SIZE);
   memcpy(iv, out + WII_BLOCK_IV_OFFSET, sizeof(iv));
   aes_cbc_encrypt(&job->aes, iv, job->data + i * DISC_WII_BLOCK_DATA_SIZE,
         out + WII_BLOCK_HASHES_SIZE, DISC_WII_BLOCK_DATA_SIZE);
}

static void hash_group(group_job_t *job)
{
   wii_hashes_t *const hashes = job->hashes;
   unsigned i;

   /* the padding stays 0 from when the memory was got */
   parallel_for(WII_BLOCKS_PER_GROUP, hash_block, job);
   for (i = 0; i < WII_BLOCKS_PER_GROUP; i++)
   {
      const unsigned first = i - i % SUBGROUP;
      if (i == first)
         SHA1Digest(&hashes[i].h1[0][0], sizeof(hashes[i].h1), hashes[0].h2[i / SUBGROUP]);
      else
         memcpy(hashes[i].h1, hashes[first].h1, sizeof(hashes[i].h1));
   }
   for (i = 1; i < WII_BLOCKS_PER_GROUP; i++)
      memcpy(hashes[i].h2, hashes[0].h2, sizeof(hashes[i].h2));
}

void wii_encryption_free(wii_encryption_t *encryption)
{
   free(encryption->memory);
   memset(encryption, 0, sizeof(*encryption));
}

/* The group whose data is at offset of the partition's, WII_GROUP_SIZE bytes, into out */
static bool encrypt_group(wii_encryption_t *encryption, disc_blob_t *blob, u64 data_offset,
      u64 data_size, const u8 *key, u64 offset, u8 *out)
{
   const u64 left = data_size > offset ? data_size - offset : 0;
   /* a block that is not all there is none */
   const size_t size = left < WII_GROUP_DATA_SIZE
                             ? (size_t)(left - left % DISC_WII_BLOCK_DATA_SIZE)
                             : WII_GROUP_DATA_SIZE;
   group_job_t job;

   if (size && !blob->ops->read_decrypted(blob, data_offset, offset, size, encryption->data))
      return false;
   memset(encryption->data + size, 0, WII_GROUP_DATA_SIZE - size);
   if (aes_init(&job.aes, key, WII_KEY_SIZE))
      return false;
   job.data   = encryption->data;
   job.hashes = (wii_hashes_t*)encryption->hashes;
   job.out    = out;
   hash_group(&job);
   parallel_for(WII_BLOCKS_PER_GROUP, encrypt_block, &job);
   return true;
}

static bool get_memory(wii_encryption_t *encryption)
{
   if (encryption->memory)
      return true;
   encryption->memory = (u8*)calloc(
         1, WII_GROUP_SIZE + WII_GROUP_DATA_SIZE + WII_BLOCKS_PER_GROUP * sizeof(wii_hashes_t));
   if (!encryption->memory)
      return false;
   encryption->group  = encryption->memory;
   encryption->data   = encryption->group + WII_GROUP_SIZE;
   encryption->hashes = encryption->data + WII_GROUP_DATA_SIZE;
   return true;
}

bool wii_encryption_read(wii_encryption_t *encryption, disc_blob_t *blob, u64 data_offset,
      u64 data_size, const u8 *key, u64 offset, u64 size, u8 *out)
{
   if (!get_memory(encryption))
      return false;
   while (size)
   {
      const u32 in_group     = (u32)(offset % WII_GROUP_SIZE);
      const u32 left         = WII_GROUP_SIZE - in_group;
      const u32 n            = size < left ? (u32)size : left;
      const u64 group_offset = data_offset + offset - in_group;
      const u64 group_data   = offset / WII_GROUP_SIZE * WII_GROUP_DATA_SIZE;
      const bool is_kept     = encryption->has_group && encryption->group_offset == group_offset;

      /* a whole group goes straight to the caller */
      if (n == WII_GROUP_SIZE && !is_kept)
      {
         if (!encrypt_group(encryption, blob, data_offset, data_size, key, group_data, out))
            return false;
      }
      else
      {
         if (!is_kept)
         {
            encryption->has_group = encrypt_group(encryption, blob, data_offset, data_size, key,
                  group_data, encryption->group);
            if (!encryption->has_group)
               return false;
            encryption->group_offset = group_offset;
         }
         memcpy(out, encryption->group + in_group, n);
      }
      offset += n;
      out += n;
      size -= n;
   }
   return true;
}
