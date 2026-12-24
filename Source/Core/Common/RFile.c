/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>

#include <file/file_path.h>

#include "Common/RFile.h"

/* fopen() modes in filestream's terms */
static unsigned rfile_mode(const char *openmode, bool *append)
{
   bool read  = false;
   bool write = false;
   bool plus  = false;
   const char *p;

   *append = false;
   for (p = openmode; *p; p++)
   {
      switch (*p)
      {
         case 'r':
            read = true;
            break;
         case 'w':
            write = true;
            break;
         case 'a':
            *append = true;
            break;
         case '+':
            plus = true;
            break;
         default:
            break;
      }
   }
   if (*append)
      return RETRO_VFS_FILE_ACCESS_WRITE | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING
         | (plus ? RETRO_VFS_FILE_ACCESS_READ : 0);
   if (read && plus)
      return RETRO_VFS_FILE_ACCESS_READ_WRITE | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING;
   if (write)
      return plus ? RETRO_VFS_FILE_ACCESS_READ_WRITE : RETRO_VFS_FILE_ACCESS_WRITE;
   return RETRO_VFS_FILE_ACCESS_READ;
}

/* bulk: the file is read or written once, in one call, and closed, so the VFS keeps no buffer or
 * mapping for it */
static RFILE *rfile_open_hinted(const char *path, const char *mode, bool bulk)
{
   bool append;
   const unsigned access = rfile_mode(mode, &append);
   const unsigned hints  = bulk ? RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK
      : access == RETRO_VFS_FILE_ACCESS_READ ? RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS
                                             : RETRO_VFS_FILE_ACCESS_HINT_NONE;
   RFILE *file           = filestream_open(path, access, hints);
   /* as fopen's "a", a file not there yet is made */
   if (!file && append && !path_is_valid(path))
      file = filestream_open(path, access & ~RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING, hints);
   if (file && append && filestream_seek(file, 0, RETRO_VFS_SEEK_POSITION_END) < 0)
   {
      filestream_close(file);
      return NULL;
   }
   return file;
}

RFILE *rfile_open(const char *path, const char *mode)
{
   return rfile_open_hinted(path, mode, false);
}

bool rfile_close(RFILE *file)
{
   return !file || filestream_close(file) == 0;
}

bool rfile_read(RFILE *file, void *data, size_t len)
{
   if (!file)
      return false;
   if (!len)
      return true;
   return filestream_read(file, data, (int64_t)len) == (int64_t)len;
}

bool rfile_write(RFILE *file, const void *data, size_t len)
{
   if (!file)
      return false;
   if (!len)
      return true;
   return filestream_write(file, data, (int64_t)len) == (int64_t)len;
}

bool rfile_read_first(const char *path, void *data, size_t len)
{
   RFILE *file   = rfile_open_hinted(path, "rb", true);
   const bool ok = rfile_read(file, data, len);
   rfile_close(file);
   return ok;
}

bool rfile_append(const char *path, const void *data, size_t len)
{
   RFILE *file   = rfile_open_hinted(path, "ab", true);
   const bool ok = rfile_write(file, data, len);
   return rfile_close(file) && ok;
}

uint64_t rfile_size(RFILE *file)
{
   int64_t size;
   if (!file)
      return 0;
   size = filestream_get_size(file);
   return size > 0 ? (uint64_t)size : 0;
}

bool rfile_seek(RFILE *file, int64_t offset, int whence)
{
   return file && filestream_seek(file, offset, whence) >= 0;
}

uint64_t rfile_tell(RFILE *file)
{
   int64_t pos;
   if (!file)
      return UINT64_MAX;
   pos = filestream_tell(file);
   return pos < 0 ? UINT64_MAX : (uint64_t)pos;
}

bool rfile_flush(RFILE *file)
{
   return file && filestream_flush(file) == 0;
}

bool rfile_truncate(RFILE *file, uint64_t size)
{
   return file && filestream_truncate(file, (int64_t)size) == 0;
}

bool rfile_loan_begin(rfile_loan_t *loan, const char *path)
{
   int64_t map_size = 0;
   const uint8_t *map;
   uint64_t size;

   loan->data  = NULL;
   loan->size  = 0;
   loan->owned = NULL;
   loan->file  = rfile_open(path, "rb");
   if (!loan->file)
      return false;

   map = filestream_get_mapped_ptr(loan->file, &map_size);
   if (map)
   {
      loan->data = map;
      loan->size = (uint64_t)map_size;
      return true;
   }

   size        = rfile_size(loan->file);
   loan->owned = (uint8_t*)malloc(size ? (size_t)size : 1);
   if (!loan->owned || !rfile_read(loan->file, loan->owned, (size_t)size))
   {
      rfile_loan_end(loan);
      return false;
   }
   loan->data = loan->owned;
   loan->size = size;
   return true;
}

void rfile_loan_end(rfile_loan_t *loan)
{
   free(loan->owned);
   loan->owned = NULL;
   loan->data  = NULL;
   loan->size  = 0;
   rfile_close(loan->file);
   loan->file  = NULL;
}
