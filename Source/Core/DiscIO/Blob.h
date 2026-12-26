/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DISCIO_BLOB_H
#define DISCIO_BLOB_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "Common/DFile.h"
#include "Common/Swap.h"

RETRO_BEGIN_DECLS

/* The reader of a disc's image, of any of the formats: it gives the disc's bytes. One thread at a
 * time, but for disc_blob_view and disc_blob_prefetch. */
typedef struct disc_blob disc_blob_t;

/* A format's functions; those from view on may be NULL */
typedef struct disc_blob_ops
{
   /* Frees the reader too, one that failed to open included */
   void (*close)(disc_blob_t *blob);
   disc_blob_t *(*copy)(const disc_blob_t *blob);
   /* The range is within the size */
   bool (*read)(disc_blob_t *blob, u64 offset, u64 size, u8 *out);
   const u8 *(*view)(const disc_blob_t *blob, u64 offset, u64 size);
   void (*prefetch)(const disc_blob_t *blob, u64 offset, u64 size);
   /* Whether the reader has the data of a Wii partition decrypted, which begins at that offset on
    * the disc, and what is at an offset in that data */
   bool (*has_decrypted)(const disc_blob_t *blob, u64 data_offset, u64 offset, u64 size);
   bool (*read_decrypted)(disc_blob_t *blob, u64 data_offset, u64 offset, u64 size, u8 *out);
} disc_blob_ops_t;

/* What each reader begins with */
struct disc_blob
{
   const disc_blob_ops_t *ops;
   u64 size; /* the disc's */
   bool is_accurate;  /* the size is that of the disc: some formats do not have it */
   bool is_endless;   /* what is after the size reads as zeros */
   bool is_directory; /* it is made of a directory's files */
   bool is_cached;    /* disc_blob_cached made it */
   /* What is read at once for a little of it; 0 when that is just as little */
   u32 block_size;
};

/* The image at path; NULL when it cannot be read as a disc. One that is no format known is taken
 * for a plain one. */
disc_blob_t *disc_blob_open(const char *path);
/* NULL is let be */
void disc_blob_close(disc_blob_t *blob);
/* Another reader of the same; NULL when it cannot be */
disc_blob_t *disc_blob_copy(const disc_blob_t *blob);
/* The reader with a cache in memory of all of the disc, filled from a copy of it on a thread, and
 * with scrub, but for what no file of the disc has. Takes blob, and gives it back as it is where
 * that cannot be; NULL is let be. */
disc_blob_t *disc_blob_cached(disc_blob_t *blob, bool scrub);

/* False, with out in any state, when it is not all there */
bool disc_blob_read(disc_blob_t *blob, u64 offset, u64 size, u8 *out);
bool disc_blob_read_u8(disc_blob_t *blob, u64 offset, u8 *out);
bool disc_blob_read_be32(disc_blob_t *blob, u64 offset, u32 *out);

/* These are for any thread, also while another reads: */

/* What disc_blob_read would give, lent, valid while the reader lives; NULL where the format or the
 * file cannot lend it */
const u8 *disc_blob_view(const disc_blob_t *blob, u64 offset, u64 size);
/* Asks the OS to start reading what disc_blob_view lends; returns at once */
void disc_blob_prefetch(const disc_blob_t *blob, u64 offset, u64 size);

/* ---- The formats. Each takes the open file, closed where it is NULL that is returned. */

/* The first 4 bytes of the file, which tell the format */
#define DISC_MAGIC_CISO 0x4F534943u /* "CISO" */
#define DISC_MAGIC_GCZ  0xB10BC001u
#define DISC_MAGIC_TGC  0xA2380FAEu
#define DISC_MAGIC_WBFS 0x53464257u /* "WBFS" */
#define DISC_MAGIC_WIA  0x01414957u /* "WIA\x1" */
#define DISC_MAGIC_RVZ  0x015A5652u /* "RVZ\x1" */
#define DISC_MAGIC_NFS  0x53474745u /* "EGGS" */

disc_blob_t *disc_blob_open_ciso(dfile_t *file);
disc_blob_t *disc_blob_open_gcz(dfile_t *file, const char *path);
disc_blob_t *disc_blob_open_tgc(dfile_t *file);
/* path is what its parts are named after */
disc_blob_t *disc_blob_open_wbfs(dfile_t *file, const char *path);
disc_blob_t *disc_blob_open_wia(dfile_t *file, const char *path);
disc_blob_t *disc_blob_open_nfs(dfile_t *file, const char *path);
/* The disc whose files are extracted, by its sys/main.dol; NULL when path is not one */
disc_blob_t *disc_blob_open_directory(const char *path);

RETRO_END_DECLS

#endif
