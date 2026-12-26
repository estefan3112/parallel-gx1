/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DiscIO/Blob.h"

#include <stdlib.h>
#include <string.h>

#include <encodings/deflate.h>

#include "Common/Hash.h"
#include "Common/Logging/LogC.h"

/* A GCZ file: this header, little endian, then for each block of the disc where it is in the data
 * that comes last, the top bit set for one that is not compressed, then the blocks' checksums.
 * Blocks that won't compress to less than 97% of the original size are stored as-is. */
typedef struct gcz_header
{
   u32 magic;
   u32 sub_type; /* GC image, whatever */
   u64 compressed_size;
   u64 disc_size;
   u32 block_size;
   u32 num_blocks;
} gcz_header_t;

#define GCZ_UNCOMPRESSED ((u64)1 << 63)
#define GCZ_CACHE_LINES  32
/* Far more than there are, and all lines of it still fit in memory */
#define GCZ_MAX_BLOCK_SIZE 0x2000000

/* A block that was read, kept for the next read of a part of it */
typedef struct gcz_line
{
   u64 block; /* counted from 1, 0 for none */
   u64 last_use;
   u8 *data;
} gcz_line_t;

typedef struct gcz_blob
{
   disc_blob_t base;
   gcz_header_t header;
   dfile_t file;
   u64 *blocks;
   u32 *hashes;
   u64 data_offset;
   u8 *compressed;
   u32 compressed_room;
   void *inflate; /* made once */
   gcz_line_t lines[GCZ_CACHE_LINES];
   u8 *line_data; /* of all of them */
   u64 uses;
} gcz_blob_t;

static void gcz_log_error(const char *what, u64 block)
{
   common_log(COMMON_LOG_LERROR, COMMON_LOG_DISCIO, __FILE__, __LINE__, "GCZ: %s (block %u)", what,
         (unsigned)block);
}

static void gcz_close(disc_blob_t *blob)
{
   gcz_blob_t *const gcz = (gcz_blob_t*)blob;
   dfile_close(&gcz->file);
   rinflate_free(gcz->inflate);
   free(gcz->line_data);
   free(gcz->compressed);
   free(gcz->hashes);
   free(gcz->blocks);
   free(gcz);
}

static disc_blob_t *gcz_copy(const disc_blob_t *blob)
{
   const gcz_blob_t *const gcz = (const gcz_blob_t*)blob;
   dfile_t file;
   memset(&file, 0, sizeof(file));
   dfile_duplicate(&file, &gcz->file);
   return disc_blob_open_gcz(&file, gcz->file.path);
}

/* The size a block has in the file */
static u64 gcz_block_size(const gcz_blob_t *gcz, u32 block)
{
   const u64 end = block + 1 < gcz->header.num_blocks ? gcz->blocks[block + 1] & ~GCZ_UNCOMPRESSED
                                                      : gcz->header.compressed_size;
   return end - (gcz->blocks[block] & ~GCZ_UNCOMPRESSED);
}

static bool gcz_blocks_are_valid(const gcz_blob_t *gcz)
{
   u32 i;
   for (i = 0; i < gcz->header.num_blocks; i++)
   {
      const u64 offset = gcz->blocks[i] & ~GCZ_UNCOMPRESSED;
      const u64 size   = gcz_block_size(gcz, i);
      /* one that ends before it begins has a size that is not */
      if (offset > gcz->header.compressed_size ||
            size > gcz->header.compressed_size - offset ||
            ((gcz->blocks[i] & GCZ_UNCOMPRESSED) ? size != gcz->header.block_size
                                                 : size > gcz->compressed_room))
      {
         gcz_log_error("Invalid block pointer", i);
         return false;
      }
   }
   return true;
}

static bool gcz_inflate(gcz_blob_t *gcz, u32 block, const u8 *data, size_t size, u8 *out)
{
   size_t read, wrote, total = 0;
   int status;

   rinflate_reset(gcz->inflate, 15);
   rinflate_set_in(gcz->inflate, data, size);
   rinflate_set_out(gcz->inflate, out, gcz->header.block_size);
   do
   {
      read   = 0;
      wrote  = 0;
      status = rinflate_process(gcz->inflate, &read, &wrote);
      total += wrote;
   } while (status == RDEFLATE_PROCESS_NEXT && (read || wrote));
   if (status != RDEFLATE_PROCESS_END)
      gcz_log_error("Out of data and not at the end", block);
   if (total == gcz->header.block_size)
      return true;
   gcz_log_error("Wrong block size", block);
   return false;
}

static bool gcz_read_block(gcz_blob_t *gcz, u64 index, u8 *out)
{
   const u32 block = (u32)index;
   const u8 *data;
   u64 offset;
   size_t size;
   bool is_compressed;

   if (index >= gcz->header.num_blocks)
      return false;
   is_compressed = !(gcz->blocks[block] & GCZ_UNCOMPRESSED);
   offset        = (gcz->blocks[block] & ~GCZ_UNCOMPRESSED) + gcz->data_offset;
   size          = (size_t)gcz_block_size(gcz, block);

   /* a compressed one where it lies in the file, when that is lent */
   data = is_compressed ? dfile_view(&gcz->file, offset, size) : NULL;
   if (!data)
   {
      u8 *const to = is_compressed ? gcz->compressed : out;
      if (!dfile_read_at(&gcz->file, offset, to, size))
      {
         gcz_log_error("The image is truncated, some of the data is missing", block);
         return false;
      }
      data = to;
   }
   if (common_hash_adler32(data, size) != gcz->hashes[block])
      gcz_log_error("The image is corrupt: wrong checksum", block);
   return !is_compressed || gcz_inflate(gcz, block, data, size, out);
}

