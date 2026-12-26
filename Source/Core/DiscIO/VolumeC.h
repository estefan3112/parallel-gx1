/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DISCIO_VOLUME_C_H
#define DISCIO_VOLUME_C_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "DiscIO/Enums.h"

RETRO_BEGIN_DECLS

struct es_blob;

/* A disc or a WAD, for C: it is a DiscIO::Volume (Volume.h) */
typedef struct disc_volume disc_volume_t;

/* A partition is its offset on the disc; this is none, for all of the disc as it is */
#define DISC_PARTITION_NONE UINT64_C(0xfffffffffffffffe)

/* The data in each block of an encrypted partition, which its hashes come before */
#define DISC_WII_BLOCK_DATA_SIZE 0x7C00

/* The disc or the WAD at path, closed with disc_volume_close; NULL when it is not one */
disc_volume_t *disc_volume_open_disc(const char *path);
disc_volume_t *disc_volume_open_wad(const char *path);
/* NULL is let be */
void disc_volume_close(disc_volume_t *volume);

disc_region_t disc_volume_region(const disc_volume_t *volume);
disc_platform_t disc_volume_platform(const disc_volume_t *volume);
/* Into out, cut to size */
void disc_volume_game_id(const disc_volume_t *volume, char *out, size_t size);
/* A partition's title ID; false when it has none */
bool disc_volume_title_id(const disc_volume_t *volume, uint64_t partition, uint64_t *title_id);
/* A partition's TMD and ticket, lent; ones that are not valid when it has none */
const struct es_blob *disc_volume_tmd(const disc_volume_t *volume, uint64_t partition);
const struct es_blob *disc_volume_ticket(const disc_volume_t *volume, uint64_t partition);
bool disc_volume_is_datel(const disc_volume_t *volume);
/* Whether it is made of a directory's files, not of an image */
bool disc_volume_is_directory(const disc_volume_t *volume);
/* The disc's size, and whether that is what a drive would find */
uint64_t disc_volume_data_size(const disc_volume_t *volume, bool *accurate);
/* The end of the last thing the disc refers to */
uint64_t disc_volume_biggest_offset(const disc_volume_t *volume);
/* Whether a read of a little of it reads very much of the image */
bool disc_volume_has_large_blocks(const disc_volume_t *volume);

/* The bytes at offset of a partition; one thread at a time */
bool disc_volume_read(const disc_volume_t *volume, uint64_t partition, uint64_t offset,
      uint64_t length, uint8_t *data);
/* The rest are for any thread, also while another reads: */

/* What disc_volume_read would give, lent from the image instead, valid while this volume lives;
 * NULL when it cannot be lent (compressed, encrypted or assembled images) */
const uint8_t *disc_volume_view(const disc_volume_t *volume, uint64_t partition, uint64_t offset,
      uint64_t length);
/* Asks the OS to start reading what disc_volume_view lends; returns at once */
void disc_volume_prefetch(const disc_volume_t *volume, uint64_t partition, uint64_t offset,
      uint64_t length);
bool disc_volume_has_wii_hashes(const disc_volume_t *volume);
/* Where the offset in a partition is on the disc */
uint64_t disc_volume_raw_offset(const disc_volume_t *volume, uint64_t partition, uint64_t offset);

/* The file that has the byte at offset of a partition, where it begins, its size and its path, cut
 * to path_size; false when there is none. Not while another thread reads. */
bool disc_volume_file_at(const disc_volume_t *volume, uint64_t partition, uint64_t offset,
      uint64_t *file_offset, uint32_t *file_size, char *path, size_t path_size);

/* Of a WAD only: its title */

/* Lent; one that is not valid when the WAD has none */
const struct es_blob *disc_wad_tmd(const disc_volume_t *wad);
/* A copy for the caller to free, with the common key that its contents are encrypted by; one that
 * is not valid when the WAD has none */
void disc_wad_ticket(const disc_volume_t *wad, struct es_blob *ticket);
/* The certificates, lent, and their size; NULL and 0 when there are none */
const uint8_t *disc_wad_certs(const disc_volume_t *wad, size_t *size);
/* Where the content with that index is, encrypted; false when there is none */
bool disc_wad_content_location(const disc_volume_t *wad, uint16_t index, uint64_t *offset,
      uint64_t *size);
bool disc_wad_read(const disc_volume_t *wad, uint64_t offset, uint64_t size, uint8_t *data);

RETRO_END_DECLS

#endif
