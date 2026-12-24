/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include "Common/DFile.h"

/* f's handle on path, read-only and mapped where it can be */
static bool dfile_open_handle(dfile_t *f, const char *path)
{
   int64_t map_len = 0;
   size_t len;

   f->file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS);
   if (!f->file)
      return false;
   len     = strlen(path) + 1;
   f->path = (char*)malloc(len);
   if (f->path)
      memcpy(f->path, path, len);
   f->offset   = 0;
   f->map      = filestream_get_mapped_ptr(f->file, &map_len);
   f->map_size = f->map ? (uint64_t)map_len : 0;
   return true;
}

bool dfile_open(dfile_t *f, const char *path)
{
   dfile_close(f);
   return dfile_open_handle(f, path);
}

void dfile_close(dfile_t *f)
{
   if (f->file)
      filestream_close(f->file);
   free(f->path);
   memset(f, 0, sizeof(*f));
}

bool dfile_duplicate(dfile_t *dst, const dfile_t *src)
{
   dfile_close(dst);
   if (!src->file || !src->path || !dfile_open_handle(dst, src->path))
      return false;
   dst->offset = src->offset;
   return true;
}

void dfile_move(dfile_t *dst, dfile_t *src)
{
   if (dst == src)
      return;
   dfile_close(dst);
   *dst = *src;
   memset(src, 0, sizeof(*src));
}

bool dfile_read_at(dfile_t *f, uint64_t offset, void *out, uint64_t size)
{
   const uint8_t *src = dfile_view(f, offset, size);
   if (src)
   {
      memcpy(out, src, (size_t)size);
      return true;
   }
   /* mapped, the range runs past the end */
   if (!f->file || f->map)
      return false;
   /* One positional read: no seek, and no shared position, so threads may share the file.
    * -1 at the first call means there is no positional I/O here, as with an older frontend's
    * VFS: then the file is seeked and read. */
   {
      uint8_t *dst  = (uint8_t*)out;
      uint64_t done = 0;
      while (done < size)
      {
         const int64_t got = filestream_read_at(f->file, dst + done, (int64_t)(size - done),
               (int64_t)(offset + done));
         if (got < 0 && done == 0)
            return filestream_seek(f->file, (int64_t)offset, RETRO_VFS_SEEK_POSITION_START) >= 0
                && filestream_read(f->file, out, (int64_t)size) == (int64_t)size;
         if (got <= 0)
            return false;
         done += (uint64_t)got;
      }
      return true;
   }
}

bool dfile_read(dfile_t *f, void *out, uint64_t size)
{
   if (!dfile_read_at(f, f->offset, out, size))
      return false;
   f->offset += size;
   return true;
}

bool dfile_seek(dfile_t *f, int64_t offset, int whence)
{
   uint64_t base = 0;
   if (!f->file)
      return false;
   if (whence == RETRO_VFS_SEEK_POSITION_CURRENT)
      base = f->offset;
   else if (whence == RETRO_VFS_SEEK_POSITION_END)
      base = dfile_size(f);
   if (offset < 0 && (uint64_t)-offset > base)
      return false;
   f->offset = base + (uint64_t)offset;
   return true;
}

uint64_t dfile_size(const dfile_t *f)
{
   int64_t size;
   if (f->map)
      return f->map_size;
   if (!f->file)
      return 0;
   size = filestream_get_size(f->file);
   return size > 0 ? (uint64_t)size : 0;
}

void dfile_prefetch(const dfile_t *f, uint64_t offset, uint64_t size)
{
   if (f->file)
      filestream_prefetch(f->file, offset, size);
}
