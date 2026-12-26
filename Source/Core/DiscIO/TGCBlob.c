/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DiscIO/Blob.h"

#include <stdlib.h>
#include <string.h>

/* A small disc within another: a header, then the disc but for the offsets of its files, which are
 * counted from somewhere else. These words of the header, big endian, are used: */
enum
{
   TGC_HEADER_SIZE = 2,
   TGC_FST_OFFSET = 4,
   TGC_FST_SIZE = 5,
   TGC_DOL_OFFSET = 7,
   TGC_FILES_OFFSET = 9, /* where the files are, in this file */
   TGC_FILES_VIRTUAL_OFFSET = 13, /* and by the FST */
   TGC_HEADER_WORDS
};

#define FST_ENTRY_SIZE 12
/* Where a disc has the offsets of its executable and of its FST */
#define DISC_DOL_OFFSET 0x420

typedef struct tgc_blob
{
   disc_blob_t base;
   dfile_t file;
   u32 header_size;
   u8 offsets[8]; /* of the executable and the FST, as the disc has them */
   u8 *fst;       /* with the offsets that the files have on the disc */
   u32 fst_offset;
   u32 fst_size;
} tgc_blob_t;

static void tgc_close(disc_blob_t *blob)
{
   tgc_blob_t *const tgc = (tgc_blob_t*)blob;
   dfile_close(&tgc->file);
   free(tgc->fst);
   free(tgc);
}

static disc_blob_t *tgc_copy(const disc_blob_t *blob)
{
   dfile_t file;
   memset(&file, 0, sizeof(file));
   dfile_duplicate(&file, &((const tgc_blob_t*)blob)->file);
   return disc_blob_open_tgc(&file);
}

/* The part of a read that what is at place of the disc has */
static bool overlaps(u64 offset, u64 size, u64 place, u64 place_size)
{
   return offset < place + place_size && place < offset + size;
}

static void replace(u64 offset, u64 size, u8 *out, u64 place, u64 place_size, const u8 *with)
{
   const u64 end       = offset + size;
   const u64 place_end = place + place_size;
   const u64 from      = offset > place ? offset : place;
   const u64 to        = end < place_end ? end : place_end;
   if (from < to)
      memcpy(out + (from - offset), with + (from - place), (size_t)(to - from));
}

static bool tgc_read(disc_blob_t *blob, u64 offset, u64 size, u8 *out)
{
   tgc_blob_t *const tgc = (tgc_blob_t*)blob;
   if (!dfile_read_at(&tgc->file, offset + tgc->header_size, out, size))
      return false;
   replace(offset, size, out, DISC_DOL_OFFSET, sizeof(tgc->offsets), tgc->offsets);
   replace(offset, size, out, tgc->fst_offset, tgc->fst_size, tgc->fst);
   return true;
}

static const u8 *tgc_view(const disc_blob_t *blob, u64 offset, u64 size)
{
   const tgc_blob_t *const tgc = (const tgc_blob_t*)blob;
   if (overlaps(offset, size, DISC_DOL_OFFSET, sizeof(tgc->offsets)) ||
         overlaps(offset, size, tgc->fst_offset, tgc->fst_size))
      return NULL;
   return dfile_view(&tgc->file, offset + tgc->header_size, size);
}

static void tgc_prefetch(const disc_blob_t *blob, u64 offset, u64 size)
{
   const tgc_blob_t *const tgc = (const tgc_blob_t*)blob;
   dfile_prefetch(&tgc->file, offset + tgc->header_size, size);
}

static const disc_blob_ops_t s_tgc_ops = {
      tgc_close, tgc_copy, tgc_read, tgc_view, tgc_prefetch, NULL, NULL};

disc_blob_t *disc_blob_open_tgc(dfile_t *file)
{
   u32 header[TGC_HEADER_WORDS];
   const u64 file_size   = dfile_size(file);
   tgc_blob_t *const tgc = (tgc_blob_t*)calloc(1, sizeof(*tgc));
   u32 fst_offset, shift, entries, i;

   if (!tgc || !dfile_read_at(file, 0, header, sizeof(header)) || header[0] != DISC_MAGIC_TGC ||
         common_swap32(header[TGC_HEADER_SIZE]) > file_size)
   {
      dfile_close(file);
      free(tgc);
      return NULL;
   }
   for (i = 0; i < TGC_HEADER_WORDS; i++)
      header[i] = common_swap32(header[i]);

   dfile_move(&tgc->file, file);
   tgc->base.ops         = &s_tgc_ops;
   tgc->base.is_accurate = true;
   tgc->header_size      = header[TGC_HEADER_SIZE];
   tgc->base.size        = file_size - tgc->header_size;
   fst_offset            = header[TGC_FST_OFFSET];
   tgc->fst_offset       = fst_offset - tgc->header_size;
   common_write_be32(tgc->offsets, header[TGC_DOL_OFFSET] - tgc->header_size);
   common_write_be32(tgc->offsets + 4, tgc->fst_offset);

   if (header[TGC_FST_SIZE] >= FST_ENTRY_SIZE && header[TGC_FST_SIZE] <= file_size &&
         (tgc->fst = (u8*)malloc(header[TGC_FST_SIZE])) &&
         dfile_read_at(&tgc->file, fst_offset, tgc->fst, header[TGC_FST_SIZE]))
      tgc->fst_size = header[TGC_FST_SIZE];
   else
      return &tgc->base; /* it has no files */

   /* This calculation can overflow, but this is not a problem, because in that case the addition
    * below also overflows, cancelling it out */
   shift   = header[TGC_FILES_OFFSET] - header[TGC_FILES_VIRTUAL_OFFSET] - tgc->header_size;
   entries = common_read_be32(tgc->fst + 8);
   if (entries > tgc->fst_size / FST_ENTRY_SIZE)
      entries = tgc->fst_size / FST_ENTRY_SIZE;
   for (i = 0; i < entries; i++)
   {
      u8 *const entry = tgc->fst + i * FST_ENTRY_SIZE;
      if (!entry[0]) /* a file, not a directory */
         common_write_be32(entry + 4, common_read_be32(entry + 4) + shift);
   }
   return &tgc->base;
}
