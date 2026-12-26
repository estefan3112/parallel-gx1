/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_RFILE_H
#define COMMON_RFILE_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <streams/file_stream.h>

RETRO_BEGIN_DECLS

/* The little libretro-common's filestream leaves to its callers, for files opened as with
 * fopen(): everything else is filestream_* on the RFILE. */

/* mode as fopen() has it ("rb", "wb", "ab", "r+b", "w+b"...); "a" positions at the end once, at
 * open. Read-only files are mapped where the platform can: reads copy straight out of the page
 * cache, and filestream_get_mapped_ptr() and filestream_view() lend without copying. NULL on
 * failure. */
RFILE *rfile_open(const char *path, const char *mode);

/* NULL is let be; false where the close failed */
bool rfile_close(RFILE *file);

/* All len octets, or false; len 0 is true. A NULL file fails. */
bool rfile_read(RFILE *file, void *data, size_t len);
bool rfile_write(RFILE *file, const void *data, size_t len);

/* The first len octets of the file at path, or false; filestream_write_file() writes one whole */
bool rfile_read_first(const char *path, void *data, size_t len);
/* data added at the end of the file at path, made where it is not there */
bool rfile_append(const char *path, const void *data, size_t len);

/* 0 for a NULL file or on error */
uint64_t rfile_size(RFILE *file);

/* NULL-safe, as filestream's are not: false (or UINT64_MAX) for a NULL file or on error.
 * whence is a RETRO_VFS_SEEK_POSITION_*. */
bool rfile_seek(RFILE *file, int64_t offset, int whence);
uint64_t rfile_tell(RFILE *file);
bool rfile_flush(RFILE *file);
bool rfile_truncate(RFILE *file, uint64_t size);

/* A whole file to read: lent where it is mapped, else read into memory owned here. */
typedef struct rfile_loan
{
   RFILE *file;
   const uint8_t *data;
   uint64_t size;
   uint8_t *owned;
} rfile_loan_t;

bool rfile_loan_begin(rfile_loan_t *loan, const char *path);
void rfile_loan_end(rfile_loan_t *loan);

RETRO_END_DECLS

#endif