/* The block from the cache, read into the line that was longest not used where it is not there */
static const u8 *gcz_cached_block(gcz_blob_t *gcz, u64 block, bool or_read)
{
   gcz_line_t *line = &gcz->lines[0];
   u32 i;
   for (i = 0; i < GCZ_CACHE_LINES; i++)
   {
      if (gcz->lines[i].block == block + 1)
      {
         gcz->lines[i].last_use = ++gcz->uses;
         return gcz->lines[i].data;
      }
      if (gcz->lines[i].last_use < line->last_use)
         line = &gcz->lines[i];
   }
   if (!or_read)
      return NULL;
   line->block = 0;
   if (!gcz_read_block(gcz, block, line->data))
      return NULL;
   line->block    = block + 1;
   line->last_use = ++gcz->uses;
   return line->data;
}

static bool gcz_read(disc_blob_t *blob, u64 offset, u64 size, u8 *out)
{
   gcz_blob_t *const gcz = (gcz_blob_t*)blob;
   const u32 block_size  = gcz->header.block_size;
   while (size)
   {
      const u64 block      = offset / block_size;
      const u32 in_block   = (u32)(offset % block_size);
      const u32 left       = block_size - in_block;
      const u32 n          = size < left ? (u32)size : left;
      /* a whole block that is not compressed goes from the file straight to the caller; others are
       * worth keeping */
      const bool is_direct = n == block_size && block < gcz->header.num_blocks &&
                             (gcz->blocks[block] & GCZ_UNCOMPRESSED);
      const u8 *const data = gcz_cached_block(gcz, block, !is_direct);
      if (data)
         memcpy(out, data + in_block, n);
      else if (!is_direct || !gcz_read_block(gcz, block, out))
         return false;
      offset += n;
      out += n;
      size -= n;
   }
   return true;
}

static const disc_blob_ops_t s_gcz_ops = {gcz_close, gcz_copy, gcz_read, NULL, NULL, NULL, NULL};

/* The rest of a reader that has its file */
static bool gcz_start(gcz_blob_t *gcz)
{
   gcz_header_t *const header = &gcz->header;
   const u64 file_size        = dfile_size(&gcz->file);
   u32 i;

   if (!dfile_read_at(&gcz->file, 0, header, sizeof(*header)) || header->magic != DISC_MAGIC_GCZ ||
         !header->num_blocks || !header->block_size || header->block_size > GCZ_MAX_BLOCK_SIZE)
      return false;
   gcz->data_offset = sizeof(*header) + (u64)header->num_blocks * (sizeof(u64) + sizeof(u32));
   if (gcz->data_offset > file_size || header->compressed_size > file_size - gcz->data_offset)
   {
      gcz_log_error("The file is smaller than it says", 0);
      return false;
   }

   /* A compressed block is never ever longer than a decompressed block, so just the block size
    * should be fine. I still add some safety margin. */
   gcz->compressed_room = header->block_size + 64;
   gcz->compressed      = (u8*)malloc(gcz->compressed_room);
   gcz->line_data       = (u8*)malloc((size_t)GCZ_CACHE_LINES * header->block_size);
   gcz->blocks          = (u64*)malloc((size_t)header->num_blocks * sizeof(u64));
   gcz->hashes          = (u32*)malloc((size_t)header->num_blocks * sizeof(u32));
   gcz->inflate         = rinflate_new(15);
   if (!gcz->compressed || !gcz->line_data || !gcz->blocks || !gcz->hashes || !gcz->inflate)
      return false;
   for (i = 0; i < GCZ_CACHE_LINES; i++)
      gcz->lines[i].data = gcz->line_data + (size_t)i * header->block_size;

   if (!dfile_read_at(&gcz->file, sizeof(*header), gcz->blocks,
             (u64)header->num_blocks * sizeof(u64)) ||
         !dfile_read_at(&gcz->file, sizeof(*header) + (u64)header->num_blocks * sizeof(u64),
               gcz->hashes, (u64)header->num_blocks * sizeof(u32)) ||
         !gcz_blocks_are_valid(gcz))
      return false;

   gcz->base.is_accurate = true;
   gcz->base.size        = header->disc_size;
   gcz->base.block_size  = header->block_size;
   return true;
}

disc_blob_t *disc_blob_open_gcz(dfile_t *file, const char *path)
{
   gcz_blob_t *const gcz = (gcz_blob_t*)calloc(1, sizeof(*gcz));
   if (!gcz)
   {
      dfile_close(file);
      return NULL;
   }
   gcz->base.ops = &s_gcz_ops;
   dfile_move(&gcz->file, file);
   if (gcz_start(gcz))
      return &gcz->base;
   common_log(COMMON_LOG_LERROR, COMMON_LOG_DISCIO, __FILE__, __LINE__,
         "Not a GCZ image this reads: %s", path);
   gcz_close(&gcz->base);
   return NULL;
}
