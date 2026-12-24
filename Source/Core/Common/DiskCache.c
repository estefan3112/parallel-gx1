/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/DiskCache.h"

#include <stdlib.h>
#include <string.h>

#include "Common/RFile.h"
#include "Common/Version.h"

#define SIZE_BYTES   sizeof(uint32_t) /* before an entry's key */
#define NUMBER_BYTES sizeof(uint32_t) /* after its value */

struct disk_cache_header
{
   uint8_t id[4];
   uint16_t key_size;
   uint16_t value_unit;
   char revision[40];
};

struct disk_cache_borrowed
{
   const uint8_t *value;
   uint32_t value_size;
   uint32_t number;
};

static void make_header(struct disk_cache_header *header, size_t key_size)
{
   const char *const revision = common_scm_rev_git_str();
   const size_t len           = strlen(revision);

   memset(header, 0, sizeof(*header));
   memcpy(header->id, "DCAC", sizeof(header->id));
   header->key_size   = (uint16_t)key_size;
   header->value_unit = 1;
   memcpy(header->revision, revision,
         len < sizeof(header->revision) ? len : sizeof(header->revision));
}

void disk_cache_init(disk_cache_t *cache, size_t key_size)
{
   memset(cache, 0, sizeof(*cache));
   cache->key_size = key_size;
}

void disk_cache_free(disk_cache_t *cache)
{
   disk_cache_close(cache);
   free(cache->own);
   free(cache->borrowed);
   free(cache->borrowed_keys);
   disk_cache_init(cache, cache->key_size);
}

/* Hands read each whole entry after the header; returns where the last ends */
static uint64_t read_entries(disk_cache_t *cache, const uint8_t *base, uint64_t size,
      disk_cache_read_fn read, void *user)
{
   const size_t key_size = cache->key_size;
   uint64_t pos          = sizeof(struct disk_cache_header);

   while (size - pos >= SIZE_BYTES + key_size + NUMBER_BYTES)
   {
      const uint8_t *const key   = base + pos + SIZE_BYTES;
      const uint8_t *const value = key + key_size;
      uint32_t value_size;
      uint32_t number;

      memcpy(&value_size, base + pos, sizeof(value_size));
      if (size - pos - SIZE_BYTES - key_size - NUMBER_BYTES < value_size)
         break;
      memcpy(&number, value + value_size, sizeof(number));
      if (number != cache->num_entries + 1)
         break;
      read(user, key, value, value_size);
      cache->num_entries++;
      pos += SIZE_BYTES + key_size + value_size + NUMBER_BYTES;
   }
   return pos;
}

uint32_t disk_cache_open(disk_cache_t *cache, const char *path, disk_cache_read_fn read,
      void *user)
{
   struct disk_cache_header header;
   uint64_t valid_end = 0;
   rfile_loan_t in;

   disk_cache_close(cache);
   cache->num_entries = 0;
   make_header(&header, cache->key_size);

   if (      rfile_loan_begin(&in, path)
         && in.size >= sizeof(header)
         && !memcmp(&header, in.data, sizeof(header)))
      valid_end = read_entries(cache, in.data, in.size, read, user);
   rfile_loan_end(&in);

   if (valid_end)
   {
      /* what is added goes after the last whole entry */
      cache->file = rfile_open(path, "r+b");
      if (rfile_seek(cache->file, (int64_t)valid_end, RETRO_VFS_SEEK_POSITION_START))
         return cache->num_entries;
      cache->num_entries = 0;
   }

   disk_cache_close(cache);
   cache->file = rfile_open(path, "wb");
   rfile_write(cache->file, &header, sizeof(header));
   return 0;
}

void disk_cache_sync(disk_cache_t *cache)
{
   size_t i;

   if (cache->file && cache->own_size)
      rfile_write(cache->file, cache->own, cache->own_size);
   for (i = 0; cache->file && i < cache->num_borrowed; i++)
   {
      const struct disk_cache_borrowed *const entry = &cache->borrowed[i];
      rfile_write(cache->file, &entry->value_size, SIZE_BYTES);
      rfile_write(cache->file, cache->borrowed_keys + i * cache->key_size, cache->key_size);
      rfile_write(cache->file, entry->value, entry->value_size);
      rfile_write(cache->file, &entry->number, NUMBER_BYTES);
   }
   cache->own_size     = 0;
   cache->num_borrowed = 0;
   rfile_flush(cache->file);
}

