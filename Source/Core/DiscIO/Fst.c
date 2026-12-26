/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DiscIO/Fst.h"

#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <encodings/shiftjis.h>

#include "Common/Logging/LogC.h"
#include "Common/StringUtil.h"
#include "Common/Swap.h"
#include "DiscIO/Volume.h"

/* An entry has 3 words, big endian. The first is the offset of its name in the names, which come
 * after the entries, with the top byte not 0 for a directory. Then a file's offset and its size; a
 * directory's parent, 0 for the root, and the index of the next entry that is not in it. */
#define FST_ENTRY_SIZE 12
#define FST_NAME       0
#define FST_OFFSET     4
#define FST_PARENT     4
#define FST_SIZE       8
#define FST_END        8

/* 128 MiB is more than the total amount of RAM in a Wii.
 * No file system should use anywhere near that much. */
#define FST_SIZE_LIMIT (128 * 1024 * 1024)

typedef struct file_end
{
   u64 end;
   u32 index;
} file_end_t;

struct disc_fst
{
   u8 *data;
   u64 size;
   u32 num_entries;
   unsigned offset_shift;
   /* The files with data by where they end, one for each end, the first in the FST; made for the
    * first search */
   file_end_t *ends;
   u32 num_ends;
};

static u32 fst_word(const disc_fst_t *fst, u32 index, unsigned word)
{
   return common_read_be32(fst->data + (size_t)index * FST_ENTRY_SIZE + word);
}

static u64 fst_name_offset(const disc_fst_t *fst, u32 index)
{
   return (u64)fst->num_entries * FST_ENTRY_SIZE + (fst_word(fst, index, FST_NAME) & 0xFFFFFF);
}

static const char *fst_name(const disc_fst_t *fst, u32 index)
{
   return (const char*)fst->data + fst_name_offset(fst, index);
}

u32 disc_fst_num_entries(const disc_fst_t *fst)
{
   return fst->num_entries;
}

bool disc_fst_is_directory(const disc_fst_t *fst, u32 index)
{
   return fst->data[(size_t)index * FST_ENTRY_SIZE] != 0;
}

u64 disc_fst_file_offset(const disc_fst_t *fst, u32 index)
{
   return (u64)fst_word(fst, index, FST_OFFSET) << fst->offset_shift;
}

u32 disc_fst_file_size(const disc_fst_t *fst, u32 index)
{
   return fst_word(fst, index, FST_SIZE);
}

static bool fst_error(const char *what)
{
   common_log(COMMON_LOG_LERROR, COMMON_LOG_DISCIO, __FILE__, __LINE__, "File system: %s", what);
   return false;
}

static bool fst_is_valid(disc_fst_t *fst)
{
   u32 directory = 0; /* the one the entry is in */
   u32 i;

   if (!disc_fst_is_directory(fst, 0) || fst_word(fst, 0, FST_PARENT))
      return fst_error("The root is not a directory");
   fst->num_entries = fst_word(fst, 0, FST_END);
   if (!fst->num_entries || fst->num_entries > fst->size / FST_ENTRY_SIZE)
      return fst_error("Too many entries for its size");
   /* If the last byte isn't 0, a name can go on past the end */
   if (fst->data[fst->size - 1])
      return fst_error("It does not end with a null byte");

   for (i = 0; i < fst->num_entries; i++)
   {
      if (fst_name_offset(fst, i) >= fst->size)
         return fst_error("Impossibly large name offset");
      while (i >= fst_word(fst, directory, FST_END))
         directory = fst_word(fst, directory, FST_PARENT);
      if (i && disc_fst_is_directory(fst, i))
      {
         const u32 end = fst_word(fst, i, FST_END);
         if (fst_word(fst, i, FST_PARENT) != directory)
            return fst_error("Incorrect parent of a directory");
         if (end <= i || end > fst_word(fst, directory, FST_END))
            return fst_error("Impossible size of a directory");
         directory = i;
      }
   }
   return true;
}

