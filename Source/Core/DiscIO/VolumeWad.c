/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DiscIO/VolumeKinds.h"

#include <stdlib.h>
#include <string.h>

#include <crypto/crypto.h>
#include <lrc_hash.h>

#include "Common/Align.h"
#include "Common/Logging/LogC.h"
#include "Core/IOS/IOSC.h"

/* A header with the sizes of the parts, big endian, which follow, each on a multiple of 0x40:
 * http://wiibrew.org/wiki/WAD_files */
#define WAD_HEADER_SIZE 0x00
#define WAD_CERTS_SIZE  0x08
#define WAD_TICKET_SIZE 0x10
#define WAD_TMD_SIZE    0x14
#define WAD_ALIGNMENT   0x40

typedef struct volume_wad
{
   disc_volume_t base;
   es_blob_t ticket;
   es_blob_t tmd;
   es_blob_t certs;
   u32 ticket_offset;
   u32 contents_offset;
} volume_wad_t;

/* The part of the WAD at offset, left none when it is not all there */
static void wad_read_part(volume_wad_t *wad, es_blob_t *part, u32 offset, u32 size)
{
   u8 *const data = size <= wad->base.blob->size ? es_blob_resize(part, size) : NULL;
   if (data && !disc_blob_read(wad->base.blob, offset, size, data))
      es_blob_free(part);
}

disc_volume_t *volume_wad_new(disc_blob_t *blob)
{
   volume_wad_t *const wad = (volume_wad_t*)calloc(1, sizeof(*wad));
   u8 header[0x20]         = {0};
   u32 certs_offset, certs_size, ticket_size, tmd_offset, tmd_size;

   if (!wad)
   {
      disc_blob_close(blob);
      return NULL;
   }
   wad->base.kind = DISC_VOLUME_WAD;
   wad->base.blob = blob;
   if (!disc_blob_read(blob, 0, sizeof(header), header))
      memset(header, 0, sizeof(header));
   certs_size   = common_read_be32(header + WAD_CERTS_SIZE);
   ticket_size  = common_read_be32(header + WAD_TICKET_SIZE);
   tmd_size     = common_read_be32(header + WAD_TMD_SIZE);
   certs_offset = common_align_up_u32(common_read_be32(header + WAD_HEADER_SIZE), WAD_ALIGNMENT);

   wad->ticket_offset   = certs_offset + common_align_up_u32(certs_size, WAD_ALIGNMENT);
   tmd_offset           = wad->ticket_offset + common_align_up_u32(ticket_size, WAD_ALIGNMENT);
   wad->contents_offset = tmd_offset + common_align_up_u32(tmd_size, WAD_ALIGNMENT);

   wad_read_part(wad, &wad->ticket, wad->ticket_offset, ticket_size);
   if (es_tmd_is_valid_size(tmd_size))
   {
      wad_read_part(wad, &wad->tmd, tmd_offset, tmd_size);
      wad_read_part(wad, &wad->certs, certs_offset, certs_size);
   }
   else
      common_log(COMMON_LOG_LERROR, COMMON_LOG_DISCIO, __FILE__, __LINE__,
            "TMD has an invalid size: %u bytes", (unsigned)tmd_size);
   return &wad->base;
}

void volume_wad_free(disc_volume_t *volume)
{
   volume_wad_t *const wad = (volume_wad_t*)volume;
   es_blob_free(&wad->certs);
   es_blob_free(&wad->tmd);
   es_blob_free(&wad->ticket);
   disc_blob_close(volume->blob);
   free(wad);
}

bool volume_wad_title_id(const disc_volume_t *volume, u64 *title_id)
{
   u8 bytes[8];
   if (!disc_blob_read(volume->blob,
             (u64)((const volume_wad_t*)volume)->ticket_offset + offsetof(es_ticket_t, title_id),
             sizeof(bytes), bytes))
      return false;
   *title_id = common_read_be64(bytes);
   return true;
}

const es_blob_t *volume_wad_ticket(const disc_volume_t *volume)
{
   return &((const volume_wad_t*)volume)->ticket;
}

const es_blob_t *disc_wad_tmd(const disc_volume_t *wad)
{
   return &((const volume_wad_t*)wad)->tmd;
}

const uint8_t *disc_wad_certs(const disc_volume_t *wad, size_t *size)
{
   const es_blob_t *const certs = &((const volume_wad_t*)wad)->certs;
   *size                        = certs->size;
   return certs->bytes;
}

bool disc_wad_read(const disc_volume_t *wad, uint64_t offset, uint64_t size, uint8_t *data)
{
   return disc_blob_read(wad->blob, offset, size, data);
}