void disk_cache_close(disk_cache_t *cache)
{
   if (cache->file)
   {
      disk_cache_sync(cache);
      rfile_close(cache->file);
      cache->file = NULL;
   }
   cache->own_size     = 0;
   cache->num_borrowed = 0;
}

uint8_t *disk_cache_append_begin(disk_cache_t *cache, size_t max_size)
{
   const size_t needed = SIZE_BYTES + cache->key_size + max_size + NUMBER_BYTES;

   if (!cache->file || cache->num_borrowed)
      return NULL;
   if (cache->own_capacity - cache->own_size < needed)
   {
      /* doubles, so a run allocates a handful of times */
      size_t capacity = cache->own_capacity ? cache->own_capacity * 2 : 64 * 1024;
      uint8_t *grown;
      while (capacity - cache->own_size < needed)
         capacity *= 2;
      grown = (uint8_t*)realloc(cache->own, capacity);
      if (!grown)
         return NULL;
      cache->own          = grown;
      cache->own_capacity = capacity;
   }
   return cache->own + cache->own_size + SIZE_BYTES + cache->key_size;
}

/* An entry around the value already in it */
static void complete_entry(uint8_t *entry, const void *key, size_t key_size,
      uint32_t value_size, uint32_t number)
{
   memcpy(entry, &value_size, SIZE_BYTES);
   memcpy(entry + SIZE_BYTES, key, key_size);
   memcpy(entry + SIZE_BYTES + key_size + value_size, &number, NUMBER_BYTES);
}

void disk_cache_append_end(disk_cache_t *cache, const void *key, uint32_t value_size)
{
   complete_entry(cache->own + cache->own_size, key, cache->key_size, value_size,
         ++cache->num_entries);
   cache->own_size += SIZE_BYTES + cache->key_size + value_size + NUMBER_BYTES;
}

void disk_cache_append_borrowed(disk_cache_t *cache, const void *key, const uint8_t *value,
      uint32_t value_size)
{
   struct disk_cache_borrowed *entry;

   if (!cache->file || cache->own_size)
      return;
   if (cache->num_borrowed == cache->borrowed_capacity)
   {
      /* doubles, as above */
      const size_t capacity = cache->borrowed_capacity ? cache->borrowed_capacity * 2 : 256;
      struct disk_cache_borrowed *entries;
      uint8_t *keys;

      entries = (struct disk_cache_borrowed*)realloc(cache->borrowed,
            capacity * sizeof(*entries));
      if (!entries)
         return;
      cache->borrowed = entries;
      keys            = (uint8_t*)realloc(cache->borrowed_keys, capacity * cache->key_size);
      if (!keys)
         return;
      cache->borrowed_keys     = keys;
      cache->borrowed_capacity = capacity;
   }
   memcpy(cache->borrowed_keys + cache->num_borrowed * cache->key_size, key, cache->key_size);
   entry             = &cache->borrowed[cache->num_borrowed++];
   entry->value      = value;
   entry->value_size = value_size;
   entry->number     = ++cache->num_entries;
}

size_t disk_cache_single_size(size_t key_size, uint32_t value_size)
{
   return sizeof(struct disk_cache_header) + SIZE_BYTES + key_size + value_size + NUMBER_BYTES;
}

uint8_t *disk_cache_single_value(uint8_t *store, size_t key_size)
{
   return store + sizeof(struct disk_cache_header) + SIZE_BYTES + key_size;
}

bool disk_cache_write_single(const char *path, const void *key, size_t key_size,
      uint8_t *store, uint32_t value_size)
{
   const size_t size = disk_cache_single_size(key_size, value_size);
   struct disk_cache_header header;

   make_header(&header, key_size);
   memcpy(store, &header, sizeof(header));
   complete_entry(store + sizeof(header), key, key_size, value_size, 1);
   return filestream_matches_buf(path, store, size)
         || filestream_write_file_atomic(path, store, (int64_t)size);
}
