/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DiscIO/Blob.h"

#include <stdlib.h>
#include <string.h>

#include "Common/Logging/LogC.h"

/* The disc in clusters, those it has, anywhere in the file, which can be in parts: .wbfs, .wbf1 to
 * .wbf9. A header, big endian: "WBFS", the count of the medium's sectors, the binary logarithms of
 * the sizes of these and of the clusters, 2 bytes, and a table of the discs, of which the first is
 * read. A disc has a sector or more with the start of its header and a table of its clusters. */
#define WBFS_SECTOR_COUNT  4
#define WBFS_SECTOR_SHIFT  8
#define WBFS_CLUSTER_SHIFT 9
#define WBFS_DISC_TABLE    12
#define WBFS_DISC_HEADER   256

#define WBFS_MAX_PARTS 10
#define WII_DISC_SIZE  ((u64)143432 * 2 * 0x8000)

typedef struct wbfs_part
{
   dfile_t file;
   u64 offset;
   u64 size;
} wbfs_part_t;

typedef struct wbfs_blob
{
   disc_blob_t base;
   wbfs_part_t parts[WBFS_MAX_PARTS];
   unsigned num_parts;
   u64 size;      /* of the parts */
   u16 *clusters; /* big endian */
   u32 cluster_size;
} wbfs_blob_t;

static void wbfs_close(disc_blob_t *blob)
{
   wbfs_blob_t *const wbfs = (wbfs_blob_t*)blob;
   unsigned i;
   for (i = 0; i < wbfs->num_parts; i++)
      dfile_close(&wbfs->parts[i].file);
   free(wbfs->clusters);
   free(wbfs);
}

/* The next part, whose file was opened in place */
static void wbfs_add_part(wbfs_blob_t *wbfs)
{
   wbfs_part_t *const part = &wbfs->parts[wbfs->num_parts++];
   part->offset            = wbfs->size;
   part->size              = dfile_size(&part->file);
   wbfs->size += part->size;
}

/* Where in the files the disc's byte at offset is, and how many bytes are together from there on */
static const wbfs_part_t *wbfs_place(
      const wbfs_blob_t *wbfs, u64 offset, u64 *place, u64 *left)
{
   const u32 cluster_size = wbfs->cluster_size;
   const u64 cluster      = common_swap16(wbfs->clusters[offset / cluster_size]);
   const u64 in_files     = cluster * cluster_size + offset % cluster_size;
   unsigned i;
   for (i = 0; i < wbfs->num_parts; i++)
   {
      const wbfs_part_t *const part = &wbfs->parts[i];
      if (in_files >= part->offset + part->size)
         continue;
      *place = in_files - part->offset;
      *left  = part->size - *place;
      if (*left > cluster_size - offset % cluster_size)
         *left = cluster_size - offset % cluster_size;
      return part;
   }
   return NULL;
}

static bool wbfs_read(disc_blob_t *blob, u64 offset, u64 size, u8 *out)
{
   while (size)
   {
      u64 place, left;
      wbfs_part_t *const part =
            (wbfs_part_t*)wbfs_place((wbfs_blob_t*)blob, offset, &place, &left);
      if (!part)
      {
         common_log(COMMON_LOG_LERROR, COMMON_LOG_DISCIO, __FILE__, __LINE__,
               "Read beyond end of disc");
         return false;
      }
      if (left > size)
         left = size;
      if (!dfile_read_at(&part->file, place, out, left))
         return false;
      offset += left;
      out += left;
      size -= left;
   }
   return true;
}

static const u8 *wbfs_view(const disc_blob_t *blob, u64 offset, u64 size)
{
   u64 place, left;
   const wbfs_part_t *const part =
         wbfs_place((const wbfs_blob_t*)blob, offset, &place, &left);
   return part && size <= left ? dfile_view(&part->file, place, size) : NULL;
}

