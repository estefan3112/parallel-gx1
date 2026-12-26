/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DiscIO/Blob.h"

#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>
#include <rthreads/rthreads.h>

#include "Common/Logging/LogC.h"
#include "Common/MemArena.h"
#include "Common/Thread.h"
#include "DiscIO/DiscScrubber.h"
#include "DiscIO/Volume.h"
#include "DiscIO/WiiEncryption.h"

/* The disc in memory, which a thread fills from the start on. The readers copied from one another
 * have the same; the last closed frees it. */
typedef struct disc_cache
{
   retro_atomic_int_t refs;
   retro_atomic_int_t stop;
   retro_atomic_64_t filled; /* how much of the disc there is */
   lazy_region_t region;
   u8 *data;
   u64 size;
   u8 *is_free; /* the clusters left out, by disc_scrub; NULL for none */
   bool scrub;
   disc_blob_t *blob; /* the thread's, to fill it from */
   sthread_t *thread;
} disc_cache_t;

typedef struct cached_blob
{
   disc_blob_t base;
   disc_cache_t *cache;
   disc_blob_t *blob;
} cached_blob_t;

static void cache_log(int level, const char *what, u64 offset)
{
   common_log((enum common_log_level)level, COMMON_LOG_DISCIO, __FILE__, __LINE__,
         "Disc cache: %s (%u MiB)", what, (unsigned)(offset >> 20));
}

static void cache_thread(void *context)
{
   disc_cache_t *const cache = (disc_cache_t*)context;
   u64 cached                = 0;
   u64 offset                = 0;

   if (cache->scrub)
   {
      disc_blob_t *const copy     = disc_blob_copy(cache->blob);
      disc_volume_t *const volume = copy ? disc_volume_open_blob(copy) : NULL;
      if (volume)
         cache->is_free = disc_scrub(volume);
      disc_volume_close(volume);
      if (!cache->is_free)
         cache_log(COMMON_LOG_LWARNING, "Failed to scrub, all of the disc will be cached",
               cache->size);
   }

   while (offset < cache->size && !retro_atomic_load_relaxed_int(&cache->stop))
   {
      const u64 left    = cache->size - offset;
      const size_t size = left < DISC_CLUSTER_SIZE ? (size_t)left : DISC_CLUSTER_SIZE;
      if (!cache->is_free || !cache->is_free[offset / DISC_CLUSTER_SIZE])
      {
         lazy_region_ensure_pages_writable(&cache->region, (size_t)offset, size);
         if (!disc_blob_read(cache->blob, offset, size, cache->data + offset))
         {
            cache_log(COMMON_LOG_LERROR, "The disc could not be read", offset);
            break;
         }
         cached += size;
      }
      offset += size;
      retro_atomic_store_release_64(&cache->filled, (int64_t)offset);
   }
   if (offset == cache->size)
      cache_log(COMMON_LOG_LNOTICE, "All of the disc is cached", cached);
   disc_blob_close(cache->blob);
   cache->blob = NULL;
}

static void cache_release(disc_cache_t *cache)
{
   if (retro_atomic_fetch_sub_int(&cache->refs, 1) != 1)
      return;
   retro_atomic_store_relaxed_int(&cache->stop, 1);
   common_join_thread(&cache->thread);
   disc_blob_close(cache->blob); /* when the thread never ran */
   lazy_region_destroy(&cache->region);
   free(cache->is_free);
   free(cache);
}

static disc_cache_t *cache_new(const disc_blob_t *blob, bool scrub)
{
   disc_cache_t *const cache = (disc_cache_t*)calloc(1, sizeof(*cache));
   if (!cache)
      return NULL;
   retro_atomic_int_init(&cache->refs, 1);
   retro_atomic_int_init(&cache->stop, 0);
   lazy_region_construct(&cache->region);
   cache->size  = blob->size;
   cache->scrub = scrub;
   cache->blob  = disc_blob_copy(blob);
   if (cache->blob && cache->size && (size_t)cache->size == cache->size &&
         (cache->data = (u8*)lazy_region_create(&cache->region, (size_t)cache->size)) &&
         (cache->thread = sthread_create(cache_thread, cache)))
      return cache;
   cache_log(COMMON_LOG_LERROR, "There is no memory for the disc", cache->size);
   cache_release(cache);
   return NULL;
}

