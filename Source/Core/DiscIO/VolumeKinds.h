/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DISCIO_VOLUME_KINDS_H
#define DISCIO_VOLUME_KINDS_H

#include "Common/CommonTypes.h"
#include "Core/IOS/ES/EsFormats.h"
#include "DiscIO/Blob.h"
#include "DiscIO/Fst.h"
#include "DiscIO/Volume.h"

RETRO_BEGIN_DECLS

/* The kinds of volume, for Volume.c, which does what is the same for all */

typedef enum disc_volume_kind
{
   DISC_VOLUME_GC = 0,
   DISC_VOLUME_WII,
   DISC_VOLUME_WAD
} disc_volume_kind_t;

/* What each begins with */
struct disc_volume
{
   disc_volume_kind_t kind;
   disc_blob_t *blob; /* owned */
};

/* Each takes blob, as what frees one does */

/* What boot.id has, a file on a Triforce's discs, some of it */
typedef struct triforce_boot_id
{
   u8 magic[4]; /* "BTID" */
   u8 unknown0[0x2c];
   u8 game_id[8];
   u8 region; /* the first of 4 */
   u8 unknown1[0x27];
   u8 manufacturer[0x20];
} triforce_boot_id_t;

typedef struct volume_gc
{
   disc_volume_t base;
   disc_fst_t *fst; /* NULL when it could not be read */
   bool is_triforce;
   triforce_boot_id_t boot_id; /* of a Triforce's */
} volume_gc_t;

disc_volume_t *volume_gc_new(disc_blob_t *blob);
void volume_gc_free(disc_volume_t *volume);
disc_region_t volume_gc_region(const volume_gc_t *gc);
/* A Triforce's disc has its ID in boot.id: 6 characters */
void volume_gc_triforce_id(const volume_gc_t *gc, char *id);

disc_volume_t *volume_wii_new(disc_blob_t *blob);
void volume_wii_free(disc_volume_t *volume);
disc_region_t volume_wii_region(const disc_volume_t *volume);
uint32_t volume_wii_num_partitions(const disc_volume_t *volume);
uint64_t volume_wii_partition(const disc_volume_t *volume, uint32_t index);
uint64_t volume_wii_game_partition(const disc_volume_t *volume);
const es_blob_t *volume_wii_tmd(const disc_volume_t *volume, u64 partition);
const es_blob_t *volume_wii_ticket(const disc_volume_t *volume, u64 partition);
const disc_fst_t *volume_wii_fst(const disc_volume_t *volume, u64 partition);
bool volume_wii_read(const disc_volume_t *volume, u64 partition, u64 offset, u64 length, u8 *data);
/* Where on the disc as it is the bytes are that a read of a partition would give, when they are
 * there as such and in one piece */
bool volume_wii_plain_offset(const disc_volume_t *volume, u64 partition, u64 offset, u64 length,
      u64 *raw_offset);
bool volume_wii_has_hashes(const disc_volume_t *volume);
u64 volume_wii_raw_offset(const disc_volume_t *volume, u64 partition, u64 offset);

disc_volume_t *volume_wad_new(disc_blob_t *blob);
void volume_wad_free(disc_volume_t *volume);
bool volume_wad_title_id(const disc_volume_t *volume, u64 *title_id);
const es_blob_t *volume_wad_ticket(const disc_volume_t *volume);

RETRO_END_DECLS

#endif
