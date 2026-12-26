/* Copyright 2018 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DiscIO/Blob.h"

#include <stdlib.h>
#include <string.h>

#include <formats/rvz.h>

#include "Common/Logging/LogC.h"

/* WIA and RVZ images, read through libretro-common's formats/rvz */
typedef struct wia_blob
{
   disc_blob_t base;
   dfile_t file;
   rvz_t *reader;
} wia_blob_t;

static void wia_close(disc_blob_t *blob)
{
   wia_blob_t *const wia = (wia_blob_t*)blob;
   dfile_close(&wia->file);
   rvz_free(wia->reader);
   free(wia);
}

static disc_blob_t *wia_copy(const disc_blob_t *blob)
{
   const wia_blob_t *const wia = (const wia_blob_t*)blob;
   dfile_t file;
   memset(&file, 0, sizeof(file));
   dfile_duplicate(&file, &wia->file);
   return disc_blob_open_wia(&file, wia->file.path);
}

/* The range of the file the reader asks for, read straight into the memory it names; a failed read
 * ends the operation */
static bool wia_fetch(wia_blob_t *wia, const rvz_request_t *request)
{
   const bool done = dfile_read_at(&wia->file, request->offset, request->dst, request->length);
   rvz_feed(wia->reader, done ? request->length : 0);
   return done;
}

/* Runs an armed read of size bytes */
static bool wia_run(wia_blob_t *wia, int armed, u64 size)
{
   rvz_request_t request;
   int status;
   if (armed != RVZ_OK)
      return false;
   while ((status = rvz_read_step(wia->reader, &request)) == RVZ_PENDING)
   {
      if (!wia_fetch(wia, &request))
         return false;
   }
   return status == RVZ_OK && rvz_read_progress(wia->reader) == size;
}

static bool wia_read(disc_blob_t *blob, u64 offset, u64 size, u8 *out)
{
   wia_blob_t *const wia = (wia_blob_t*)blob;
   return wia_run(wia, rvz_read_begin(wia->reader, offset, out, (size_t)size), size);
}

static bool wia_has_decrypted(const disc_blob_t *blob, u64 data_offset, u64 offset, u64 size)
{
   return rvz_decrypted_supported(((const wia_blob_t*)blob)->reader, data_offset, offset, size);
}

static bool wia_read_decrypted(disc_blob_t *blob, u64 data_offset, u64 offset, u64 size, u8 *out)
{
   wia_blob_t *const wia = (wia_blob_t*)blob;
   return wia_run(wia,
         rvz_read_decrypted_begin(wia->reader, data_offset, offset, out, (size_t)size), size);
}

static const disc_blob_ops_t s_wia_ops = {
      wia_close, wia_copy, wia_read, NULL, NULL, wia_has_decrypted, wia_read_decrypted};

static bool wia_start(wia_blob_t *wia)
{
   rvz_request_t request;
   int status;
   if (!(wia->reader = rvz_new()))
      return false;
   while ((status = rvz_open_step(wia->reader, &request)) == RVZ_PENDING)
   {
      if (!wia_fetch(wia, &request))
         return false;
   }
   if (status != RVZ_OK)
      return false;
   wia->base.is_accurate = true;
   wia->base.size        = rvz_disc_size(wia->reader);
   wia->base.block_size  = (u32)rvz_chunk_size(wia->reader);
   return true;
}

disc_blob_t *disc_blob_open_wia(dfile_t *file, const char *path)
{
   wia_blob_t *const wia = (wia_blob_t*)calloc(1, sizeof(*wia));
   if (!wia)
   {
      dfile_close(file);
      return NULL;
   }
   wia->base.ops = &s_wia_ops;
   dfile_move(&wia->file, file);
   if (wia_start(wia))
      return &wia->base;
   common_log(COMMON_LOG_LERROR, COMMON_LOG_DISCIO, __FILE__, __LINE__,
         "Not a WIA or RVZ image this reads: %s", path);
   wia_close(&wia->base);
   return NULL;
}
