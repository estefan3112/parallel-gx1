/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DiscIO/Blob.h"

#include <stdlib.h>
#include <string.h>

/* The file starts with "CISO" and the size of the blocks, little endian, then a byte for each block
 * of the disc: 1 for those there are, whose data follows, one after the other. */
#define CISO_HEADER_SIZE 0x8000
#define CISO_MAP_OFFSET  8
#define CISO_BLOCKS      (CISO_HEADER_SIZE - CISO_MAP_OFFSET)
#define CISO_UNUSED      0xFFFF

typedef struct ciso_blob
{
   disc_blob_t base;
   dfile_t file;
   u32 block_size;
   u16 map[CISO_BLOCKS]; /* each block's place in the file */
} ciso_blob_t;

static void ciso_close(disc_blob_t *blob)
{
   dfile_close(&((ciso_blob_t*)blob)->file);
   free(blob);
}

static disc_blob_t *ciso_copy(const disc_blob_t *blob)
{
   dfile_t file;
   memset(&file, 0, sizeof(file));
   dfile_duplicate(&file, &((const ciso_blob_t*)blob)->file);
   return disc_blob_open_ciso(&file);
}

/* Where in the file the disc's byte at offset is, 0 where there is none, and how many bytes from
 * there on are in the same block */
static u64 ciso_place(const ciso_blob_t *ciso, u64 offset, u64 *left)
{
   const u32 block_size = ciso->block_size;
   const u16 block      = ciso->map[offset / block_size];
   *left                = block_size - offset % block_size;
   if (block == CISO_UNUSED)
      return 0;
   return CISO_HEADER_SIZE + (u64)block * block_size + offset % block_size;
}

static bool ciso_read(disc_blob_t *blob, u64 offset, u64 size, u8 *out)
{
   ciso_blob_t *const ciso = (ciso_blob_t*)blob;
   while (size)
   {
      u64 left;
      const u64 place = ciso_place(ciso, offset, &left);
      const u64 n     = left < size ? left : size;
      if (!place)
         memset(out, 0, (size_t)n);
      else if (!dfile_read_at(&ciso->file, place, out, n))
         return false;
      offset += n;
      out += n;
      size -= n;
   }
   return true;
}

static const u8 *ciso_view(const disc_blob_t *blob, u64 offset, u64 size)
{
   const ciso_blob_t *const ciso = (const ciso_blob_t*)blob;
   u64 left;
   const u64 place = ciso_place(ciso, offset, &left);
   return place && size <= left ? dfile_view(&ciso->file, place, size) : NULL;
}

static void ciso_prefetch(const disc_blob_t *blob, u64 offset, u64 size)
{
   const ciso_blob_t *const ciso = (const ciso_blob_t*)blob;
   u64 left;
   const u64 place = ciso_place(ciso, offset, &left);
   if (place)
      dfile_prefetch(&ciso->file, place, size < left ? size : left);
}

static const disc_blob_ops_t s_ciso_ops = {
      ciso_close, ciso_copy, ciso_read, ciso_view, ciso_prefetch, NULL, NULL};

disc_blob_t *disc_blob_open_ciso(dfile_t *file)
{
   ciso_blob_t *const ciso = (ciso_blob_t*)calloc(1, sizeof(*ciso));
   u32 head[2];
   const u8 *bytes;
   u16 count = 0;
   u32 i;

   /* the bytes are read to the end of where their words go, and made these from the first on */
   if (!ciso || !dfile_read_at(file, 0, head, sizeof(head)) || head[0] != DISC_MAGIC_CISO ||
         !dfile_read_at(file, CISO_MAP_OFFSET, (u8*)ciso->map + CISO_BLOCKS, CISO_BLOCKS))
   {
      dfile_close(file);
      free(ciso);
      return NULL;
   }
   bytes = (const u8*)ciso->map + CISO_BLOCKS;
   for (i = 0; i < CISO_BLOCKS; i++)
   {
      const u8 used = bytes[i];
      ciso->map[i]  = used == 1 ? count++ : CISO_UNUSED;
   }

   dfile_move(&ciso->file, file);
   ciso->base.ops   = &s_ciso_ops;
   ciso->block_size = head[1];
   ciso->base.size  = (u64)CISO_BLOCKS * head[1];
   return &ciso->base;
}
