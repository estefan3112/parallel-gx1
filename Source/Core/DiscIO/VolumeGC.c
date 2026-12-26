/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DiscIO/VolumeKinds.h"

#include <stdlib.h>
#include <string.h>

typedef char triforce_boot_id_is_right[sizeof(triforce_boot_id_t) == 0x80 ? 1 : -1];

/* A Triforce's regions, each with the letter that the game ID has for it */
#define TRIFORCE_ASIA   0x08
#define TRIFORCE_EXPORT 0x0C
#define TRIFORCE_USA    0x0E

disc_volume_t *volume_gc_new(disc_blob_t *blob)
{
   volume_gc_t *const gc = (volume_gc_t*)calloc(1, sizeof(*gc));
   u32 file;
   if (!gc)
   {
      disc_blob_close(blob);
      return NULL;
   }
   gc->base.kind = DISC_VOLUME_GC;
   gc->base.blob = blob;
   gc->fst       = disc_fst_read(&gc->base, DISC_PARTITION_NONE);
   file          = gc->fst ? disc_fst_find(gc->fst, "boot.id") : 0;
   if (file)
   {
      const u32 size  = disc_fst_file_size(gc->fst, file);
      gc->is_triforce = disc_blob_read(blob, disc_fst_file_offset(gc->fst, file),
                              size < sizeof(gc->boot_id) ? size : sizeof(gc->boot_id),
                              (u8*)&gc->boot_id) &&
                        !memcmp(gc->boot_id.magic, "BTID", 4);
   }
   return &gc->base;
}

void volume_gc_free(disc_volume_t *volume)
{
   volume_gc_t *const gc = (volume_gc_t*)volume;
   disc_fst_free(gc->fst);
   disc_blob_close(volume->blob);
   free(gc);
}

disc_region_t volume_gc_region(const volume_gc_t *gc)
{
   u32 region;
   if (gc->is_triforce)
   {
      if (gc->boot_id.region == TRIFORCE_USA)
         return DISC_REGION_NTSC_U;
      return gc->boot_id.region == TRIFORCE_EXPORT ? DISC_REGION_PAL : DISC_REGION_NTSC_J;
   }
   if (!disc_blob_read_be32(gc->base.blob, 0x458, &region) || region > DISC_REGION_NTSC_K)
      return DISC_REGION_UNKNOWN;
   return (disc_region_t)region;
}

void volume_gc_triforce_id(const volume_gc_t *gc, char *id)
{
   id[0] = 'G';
   id[1] = (char)gc->boot_id.game_id[2];
   id[2] = (char)gc->boot_id.game_id[3];
   switch (gc->boot_id.region)
   {
   case TRIFORCE_ASIA:
      id[3] = 'W';
      break;
   case TRIFORCE_USA:
      id[3] = 'E';
      break;
   case TRIFORCE_EXPORT:
      id[3] = 'P';
      break;
   default:
      id[3] = 'J';
      break;
   }
   /* boot.id has the maker's name. There only seem to be three:
    * NAMCO CORPORATION, SEGA CORPORATION and Hitmaker co,ltd. */
   switch (gc->boot_id.manufacturer[0])
   {
   case 'S':
   case 'H':
      memcpy(id + 4, "6E", 2);
      break;
   case 'N':
      memcpy(id + 4, "82", 2);
      break;
   default:
      if (!disc_blob_read(gc->base.blob, 4, 2, (u8*)id + 4))
         memset(id + 4, 0, 2);
      break;
   }
}
