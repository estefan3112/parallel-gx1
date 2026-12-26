/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DiscIO/DiscScrubber.h"

#include <stdlib.h>
#include <string.h>

#include "Common/Logging/LogC.h"
#include "DiscIO/Fst.h"
#include "DiscIO/Volume.h"
#include "DiscIO/WiiEncryption.h"

typedef struct scrubber
{
   const disc_volume_t *volume;
   u8 *is_free;
   u64 num_clusters;
} scrubber_t;

static void mark_used(scrubber_t *scrubber, u64 offset, u64 size)
{
   const u64 first = offset / DISC_CLUSTER_SIZE;
   u64 last;
   if (!size || first >= scrubber->num_clusters)
      return;
   last = size - 1 > ~(u64)0 - offset ? scrubber->num_clusters - 1
                                      : (offset + size - 1) / DISC_CLUSTER_SIZE;
   if (last >= scrubber->num_clusters)
      last = scrubber->num_clusters - 1;
   memset(scrubber->is_free + first, 0, (size_t)(last - first + 1));
}

/* The same in a partition, where whole blocks are used, with their hashes */
static void mark_used_in(scrubber_t *scrubber, u64 partition, u64 offset, u64 size)
{
   if (size && partition != DISC_PARTITION_NONE && disc_volume_has_wii_hashes(scrubber->volume))
   {
      const u64 first = offset / DISC_WII_BLOCK_DATA_SIZE;
      const u64 end   = (offset + size - 1) / DISC_WII_BLOCK_DATA_SIZE + 1;
      offset          = first * DISC_WII_BLOCK_DATA_SIZE;
      size            = (end - first) * WII_BLOCK_SIZE;
   }
   mark_used(scrubber, disc_volume_raw_offset(scrubber->volume, partition, offset), size);
}

static bool scrub_partition(scrubber_t *scrubber, u64 partition)
{
   const disc_volume_t *const volume = scrubber->volume;
   const disc_fst_t *const fst       = disc_volume_fst(volume, partition);
   u32 apploader_size, trailer_size, dol_size, i;
   u64 dol_offset, fst_offset, fst_size;

   if (!fst)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_DISCIO, __FILE__, __LINE__,
            "Failed to read file system for the partition at %#lx%08lx",
            (unsigned long)(partition >> 32), (unsigned long)(partition & 0xFFFFFFFF));
      return false;
   }
   if (!disc_volume_read_be32(volume, partition, DISC_APPLOADER_ADDRESS + 0x14, &apploader_size) ||
         !disc_volume_read_be32(volume, partition, DISC_APPLOADER_ADDRESS + 0x18, &trailer_size) ||
         !disc_volume_dol(volume, partition, &dol_offset, &dol_size) ||
         !disc_volume_read_offset(volume, partition, 0x424, &fst_offset) ||
         !disc_volume_read_offset(volume, partition, 0x428, &fst_size))
      return false;

   /* What is not in the file system: the headers, the apploader, the executable */
   mark_used_in(scrubber, partition, 0,
         (u64)DISC_APPLOADER_ADDRESS + 0x20 + apploader_size + trailer_size);
   mark_used_in(scrubber, partition, dol_offset, dol_size);
   mark_used_in(scrubber, partition, fst_offset, fst_size);
   for (i = 1; i < disc_fst_num_entries(fst); i++)
   {
      if (!disc_fst_is_directory(fst, i))
         mark_used_in(scrubber, partition, disc_fst_file_offset(fst, i),
               disc_fst_file_size(fst, i));
   }
   return true;
}

/* What a partition has before its data */
static bool scrub_partition_header(scrubber_t *scrubber, u64 partition)
{
   const disc_volume_t *const volume = scrubber->volume;
   u32 tmd_size, certs_size;
   u64 tmd_offset, certs_offset, h3_offset;

   if (!disc_volume_read_be32(
             volume, DISC_PARTITION_NONE, partition + WII_PARTITION_TMD_SIZE, &tmd_size) ||
         !disc_volume_read_offset(
               volume, DISC_PARTITION_NONE, partition + WII_PARTITION_TMD_OFFSET, &tmd_offset) ||
         !disc_volume_read_be32(
               volume, DISC_PARTITION_NONE, partition + WII_PARTITION_CERTS_SIZE, &certs_size) ||
         !disc_volume_read_offset(volume, DISC_PARTITION_NONE,
               partition + WII_PARTITION_CERTS_OFFSET, &certs_offset) ||
         !disc_volume_read_offset(
               volume, DISC_PARTITION_NONE, partition + WII_PARTITION_H3_OFFSET, &h3_offset))
      return false;
   mark_used(scrubber, partition, WII_PARTITION_HEADER_SIZE);
   mark_used(scrubber, partition + tmd_offset, tmd_size);
   mark_used(scrubber, partition + certs_offset, certs_size);
   mark_used(scrubber, partition + h3_offset, WII_PARTITION_H3_SIZE);
   return true;
}

u8 *disc_scrub(const disc_volume_t *volume)
{
   const u32 num_partitions = disc_volume_num_partitions(volume);
   bool is_accurate;
   const u64 size = disc_volume_data_size(volume, &is_accurate);
   scrubber_t scrubber;
   bool done = true;
   u32 i;

   scrubber.volume       = volume;
   scrubber.num_clusters = size / DISC_CLUSTER_SIZE + (size % DISC_CLUSTER_SIZE != 0);
   scrubber.is_free      = (u8*)malloc((size_t)scrubber.num_clusters + 1);
   if (!scrubber.is_free)
      return NULL;
   memset(scrubber.is_free, 1, (size_t)scrubber.num_clusters);

   if (!num_partitions)
      done = scrub_partition(&scrubber, DISC_PARTITION_NONE);
   else
      mark_used(&scrubber, 0, 0x50000); /* it's mostly 0s anyways */
   for (i = 0; i < num_partitions && done; i++)
   {
      const u64 partition = disc_volume_partition(volume, i);
      done                = scrub_partition_header(&scrubber, partition) &&
             scrub_partition(&scrubber, partition);
   }
   if (done)
      return scrubber.is_free;
   free(scrubber.is_free);
   return NULL;
}
