/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_DISKCACHE_H
#define COMMON_DISKCACHE_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <streams/file_stream.h>

RETRO_BEGIN_DECLS

/* An unsorted store of keys, all of one size, and the bytes each stands for,
 * in a file that is read whole when opened and added to after: compiled
 * shaders and pipelines from one run to the next.
 *
 * What is added is kept in memory and written when the store is synced or
 * closed: whoever adds, while a game runs, never touches the disk. A store
 * takes values of its own or borrowed ones, not both, so its entries are
 * written in the order they came.
 *
 * On disk: a header, "DCAC", the key's size and a value's unit (1) as u16s,
 * and 40 bytes of the revision that wrote it, the whole of which has to
 * match; then for each entry the value's size as a u32, the key, the value
 * and the entry's number from 1 as a u32. */
struct disk_cache_borrowed;

typedef struct disk_cache
{
   RFILE *file;
   size_t key_size;
   uint32_t num_entries;

   uint8_t *own;
   size_t own_size;
   size_t own_capacity;

   struct disk_cache_borrowed *borrowed;
   uint8_t *borrowed_keys;
   size_t num_borrowed;
   size_t borrowed_capacity;
} disk_cache_t;

void disk_cache_init(disk_cache_t *cache, size_t key_size);
/* Closes it first */
void disk_cache_free(disk_cache_t *cache);

/* One entry, where it lies in the file: key and value are aligned for nothing
 * and gone once this returns */
typedef void (*disk_cache_read_fn)(void *user, const void *key, const uint8_t *value,
      uint32_t value_size);

/* Opens the store at path, handing read each entry it has, and returns how
 * many there were. A file that is not there, or another revision's, is made
 * anew. */
uint32_t disk_cache_open(disk_cache_t *cache, const char *path, disk_cache_read_fn read,
      void *user);
/* Writes what was added since */
void disk_cache_sync(disk_cache_t *cache);
/* Syncs it first; nothing without an open file */
void disk_cache_close(disk_cache_t *cache);

/* Room for a value of up to max_size bytes, where whoever makes it writes it;
 * NULL when there is none. disk_cache_append_end adds it, value_size bytes of
 * it, or nothing does. */
uint8_t *disk_cache_append_begin(disk_cache_t *cache, size_t max_size);
void disk_cache_append_end(disk_cache_t *cache, const void *key, uint32_t value_size);

/* Adds a value that its owner keeps, unchanged, until the next sync or close */
void disk_cache_append_borrowed(disk_cache_t *cache, const void *key, const uint8_t *value,
      uint32_t value_size);

/* A store of one entry, built in place: the bytes it takes, and where in them
 * the value goes, for whoever makes it to write it there */
size_t disk_cache_single_size(size_t key_size, uint32_t value_size);
uint8_t *disk_cache_single_value(uint8_t *store, size_t key_size);
/* Completes the store and replaces the file at path with it, unless that holds
 * exactly this already */
bool disk_cache_write_single(const char *path, const void *key, size_t key_size,
      uint8_t *store, uint32_t value_size);

RETRO_END_DECLS

#endif
