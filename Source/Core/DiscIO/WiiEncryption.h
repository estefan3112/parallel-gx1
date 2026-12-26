/* Copyright 2020 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DISCIO_WII_ENCRYPTION_H
#define DISCIO_WII_ENCRYPTION_H

#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "DiscIO/Blob.h"

RETRO_BEGIN_DECLS

/* What a partition of a Wii disc begins with: its ticket, then these, big endian, the offsets of
 * words and from the partition's start */
#define WII_PARTITION_TICKET_SIZE  0x2A4
#define WII_PARTITION_TMD_SIZE     0x2A4
#define WII_PARTITION_TMD_OFFSET   0x2A8
#define WII_PARTITION_CERTS_SIZE   0x2AC
#define WII_PARTITION_CERTS_OFFSET 0x2B0
#define WII_PARTITION_H3_OFFSET    0x2B4
#define WII_PARTITION_DATA_OFFSET  0x2B8
#define WII_PARTITION_HEADER_SIZE  0x2C0
#define WII_PARTITION_H3_SIZE      0x18000

#define WII_REGION_DATA_ADDRESS 0x4E000
#define WII_REGION_DATA_SIZE    0x20

/* A partition's data is in blocks, each the hashes and then DISC_WII_BLOCK_DATA_SIZE of the data,
 * encrypted by the title key. The hashes of a block are also of the others in its group. */
#define WII_KEY_SIZE          16
#define WII_BLOCK_HASHES_SIZE 0x400
#define WII_BLOCK_SIZE        0x8000
#define WII_BLOCK_IV_OFFSET   0x3D0
#define WII_BLOCKS_PER_GROUP  64
#define WII_GROUP_DATA_SIZE   (0x7C00 * WII_BLOCKS_PER_GROUP)
#define WII_GROUP_SIZE        (WII_BLOCK_SIZE * WII_BLOCKS_PER_GROUP)

/* Encrypts what a reader has decrypted, the group last read kept; all zeroes is one that has not
 * begun */
typedef struct wii_encryption
{
   u8 *memory; /* of the rest; got at the first read */
   u8 *group;
   u8 *data;
   u8 *hashes;
   u64 group_offset; /* on the disc */
   bool has_group;
} wii_encryption_t;

void wii_encryption_free(wii_encryption_t *encryption);
/* The bytes at offset of the partition's data as the disc has it, which begins at data_offset and
 * is data_size bytes when decrypted; blob is the reader that has them */
bool wii_encryption_read(wii_encryption_t *encryption, disc_blob_t *blob, u64 data_offset,
      u64 data_size, const u8 *key, u64 offset, u64 size, u8 *out);

RETRO_END_DECLS

#endif
