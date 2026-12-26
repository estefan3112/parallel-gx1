/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DiscIO/Blob.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- A plain image, of one file or in parts of less than 4 GiB */

#define MAX_PARTS 64

typedef struct disc_part
{
   dfile_t file;
   u64 offset; /* on the disc */
   u64 size;
} disc_part_t;

typedef struct plain_blob
{
   disc_blob_t base;
   unsigned num_parts;
   disc_part_t parts[1]; /* as many as there are */
} plain_blob_t;

static const disc_blob_ops_t s_plain_ops;

static plain_blob_t *plain_new(unsigned max_parts)
{
   plain_blob_t *const plain = (plain_blob_t*)calloc(
         1, offsetof(plain_blob_t, parts) + max_parts * sizeof(disc_part_t));
   if (!plain)
      return NULL;
   plain->base.ops         = &s_plain_ops;
   plain->base.is_accurate = true;
   return plain;
}

static void plain_close(disc_blob_t *blob)
{
   plain_blob_t *const plain = (plain_blob_t*)blob;
   unsigned i;
   for (i = 0; i < plain->num_parts; i++)
      dfile_close(&plain->parts[i].file);
   free(plain);
}

/* The next part, whose file was opened in place */
static void plain_add_part(plain_blob_t *plain)
{
   disc_part_t *const part = &plain->parts[plain->num_parts++];
   part->offset            = plain->base.size;
   part->size              = dfile_size(&part->file);
   plain->base.size += part->size;
}

static disc_blob_t *plain_copy(const disc_blob_t *blob)
{
   const plain_blob_t *const plain = (const plain_blob_t*)blob;
   plain_blob_t *const copy        = plain_new(plain->num_parts);
   unsigned i;
   if (!copy)
      return NULL;
   for (i = 0; i < plain->num_parts; i++)
   {
      if (!dfile_duplicate(&copy->parts[i].file, &plain->parts[i].file))
      {
         plain_close(&copy->base);
         return NULL;
      }
      plain_add_part(copy);
   }
   return &copy->base;
}

/* The part that has the byte at offset */
static const disc_part_t *plain_part_at(const plain_blob_t *plain, u64 offset)
{
   unsigned i = 0;
   while (i + 1 < plain->num_parts && offset >= plain->parts[i + 1].offset)
      i++;
   return &plain->parts[i];
}

static bool plain_read(disc_blob_t *blob, u64 offset, u64 size, u8 *out)
{
   while (size)
   {
      disc_part_t *const part = (disc_part_t*)plain_part_at((plain_blob_t*)blob, offset);
      const u64 left          = part->offset + part->size - offset;
      const u64 n             = left < size ? left : size;
      if (!dfile_read_at(&part->file, offset - part->offset, out, n))
         return false;
      offset += n;
      out += n;
      size -= n;
   }
   return true;
}

/* one that goes on in the next part is NULL, as past the file's end */
static const u8 *plain_view(const disc_blob_t *blob, u64 offset, u64 size)
{
   const disc_part_t *const part = plain_part_at((const plain_blob_t*)blob, offset);
   return dfile_view(&part->file, offset - part->offset, size);
}

static void plain_prefetch(const disc_blob_t *blob, u64 offset, u64 size)
{
   const disc_part_t *const part = plain_part_at((const plain_blob_t*)blob, offset);
   dfile_prefetch(&part->file, offset - part->offset, size);
}

static const disc_blob_ops_t s_plain_ops = {
      plain_close, plain_copy, plain_read, plain_view, plain_prefetch, NULL, NULL};

static disc_blob_t *open_plain(dfile_t *file)
{
   plain_blob_t *const plain = plain_new(1);
   if (!plain)
   {
      dfile_close(file);
      return NULL;
   }
   dfile_move(&plain->parts[0].file, file);
   plain_add_part(plain);
   return &plain->base;
}

/* An image whose first part is path, "<name>.part0.iso" with "<name>.part1.iso" after it and so
 * on; NULL when it is not */