static void wbfs_prefetch(const disc_blob_t *blob, u64 offset, u64 size)
{
   u64 place, left;
   const wbfs_part_t *const part =
         wbfs_place((const wbfs_blob_t*)blob, offset, &place, &left);
   if (part)
      dfile_prefetch(&part->file, place, size < left ? size : left);
}

/* The header and the table, once it has all its parts */
static bool wbfs_start(wbfs_blob_t *wbfs)
{
   u8 header[WBFS_DISC_TABLE + 1];
   dfile_t *const file = &wbfs->parts[0].file;
   u64 sector_size, cluster_size;
   size_t num_clusters;

   if (!dfile_read_at(file, 0, header, sizeof(header)) ||
         memcmp(header, "WBFS", 4) || !header[WBFS_DISC_TABLE] ||
         header[WBFS_SECTOR_SHIFT] > 31 || header[WBFS_CLUSTER_SHIFT] < 15 ||
         header[WBFS_CLUSTER_SHIFT] > 31)
      return false;
   sector_size  = (u64)1 << header[WBFS_SECTOR_SHIFT];
   cluster_size = (u64)1 << header[WBFS_CLUSTER_SHIFT];
   if (wbfs->size != common_read_be32(header + WBFS_SECTOR_COUNT) * sector_size)
      return false;

   num_clusters   = (size_t)((WII_DISC_SIZE + cluster_size - 1) / cluster_size);
   wbfs->clusters = (u16*)malloc(num_clusters * sizeof(u16));
   if (!wbfs->clusters || !dfile_read_at(file, sector_size + WBFS_DISC_HEADER, wbfs->clusters,
                                num_clusters * sizeof(u16)))
      return false;
   wbfs->base.size    = WII_DISC_SIZE;
   wbfs->cluster_size = (u32)cluster_size;
   return true;
}

static disc_blob_t *wbfs_copy(const disc_blob_t *blob);

static const disc_blob_ops_t s_wbfs_ops = {
      wbfs_close, wbfs_copy, wbfs_read, wbfs_view, wbfs_prefetch, NULL, NULL};

static disc_blob_t *wbfs_copy(const disc_blob_t *blob)
{
   const wbfs_blob_t *const wbfs = (const wbfs_blob_t*)blob;
   wbfs_blob_t *const copy       = (wbfs_blob_t*)calloc(1, sizeof(*copy));
   unsigned i;
   if (!copy)
      return NULL;
   copy->base.ops = &s_wbfs_ops;
   for (i = 0; i < wbfs->num_parts; i++)
   {
      if (!dfile_duplicate(&copy->parts[i].file, &wbfs->parts[i].file))
         break;
      wbfs_add_part(copy);
   }
   if (i == wbfs->num_parts && wbfs_start(copy))
      return &copy->base;
   wbfs_close(&copy->base);
   return NULL;
}

disc_blob_t *disc_blob_open_wbfs(dfile_t *file, const char *path)
{
   const size_t length     = strlen(path);
   wbfs_blob_t *const wbfs = (wbfs_blob_t*)calloc(1, sizeof(*wbfs));
   char *const part_path   = (char*)malloc(length + 1);

   if (!wbfs || !part_path)
   {
      dfile_close(file);
      free(wbfs);
      free(part_path);
      return NULL;
   }
   wbfs->base.ops = &s_wbfs_ops;
   dfile_move(&wbfs->parts[0].file, file);
   wbfs_add_part(wbfs);

   /* the parts' names end with their number, "wbfs" becoming "wbf1" */
   memcpy(part_path, path, length + 1);
   while (length >= 4 && wbfs->num_parts < WBFS_MAX_PARTS)
   {
      part_path[length - 1] = (char)('0' + wbfs->num_parts);
      if (!dfile_open(&wbfs->parts[wbfs->num_parts].file, part_path))
         break;
      wbfs_add_part(wbfs);
   }
   free(part_path);

   if (wbfs_start(wbfs))
      return &wbfs->base;
   wbfs_close(&wbfs->base);
   return NULL;
}
