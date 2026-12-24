/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DISCIO_BLOB_C_H
#define DISCIO_BLOB_C_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

/* The reader of a disc's image, for C: a DiscIO::BlobReader (Blob.h) */
#ifdef __cplusplus
namespace DiscIO
{
class BlobReader;
}
typedef DiscIO::BlobReader disc_blob_t;
#else
typedef struct disc_blob disc_blob_t;
#endif

RETRO_BEGIN_DECLS

/* One thread at a time */
bool disc_blob_read(disc_blob_t *blob, uint64_t offset, uint64_t size, uint8_t *out);
/* NULL is let be */
void disc_blob_close(disc_blob_t *blob);

RETRO_END_DECLS

#endif