static disc_blob_t *open_split(const char *path)
{
   static const char first[] = ".part0.iso";
   const size_t length       = strlen(path);
   const size_t name_length  = length - (sizeof(first) - 1);
   plain_blob_t *split;
   char *part_path;
   bool is_whole = true;

   if (length < sizeof(first) - 1 || strcmp(path + name_length, first))
      return NULL;
   part_path = (char*)malloc(length + 2);
   split     = plain_new(MAX_PARTS);
   if (part_path && split)
   {
      memcpy(part_path, path, name_length);
      while (split->num_parts < MAX_PARTS)
      {
         snprintf(part_path + name_length, sizeof(first) + 1, ".part%u.iso", split->num_parts);
         if (!dfile_open(&split->parts[split->num_parts].file, part_path))
            break;
         plain_add_part(split);
         if (!split->parts[split->num_parts - 1].size)
            is_whole = false;
      }
   }
   free(part_path);
   if (split && is_whole && split->num_parts >= 2)
      return &split->base;
   if (split)
      plain_close(&split->base);
   return NULL;
}

/* ---- */

disc_blob_t *disc_blob_open(const char *path)
{
   dfile_t file;
   disc_blob_t *blob;
   u32 magic;

   memset(&file, 0, sizeof(file));
   if (!dfile_open(&file, path) || !dfile_read_at(&file, 0, &magic, sizeof(magic)))
   {
      dfile_close(&file);
      return NULL;
   }

   /* Conveniently, every supported file format (except for plain disc images and extracted discs)
    * starts with a 4-byte magic number that identifies the format. If the magic number doesn't
    * match any known magic number and the directory structure doesn't match the directory blob
    * format, we assume it's a plain disc image. If that assumption is wrong, the volume code that
    * runs later will notice the error because the blob won't provide the right data when reading
    * the GC/Wii disc header. */
   switch (magic)
   {
   case DISC_MAGIC_CISO:
      return disc_blob_open_ciso(&file);
   case DISC_MAGIC_GCZ:
      return disc_blob_open_gcz(&file, path);
   case DISC_MAGIC_TGC:
      return disc_blob_open_tgc(&file);
   case DISC_MAGIC_WBFS:
      return disc_blob_open_wbfs(&file, path);
   case DISC_MAGIC_WIA:
   case DISC_MAGIC_RVZ:
      return disc_blob_open_wia(&file, path);
   case DISC_MAGIC_NFS:
      return disc_blob_open_nfs(&file, path);
   }

   if ((blob = disc_blob_open_directory(path)) || (blob = open_split(path)))
   {
      dfile_close(&file);
      return blob;
   }
   return open_plain(&file);
}

void disc_blob_close(disc_blob_t *blob)
{
   if (blob)
      blob->ops->close(blob);
}

disc_blob_t *disc_blob_copy(const disc_blob_t *blob)
{
   return blob->ops->copy(blob);
}

static bool is_within(const disc_blob_t *blob, u64 offset, u64 size)
{
   if (blob->is_endless)
      return size <= ~(u64)0 - offset;
   return offset <= blob->size && size <= blob->size - offset;
}

bool disc_blob_read(disc_blob_t *blob, u64 offset, u64 size, u8 *out)
{
   return is_within(blob, offset, size) && (!size || blob->ops->read(blob, offset, size, out));
}

bool disc_blob_read_u8(disc_blob_t *blob, u64 offset, u8 *out)
{
   return disc_blob_read(blob, offset, sizeof(*out), out);
}

bool disc_blob_read_be32(disc_blob_t *blob, u64 offset, u32 *out)
{
   u32 v;
   if (!disc_blob_read(blob, offset, sizeof(v), (u8*)&v))
      return false;
   *out = common_swap32(v);
   return true;
}

const u8 *disc_blob_view(const disc_blob_t *blob, u64 offset, u64 size)
{
   if (!blob->ops->view || !size || !is_within(blob, offset, size))
      return NULL;
   return blob->ops->view(blob, offset, size);
}

void disc_blob_prefetch(const disc_blob_t *blob, u64 offset, u64 size)
{
   if (blob->ops->prefetch && size && is_within(blob, offset, size))
      blob->ops->prefetch(blob, offset, size);
}