disc_fst_t *disc_fst_read(const disc_volume_t *volume, u64 partition)
{
   disc_fst_t *fst;
   unsigned offset_shift;
   u64 offset;
   u64 size;
   u32 magic;

   if (disc_volume_read_be32(volume, partition, DISC_WII_MAGIC_ADDRESS, &magic) &&
         magic == DISC_WII_MAGIC)
      offset_shift = 2;
   else if (disc_volume_read_be32(volume, partition, DISC_GAMECUBE_MAGIC_ADDRESS, &magic) &&
            magic == DISC_GAMECUBE_MAGIC)
      offset_shift = 0;
   else
      return NULL; /* maybe someone removed the partition's data but not its table entry */

   if (!disc_volume_read_offset(volume, partition, 0x424, &offset) ||
         !disc_volume_read_offset(volume, partition, 0x428, &size))
      return NULL;
   if (size < FST_ENTRY_SIZE || size > FST_SIZE_LIMIT)
   {
      fst_error("Impossible size");
      return NULL;
   }

   if (!(fst = (disc_fst_t*)calloc(1, sizeof(*fst))))
      return NULL;
   fst->size         = size;
   fst->offset_shift = offset_shift;
   fst->data         = (u8*)malloc((size_t)size);
   if (!fst->data || !disc_volume_read(volume, partition, offset, size, fst->data))
      fst_error("It could not be read");
   else if (fst_is_valid(fst))
      return fst;
   disc_fst_free(fst);
   return NULL;
}

void disc_fst_free(disc_fst_t *fst)
{
   if (!fst)
      return;
   free(fst->ends);
   free(fst->data);
   free(fst);
}

/* The entry after this one, or after all of a directory's */
static u32 fst_next(const disc_fst_t *fst, u32 index)
{
   return disc_fst_is_directory(fst, index) ? fst_word(fst, index, FST_END) : index + 1;
}

void disc_fst_path(const disc_fst_t *fst, u32 index, char *out, size_t size)
{
   size_t length = 0;
   u32 i         = 1;

   if (!size)
      return;
   out[0] = '\0';
   /* from the root down, over the entries that do not have it */
   while (index && index < fst->num_entries)
   {
      const u32 next         = fst_next(fst, i);
      const char *const name = fst_name(fst, i);
      if (index >= next)
      {
         i = next;
         continue;
      }
      /* TODO: Should we really always use SHIFT-JIS?
       * Some names in Pikmin (NTSC-U) don't make sense without it, but is it correct? */
      length += sjis_to_utf8(out + length, size - length, name, strlen(name));
      if (i == index)
         return;
      strlcat(out, "/", size);
      length += length + 1 < size;
      i++;
   }
}

u32 disc_fst_find(const disc_fst_t *fst, const char *name)
{
   u32 i;
   for (i = 1; i < fst->num_entries; i = fst_next(fst, i))
   {
      const char *const own = fst_name(fst, i);
      size_t n              = 0;
      while (name[n] && common_char_to_lower(own[n]) == common_char_to_lower(name[n]))
         n++;
      if (!name[n] && !own[n])
         return disc_fst_is_directory(fst, i) ? 0 : i;
   }
   return 0;
}

static int compare_file_ends(const void *a, const void *b)
{
   const file_end_t *const end_a = (const file_end_t*)a;
   const file_end_t *const end_b = (const file_end_t*)b;
   if (end_a->end != end_b->end)
      return end_a->end < end_b->end ? -1 : 1;
   return end_a->index < end_b->index ? -1 : end_a->index > end_b->index;
}

static bool fst_make_ends(disc_fst_t *fst)
{
   u32 count = 0;
   u32 kept  = 0;
   u32 i;

   if (!(fst->ends = (file_end_t*)malloc(fst->num_entries * sizeof(file_end_t))))
      return false;
   for (i = 1; i < fst->num_entries; i++)
   {
      if (disc_fst_is_directory(fst, i) || !disc_fst_file_size(fst, i))
         continue;
      fst->ends[count].end   = disc_fst_file_offset(fst, i) + disc_fst_file_size(fst, i);
      fst->ends[count].index = i;
      count++;
   }
   if (count)
      qsort(fst->ends, count, sizeof(file_end_t), compare_file_ends);
   for (i = 0; i < count; i++)
   {
      if (!kept || fst->ends[kept - 1].end != fst->ends[i].end)
         fst->ends[kept++] = fst->ends[i];
   }
   fst->num_ends = kept;
   return true;
}

u32 disc_fst_find_offset(disc_fst_t *fst, u64 offset)
{
   u32 low = 0;
   u32 high;

   if (!fst->ends && !fst_make_ends(fst))
      return 0;
   /* the first that ends after offset */
   high = fst->num_ends;
   while (low < high)
   {
      const u32 mid = low + (high - low) / 2;
      if (fst->ends[mid].end <= offset)
         low = mid + 1;
      else
         high = mid;
   }
   if (low == fst->num_ends || disc_fst_file_offset(fst, fst->ends[low].index) > offset)
      return 0;
   return fst->ends[low].index;
}
