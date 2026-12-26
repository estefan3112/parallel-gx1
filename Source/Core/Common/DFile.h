/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_DFILE_H
#define COMMON_DFILE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>
#include <streams/file_stream.h>

RETRO_BEGIN_DECLS

/* A file read at offsets, through libretro-common's filestream: mapped where the platform can,
 * so dfile_read_at() copies straight out of the mapping and dfile_view() lends from it, both
 * thread safe on one file. Unmapped, one file is one thread's; dfile_duplicate() gives another
 * thread a handle of its own. All zeroes is a closed file. */
typedef struct dfile
{
   RFILE *file;
   const uint8_t *map;
   uint64_t map_size;
   uint64_t offset; /* where dfile_read() reads next */
   char *path;      /* malloc'd, for dfile_duplicate() */
} dfile_t;

/* f closed; false, with f left closed, where path does not open */
bool dfile_open(dfile_t *f, const char *path);
/* closed and zeroed; a closed file is let be */
void dfile_close(dfile_t *f);
/* dst, closed, a handle of its own on what src has open, at src's offset */
bool dfile_duplicate(dfile_t *dst, const dfile_t *src);
/* dst closed, then given what src holds; src left closed */
void dfile_move(dfile_t *dst, dfile_t *src);

/* size octets at offset, or false; the file's offset is left as it is */
bool dfile_read_at(dfile_t *f, uint64_t offset, void *out, uint64_t size);
/* 0 when closed or on error */
uint64_t dfile_size(const dfile_t *f);
/* asks the OS to start reading [offset, offset + size) in; returns at once */
void dfile_prefetch(const dfile_t *f, uint64_t offset, uint64_t size);

/* size octets at offset, lent from the mapping: NULL when the file is not mapped or the range
 * runs past its end. Valid until the file is closed. */
static INLINE const uint8_t *dfile_view(const dfile_t *f, uint64_t offset, uint64_t size)
{
   if (f->map && offset <= f->map_size && size <= f->map_size - offset)
      return f->map + offset;
   return NULL;
}

RETRO_END_DECLS

#endif