/* The i-th content of the TMD, and where it is; the offset goes on from the one before */
static bool wad_next_content(const volume_wad_t *wad, u16 i, es_content_t *content, u64 *offset)
{
   es_content_t before;
   if (!i)
      *offset = wad->contents_offset;
   else if (es_tmd_content(&wad->tmd, i - 1, &before))
      *offset += common_align_up_u64(before.size, WAD_ALIGNMENT);
   return i < es_tmd_num_contents(&wad->tmd) && es_tmd_content(&wad->tmd, i, content);
}

bool disc_wad_content_location(const disc_volume_t *wad, uint16_t index, uint64_t *offset,
      uint64_t *size)
{
   es_content_t content;
   u64 at = 0;
   u16 i;
   for (i = 0; wad_next_content((const volume_wad_t*)wad, i, &content, &at); i++)
   {
      if (content.index == index)
      {
         *offset = at;
         *size   = common_align_up_u64(content.size, WAD_ALIGNMENT);
         return true;
      }
   }
   return false;
}

/* Whether the content, of size bytes with what it is padded to, decrypts to what its hash is of */
static bool wad_content_matches(const es_content_t *content, const u8 *encrypted, size_t size,
      const es_blob_t *ticket)
{
   struct aes_ctx aes;
   struct sha1_state sha1;
   u8 digest[ES_SHA1_SIZE];
   u8 iv[AES_BLOCK_SIZE] = {0};
   u8 chunk[2048];
   u8 key[16];
   size_t offset = 0;

   es_ticket_title_key(ticket, es_ticket_is_devkit(ticket), key);
   if (aes_init(&aes, key, sizeof(key)))
      return false;
   common_write_be16(iv, content->index);
   sha1_stream_init(&sha1);
   while (offset < size)
   {
      const size_t left   = size - offset;
      const size_t n      = left < sizeof(chunk) ? left : sizeof(chunk);
      const u64 to_hash   = content->size > offset ? content->size - offset : 0;
      aes_cbc_decrypt(&aes, iv, encrypted + offset, chunk, n);
      sha1_stream_update(&sha1, chunk, to_hash < n ? (size_t)to_hash : n);
      offset += n;
   }
   sha1_stream_final(&sha1, digest);
   return !memcmp(digest, content->sha1, sizeof(digest));
}

static bool wad_ticket_is_signed(const es_blob_t *ticket)
{
   size_t size, i;
   const u8 *const signature = es_signature_bytes(ticket->bytes, &size);
   for (i = 0; i < size; i++)
   {
      if (signature[i])
         return true;
   }
   return false;
}

void disc_wad_ticket(const disc_volume_t *volume, es_blob_t *ticket)
{
   const volume_wad_t *const wad = (const volume_wad_t*)volume;
   es_content_t content, smallest = {0};
   u64 offset = 0, smallest_offset = 0, padded_size;
   const u8 *data;
   u8 *copy = NULL;
   u8 *key_index;
   u8 own_index;
   u16 i;

   es_blob_set(ticket, wad->ticket.bytes, wad->ticket.size);
   /* One that is signed has the right common key. Otherwise it is found by trying each on a
    * content, the smallest so that it is done soon. */
   if (!es_ticket_is_valid(ticket) || !es_tmd_is_valid(&wad->tmd) || wad_ticket_is_signed(ticket))
      return;
   for (i = 0; wad_next_content(wad, i, &content, &offset); i++)
   {
      if (!i || content.size < smallest.size)
      {
         smallest        = content;
         smallest_offset = offset;
      }
   }
   if (!i || smallest.size > volume->blob->size)
      return;

   padded_size = common_align_up_u64(smallest.size, WAD_ALIGNMENT);
   data        = disc_blob_view(volume->blob, smallest_offset, padded_size);
   if (!data)
   {
      copy = (u8*)malloc(padded_size ? (size_t)padded_size : 1);
      if (!copy || !disc_blob_read(volume->blob, smallest_offset, padded_size, copy))
      {
         free(copy);
         return;
      }
      data = copy;
   }

   key_index = ticket->bytes + offsetof(es_ticket_t, common_key_index);
   own_index = *key_index;
   if (own_index >= IOSC_NUM_COMMON_KEYS ||
         !wad_content_matches(&smallest, data, (size_t)padded_size, ticket))
   {
      for (i = 0; i < IOSC_NUM_COMMON_KEYS; i++)
      {
         *key_index = (u8)i;
         if (i != own_index && wad_content_matches(&smallest, data, (size_t)padded_size, ticket))
            break;
      }
      if (i == IOSC_NUM_COMMON_KEYS)
      {
         *key_index = own_index;
         common_log(COMMON_LOG_LERROR, COMMON_LOG_DISCIO, __FILE__, __LINE__,
               "Couldn't find valid common key for WAD file (%u specified)", (unsigned)own_index);
      }
   }
   free(copy);
}