/* The bytes in the cache; NULL when it does not have them all, or not yet */
static const u8 *cache_view(const disc_cache_t *cache, u64 offset, u64 size)
{
   u64 i;
   const u64 filled = (u64)retro_atomic_load_acquire_64((retro_atomic_64_t*)&cache->filled);
   if (offset > filled || size > filled - offset)
      return NULL;
   if (cache->is_free && size)
   {
      for (i = offset / DISC_CLUSTER_SIZE; i <= (offset + size - 1) / DISC_CLUSTER_SIZE; i++)
      {
         if (cache->is_free[i])
            return NULL;
      }
   }
   return cache->data + offset;
}

static void cached_close(disc_blob_t *blob)
{
   cached_blob_t *const cached = (cached_blob_t*)blob;
   cache_release(cached->cache);
   disc_blob_close(cached->blob);
   free(cached);
}

static bool cached_read(disc_blob_t *blob, u64 offset, u64 size, u8 *out)
{
   cached_blob_t *const cached = (cached_blob_t*)blob;
   const u8 *const view        = cache_view(cached->cache, offset, size);
   if (!view)
      return disc_blob_read(cached->blob, offset, size, out);
   memcpy(out, view, (size_t)size);
   return true;
}

static const u8 *cached_view(const disc_blob_t *blob, u64 offset, u64 size)
{
   const cached_blob_t *const cached = (const cached_blob_t*)blob;
   const u8 *const view              = cache_view(cached->cache, offset, size);
   return view ? view : disc_blob_view(cached->blob, offset, size);
}

static void cached_prefetch(const disc_blob_t *blob, u64 offset, u64 size)
{
   const cached_blob_t *const cached = (const cached_blob_t*)blob;
   if (!cache_view(cached->cache, offset, size))
      disc_blob_prefetch(cached->blob, offset, size);
}

/* What the cache does not have yet is read decrypted where the image is that */
static bool cached_has_decrypted(const disc_blob_t *blob, u64 data_offset, u64 offset, u64 size)
{
   const cached_blob_t *const cached = (const cached_blob_t*)blob;
   const disc_blob_t *const own      = cached->blob;
   const u64 first                   = offset / DISC_WII_BLOCK_DATA_SIZE;
   const u64 end                     = (offset + size - 1) / DISC_WII_BLOCK_DATA_SIZE + 1;
   return size && own->ops->has_decrypted &&
          own->ops->has_decrypted(own, data_offset, offset, size) &&
          !cache_view(cached->cache, data_offset + first * WII_BLOCK_SIZE,
                (end - first) * WII_BLOCK_SIZE);
}

static bool cached_read_decrypted(
      disc_blob_t *blob, u64 data_offset, u64 offset, u64 size, u8 *out)
{
   disc_blob_t *const own = ((cached_blob_t*)blob)->blob;
   return own->ops->read_decrypted(own, data_offset, offset, size, out);
}

static disc_blob_t *cached_copy(const disc_blob_t *blob);

static const disc_blob_ops_t s_cached_ops = {cached_close, cached_copy, cached_read, cached_view,
      cached_prefetch, cached_has_decrypted, cached_read_decrypted};

/* Takes both */
static disc_blob_t *cached_new(disc_cache_t *cache, disc_blob_t *blob)
{
   cached_blob_t *const cached = (cached_blob_t*)calloc(1, sizeof(*cached));
   if (!cached)
   {
      cache_release(cache);
      return blob;
   }
   cached->base            = *blob;
   cached->base.ops        = &s_cached_ops;
   cached->base.is_cached  = true;
   cached->base.block_size = 0;
   cached->cache           = cache;
   cached->blob            = blob;
   return &cached->base;
}

static disc_blob_t *cached_copy(const disc_blob_t *blob)
{
   const cached_blob_t *const cached = (const cached_blob_t*)blob;
   disc_blob_t *const own            = disc_blob_copy(cached->blob);
   if (!own)
      return NULL;
   retro_atomic_fetch_add_int(&cached->cache->refs, 1);
   return cached_new(cached->cache, own);
}

disc_blob_t *disc_blob_cached(disc_blob_t *blob, bool scrub)
{
   disc_cache_t *cache;
   if (!blob || blob->is_cached || !(cache = cache_new(blob, scrub)))
      return blob;
   return cached_new(cache, blob);
}
