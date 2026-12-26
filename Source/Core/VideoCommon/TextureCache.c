/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/Present.h"
#include "VideoCommon/ShaderCache.h"
#include "VideoCommon/TextureCache.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/Align.h"
#include "Common/BitUtils.h"
#include "Common/FileUtil.h"
#include "Common/Hash.h"
#include "Common/HookableEvent.h"
#include "Common/Logging/LogC.h"
#include "Common/MemoryUtil.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Core/Config/GraphicsSettings.h"
#include "Core/FifoPlayer/FifoPlayer.h"
#include "Core/HW/MemmapC.h"
#include "Core/SystemC.h"
#include "VideoBackends/Software/TextureEncoder.h"
#include "VideoCommon/CustomTexture.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/HiresTextures.h"
#include "VideoCommon/PixelShaderManager.h"
#include "VideoCommon/TMEM.h"
#include "VideoCommon/TextureConversionShader.h"
#include "VideoCommon/TextureConverterShaderGen.h"
#include "VideoCommon/TextureDecoder.h"
#include "VideoCommon/TextureDumper.h"
#include "VideoCommon/TextureFormats.h"
#include "VideoCommon/TextureIndex.h"
#include "VideoCommon/Upscaler.h"
#include "VideoCommon/VertexManager.h"
#include "VideoCommon/VideoBackendKind.h"
#include "VideoCommon/VideoC.h"
#include "VideoCommon/VideoEvents.h"

#define EFB_WIDTH GFX_NATIVE_EFB_WIDTH
#define EFB_HEIGHT GFX_NATIVE_EFB_HEIGHT

#define NUM_STAGES 8

/* Frames a texture goes unused before it goes. Sonic the Fighters (inside Sonic Gems Collection)
 * loops a 64 frames animation */
#define TEXTURE_KILL_THRESHOLD 64
#define TEXTURE_POOL_KILL_THRESHOLD 3
/* Textures unused past the threshold stay pooled while the pool holds less than this, the oldest
 * dropped first: a config that comes back reuses one, where it would make a new one */
#define TEXTURE_POOL_BUDGET (64u * 1024u * 1024u)
/* An entry's or pooled texture's frame while the one it was used in goes on */
#define FRAME_CURRENT 0
/* Frames without a save before the textures one reads the GPU's through are freed */
#define READBACK_IDLE_FRAMES 60

/* What there is room for from the start: what the heaviest games keep */
#define ENTRY_CHUNK 64
#define ENTRY_CHUNKS_START 8
#define INDEX_CHUNKS_START 4
#define TEXTURE_POOL_START 512
#define DECODE_BUFFER_START (2048 * 2048 * 4)

/* Entries come from chunks kept for the core's life; the free ones are in a list through
 * themselves (save_next) */
struct entry_chunk
{
   struct entry_chunk *next;
   struct tcache_entry entries[ENTRY_CHUNK];
};

/* A texture kept for reuse, found by its config, which is packed into id to compare first */
struct pooled_texture
{
   u64 id;
   struct gfx_texture_config config;
   struct gfx_texture *texture;
   struct gfx_framebuffer *framebuffer;
   size_t bytes; /* what the texture holds, roughly: what the pool's budget counts */
   int frame;
};

/* The hash of memory filled with the uninitialized pattern: the same bytes for the same shape every
 * time, so hashed once a shape */
struct pattern_hash
{
   u32 bytes_per_row;
   u32 stride;
   u32 rows;
   u32 size;
   u32 samples;
   bool xfb;
   u64 hash;
};
#define NUM_PATTERN_HASHES 4

/* The settings the cache was filled under */
struct cache_settings
{
   int color_samples;
   bool format_overlay;
   bool format_overlay_center;
   bool hires_textures;
   bool cache_hires_textures;
   bool gpu_texture_decoding;
   bool disable_vram_copies;
   bool arbitrary_mipmap_detection;
   bool graphics_mods;
};

struct texture_cache
{
   bool initialized;

   /* What is in the cache is in by_address. By hash there are those that may stand in for a texture
    * at another address. One gone from both may live on with whoever holds it. */
   struct texture_index by_address;
   struct texture_index by_hash;

   /* The stages' textures, held; one may be gone from the cache */
   struct tcache_entry *bound[NUM_STAGES];

   struct entry_chunk *entry_chunks;
   struct tcache_entry *free_entries;
   u64 next_id;

   struct pooled_texture *pool;
   size_t pool_count;
   size_t pool_capacity;
   size_t pool_bytes;

   /* what the CPU decodes textures into, where the backend lends nothing to decode into */
   u8 *decode_buffer;
   size_t decode_buffer_size;

   struct cache_settings settings;

   struct tcache_entry *xfb_copy;

   /* EFB copies waiting for their writes to RAM, held, in the order they were made in: those over
    * each other are written in it. One may be gone from the cache. */
   struct tcache_entry **pending;
   size_t num_pending;
   size_t pending_capacity;

   /* the copies stitch_xfb draws, kept for the next call */
   struct tcache_entry **stitched;
   size_t stitched_capacity;

   /* What copies to RAM are encoded into, and what they are read back through, pooled */
   struct gfx_texture *encoding_texture;
   struct gfx_framebuffer *encoding_framebuffer;
   struct gfx_staging_texture **staging;
   size_t num_staging;
   size_t staging_capacity;

   /* what the GPU decodes textures into */
   struct gfx_texture *decoding_texture;

   /* What a save reads textures back through, one for each format: saves that follow each other
    * make no new one */
   struct gfx_staging_texture *readback[GFX_TEXFMT_UNDEFINED];
   u32 readback_idle_frames;
   u32 save_stamp;

   struct pattern_hash pattern_hashes[NUM_PATTERN_HASHES];
   u32 num_pattern_hashes;
   u32 next_pattern_hash;

   int num_dumped_xfbs;
   int num_dumped_efb_copies;

   event_hook_t frame_event;
};

static struct texture_cache s_cache;

/* The nodes from first up to last, which is not one of them */
struct node_range
{
   struct texture_index_node *first;
   struct texture_index_node *last;
};

static void cache_alert(const char *message)
{
   common_msg_alert(
         false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__, "%s", message);
}

/* Room for one more behind count pointers; false out of memory */
static bool grow_list(void ***list, size_t count, size_t *capacity, size_t first_capacity)
{
   if (count == *capacity)
   {
      const size_t grown = *capacity ? *capacity * 2 : first_capacity;
      void **moved = (void **)realloc(*list, grown * sizeof(*moved));
      if (!moved)
         return false;
      *list = moved;
      *capacity = grown;
   }
   return true;
}

/* ---- the texture pool */

/* The bytes a texture holds, every level, layer and sample */
static size_t config_bytes(const struct gfx_texture_config *config)
{
   const u32 block = gfx_format_block_size(config->format);
   size_t blocks = 0;
   u32 level;
   for (level = 0; level < config->levels; level++)
   {
      const u32 width = MAX(config->width >> level, 1u);
      const u32 height = MAX(config->height >> level, 1u);
      blocks += (size_t)((width + block - 1) / block) * ((height + block - 1) / block);
   }
   return blocks * gfx_format_texel_size(config->format) * config->layers
         * MAX(config->samples, 1u);
}

static u64 config_id(const struct gfx_texture_config *config)
{
   return (u64)config->flags << 58 | (u64)config->format << 50 | (u64)config->layers << 48
         | (u64)config->levels << 32 | (u64)config->height << 16 | (u64)config->width;
}

/* Takes both */
static void pool_texture(struct gfx_texture *texture, struct gfx_framebuffer *framebuffer)
{
   struct pooled_texture *pooled;

   if (s_cache.pool_count == s_cache.pool_capacity)
   {
      const size_t capacity = MAX(s_cache.pool_capacity * 2, (size_t)TEXTURE_POOL_START);
      pooled = (struct pooled_texture *)realloc(s_cache.pool, capacity * sizeof(*pooled));
      if (!pooled)
      {
         gfx_framebuffer_delete(framebuffer);
         gfx_texture_delete(texture);
         return;
      }
      s_cache.pool = pooled;
      s_cache.pool_capacity = capacity;
   }
   pooled = &s_cache.pool[s_cache.pool_count++];
   pooled->config = texture->config;
   pooled->id = config_id(&pooled->config);
   pooled->bytes = config_bytes(&pooled->config);
   pooled->frame = FRAME_CURRENT;
   pooled->framebuffer = framebuffer;
   pooled->texture = texture;
   s_cache.pool_bytes += pooled->bytes;
}

/* The last one takes its place */
static void forget_pooled(size_t place)
{
   s_cache.pool_bytes -= s_cache.pool[place].bytes;
   s_cache.pool[place] = s_cache.pool[--s_cache.pool_count];
}

static void delete_pooled(size_t place)
{
   /* the framebuffer before the texture it draws into */
   gfx_framebuffer_delete(s_cache.pool[place].framebuffer);
   gfx_texture_delete(s_cache.pool[place].texture);
   forget_pooled(place);
}

/* A pooled texture, or a new one, with its framebuffer where it is a render target, both the
 * caller's; NULL where the backend makes none */
static struct gfx_texture *allocate_texture(
      const struct gfx_texture_config *config, struct gfx_framebuffer **framebuffer)
{
   const u64 id = config_id(config);
   const bool is_target = (config->flags & GFX_TEXFLAG_RENDER_TARGET) != 0;
   struct gfx_texture *texture;
   size_t i;

   *framebuffer = NULL;
   for (i = 0; i < s_cache.pool_count; i++)
   {
      /* Not one that was used in the frame that goes on: with other data in it, a driver may have
       * to keep two copies of it anyway. Render targets are fine, as they are drawn in a pass of
       * their own. The others are usually static, so this should not matter much. */
      const struct pooled_texture *pooled = &s_cache.pool[i];
      if (pooled->id == id && (is_target || pooled->frame != FRAME_CURRENT)
            && gfx_texture_config_equal(&pooled->config, config))
      {
         texture = pooled->texture;
         *framebuffer = pooled->framebuffer;
         forget_pooled(i);
         return texture;
      }
   }

   texture = gfx_create_texture(config, NULL);
   if (texture && is_target)
   {
      *framebuffer = gfx_create_framebuffer(texture, NULL);
      if (!*framebuffer)
      {
         gfx_texture_delete(texture);
         texture = NULL;
      }
   }
   if (!texture)
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Failed to allocate a %ux%ux%u texture", config->width, config->height, config->layers);
   return texture;
}

/* ---- the entries */

static bool grow_entries(void)
{
   struct entry_chunk *chunk = (struct entry_chunk *)malloc(sizeof(*chunk));
   u32 i;
   if (!chunk)
      return false;
   chunk->next = s_cache.entry_chunks;
   s_cache.entry_chunks = chunk;
   for (i = 0; i < ENTRY_CHUNK; i++)
   {
      chunk->entries[i].save_next = s_cache.free_entries;
      s_cache.free_entries = &chunk->entries[i];
   }
   return true;
}

static void reset_entry(struct tcache_entry *entry)
{
   memset(entry, 0, offsetof(struct tcache_entry, name) + 1);
   entry->references = entry->inline_references;
   entry->references_capacity = TCACHE_INLINE_REFERENCES;
   entry->may_have_overlapping_textures = true;
   entry->lend_slot = -1;
}

/* Takes the texture and framebuffer, which may be NULL. Nobody holds it yet. */
static struct tcache_entry *new_entry(
      struct gfx_texture *texture, struct gfx_framebuffer *framebuffer)
{
   struct tcache_entry *entry;

   if (!s_cache.free_entries && !grow_entries())
   {
      gfx_framebuffer_delete(framebuffer);
      gfx_texture_delete(texture);
      return NULL;
   }
   entry = s_cache.free_entries;
   s_cache.free_entries = entry->save_next;
   reset_entry(entry);
   entry->texture = texture;
   entry->framebuffer = framebuffer;
   return entry;
}

static struct tcache_entry *allocate_entry(const struct gfx_texture_config *config)
{
   struct gfx_framebuffer *framebuffer;
   struct gfx_texture *texture = allocate_texture(config, &framebuffer);
   struct tcache_entry *entry = texture ? new_entry(texture, framebuffer) : NULL;
   if (entry)
      entry->id = s_cache.next_id++;
   return entry;
}

static bool has_reference(const struct tcache_entry *entry, const struct tcache_entry *other)
{
   u32 i;
   for (i = 0; i < entry->num_references; i++)
   {
      if (entry->references[i] == other)
         return true;
   }
   return false;
}

static void add_reference(struct tcache_entry *entry, struct tcache_entry *other)
{
   if (has_reference(entry, other))
      return;
   if (entry->num_references == entry->references_capacity)
   {
      const u32 capacity = entry->references_capacity * 2;
      const bool is_inline = entry->references == entry->inline_references;
      struct tcache_entry **grown = (struct tcache_entry **)realloc(
            is_inline ? NULL : entry->references, capacity * sizeof(*grown));
      if (!grown)
         return;
      if (is_inline)
         memcpy(grown, entry->inline_references, sizeof(entry->inline_references));
      entry->references = grown;
      entry->references_capacity = capacity;
   }
   entry->references[entry->num_references++] = other;
}

static void remove_reference(struct tcache_entry *entry, const struct tcache_entry *other)
{
   u32 i;
   for (i = 0; i < entry->num_references; i++)
   {
      if (entry->references[i] == other)
      {
         entry->references[i] = entry->references[--entry->num_references];
         return;
      }
   }
}

/* Two-way, so that either can go first */
static void link_entries(struct tcache_entry *a, struct tcache_entry *b)
{
   add_reference(a, b);
   add_reference(b, a);
}

/* Nobody holds it any more */
static void free_entry(struct tcache_entry *entry)
{
   u32 i;
   for (i = 0; i < entry->num_references; i++)
      remove_reference(entry->references[i], entry);
   if (entry->references != entry->inline_references)
      free(entry->references);
   if (entry->texture)
      pool_texture(entry->texture, entry->framebuffer);
   gfx_staging_delete(entry->pending_copy);
   entry->save_next = s_cache.free_entries;
   s_cache.free_entries = entry;
}

static INLINE void release_entry(struct tcache_entry *entry)
{
   if (--entry->refs == 0)
      free_entry(entry);
}

void tcache_entry_set(struct tcache_entry **holder, struct tcache_entry *entry)
{
   struct tcache_entry *held = *holder;
   if (entry)
      entry->refs++;
   *holder = entry;
   if (held)
      release_entry(held);
}

/* Puts a new entry in the cache, which holds it from then on; false out of memory, and one nobody
 * held is gone */
static bool insert_entry(struct tcache_entry *entry, u32 address)
{
   if (texture_index_insert(&s_cache.by_address, address, entry))
      return true;
   if (!entry->refs)
      free_entry(entry);
   return false;
}

/* What it is of in memory, as the console sees it, its rows next to each other */
static void set_shape(struct tcache_entry *entry, u32 address, u32 size, TextureFormat format,
      TLUTFormat tlut_format, u32 width, u32 height, u32 levels)
{
   entry->addr = address;
   entry->size_in_bytes = size;
   entry->format = format;
   entry->tlut_format = tlut_format;
   entry->native_width = width;
   entry->native_height = height;
   entry->native_levels = levels;
   entry->memory_stride = width;
}

static INLINE void set_hashes(struct tcache_entry *entry, u64 base_hash, u64 hash)
{
   entry->base_hash = base_hash;
   entry->hash = hash;
   entry->hash_from_state = false;
}

static INLINE u32 blocks_wide(const struct tcache_entry *entry)
{
   const u32 block = texture_format_block_width(entry->format);
   return (entry->native_width + block - 1) / block;
}

static INLINE u32 blocks_high(const struct tcache_entry *entry)
{
   const u32 block = texture_format_block_height(entry->format);
   return (entry->native_height + block - 1) / block;
}

/* RGBA8 takes two cache lines a block, all others one */
static INLINE u32 bytes_per_row(const struct tcache_entry *entry)
{
   return blocks_wide(entry) * (entry->format == TEXTURE_FORMAT_RGBA8 ? 64 : 32);
}

/* A copy's memory, its rows of blocks stride apart */
static void set_copy_stride(struct tcache_entry *entry, u32 stride)
{
   if (stride < bytes_per_row(entry))
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "The memory stride of a copy is too small");
   entry->memory_stride = stride;
   entry->size_in_bytes = stride * blocks_high(entry);
}

/* A palette counts only where the format has one */
static INLINE bool has_format(
      const struct tcache_entry *entry, TextureFormat format, TLUTFormat tlut_format)
{
   return entry->format == format
         && (!texture_format_is_indexed(format) || entry->tlut_format == tlut_format);
}

static INLINE bool overlaps(const struct tcache_entry *entry, u32 address, u32 size)
{
   return entry->addr + entry->size_in_bytes > address && entry->addr < address + size;
}

static INLINE bool is_scaled(const struct tcache_entry *entry)
{
   return entry->native_width != entry->texture->config.width
         || entry->native_height != entry->texture->config.height;
}

/* ---- hashes */

static INLINE u32 hash_samples(const struct tcache_entry *entry)
{
   return entry->force_safe_hashing ? 0 : g_ActiveConfig.iSafeTextureCache_ColorSamples;
}

/* FIXME: textures from tmem won't get the correct hash. */
static u64 hash_memory(
      const struct tcache_entry *entry, uint64_t (*hash64)(const uint8_t *, uint32_t, uint32_t))
{
   const u32 row = bytes_per_row(entry);
   const u32 samples = hash_samples(entry);
   const u8 *data = mem_get_pointer_for_range(
         core_system_memory(core_system_instance()), entry->addr, entry->size_in_bytes);
   u32 rows;
   u32 row_samples;
   u64 hash;

   if (entry->memory_stride == row)
      return hash64(data, entry->size_in_bytes, samples);

   /* At least 4 samples a row, not to hash in a bad pattern, like just the left side of a copy. The
    * prime number mixes the hash up a bit: identical blocks would cancel each other out. */
   rows = blocks_high(entry);
   row_samples = samples ? MAX(samples / rows, 4u) : 0;
   for (hash = entry->size_in_bytes; rows; rows--)
   {
      hash = (hash * 397) ^ hash64(data, row, row_samples);
      data += entry->memory_stride;
   }
   return hash;
}

static INLINE u64 current_hash(const struct tcache_entry *entry)
{
   return hash_memory(entry, common_hash64);
}

/* A state saved before whole buffers were hashed with encoding_crc32 holds the old hash of a copy,
 * whose picture is only on the host and would be lost to a mismatch: the first check after loading
 * also takes the old hash of the memory, and keeps the new one from then on. */
static bool take_state_hash(struct tcache_entry *entry, u64 *hash, u64 now)
{
   if (!entry->hash_from_state)
      return false;
   entry->hash_from_state = false;
   if (hash_memory(entry, common_hash64_v1) != *hash)
      return false;
   if (entry->base_hash == entry->hash)
      entry->base_hash = entry->hash = now;
   else
      *hash = now;
   return true;
}

/* Whether the memory still has a hash of the entry's */
static INLINE bool has_hash(struct tcache_entry *entry, u64 *hash)
{
   const u64 now = current_hash(entry);
   return now == *hash || take_state_hash(entry, hash, now);
}

static INLINE bool memory_unchanged(struct tcache_entry *entry)
{
   return has_hash(entry, &entry->hash);
}

/* ---- the cache as a whole */

/* All that may overlap the range, and some that do not: entries are found by where they start only,
 * so these are the ones that start from the most a texture is, 1024x1024 texels of 32 bits, below
 * it on. */
static struct node_range find_overlapping(u32 address, u32 size)
{
   const u32 most = 1024 * 1024 * 4;
   struct node_range range;
   range.first = texture_index_lower_bound(
         &s_cache.by_address, address > most ? address - most : 0);
   range.last = texture_index_upper_bound(&s_cache.by_address, (u32)(address + size));
   return range;
}

static void release_staging(struct gfx_staging_texture *staging)
{
   if (!grow_list((void ***)&s_cache.staging, s_cache.num_staging, &s_cache.staging_capacity, 16))
   {
      gfx_staging_delete(staging);
      return;
   }
   s_cache.staging[s_cache.num_staging++] = staging;
}

/* It loads no texture by its hash any more */
static void drop_hash_node(struct tcache_entry *entry)
{
   struct texture_index_node *node = entry->hash_node;
   if (node)
   {
      entry->hash_node = NULL;
      texture_index_erase(&s_cache.by_hash, node);
   }
}

/* Takes the node's entry out of the cache; the node behind it.
 *
 * A copy that waits for its write to RAM is not written here. Say a game draws a bloom: it copies
 * the EFB to a texture, draws that to the EFB, copies that, and so on. The second copy drops the
 * first; written then, there would be nothing left of batching them. Instead it goes on waiting,
 * out of the cache, and the copies overwrite each other when they are all written, with the same
 * end result.
 *
 * discard_pending_copy: a new copy writes over all of it, so it need not be written at all. In
 * Xenoblade's sunset scene, of 35 copies a frame 25 are to the same address. */
static struct texture_index_node *drop_entry(
      struct texture_index_node *node, bool discard_pending_copy)
{
   struct tcache_entry *entry = node->entry;

   drop_hash_node(entry);
   if (entry->pending_copy)
   {
      if (discard_pending_copy)
      {
         size_t i;
         release_staging(entry->pending_copy);
         entry->pending_copy = NULL;
         for (i = 0; i < s_cache.num_pending && s_cache.pending[i] != entry; i++)
         {
         }
         if (i < s_cache.num_pending)
         {
            /* the others keep their order */
            s_cache.num_pending--;
            memmove(&s_cache.pending[i], &s_cache.pending[i + 1],
                  (s_cache.num_pending - i) * sizeof(*s_cache.pending));
            release_entry(entry);
         }
      }
      else if (!entry->locks && entry->refs <= 2)
      {
         /* The data is in what it is read back through already: the texture can go now, unless
          * more than the cache and the pending copies hold it. A stage it is bound to can draw with
          * it again. */
         pool_texture(entry->texture, entry->framebuffer);
         entry->texture = NULL;
         entry->framebuffer = NULL;
      }
   }
   entry->invalidated = true;
   return texture_index_erase(&s_cache.by_address, node);
}

static void write_copy_to_ram(
      struct gfx_staging_texture *staging, u8 *data, u32 words, u32 rows, u32 stride)
{
   const struct gfx_rect rect = gfx_rect_make(0, 0, (int)words, (int)rows);
   gfx_staging_read_texels(staging, &rect, data, stride);
   release_staging(staging);
}

static void flush_efb_copy(struct tcache_entry *entry)
{
   const u32 size = entry->pending_height * entry->memory_stride;
   u8 *data = mem_get_pointer_for_range(
         core_system_memory(core_system_instance()), entry->addr, size);
   struct gfx_staging_texture *staging = entry->pending_copy;
   struct node_range range;
   u64 hash;

   entry->pending_copy = NULL;
   write_copy_to_ram(
         staging, data, entry->pending_width, entry->pending_height, entry->memory_stride);
   /* one no longer in the cache needed only that */
   if (entry->invalidated)
      return;

   /* Nothing has written to the memory yet that would be missed */
   hash = current_hash(entry);
   set_hashes(entry, hash, hash);

   /* XFB copies over this one have another hash now as well (texture_cache_copy_efb) */
   if (!entry->is_xfb_copy)
      return;
   range = find_overlapping(entry->addr, size);
   for (; range.first != range.last; range.first = texture_index_next(range.first))
   {
      const struct tcache_entry *other = range.first->entry;
      if (other->may_have_overlapping_textures && other->is_xfb_copy
            && overlaps(other, entry->addr, size))
      {
         hash = current_hash(other);
         set_hashes(entry, hash, hash);
      }
   }
}

/* Lets go of them, from the last one */
static void clear_pending_copies(void)
{
   while (s_cache.num_pending)
      release_entry(s_cache.pending[--s_cache.num_pending]);
}

void texture_cache_flush_efb_copies(void)
{
   size_t i;
   for (i = 0; i < s_cache.num_pending; i++)
      flush_efb_copy(s_cache.pending[i]);
   clear_pending_copies();
}

void texture_cache_flush_stale_binds(void)
{
   u32 i;
   for (i = 0; i < NUM_STAGES; i++)
   {
      if (s_cache.bound[i] && !tmem_is_cached(i))
         tcache_entry_set(&s_cache.bound[i], NULL);
   }
}

static void drop_everything(void)
{
   u32 i;

   texture_cache_flush_efb_copies();
   tmem_invalidate();
   for (i = 0; i < NUM_STAGES; i++)
      tcache_entry_set(&s_cache.bound[i], NULL);
   texture_index_clear(&s_cache.by_hash);
   texture_index_clear(&s_cache.by_address);
   while (s_cache.pool_count)
      delete_pooled(s_cache.pool_count - 1);
}

static void clean_up(int frame)
{
   struct texture_index_node *node = texture_index_first(&s_cache.by_address);
   size_t i;

   while (node)
   {
      struct tcache_entry *entry = node->entry;
      if (entry->frame == FRAME_CURRENT)
         entry->frame = frame;
      /* A copy cannot be made again: it goes only when its memory changed, so that nothing would
       * use it any more. That is looked at but once every so many frames. */
      else if (frame > TEXTURE_KILL_THRESHOLD + entry->frame
            && (!tcache_entry_is_copy(entry)
                  || ((frame - entry->frame) % TEXTURE_KILL_THRESHOLD == 1
                        && !memory_unchanged(entry))))
      {
         node = drop_entry(node, false);
         continue;
      }
      node = texture_index_next(node);
   }

   for (i = 0; i < s_cache.pool_count; i++)
   {
      if (s_cache.pool[i].frame == FRAME_CURRENT)
         s_cache.pool[i].frame = frame;
   }
   /* over the budget, the oldest past the threshold go until it holds */
   while (s_cache.pool_bytes > TEXTURE_POOL_BUDGET)
   {
      size_t oldest = s_cache.pool_count;
      for (i = 0; i < s_cache.pool_count; i++)
      {
         if (frame > TEXTURE_POOL_KILL_THRESHOLD + s_cache.pool[i].frame
               && (oldest == s_cache.pool_count
                     || s_cache.pool[i].frame < s_cache.pool[oldest].frame))
            oldest = i;
      }
      if (oldest == s_cache.pool_count)
         break;
      delete_pooled(oldest);
   }
}

static void free_readback(void)
{
   u32 i;
   for (i = 0; i < ARRAY_SIZE(s_cache.readback); i++)
   {
      gfx_staging_delete(s_cache.readback[i]);
      s_cache.readback[i] = NULL;
   }
}

static void on_frame_end(void *user, void *arg)
{
   (void)user;
   (void)arg;

   /* A game that does not wait for the vertical blank would end up with a huge list of them */
   texture_cache_flush_efb_copies();
   clean_up(presenter_frame_count());

   /* they can be GPU memory the CPU sees */
   if (s_cache.readback_idle_frames < READBACK_IDLE_FRAMES
         && ++s_cache.readback_idle_frames == READBACK_IDLE_FRAMES)
      free_readback();
}

static void take_settings(const video_config_t *config)
{
   struct cache_settings *settings = &s_cache.settings;
   settings->color_samples = config->iSafeTextureCache_ColorSamples;
   settings->format_overlay = config->bTexFmtOverlayEnable;
   settings->format_overlay_center = config->bTexFmtOverlayCenter;
   settings->hires_textures = config->bHiresTextures;
   settings->cache_hires_textures = config->bCacheHiresTextures;
   settings->gpu_texture_decoding = config->bEnableGPUTextureDecoding;
   settings->disable_vram_copies = config->bDisableCopyToVRAM;
   settings->arbitrary_mipmap_detection = config->bArbitraryMipmapDetection;
   settings->graphics_mods = config->bGraphicMods;
}

void texture_cache_on_config_changed(const video_config_t *config)
{
   const struct cache_settings old = s_cache.settings;

   take_settings(config);
   if (config->bHiresTextures != old.hires_textures
         || config->bCacheHiresTextures != old.cache_hires_textures)
      hires_textures_update();

   /* TODO: dropping everything is more than some of these take */
   if (config->iSafeTextureCache_ColorSamples != old.color_samples
         || config->bTexFmtOverlayEnable != old.format_overlay
         || config->bTexFmtOverlayCenter != old.format_overlay_center
         || config->bHiresTextures != old.hires_textures
         || config->bEnableGPUTextureDecoding != old.gpu_texture_decoding
         || config->bDisableCopyToVRAM != old.disable_vram_copies
         || config->bArbitraryMipmapDetection != old.arbitrary_mipmap_detection
         || config->bGraphicMods != old.graphics_mods)
   {
      drop_everything();
      texture_decoder_set_overlay(config->bTexFmtOverlayEnable, config->bTexFmtOverlayCenter);
   }
}

/* The CPU's buffer, of size bytes at least; NULL out of memory */
static u8 *get_decode_buffer(size_t size)
{
   if (size > s_cache.decode_buffer_size)
   {
      common_free_aligned_memory(s_cache.decode_buffer);
      s_cache.decode_buffer = (u8 *)common_allocate_aligned_memory(size, 16);
      s_cache.decode_buffer_size = s_cache.decode_buffer ? size : 0;
   }
   return s_cache.decode_buffer;
}

static bool make_utility_textures(void)
{
   struct gfx_texture_config config = gfx_texture_config_make(EFB_WIDTH * 4, 1024, 1, 1, 1,
         GFX_TEXFMT_BGRA8, GFX_TEXFLAG_RENDER_TARGET, GFX_TEXTYPE_2D_ARRAY);

   s_cache.encoding_texture = gfx_create_texture(&config, "EFB encoding texture");
   if (s_cache.encoding_texture)
      s_cache.encoding_framebuffer = gfx_create_framebuffer(s_cache.encoding_texture, NULL);
   if (!s_cache.encoding_framebuffer)
      return false;

   if (!g_backend_info.bSupportsGPUTextureDecoding)
      return true;
   config = gfx_texture_config_make(
         1024, 1024, 1, 1, 1, GFX_TEXFMT_RGBA8, GFX_TEXFLAG_COMPUTE_IMAGE, GFX_TEXTYPE_2D_ARRAY);
   s_cache.decoding_texture = gfx_create_texture(&config, "GPU texture decoding texture");
   return s_cache.decoding_texture != NULL;
}

bool texture_cache_init(void)
{
   u32 i;

   memset(&s_cache, 0, sizeof(s_cache));
   s_cache.initialized = true;
   s_cache.readback_idle_frames = READBACK_IDLE_FRAMES;
   event_hook_register(
         &s_cache.frame_event, &video_events_get()->after_frame_event, on_frame_end, NULL);
   take_settings(&g_ActiveConfig);

   /* what play needs, made now; where there is no memory for it, it is looked for again then */
   get_decode_buffer(DECODE_BUFFER_START);
   s_cache.pool = (struct pooled_texture *)malloc(TEXTURE_POOL_START * sizeof(*s_cache.pool));
   if (s_cache.pool)
      s_cache.pool_capacity = TEXTURE_POOL_START;
   for (i = 0; i < ENTRY_CHUNKS_START; i++)
      grow_entries();
   for (i = 0; i < INDEX_CHUNKS_START; i++)
   {
      texture_index_grow(&s_cache.by_hash);
      texture_index_grow(&s_cache.by_address);
   }

   texture_decoder_set_overlay(
         g_ActiveConfig.bTexFmtOverlayEnable, g_ActiveConfig.bTexFmtOverlayCenter);
   tmem_invalidate();

   if (make_utility_textures())
      return true;
   cache_alert("Failed to create utility textures.");
   return false;
}

void texture_cache_shutdown(void)
{
   if (!s_cache.initialized)
      return;
   /* not written: there is nothing left that reads them */
   clear_pending_copies();
   drop_everything();
}

void texture_cache_free(void)
{
   if (!s_cache.initialized)
      return;
   event_hook_remove(&s_cache.frame_event);
   clear_pending_copies();
   texture_index_free(&s_cache.by_hash);
   texture_index_free(&s_cache.by_address);
   while (s_cache.pool_count)
      delete_pooled(s_cache.pool_count - 1);
   free(s_cache.pool);
   free(s_cache.stitched);
   free(s_cache.pending);
   common_free_aligned_memory(s_cache.decode_buffer);
   free_readback();
   while (s_cache.num_staging)
      gfx_staging_delete(s_cache.staging[--s_cache.num_staging]);
   free(s_cache.staging);
   gfx_texture_delete(s_cache.decoding_texture);
   gfx_framebuffer_delete(s_cache.encoding_framebuffer);
   gfx_texture_delete(s_cache.encoding_texture);
   while (s_cache.entry_chunks)
   {
      struct entry_chunk *next = s_cache.entry_chunks->next;
      free(s_cache.entry_chunks);
      s_cache.entry_chunks = next;
   }
   texture_dumper_free();
   memset(&s_cache, 0, sizeof(s_cache));
}

/* ---- drawing entries from others */

static void draw_entry(const struct tcache_entry *entry, const struct gfx_pipeline *pipeline,
      u32 texture_unit, struct gfx_texture *from)
{
   gfx_begin_utility_drawing();
   gfx_set_and_discard_framebuffer(entry->framebuffer);
   gfx_set_viewport_and_scissor(gfx_texture_config_rect(&entry->texture->config, 0));
   gfx_set_pipeline(pipeline);
   gfx_set_texture(texture_unit, from);
   gfx_set_sampler_state(1, sampler_state_point());
   gfx_draw(0, 3);
   gfx_end_utility_drawing();
   gfx_texture_finished_rendering(entry->texture);
}

/* A new entry in the cache for what a copy holds, to be drawn to, of its memory and hashes; NULL
 * where there is none to be had */
static struct tcache_entry *allocate_converted(
      const struct tcache_entry *copy, TextureFormat format)
{
   struct gfx_texture_config config = copy->texture->config;
   struct tcache_entry *entry;

   config.levels = 1;
   config.flags |= GFX_TEXFLAG_RENDER_TARGET;
   entry = allocate_entry(&config);
   if (!entry)
      return NULL;
   set_shape(entry, copy->addr, copy->size_in_bytes, format, copy->tlut_format, copy->native_width,
         copy->native_height, 1);
   set_hashes(entry, copy->base_hash, copy->hash);
   entry->may_have_overlapping_textures = copy->may_have_overlapping_textures;
   return insert_entry(entry, entry->addr) ? entry : NULL;
}

/* A copy looked up in a palette */
static struct tcache_entry *convert_palette(
      const struct tcache_entry *copy, const u8 *palette, TLUTFormat tlut_format)
{
   struct
   {
      float multiplier;
      u32 texel_buffer_offset;
      u32 pad[2];
   } uniforms;
   const bool is_i4 = copy->format == TEXTURE_FORMAT_I4;
   const u32 palette_size = is_i4 ? 32 : 512;
   const struct gfx_pipeline *pipeline;
   struct tcache_entry *entry = allocate_converted(copy, copy->format);

   if (!entry)
      return NULL;
   memset(&uniforms, 0, sizeof(uniforms));
   uniforms.multiplier = is_i4 ? 15.0f : 255.0f;
   if (!vertex_manager_upload_texel_buffer(
             palette, palette_size, TEXEL_BUFFER_FORMAT_R16_UINT, &uniforms.texel_buffer_offset))
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Texel buffer upload of %u bytes failed", palette_size);

   pipeline = shader_cache_palette_conversion_pipeline(tlut_format);
   if (!pipeline)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Failed to get conversion pipeline for format %u", (unsigned)tlut_format);
      return entry;
   }
   vertex_manager_upload_utility_uniforms(&uniforms, sizeof(uniforms));
   draw_entry(entry, pipeline, 1, copy->texture);
   return entry;
}

/* A copy whose texels are those of another format */
static struct tcache_entry *convert_format(const struct tcache_entry *copy, TextureFormat format)
{
   const struct gfx_pipeline *pipeline;
   struct tcache_entry *entry = allocate_converted(copy, format);

   if (!entry)
      return NULL;
   entry->force_safe_hashing = copy->force_safe_hashing;
   entry->frame = copy->frame;
   entry->is_efb_copy = copy->is_efb_copy;

   pipeline = shader_cache_texture_reinterpret_pipeline(copy->format, format);
   if (pipeline)
      draw_entry(entry, pipeline, 0, copy->texture);
   else
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Failed to obtain texture reinterpreting pipeline from format %u to %u",
            (unsigned)copy->format, (unsigned)format);
   return entry;
}

/* Scales its texture to the EFB's scale */
static void scale_entry(struct tcache_entry *entry)
{
   const struct gfx_texture_config *old = &entry->texture->config;
   const u32 width = (u32)fbm_scale((int)entry->native_width);
   const u32 height = (u32)fbm_scale((int)entry->native_height);
   struct gfx_texture_config config;
   struct gfx_framebuffer *framebuffer;
   struct gfx_texture *texture;
   struct gfx_rect from;
   struct gfx_rect to;

   if (old->width == width && old->height == height)
      return;
   if (width > g_backend_info.MaxTextureSize || height > g_backend_info.MaxTextureSize)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Texture too big, width = %u, height = %u", width, height);
      return;
   }
   config = gfx_texture_config_make(width, height, 1, old->layers, 1, GFX_TEXFMT_RGBA8,
         GFX_TEXFLAG_RENDER_TARGET, GFX_TEXTYPE_2D_ARRAY);
   texture = allocate_texture(&config, &framebuffer);
   if (!texture)
      return;

   to = gfx_texture_config_rect(&config, 0);
   from = gfx_texture_config_rect(old, 0);
   gfx_scale_texture(framebuffer, &to, entry->texture, &from);
   pool_texture(entry->texture, entry->framebuffer);
   entry->texture = texture;
   entry->framebuffer = framebuffer;
}

/* The backends clamp nothing: coordinates out of a texture can reset the GPU */
static bool is_within(const struct tcache_entry *entry, const struct gfx_rect *rect)
{
   return (u32)rect->right <= entry->texture->config.width
         && (u32)rect->bottom <= entry->texture->config.height;
}

/* If one is stereo, and the other isn't, only the left eye's goes */
static void copy_layers(struct tcache_entry *to, const struct gfx_rect *to_rect,
      const struct tcache_entry *from, const struct gfx_rect *from_rect)
{
   const u32 layers = MIN(from->texture->config.layers, to->texture->config.layers);
   u32 layer;
   for (layer = 0; layer < layers; layer++)
      gfx_texture_copy_rectangle(
            to->texture, from->texture, from_rect, layer, 0, to_rect, layer, 0);
}

/* Draws the copies over a texture's memory into it, those that are not in it yet; false where it
 * cannot be drawn to */
static bool update_from_copies(
      struct tcache_entry *entry, const u8 *palette, TLUTFormat tlut_format)
{
   const bool is_paletted = texture_format_is_indexed(entry->format);
   u32 block_width;
   u32 block_height;
   u32 block_size;
   u32 blocks_x;
   struct node_range range;

   /* It is set for new textures, and for those a new copy is over */
   if (!entry->may_have_overlapping_textures)
      return true;
   entry->may_have_overlapping_textures = false;

   /* Not copies themselves, until there is a game that would gain by it: that takes more work */
   if (tcache_entry_is_copy(entry))
      return true;
   if (entry->locks)
   {
      /* TODO: it would take a copy of the entry and its texture */
      cache_alert("TextureCache: PartialTextureUpdates of locked textures is not implemented");
      return false;
   }

   block_width = texture_format_block_width(entry->format);
   block_height = texture_format_block_height(entry->format);
   block_size = block_width * block_height * texture_format_texel_nibbles(entry->format) / 2;
   blocks_x = blocks_wide(entry);

   range = find_overlapping(entry->addr, entry->size_in_bytes);
   while (range.first != range.last)
   {
      struct texture_index_node *node = range.first;
      struct tcache_entry *copy = node->entry;
      struct gfx_rect from;
      struct gfx_rect to;
      u32 src_y = 0;
      u32 dst_x;
      u32 dst_y = 0;
      u32 width;
      u32 height;
      u32 blocks;

      if (copy == entry || !tcache_entry_is_copy(copy)
            || !overlaps(copy, entry->addr, entry->size_in_bytes)
            || copy->memory_stride != blocks_x * block_size || has_reference(copy, entry))
      {
         range.first = texture_index_next(node);
         continue;
      }
      /* one whose memory changed will not be used for anything */
      if (!memory_unchanged(copy))
      {
         range.first = drop_entry(node, false);
         continue;
      }

      if (!texture_formats_are_compatible(entry->format, copy->format))
      {
         struct tcache_entry *converted;
         if (!texture_format_can_reinterpret(entry->format, copy->format))
         {
            range.first = texture_index_next(node);
            continue;
         }
         converted = convert_format(copy, entry->format);
         if (converted)
         {
            tcache_entry_set(&node->entry, converted);
            copy = converted;
         }
      }
      if (is_paletted)
      {
         struct tcache_entry *converted = convert_palette(copy, palette, tlut_format);
         if (!converted)
         {
            range.first = texture_index_next(node);
            continue;
         }
         /* so that it is not drawn into it again; and it is used, as if it was loaded itself */
         link_entries(copy, entry);
         copy->frame = FRAME_CURRENT;
         tcache_entry_set(&node->entry, converted);
         copy = converted;
      }

      /* Textures have no stride: where a copy starts before one, it is at the left of it */
      if (copy->addr >= entry->addr)
      {
         blocks = (copy->addr - entry->addr) / block_size;
         dst_x = blocks % blocks_x * block_width;
         dst_y = blocks / blocks_x * block_height;
      }
      else
      {
         u32 block_x;
         blocks = (entry->addr - copy->addr) / block_size;
         block_x = (0u - blocks) % blocks_x;
         dst_x = block_x * block_width;
         src_y = (blocks + block_x) / blocks_x * block_height;
      }
      width = MIN(copy->native_width, entry->native_width - dst_x);
      height = MIN(copy->native_height - src_y, entry->native_height - dst_y);

      /* where one of them is scaled, both are */
      if (is_scaled(entry) || is_scaled(copy))
      {
         scale_entry(entry);
         scale_entry(copy);
         src_y = fbm_scale(src_y);
         dst_x = fbm_scale(dst_x);
         dst_y = fbm_scale(dst_y);
         width = fbm_scale(width);
         height = fbm_scale(height);
      }
      from = gfx_rect_make(0, src_y, width, src_y + height);
      to = gfx_rect_make(dst_x, dst_y, dst_x + width, dst_y + height);
      if (!is_within(copy, &from) || !is_within(entry, &to))
      {
         range.first = texture_index_next(node);
         continue;
      }
      copy_layers(entry, &to, copy, &from);

      if (is_paletted)
      {
         /* TODO: It would be nice to convert and copy in one step, but this isn't common */
         range.first = drop_entry(node, false);
      }
      else
      {
         link_entries(copy, entry);
         copy->frame = FRAME_CURRENT;
         range.first = texture_index_next(node);
      }
   }
   return true;
}

/* ---- the stages */

SamplerState texture_cache_sampler_state(u32 stage, const struct tcache_entry *entry)
{
   const TexMode0 mode = tex_unit(&bpmem.tex, stage)->texMode0;
   SamplerState state = sampler_state_from_bp(&bpmem, stage);
   s32 lod_offset = 0;

   if (g_ActiveConfig.texture_filtering_mode == TEXTURE_FILTERING_NEAREST)
   {
      state.tm0.min_filter = FILTER_MODE_NEAR;
      state.tm0.mag_filter = FILTER_MODE_NEAR;
      state.tm0.mipmap_filter = FILTER_MODE_NEAR;
   }
   else if (g_ActiveConfig.texture_filtering_mode == TEXTURE_FILTERING_LINEAR)
   {
      state.tm0.min_filter = FILTER_MODE_LINEAR;
      state.tm0.mag_filter = FILTER_MODE_LINEAR;
      state.tm0.mipmap_filter = mode.mipmap_filter != MIP_MODE_NONE ? FILTER_MODE_LINEAR :
                                                                      FILTER_MODE_NEAR;
   }

   /* Custom textures may have a greater number of mips */
   if (entry->is_custom_tex)
      state.tm1.max_lod = 255;

   /* A texture the game reads by point both ways is usually a part of some 2D interface, whose
    * pixels an anisotropic filter would put out of place: it is as good as forcing a filter */
   if (g_ActiveConfig.iMaxAnisotropy != ANISOTROPIC_FILTERING_DEFAULT
         && !(mode.min_filter == FILTER_MODE_NEAR && mode.mag_filter == FILTER_MODE_NEAR))
      state.tm0.anisotropic_filtering = (u32)g_ActiveConfig.iMaxAnisotropy;

   if (state.tm0.anisotropic_filtering != 0)
   {
      /* https://www.opengl.org/registry/specs/EXT/texture_filter_anisotropic.txt
       * For predictable results on all hardware/drivers, only use one of:
       *    GL_LINEAR + GL_LINEAR (No Mipmaps [Bilinear])
       *    GL_LINEAR + GL_LINEAR_MIPMAP_LINEAR (w/ Mipmaps [Trilinear])
       * Letting the game set other combinations will have varying arbitrary results;
       * possibly being interpreted as equal to bilinear/trilinear, implicitly
       * disabling anisotropy, or changing the anisotropic algorithm employed. */
      state.tm0.min_filter = FILTER_MODE_LINEAR;
      state.tm0.mag_filter = FILTER_MODE_LINEAR;
      if (mode.mipmap_filter != MIP_MODE_NONE)
         state.tm0.mipmap_filter = FILTER_MODE_LINEAR;
   }

   if (mode.mipmap_filter == MIP_MODE_NONE)
      return state;
   if (entry->has_arbitrary_mips)
   {
      /* Levels with contents of their own, that make fog say, matter by the distance they start at:
       * they are pulled in by the scale, less a custom texture's own */
      const float custom_scale = entry->texture->config.width / (float)entry->native_width;
      lod_offset = (s32)(log2f(g_fbm.scale / custom_scale) * 256.0f);
      /* Anisotropic also pushes mips farther away so it cannot be used either */
      state.tm0.anisotropic_filtering = 0;
   }
   else
   {
      /* Drawn at the temporal upscaler's render size, sampled as sharp as at the size it shows: its
       * mip bias (0 when not) */
      lod_offset = (s32)(upscaler_mip_bias() * 256.0f);
   }
   lod_offset += state.tm0.lod_bias;
   state.tm0.lod_bias = MAX(MIN(lod_offset, 32767), -32768);
   return state;
}

void texture_cache_bind(u32 used_textures, const SamplerState *samplers)
{
   struct pixel_shader_manager *psm = core_system_pixel_shader_manager(core_system_instance());
   u32 left;

   for (left = used_textures & ((1u << NUM_STAGES) - 1); left; left &= left - 1)
   {
      const u32 stage = compat_ctz(left);
      const struct tcache_entry *entry = s_cache.bound[stage];
      if (!entry)
         continue;
      gfx_set_texture(stage, entry->texture);
      gfx_set_sampler_state(stage, samplers[stage]);
      psm_set_tex_dims(psm, stage, entry->native_width, entry->native_height);
      psm_set_sampler_state(psm, stage, samplers[stage].tm0.hex, samplers[stage].tm1.hex);
   }
   tmem_finalize_binds(used_textures);
}

/* ---- loading textures */

/* A texture's decoded levels, to tell whether each is the one before scaled down or a picture of
 * its own. There are 11 at most, 1024 down to 1. */
#define MOST_LEVELS 16
struct decoded_level
{
   const u8 *texels;
   u32 width;
   u32 height;
   u32 row_length;
};
struct decoded_levels
{
   struct decoded_level levels[MOST_LEVELS];
   u32 count;
};

static void add_level(
      struct decoded_levels *levels, const u8 *texels, u32 width, u32 height, u32 row_length)
{
   struct decoded_level *level;
   if (levels->count == MOST_LEVELS)
      return;
   level = &levels->levels[levels->count++];
   level->texels = texels;
   level->width = width;
   level->height = height;
   level->row_length = row_length;
}

/* A level (its shape is from's, its texels in src) scaled down by a box filter, in the next one's
 * shape. A level one texel wide or high has that one twice. */
static void downsample(
      const u8 *src, const struct decoded_level *from, u8 *dst, const struct decoded_level *to)
{
   const u32 below = from->height > 1 ? from->row_length * 4 : 0;
   const u32 right = from->width > 1 ? 4 : 0;
   u32 x, y, channel;
   for (y = 0; y < to->height; y++)
   {
      const u8 *top = src + y * 2 * from->row_length * 4;
      u8 *out = dst + y * to->row_length * 4;
      for (x = 0; x < to->width; x++, top += 8, out += 4)
      {
         const u8 *bottom = top + below;
         for (channel = 0; channel < 4; channel++)
            out[channel] = (u8)((top[channel] + top[channel + right] + bottom[channel]
                                      + bottom[channel + right] + 2)
                  / 4);
      }
   }
}

/* The mean square difference of a level's texels and others in its shape, in percent */
static float level_difference(const struct decoded_level *level, const u8 *other)
{
   u64 sum = 0;
   u32 x, y;
   for (y = 0; y < level->height; y++)
   {
      const u8 *a = level->texels + y * level->row_length * 4;
      const u8 *b = other + y * level->row_length * 4;
      /* a row of 1024 texels adds up to no more than fits */
      u32 row_sum = 0;
      for (x = 0; x < level->width * 4; x++)
      {
         const int difference = a[x] - b[x];
         row_sum += (u32)(difference * difference);
      }
      sum += row_sum;
   }
   return sqrtf((float)sum / (level->width * level->height * 4)) / 2.56f;
}

/* buffer has room for a quarter and a sixteenth of the first level */
static bool has_arbitrary_mips(const struct decoded_levels *levels, u8 *buffer)
{
   const struct decoded_level *level = levels->levels;
   const u8 *src = level->texels;
   u8 *spare;
   u8 *dst = buffer;
   float total = 0.0f;
   u32 i;

   if (levels->count < 2 || !g_ActiveConfig.bArbitraryMipmapDetection)
      return false;

   /* What a level scaled down over and over looks like: not quite as whatever the artists used
    * would make it, but closer to it than what was never scaled down. The threshold, 4.5%, is just
    * below the lowest texture that clearly has levels of its own, the background clouds in Mario
    * Galaxy's Observatory lobby. */
   spare = buffer + level[1].row_length * level[1].height * 4;
   for (i = 0; i < levels->count - 1; i++)
   {
      u8 *drawn = dst;
      downsample(src, &level[i], dst, &level[i + 1]);
      total += level_difference(&level[i + 1], dst);
      src = drawn;
      dst = spare;
      spare = drawn;
   }
   return total / (levels->count - 1) > g_ActiveConfig.fArbitraryMipmapDetectionThreshold;
}

/* A level to be decoded into an entry's texture */
struct level_source
{
   const u8 *data;
   u32 size;
   u32 level;
   u32 width;
   u32 height;
   /* in whole blocks */
   u32 expanded_width;
   u32 expanded_height;
   /* of blocks, in bytes */
   u32 row_stride;
   TextureFormat format;
   const u8 *palette;
   TLUTFormat palette_format;
};

/* false where the GPU has no shader for it, or no room: the CPU is to do it */
static bool decode_on_gpu(struct tcache_entry *entry, const struct level_source *source)
{
   struct
   {
      u32 dst_width, dst_height;
      u32 src_width, src_height;
      u32 src_offset, src_row_stride;
      u32 palette_offset, unused;
   } uniforms;
   const struct decoding_shader_info *info = decoding_shader_find(source->format);
   const struct gfx_shader *shader;
   struct gfx_rect rect;
   u32 groups_x, groups_y;
   bool uploaded;

   if (!info)
      return false;
   shader = shader_cache_texture_decoding_shader(
         source->format, info->palette_size ? &source->palette_format : NULL);
   if (!shader)
      return false;

   /* with no room in the buffer until the GPU has read more of it, the video thread does not wait
    */
   memset(&uniforms, 0, sizeof(uniforms));
   vertex_manager_set_texel_upload_waits(false);
   if (info->palette_size)
      uploaded = vertex_manager_upload_texel_buffer_palette(source->data, source->size,
            info->buffer_format, &uniforms.src_offset, source->palette, info->palette_size,
            TEXEL_BUFFER_FORMAT_R16_UINT, &uniforms.palette_offset);
   else
      uploaded = vertex_manager_upload_texel_buffer(
            source->data, source->size, info->buffer_format, &uniforms.src_offset);
   vertex_manager_set_texel_upload_waits(true);
   if (!uploaded)
      return false;

   uniforms.dst_width = source->width;
   uniforms.dst_height = source->height;
   uniforms.src_width = source->expanded_width;
   uniforms.src_height = source->expanded_height;
   /* in the buffer's elements: R8, R16, RGBA8 and R32G32 */
   uniforms.src_row_stride = source->row_stride >> info->buffer_format;
   vertex_manager_upload_utility_uniforms(&uniforms, sizeof(uniforms));

   decoding_shader_groups(
         info, source->expanded_width, source->expanded_height, &groups_x, &groups_y);
   rect = gfx_texture_config_rect(&entry->texture->config, source->level);
   /* ahead of the draws where the backend can, so no render pass ends for it */
   if (gfx_decode_texture_ahead(shader, info->group_size_x, info->group_size_y, groups_x, groups_y,
             s_cache.decoding_texture, entry->texture, &rect, source->level))
      return true;

   gfx_set_compute_image_texture(0, s_cache.decoding_texture, false, true);
   gfx_dispatch_compute_shader(
         shader, info->group_size_x, info->group_size_y, 1, groups_x, groups_y, 1);
   /* not decoded into the texture itself: that would take a view of every layer and level */
   gfx_texture_copy_rectangle(
         entry->texture, s_cache.decoding_texture, &rect, 0, 0, &rect, 0, source->level);
   gfx_texture_finished_rendering(entry->texture);
   return true;
}

/* Fills a new entry's texture from the pack's */
static struct tcache_entry *load_custom(const struct custom_texture *custom, bool no_mips)
{
   const u32 levels = no_mips ? 1 : custom->level_count;
   const struct gfx_texture_config config = gfx_texture_config_make(custom->levels[0].width,
         custom->levels[0].height, levels, 1, 1, custom->levels[0].format, 0, GFX_TEXTYPE_2D_ARRAY);
   struct tcache_entry *entry = allocate_entry(&config);
   u32 i;

   if (!entry)
      return NULL;
   for (i = 0; i < levels; i++)
   {
      const struct custom_texture_level *level = &custom->levels[i];
      gfx_texture_load(entry->texture, i, level->width, level->height, level->row_length,
            level->data.data, level->data.size, 0);
   }
   entry->is_custom_tex = true;
   return entry;
}

/* Decodes a level on the CPU: straight into the backend's upload memory, or else into buffer, which
 * moves on behind it. The mipmap detection reads it from there. */
static void decode_on_cpu(struct tcache_entry *entry, const struct texture_info *info,
      const struct level_source *source, u8 **buffer, struct decoded_levels *levels)
{
   const size_t size = (size_t)source->expanded_width * source->expanded_height * 4;
   u8 *lent = NULL;
   u8 *decoded;

   if (!g_ActiveConfig.bArbitraryMipmapDetection)
      lent = gfx_texture_lend_load(entry->texture, source->level, source->width, source->height,
            source->expanded_width, size, 0);
   decoded = lent ? lent : *buffer;
   if (!decoded)
      return;
   if (source->level == 0 && info->from_tmem && source->format == TEXTURE_FORMAT_RGBA8)
      texture_decode_rgba8_tmem(decoded, source->data, info->tmem_odd.data, source->expanded_width,
            source->expanded_height);
   else
      texture_decode(decoded, source->data, source->expanded_width, source->expanded_height,
            source->format, source->palette, source->palette_format);
   if (lent)
   {
      gfx_texture_commit_load(entry->texture);
      return;
   }
   gfx_texture_load(entry->texture, source->level, source->width, source->height,
         source->expanded_width, decoded, size, 0);
   add_level(levels, decoded, source->width, source->height, source->expanded_width);
   *buffer += size;
}

/* A new entry for the texture, decoded from memory */
static struct tcache_entry *load_from_memory(const struct texture_info *info, bool no_mips)
{
   const u32 num_levels = no_mips ? 1 : info->mip_count + 1;
   const u32 block_size = info->block_width * info->block_height
         * texture_format_texel_nibbles(info->format) / 2;
   const struct gfx_texture_config config = gfx_texture_config_make(
         info->width, info->height, num_levels, 1, 1, GFX_TEXFMT_RGBA8, 0, GFX_TEXTYPE_2D_ARRAY);
   /* RGBA8 in texture memory is in two banks: the CPU would have to put them together first, and
    * then it may as well do all of it, as nothing is converted. A shader could do it. */
   const bool gpu = video_config_gpu_texture_decoding(&g_ActiveConfig)
         && !(info->from_tmem && info->format == TEXTURE_FORMAT_RGBA8);
   struct tcache_entry *entry = allocate_entry(&config);
   struct decoded_levels levels;
   struct level_source source;
   struct texture_mip mip;
   /* 1024x1024 at most, with its other levels and what the mipmap detection takes: it has room for
    * all of it from the start */
   u8 *buffer = get_decode_buffer(DECODE_BUFFER_START);

   if (!entry)
      return NULL;
   levels.count = 0;
   source.data = info->data.data;
   source.size = info->size;
   source.level = 0;
   source.width = info->width;
   source.height = info->height;
   source.expanded_width = info->expanded_width;
   source.expanded_height = info->expanded_height;
   source.row_stride = block_size * (info->expanded_width / info->block_width);
   source.format = info->format;
   source.palette = info->tlut.data;
   source.palette_format = info->tlut_format;
   if (!gpu || !decode_on_gpu(entry, &source))
      decode_on_cpu(entry, info, &source, &buffer, &levels);

   if (num_levels > 1)
      texture_mip_first(&mip, info);
   while (++source.level < num_levels)
   {
      if (source.level > 1)
         texture_mip_next(&mip, info);
      if (!mip.valid)
      {
         common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "Trying to use an invalid mipmap address %#010x", info->address);
         continue;
      }
      source.data = mip.data;
      source.size = mip.size;
      source.width = mip.width;
      source.height = mip.height;
      source.expanded_width = mip.expanded_width;
      source.expanded_height = mip.expanded_height;
      source.row_stride = block_size * (mip.expanded_width / info->block_width);
      if (!gpu || !decode_on_gpu(entry, &source))
         decode_on_cpu(entry, info, &source, &buffer, &levels);
   }
   entry->has_arbitrary_mips = buffer && has_arbitrary_mips(&levels, buffer);
   return entry;
}

static void dump_texture(const struct tcache_entry *entry, const char *name)
{
   u32 level;
   if (g_ActiveConfig.bDumpBaseTextures)
      texture_dumper_dump(entry->texture, name, 0, entry->has_arbitrary_mips);
   if (g_ActiveConfig.bDumpMipmapTextures)
   {
      for (level = 1; level < entry->texture->config.levels; level++)
         texture_dumper_dump(entry->texture, name, level, entry->has_arbitrary_mips);
   }
}

/* Whether all of a texture and its palette is hashed: then it is known by its hash */
static INLINE bool is_fully_hashed(const struct texture_info *info)
{
   const u32 samples = g_ActiveConfig.iSafeTextureCache_ColorSamples;
   return samples == 0 || MAX(info->size, info->palette_size) <= samples * 8;
}

static struct tcache_entry *make_entry(const struct texture_info *info, u64 base_hash, u64 hash)
{
#ifdef __APPLE__
   const bool no_mips = g_ActiveConfig.bNoMipmapping;
#else
   const bool no_mips = false;
#endif
   struct hires_texture *hires = NULL;
   const struct custom_texture *custom = NULL;
   struct tcache_entry *entry;
   struct texture_name name;

   /* its hash is over the whole texture */
   name.base[0] = '\0';
   if (g_ActiveConfig.bHiresTextures || g_ActiveConfig.bGraphicMods || g_ActiveConfig.bDumpTextures)
      texture_info_name(info, &name);

   if (g_ActiveConfig.bHiresTextures)
      hires = hires_textures_search(name.base, name.texture, name.tlut, name.format);
   if (hires)
      custom = hires_texture_request(hires);
   if (custom)
   {
      custom_texture_check_size(custom, hires_texture_path(hires), info->width, info->height);
      entry = load_custom(custom, no_mips);
      if (entry)
         entry->has_arbitrary_mips = hires_texture_has_arbitrary_mipmaps(hires);
   }
   else
      entry = load_from_memory(info, no_mips);
   if (!entry)
      return NULL;
   entry->hires_texture = hires;

   if (g_ActiveConfig.bDumpTextures && !hires)
   {
      char full_name[TEXTURE_NAME_SIZE];
      texture_name_join(&name, full_name, sizeof(full_name));
      dump_texture(entry, full_name);
   }
   if (g_ActiveConfig.bGraphicMods)
      texture_name_join(&name, entry->name, sizeof(entry->name));

   set_shape(entry, info->address, info->size, info->format, info->tlut_format, info->width,
         info->height, info->mip_count + 1);
   set_hashes(entry, base_hash, hash);
   entry->memory_stride = bytes_per_row(entry);
   if (!insert_entry(entry, info->address))
      return NULL;
   if (is_fully_hashed(info))
      entry->hash_node = texture_index_insert(&s_cache.by_hash, hash, entry);

   update_from_copies(entry, info->tlut.data, info->tlut_format);
   /* it was drawn to if it was updated, or decoded by the GPU */
   gfx_texture_finished_rendering(entry->texture);
   return entry;
}

/* A normal texture is found by all there is to it but its address */
static INLINE bool is_texture(const struct tcache_entry *entry, const struct texture_info *info)
{
   return has_format(entry, info->format, info->tlut_format)
         && entry->native_levels >= info->mip_count + 1 && entry->native_width == info->width
         && entry->native_height == info->height;
}

/* The entry of a texture, from the cache where it can be */
static struct tcache_entry *get_texture(const struct texture_info *info)
{
   const u32 samples = g_ActiveConfig.iSafeTextureCache_ColorSamples;
   const bool convert_palettes = g_backend_info.bSupportsPaletteConversion;
   struct texture_index_node *node;
   struct texture_index_node *last;
   struct texture_index_node *oldest = NULL;
   struct texture_index_node *unconverted = NULL;
   struct texture_index_node *unreinterpreted = NULL;
   struct tcache_entry *entry;
   int oldest_frame = 0x7fffffff;
   u64 base_hash;
   u64 hash;

   if (!info->valid || (info->palette_size && !tlut_format_is_valid(info->tlut_format)))
      return NULL;

   /* TODO: the lookup is by address, but a texture from tmem has no reason to have a unique and
    * valid one: it could be taken for a normal texture that is there.
    * TODO: This doesn't hash GB tiles for preloaded RGBA8 textures (instead, it's hashing more data
    * from the low tmem bank than it should) */
   base_hash = common_hash64(info->data.data, info->size, samples);
   hash = base_hash;
   if (info->palette_size)
      hash ^= common_hash64(info->tlut.data, info->palette_size, samples);

   /* First among the entries of its address, to use one of them or to make another.
    *
    * It is fastest to have one entry an address. When a texture changes, the old one is unlikely to
    * be used again: with a new entry for every change there would be many without use, and as
    * textures are pooled, replacing one is faster than making one from nothing.
    *
    * Some games use an address for several textures though, which would replace each other all the
    * time, as if there was no cache. Metroid Prime has sets of fonts over each other in one
    * texture, with palettes that make some of the characters visible. Castlevania 3 uses textures
    * for two things, or in two ways (1024x1024 and 1024x256).
    *
    * So: where an address is used more than once in a frame, it is taken to be for more than one
    * thing, and gets another entry. Where it has one not used in this frame, that is replaced.
    *
    * An EFB copy always has to be used where there is one, or it was made in vain. */
   node = texture_index_lower_bound(&s_cache.by_address, info->address);
   last = texture_index_upper_bound(&s_cache.by_address, info->address);
   while (node != last)
   {
      entry = node->entry;

      /* TODO: Some games (Rogue Squadron 3, Twin Snakes) seem to load a previously made XFB
       * copy as a regular texture. You can see this particularly well in RS3 whenever the
       * game freezes the image and fades it out to black on screen transitions, which fades
       * out a purple screen in XFB2Tex. Check for this here and convert them if necessary. */

      /* Not copies with a stride, which are not meant to be used directly, nor those partly written
       * over */
      if (entry->is_efb_copy && entry->native_width == info->width
            && entry->native_height == info->height && !entry->may_have_overlapping_textures
            && entry->memory_stride == bytes_per_row(entry))
      {
         if (!(base_hash == entry->hash && (!info->palette_size || convert_palettes))
               && !IsPlayingBackFifologWithBrokenEFBCopies)
         {
            /* One without use here will probably never have any again. A game could do something
             * weird where it would, but none does. */
            node = drop_entry(node, false);
            continue;
         }
         /* The copy is to have the texture's format. Some are the same as another, such as I8 and
          * C8. Others have as many bits a texel, and the GPU can take one for the other, such as
          * IA4 and I8 or RGB565 and RGB5A3: the only known game that needs it is Spiderman
          * Shattered Dimensions, which copies B8 and has an IA4 texture there. For the rest there
          * is the copy in RAM. */
         if (!texture_formats_are_compatible(entry->format, info->format))
         {
            /* after the others, among which it may be converted already */
            if (texture_format_can_reinterpret(entry->format, info->format))
               unreinterpreted = node;
            node = texture_index_next(node);
            continue;
         }

         /* TODO: We should check width/height/levels for EFB copies. I'm not sure what effect
          * checking width/height/levels would have. */
         if (!info->palette_size || !convert_palettes)
            return entry;
         /* Looked up in its palette after the others as well. Only palettes are, until something
          * else proves to be worth it. */
         unconverted = node;
      }
      else if (!entry->is_efb_copy && entry->hash == hash && is_texture(entry, info)
            && update_from_copies(entry, info->tlut.data, info->tlut_format))
      {
         gfx_texture_finished_rendering(entry->texture);
         return entry;
      }

      /* The one that was not used for the longest time. Those that differ by their palettes alone
       * are not replaced by each other: it makes games with many palettes much faster, Sonic the
       * Fighters (inside Sonic Gems Collection) for one. Neither are copies, which textures are
       * updated from, and XFBs shown or loaded as textures later. */
      if (entry->frame != FRAME_CURRENT && entry->frame < oldest_frame
            && !tcache_entry_is_copy(entry)
            && !(info->palette_size && entry->base_hash == base_hash))
      {
         oldest_frame = entry->frame;
         oldest = node;
      }
      node = texture_index_next(node);
   }

   if (unreinterpreted)
   {
      entry = convert_format(unreinterpreted->entry, info->format);
      if (entry)
         return entry;
   }
   if (unconverted)
   {
      entry = convert_palette(unconverted->entry, info->tlut.data, info->tlut_format);
      if (entry)
         return entry;
   }

   /* Then by its hash, where all of it was hashed: textures that are the same take one entry. Tales
    * of Symphonia (GC) uses over 500 small ones in its menus, but only around 70 different ones. */
   if (is_fully_hashed(info))
   {
      node = texture_index_lower_bound(&s_cache.by_hash, hash);
      last = texture_index_upper_bound(&s_cache.by_hash, hash);
      for (; node != last; node = texture_index_next(node))
      {
         entry = node->entry;
         if (is_texture(entry, info)
               && update_from_copies(entry, info->tlut.data, info->tlut_format))
         {
            gfx_texture_finished_rendering(entry->texture);
            return entry;
         }
      }
   }

   if (oldest)
      drop_entry(oldest, false);
   return make_entry(info, base_hash, hash);
}

/* What the stage is bound to, where nothing changed since; NULL otherwise */
static struct tcache_entry *still_bound(u32 stage)
{
   struct tcache_entry *entry = s_cache.bound[stage];

   if (!entry || !tmem_is_valid(stage))
      return NULL;
   /* What the console's texture memory still holds is what it draws with, whatever became of it in
    * RAM, and here of the entry. Spyro: A Hero's Tail relies on it for its bloom, whose textures it
    * writes over. */
   if (tmem_is_cached(stage))
      return entry;
   /* FIXME: this doesn't correctly handle textures from tmem. */
   return !entry->invalidated && has_hash(entry, &entry->base_hash) ? entry : NULL;
}

static struct tcache_entry *load_stage(u32 stage)
{
   struct texture_info info;
   struct tcache_entry *entry;

   texture_info_from_stage(&info, stage);
   entry = get_texture(&info);
   if (!entry)
      return NULL;

   entry->frame = FRAME_CURRENT;
   if (!entry->name[0] && g_ActiveConfig.bGraphicMods)
   {
      texture_info_full_name(&info, entry->name, sizeof(entry->name));
      graphics_mods_on_texture_load(entry->name);
   }
   tcache_entry_set(&s_cache.bound[stage], entry);
   tmem_bind(stage, blocks_wide(entry), blocks_high(entry), entry->texture->config.levels > 1,
         entry->format == TEXTURE_FORMAT_RGBA8);
   return entry;
}

/* Its node in the index by address, NULL where it is not in it */
static struct texture_index_node *find_node(const struct tcache_entry *entry)
{
   struct texture_index_node *node = texture_index_lower_bound(&s_cache.by_address, entry->addr);
   while (node && node->key == entry->addr && node->entry != entry)
      node = texture_index_next(node);
   return node && node->entry == entry ? node : NULL;
}

struct tcache_entry *texture_cache_load(u32 stage)
{
   struct tcache_entry *entry = still_bound(stage);
   struct texture_index_node *node;

   if (!entry)
      entry = load_stage(stage);
   if (!entry || !entry->hires_texture)
      return entry;

   if (entry->is_custom_tex)
   {
      hires_texture_touch(entry->hires_texture);
      return entry;
   }
   /* the pack's texture takes the place of the game's once it is loaded */
   if (!hires_texture_request(entry->hires_texture))
      return entry;
   node = find_node(entry);
   if (node)
      drop_entry(node, false);
   return load_stage(stage);
}

/* ---- XFBs */

/* What copies kept on the GPU leave in RAM: black in the EFB's formats, and in an XFB's fuchsia
 * (Y=1, U=V=254), which tells one that is partly written, and black it was cleared to, from it */
static void fill_uninitialized(u8 *data, u32 stride, u32 row, u32 rows, bool xfb)
{
   u32 y;
   u32 x;

   if (!xfb)
   {
      for (y = 0; y < rows; y++)
         memset(data + y * stride, 0, row);
      return;
   }
   if (!rows)
      return;
   for (x = 0; x < row; x += 2)
   {
      data[x] = 1;
      data[x + 1] = 254;
   }
   /* rows may be over each other: the pattern is the same at any of them */
   for (y = 1; y < rows; y++)
      memmove(data + y * stride, data, row);
}

/* Whether an XFB in RAM holds only that. The copy is gone once the cache is (the video backend made
 * again, a state loaded), and RAM has no picture to give in its place. */
static bool is_uninitialized_xfb(const u8 *data, u32 width, u32 height, u32 stride)
{
   static const u8 pattern[8] = {1, 254, 1, 254, 1, 254, 1, 254};
   u64 expected;
   u32 y;

   memcpy(&expected, pattern, sizeof(expected));
   for (y = 0; y < height; y++)
   {
      const u8 *row = data + y * stride;
      u32 x;
      for (x = 0; x + 8 <= width * 2; x += 8)
      {
         u64 texels;
         memcpy(&texels, row + x, sizeof(texels));
         if (texels != expected)
            return false;
      }
      if (memcmp(row + x, pattern, width * 2 - x))
         return false;
   }
   return true;
}

/* The hash of a copy's memory that was just filled so */
static u64 filled_hash(const struct tcache_entry *entry, bool xfb)
{
   struct pattern_hash shape;
   u32 i;

   shape.bytes_per_row = bytes_per_row(entry);
   shape.stride = entry->memory_stride;
   shape.rows = blocks_high(entry);
   shape.size = entry->size_in_bytes;
   shape.samples = hash_samples(entry);
   shape.xfb = xfb;
   for (i = 0; i < s_cache.num_pattern_hashes; i++)
   {
      const struct pattern_hash *known = &s_cache.pattern_hashes[i];
      if (known->bytes_per_row == shape.bytes_per_row && known->stride == shape.stride
            && known->rows == shape.rows && known->size == shape.size
            && known->samples == shape.samples && known->xfb == xfb)
         return known->hash;
   }
   shape.hash = current_hash(entry);
   s_cache.pattern_hashes[s_cache.next_pattern_hash] = shape;
   s_cache.next_pattern_hash = (s_cache.next_pattern_hash + 1) % NUM_PATTERN_HASHES;
   if (s_cache.num_pattern_hashes < NUM_PATTERN_HASHES)
      s_cache.num_pattern_hashes++;
   return shape.hash;
}

/* Names an EFB or XFB copy for graphics mods ("<prefix>_<id>") and dumps it, each when asked */
static void name_and_dump_copy(
      struct tcache_entry *entry, const char *prefix, const char *id, bool dump, int *num_dumped)
{
   if (g_ActiveConfig.bGraphicMods)
      snprintf(entry->name, sizeof(entry->name), "%s_%s", prefix, id);
   if (dump)
   {
      const char *directory = common_file_user_path(D_DUMPTEXTURES_IDX);
      const size_t size = strlen(directory) + strlen(prefix) + strlen(id) + 32;
      char *path = (char *)malloc(size);
      if (!path)
         return;
      snprintf(path, size, "%s%s_n%06d_%s.png", directory, prefix, (*num_dumped)++, id);
      gfx_texture_save(entry->texture, path, 0);
      free(path);
   }
}

static void name_and_dump_xfb(struct tcache_entry *entry)
{
   char id[32];
   if (!g_ActiveConfig.bDumpXFBTarget && !g_ActiveConfig.bGraphicMods)
      return;
   snprintf(id, sizeof(id), "%ux%u", entry->native_width, entry->native_height);
   name_and_dump_copy(
         entry, XFB_COPY_NAME_PREFIX, id, g_ActiveConfig.bDumpXFBTarget, &s_cache.num_dumped_xfbs);
}

/* Draws the copies over an XFB into it, in the order they were made in: they can be over each
 * other, as in Rogue Leader, and so what is written over in memory is here as well. It may be
 * better to keep track of what of a copy is no longer valid, which would be less to copy. */
static void stitch_xfb(struct tcache_entry *xfb)
{
   struct node_range range = find_overlapping(xfb->addr, xfb->size_in_bytes);
   size_t count = 0;
   size_t i;
   bool upscale = false;

   while (range.first != range.last)
   {
      struct tcache_entry *copy = range.first->entry;

      /* A copy of another stride is left out, as one of an interlaced picture is: it does not occur
       * while the picture is forced to be progressive, and XFBs should be copied to RAM where it is
       * not. It would take a shader that reads every second line. */
      if (copy != xfb && tcache_entry_is_copy(copy) && copy->memory_stride == xfb->memory_stride
            && overlaps(copy, xfb->addr, xfb->size_in_bytes))
      {
         if (!memory_unchanged(copy))
         {
            /* it will not be used for anything */
            range.first = drop_entry(range.first, false);
            continue;
         }
         /* not its height, which the Y scale changes */
         if (copy->native_width != copy->texture->config.width)
            upscale = true;
         if (!grow_list((void ***)&s_cache.stitched, count, &s_cache.stitched_capacity, 32))
            break;
         /* insertion sort, as there are few */
         for (i = count++; i > 0 && s_cache.stitched[i - 1]->id > copy->id; i--)
            s_cache.stitched[i] = s_cache.stitched[i - 1];
         s_cache.stitched[i] = copy;
      }
      range.first = texture_index_next(range.first);
   }
   if (!count)
      return;

   /* it is scaled only where a copy is, not to lose any of that one */
   if (upscale)
      scale_entry(xfb);

   for (i = 0; i < count; i++)
   {
      struct tcache_entry *copy = s_cache.stitched[i];
      const bool ahead = copy->addr >= xfb->addr;
      const u32 pixels = (ahead ? copy->addr - xfb->addr : xfb->addr - copy->addr) / 2;
      const u32 line = ahead ? xfb->native_width : copy->native_width;
      const int x = (int)(pixels % line);
      const int y = (int)(pixels / line);
      const int src_x = ahead ? 0 : x;
      const int src_y = ahead ? 0 : y;
      const int dst_x = ahead ? x : 0;
      const int dst_y = ahead ? y : 0;
      const int width = (int)MIN(copy->native_width - src_x, xfb->native_width - dst_x);
      const int height = (int)MIN(copy->native_height - src_y, xfb->native_height - dst_y);
      struct gfx_rect from = gfx_rect_make(src_x, src_y, src_x + width, src_y + height);
      struct gfx_rect to = gfx_rect_make(dst_x, dst_y, dst_x + width, dst_y + height);

      if (copy->native_width != copy->texture->config.width)
         from = fbm_scale_rect(&from);
      if (upscale)
         to = fbm_scale_rect(&to);
      if (!is_within(copy, &from) || !is_within(xfb, &to))
         continue;
      if (gfx_rect_width(&from) != gfx_rect_width(&to)
            || gfx_rect_height(&from) != gfx_rect_height(&to))
         gfx_scale_texture(xfb->framebuffer, &to, copy->texture, &from);
      else
         copy_layers(xfb, &to, copy, &from);

      /* so that it is not drawn into it again; and it is used, as if it was loaded itself */
      link_entries(copy, xfb);
      copy->frame = FRAME_CURRENT;
   }
}

/* Whether there are any: a game that copies its picture in pieces never makes one that is all of
 * the XFB, which is then made from RAM, where the pieces left only the pattern, and they are drawn
 * over it. */
static bool has_copies_to_stitch(u32 address, u32 size, u32 stride)
{
   struct node_range range = find_overlapping(address, size);
   for (; range.first != range.last; range.first = texture_index_next(range.first))
   {
      const struct tcache_entry *entry = range.first->entry;
      if (tcache_entry_is_copy(entry) && entry->memory_stride == stride
            && overlaps(entry, address, size))
         return true;
   }
   return false;
}

static struct tcache_entry *find_xfb(u32 address, u32 width, u32 height, u32 stride)
{
   struct texture_index_node *node = texture_index_lower_bound(&s_cache.by_address, address);
   struct texture_index_node *last = texture_index_upper_bound(&s_cache.by_address, address);

   while (node != last)
   {
      struct tcache_entry *entry = node->entry;
      /* Only the stride has to be the same: a part of it is shown where the video interface has it
       * smaller */
      if (entry->is_xfb_copy && entry->memory_stride == stride && entry->native_width >= width
            && entry->native_height >= height && !entry->may_have_overlapping_textures)
      {
         if (memory_unchanged(entry) && !entry->reference_changed)
            return entry;
         /* its memory changed, or that of one it was put together from */
         node = drop_entry(node, false);
         continue;
      }
      node = texture_index_next(node);
   }
   return NULL;
}

/* A new one, from what is in RAM and the copies over it */
static struct tcache_entry *load_xfb(const u8 *data, u32 address, u32 width, u32 height, u32 stride)
{
   const struct gfx_texture_config config = gfx_texture_config_make(
         width, height, 1, 1, 1, GFX_TEXFMT_RGBA8, GFX_TEXFLAG_RENDER_TARGET, GFX_TEXTYPE_2D_ARRAY);
   struct tcache_entry *entry = allocate_entry(&config);
   struct level_source source;
   u64 hash;

   if (!entry)
      return NULL;
   set_shape(entry, address, 0, TEXTURE_FORMAT_XFB, TLUT_FORMAT_IA8, width, height, 1);
   set_copy_stride(entry, stride);
   entry->is_xfb_copy = true;
   entry->is_xfb_container = true;
   entry->force_safe_hashing = true;
   entry->may_have_overlapping_textures = false;
   hash = current_hash(entry);
   set_hashes(entry, hash, hash);

   source.data = data;
   source.size = height * stride;
   source.level = 0;
   source.width = source.expanded_width = width;
   source.height = source.expanded_height = height;
   source.row_stride = stride;
   source.format = TEXTURE_FORMAT_XFB;
   source.palette = s_tex_mem;
   source.palette_format = TLUT_FORMAT_IA8;
   if (!video_config_gpu_texture_decoding(&g_ActiveConfig) || !decode_on_gpu(entry, &source))
   {
      const u32 size = width * height * 4;
      u8 *lent = gfx_texture_lend_load(entry->texture, 0, width, height, width, size, 0);
      u8 *decoded = lent ? lent : get_decode_buffer(size);
      if (decoded)
         texture_decode_xfb(decoded, data, width, height, stride);
      if (lent)
         gfx_texture_commit_load(entry->texture);
      else if (decoded)
         gfx_texture_load(entry->texture, 0, width, height, width, decoded, size, 0);
   }

   stitch_xfb(entry);
   gfx_texture_finished_rendering(entry->texture);
   /* for the next frame */
   if (!insert_entry(entry, address))
      return NULL;
   name_and_dump_xfb(entry);
   return entry;
}

struct tcache_entry *texture_cache_get_xfb(
      u32 address, u32 width, u32 height, u32 stride, struct gfx_rect *display_rect)
{
   const u32 size = height * stride;
   const u8 *data = mem_get_pointer_for_range(
         core_system_memory(core_system_instance()), address, size);
   struct tcache_entry *entry;

   if (!data)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Trying to load XFB texture from invalid address %#010x", address);
      return NULL;
   }

   entry = find_xfb(address, width, height, stride);
   if (entry && !entry->locks)
   {
      if (entry->is_xfb_container)
      {
         stitch_xfb(entry);
         gfx_texture_finished_rendering(entry->texture);
      }
   }
   else
   {
      if (is_uninitialized_xfb(data, width, height, stride)
            && !has_copies_to_stitch(address, size, stride))
         return NULL;
      entry = load_xfb(data, address, width, height, stride);
      if (!entry)
         return NULL;
   }

   *display_rect = gfx_rect_make(0, 0,
         (int)(width * entry->texture->config.width / entry->native_width),
         (int)(height * entry->texture->config.height / entry->native_height));
   return entry;
}

/* ---- copies of the EFB */

/* What draws or encodes a copy, beside what the game set up */
struct copy_source
{
   struct gfx_texture *texture;
   struct gfx_rect rect; /* of the texture */
   float clamp_top;
   float clamp_bottom;
   bool linear;
};

/* The filter's weights as three rows' (copy_filter_sums): 0 and 1 are the row's above, 2 to 4 the
 * row's own, 5 and 6 the one's below */
static struct copy_filter_sums sum_filter(const CopyFilterWeights *filter)
{
   struct copy_filter_sums sums;
   sums.w[0] = (u32)filter->w[0] + filter->w[1];
   sums.w[1] = (u32)filter->w[2] + filter->w[3] + filter->w[4];
   sums.w[2] = (u32)filter->w[5] + filter->w[6];
   return sums;
}

/* Fetches the EFB for a copy of it */
static void get_copy_source(struct copy_source *source, const struct efb_copy *copy)
{
   const struct gfx_rect scaled = fbm_scale_rect(&copy->rect);
   const u32 efb_height = fbm_height();
   const float rcp_height = 1.0f / (float)efb_height;
   u32 top;
   u32 bottom;

   source->rect = gfx_framebuffer_rect_native(&scaled, g_fbm.framebuffer->height);
   source->texture = copy->is_depth ? fbm_resolve_depth(&source->rect, false) :
                                      fbm_resolve_color(&source->rect);
   /* Filtered both to halve it and to bring higher resolutions down to 1x.
    * TODO: This only produces perfect downsampling for 2x IR, other resolutions will need more
    *       complex down filtering to average all pixels and produce the correct result. */
   source->linear = !copy->is_depth
         && (copy->scale_by_half || g_fbm.scale != 1 || copy->y_scale > 1.0f);

   /* Without the clamp bits the hardware reads on beyond the EFB, and gets random garbage from the
    * empty bus (confirmed by hardware tests). Here the garbage just so happens to be the top or
    * bottom row. Statistically, that could happen. */
   top = copy->clamp_top ? source->rect.top : 0;
   bottom = (copy->clamp_bottom ? (u32)source->rect.bottom : efb_height) - 1;
   source->clamp_top = ((float)top + .5f) * rcp_height;
   source->clamp_bottom = ((float)bottom + .5f) * rcp_height;
}

/* Draws the copy into an entry's texture */
static void draw_copy(const struct tcache_entry *entry, const struct efb_copy *copy)
{
   struct
   {
      float src_left, src_top, src_width, src_height;
      u32 filter[3];
      float gamma_rcp;
      float clamp_top;
      float clamp_bottom;
      float pixel_height;
      u32 copy_flags;
   } uniforms;
   struct copy_filter_sums filter = sum_filter(&copy->filter);
   const struct gfx_pipeline *pipeline;
   struct copy_source source;
   float rcp_width;
   float rcp_height;

   /* the null and software renderers keep no copies on a GPU */
   if (g_video_backend_kind == VIDEO_BACKEND_NULL || g_video_backend_kind == VIDEO_BACKEND_SOFTWARE)
      return;

   /* With the filter off, all of its weight is on the row itself: some games set the brightness by
    * it. Copies to RAM keep the filter, for games that look at them. */
   if (g_ActiveConfig.bDisableCopyFilter)
   {
      filter.w[1] += filter.w[0] + filter.w[2];
      filter.w[0] = 0;
      filter.w[2] = 0;
   }

   fbm_flush_pokes();
   pipeline = shader_cache_efb_copy_to_vram_pipeline(efb_copy_drawn_format(copy->format));
   get_copy_source(&source, copy);

   gfx_begin_utility_drawing();
   gfx_texture_finished_rendering(source.texture);

   rcp_width = 1.0f / (float)fbm_width();
   rcp_height = 1.0f / (float)fbm_height();
   uniforms.src_left = source.rect.left * rcp_width;
   uniforms.src_top = source.rect.top * rcp_height;
   uniforms.src_width = gfx_rect_width(&source.rect) * rcp_width;
   uniforms.src_height = gfx_rect_height(&source.rect) * rcp_height;
   memcpy(uniforms.filter, filter.w, sizeof(uniforms.filter));
   uniforms.gamma_rcp = 1.0f / copy->gamma;
   uniforms.clamp_top = source.clamp_top;
   uniforms.clamp_bottom = source.clamp_bottom;
   uniforms.pixel_height = g_ActiveConfig.bCopyEFBScaled ? rcp_height : 1.0f / EFB_HEIGHT;
   uniforms.copy_flags = efb_copy_flags(
         copy->format, copy->is_depth, copy->is_intensity, uniforms.gamma_rcp, &filter);
   vertex_manager_upload_utility_uniforms(&uniforms, sizeof(uniforms));

   gfx_set_and_discard_framebuffer(entry->framebuffer);
   gfx_set_viewport_and_scissor(gfx_framebuffer_rect(entry->framebuffer));
   gfx_set_pipeline(pipeline);
   gfx_set_texture(0, source.texture);
   gfx_set_sampler_state(0, source.linear ? sampler_state_linear() : sampler_state_point());
   gfx_draw(0, 3);
   gfx_end_utility_drawing();
   gfx_texture_finished_rendering(entry->texture);
}

/* Has the copy encoded as it is in RAM, native_width texels of it wide, into what it is read back
 * through */
static void encode_copy(struct gfx_staging_texture *staging, const struct efb_copy *copy,
      u32 native_width, u32 row, u32 rows)
{
   struct
   {
      s32 position[4];
      float y_scale;
      float gamma_rcp;
      float clamp_top;
      float clamp_bottom;
      u32 filter[3];
      u32 copy_flags;
   } uniforms;
   const struct copy_filter_sums filter = sum_filter(&copy->filter);
   const struct gfx_pipeline *pipeline;
   struct efb_copy_params params;
   struct copy_source source;
   struct gfx_rect rect;

   if (g_video_backend_kind == VIDEO_BACKEND_NULL)
      return;
   params.efb_format = bpmem.zcontrol.pixel_format;
   params.copy_format = copy->format;
   params.depth = copy->is_depth;
   params.yuv = copy->is_intensity;
   params.all_copy_filter_coefs_needed = copy_filter_needs_all(&filter);
   params.copy_filter_can_overflow = copy_filter_can_overflow(&filter);
   params.apply_gamma = copy->gamma != 1.0f;

   /* straight from its EFB */
   if (g_video_backend_kind == VIDEO_BACKEND_SOFTWARE)
   {
      sw_texture_encoder_encode(staging, &params, native_width, row, rows, copy->stride,
            &copy->rect, copy->scale_by_half, copy->y_scale, copy->gamma);
      return;
   }

   fbm_flush_pokes();
   pipeline = shader_cache_efb_copy_to_ram_pipeline(copy->format);
   if (!pipeline)
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Skipping EFB copy to RAM due to missing pipeline.");
      return;
   }
   get_copy_source(&source, copy);

   gfx_begin_utility_drawing();
   gfx_texture_finished_rendering(source.texture);

   uniforms.position[0] = copy->rect.left;
   uniforms.position[1] = copy->rect.top;
   uniforms.position[2] = (s32)native_width;
   uniforms.position[3] = copy->scale_by_half ? 2 : 1;
   uniforms.y_scale = copy->y_scale;
   uniforms.gamma_rcp = 1.0f / copy->gamma;
   uniforms.clamp_top = source.clamp_top;
   uniforms.clamp_bottom = source.clamp_bottom;
   memcpy(uniforms.filter, filter.w, sizeof(uniforms.filter));
   uniforms.copy_flags = efb_encoding_flags(&params);
   vertex_manager_upload_utility_uniforms(&uniforms, sizeof(uniforms));

   /* to the lower left, as the shader goes by gl_FragCoord */
   rect = gfx_rect_make(0, 0, (int)(row / 4), (int)rows);
   gfx_set_and_discard_framebuffer(s_cache.encoding_framebuffer);
   gfx_set_viewport_and_scissor(rect);
   gfx_set_pipeline(pipeline);
   gfx_set_texture(0, source.texture);
   gfx_set_sampler_state(0, source.linear ? sampler_state_linear() : sampler_state_point());
   gfx_draw(0, 3);
   gfx_staging_copy_from_texture(staging, s_cache.encoding_texture, &rect, 0, 0, &rect);
   gfx_end_utility_drawing();

   /* flushes where there were enough draws since the last one */
   vertex_manager_on_efb_copy_to_ram();
}

static struct gfx_staging_texture *get_staging(void)
{
   struct gfx_staging_texture *staging;

   /* the one used last */
   if (s_cache.num_staging)
      return s_cache.staging[--s_cache.num_staging];
   staging = gfx_create_staging_texture(GFX_STAGING_READBACK, &s_cache.encoding_texture->config);
   if (!staging)
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Failed to create EFB copy staging texture");
   return staging;
}

/* Has the copy written to RAM: now, or, where it is on the GPU as well (entry), later */
static void copy_to_ram(const struct efb_copy *copy, struct tcache_entry *entry, u8 *data,
      u32 native_width, u32 row, u32 rows)
{
   struct gfx_staging_texture *staging = get_staging();

   if (!staging)
      return;
   encode_copy(staging, copy, native_width, row, rows);
   if (entry && g_ActiveConfig.bDeferEFBCopies
         && grow_list(
               (void ***)&s_cache.pending, s_cache.num_pending, &s_cache.pending_capacity, 64))
   {
      entry->pending_copy = staging;
      entry->pending_width = row / 4;
      entry->pending_height = rows;
      entry->refs++;
      s_cache.pending[s_cache.num_pending++] = entry;
   }
   else
      write_copy_to_ram(staging, data, row / 4, rows, copy->stride);
}

/* Drops what a copy (over size bytes from address on) writes over. What it is over in part and has
 * its stride is updated from it when it is next used. on_gpu, in_ram: where the copy is.
 * TODO: The logic to detect overlapping strided efb copies is not 100% accurate. */
static void drop_overwritten(
      u32 address, u32 size, u32 stride, bool is_strided, bool on_gpu, bool in_ram)
{
   struct node_range range = find_overlapping(address, size);

   while (range.first != range.last)
   {
      struct tcache_entry *entry = range.first->entry;

      if (entry->addr == address && entry->is_xfb_copy)
      {
         u32 i;
         for (i = 0; i < entry->num_references; i++)
            entry->references[i]->reference_changed = true;
      }

      if (overlaps(entry, address, size))
      {
         const u32 end = MIN(entry->addr + entry->size_in_bytes, address + size);
         const bool is_covered = end - MAX(entry->addr, address) == entry->size_in_bytes;

         if (!on_gpu || entry->memory_stride != stride
               || (is_covered && (!is_strided || entry->addr == address)))
         {
            range.first = drop_entry(range.first, true);
            continue;
         }

         /* XFBs put together from RAM and copies would not be used again with it set, and pile up
          * for some frames */
         if (!entry->is_xfb_container)
            entry->may_have_overlapping_textures = true;

         /* XFB copies can be over each other (Rogue Squadron 2, Texas Holdem on Wiiware), which
          * changes the first one's hash. That is of no matter while RAM has only the pattern of
          * them; where they are in RAM, it is hashed again. */
         if (entry->is_xfb_copy && in_ram)
            entry->hash = current_hash(entry);

         /* with a part written over, its hash alone does not say that it is another texture */
         drop_hash_node(entry);
      }
      range.first = texture_index_next(range.first);
   }
}

/* A copy is kept on the GPU, in the format and size it is drawn in, or encoded to RAM as the
 * console has it, or both. From the GPU alone nothing is read back and it can be scaled; most games
 * never read a copy or change it. RAM then gets a pattern, or what the encoded copy is, whose hash
 * the entry has: a texture loaded from there is the copy for as long as the memory hashes to it,
 * and decoded from the memory once it does not. */
void texture_cache_copy_efb(const struct efb_copy *copy)
{
   const bool is_xfb = !copy->is_depth && !copy->is_intensity
         && copy->format == EFB_COPY_FORMAT_XFB;
   const TextureFormat format = efb_copy_texture_format(copy->format);
   const u32 block_width = texture_format_block_width(format);
   const u32 block_height = texture_format_block_height(format);
   bool on_gpu = g_backend_info.bSupportsCopyToVram && !g_ActiveConfig.bDisableCopyToVRAM;
   const bool in_ram = !on_gpu
         || !(is_xfb ? g_ActiveConfig.bSkipXFBCopyToRam : g_ActiveConfig.bSkipEFBCopyToRam);
   /* its size as the console sees it, and as it is drawn: XFB copies keep the EFB's height here */
   u32 width = copy->width;
   u32 height = copy->height;
   u32 scaled_width = (u32)fbm_scale((int)width);
   u32 scaled_height = (u32)fbm_scale((int)height);
   struct tcache_entry *entry = NULL;
   u32 row;
   u32 rows;
   u32 size;
   u8 *data;

   s_cache.xfb_copy = NULL;

   if (copy->scale_by_half)
   {
      width /= 2;
      height /= 2;
      scaled_width /= 2;
      scaled_height /= 2;
   }
   if (!is_xfb && !g_ActiveConfig.bCopyEFBScaled)
   {
      scaled_width = width;
      scaled_height = height;
   }

   /* in whole blocks */
   row = common_align_up_u32(width, block_width) / block_width
         * (format == TEXTURE_FORMAT_RGBA8 ? 64 : 32);
   rows = common_align_up_u32(height, block_height) / block_height;
   size = rows * copy->stride;
   data = mem_get_pointer_for_range(
         core_system_memory(core_system_instance()), copy->address, size);
   if (!data)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Trying to copy from EFB to invalid address %#010x", copy->address);
      return;
   }

   if (g_ActiveConfig.bGraphicMods && !is_xfb
         && graphics_mods_before_efb(width, height, format, &scaled_width, &scaled_height))
   {
      /* skipped */
      if (in_ram)
         fill_uninitialized(data, copy->stride, row, rows, false);
      return;
   }

   if (copy->stride < row)
   {
      /* The rows are written over each other, which scrambles the picture. No game means to: it may
       * be a bug of the game's, or of what is emulated here. In RAM it comes out as it does on the
       * console; one on the GPU would not be scrambled, so there is none, and a game that uses it
       * gets what is in RAM, or black where nothing is copied there. */
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Memory stride too small (%u < %u)", copy->stride, row);
      on_gpu = false;
   }

   if (on_gpu)
   {
      const struct gfx_texture_config config = gfx_texture_config_make(scaled_width, scaled_height,
            1, fbm_layers(), 1, GFX_TEXFMT_RGBA8, GFX_TEXFLAG_RENDER_TARGET, GFX_TEXTYPE_2D_ARRAY);
      entry = allocate_entry(&config);
   }
   if (entry)
   {
      /* held here while what it writes over is dropped */
      entry->refs++;
      set_shape(entry, copy->address, 0, format, TLUT_FORMAT_IA8, width, height, 1);
      set_copy_stride(entry, copy->stride);
      entry->is_xfb_copy = is_xfb;
      entry->is_efb_copy = !is_xfb;
      entry->force_safe_hashing = is_xfb;
      entry->may_have_overlapping_textures = false;
      draw_copy(entry, copy);

      if (is_xfb)
         name_and_dump_xfb(entry);
      else if (g_ActiveConfig.bDumpEFBTarget || g_ActiveConfig.bGraphicMods)
      {
         char id[48];
         snprintf(id, sizeof(id), "%ux%u_%u", width, height, format & 0xf);
         name_and_dump_copy(entry, EFB_COPY_NAME_PREFIX, id, g_ActiveConfig.bDumpEFBTarget,
               &s_cache.num_dumped_efb_copies);
      }
   }

   if (in_ram)
      copy_to_ram(copy, entry, data, width, row, rows);
   else
      fill_uninitialized(data, copy->stride, row, rows, is_xfb);

   drop_overwritten(copy->address, size, copy->stride, copy->stride != row, on_gpu, in_ram);

   if (entry)
   {
      /* It is hashed before the write to RAM as well, so that a draw that uses it before that finds
       * it. Memory filled with the pattern has its shape's hash. */
      const u64 hash = in_ram ? current_hash(entry) : filled_hash(entry, is_xfb);
      set_hashes(entry, hash, hash);
      if (insert_entry(entry, copy->address) && is_xfb)
         s_cache.xfb_copy = entry;
      release_entry(entry);
   }
}

struct tcache_entry *texture_cache_take_xfb_copy(void)
{
   struct tcache_entry *entry = s_cache.xfb_copy;
   s_cache.xfb_copy = NULL;
   return entry;
}

/* ---- savestates */

/* What a save reads a texture of a format back through, of that size at least */
static struct gfx_staging_texture *get_readback(u32 width, u32 height, u32 format)
{
   struct gfx_staging_texture **readback;

   if (format >= ARRAY_SIZE(s_cache.readback))
      return NULL;
   s_cache.readback_idle_frames = 0;
   readback = &s_cache.readback[format];
   if (!*readback || (*readback)->config.width < width || (*readback)->config.height < height)
   {
      const struct gfx_texture_config config = gfx_texture_config_make(
            MAX(width, 128u), MAX(height, 128u), 1, 1, 1, format, 0, GFX_TEXTYPE_2D_ARRAY);
      gfx_staging_delete(*readback);
      *readback = gfx_create_staging_texture(GFX_STAGING_READBACK, &config);
   }
   return *readback;
}

/* The bytes of all its levels, their rows next to each other */
static u32 packed_bytes(const struct gfx_texture_config *config)
{
   u32 size = 0;
   u32 level;
   for (level = 0; level < config->levels; level++)
      size += gfx_texture_config_stride(config, level) * MAX(config->height >> level, 1u);
   return size * config->layers;
}

void texture_cache_serialize_texture(
      struct gfx_texture *texture, const struct gfx_texture_config *config, struct pointer_wrap *p)
{
   const bool measures = p->mode == POINTER_WRAP_MEASURE;
   struct gfx_texture_config saved = *config;
   struct gfx_staging_texture *readback = NULL;
   u32 size = packed_bytes(config);
   u32 layer;
   u32 level;
   u8 *data;

   POINTER_WRAP_DO(p, saved);
   if (!measures)
   {
      readback = get_readback(config->width, config->height, config->format);
      if (!readback)
      {
         cache_alert("Failed to create staging texture for serialization");
         return;
      }
   }
   /* read back straight into the state */
   data = pointer_wrap_do_external(p, &size);
   if (measures)
      return;
   if (p->mode == POINTER_WRAP_MEASURE)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Couldn't acquire %u bytes for serializing texture.", size);
      return;
   }
   for (layer = 0; layer < config->layers; layer++)
   {
      for (level = 0; level < config->levels; level++)
      {
         const struct gfx_rect rect = gfx_texture_config_rect(&texture->config, level);
         const u32 stride = gfx_texture_config_stride(config, level);
         gfx_staging_copy_from_texture(readback, texture, &rect, layer, level, &rect);
         gfx_staging_read_texels(readback, &rect, data, stride);
         data += stride * MAX(config->height >> level, 1u);
      }
   }
}

struct gfx_texture *texture_cache_deserialize_texture(
      struct pointer_wrap *p, struct gfx_framebuffer **framebuffer)
{
   struct gfx_texture_config config;
   struct gfx_texture *texture;
   const u8 *data;
   u32 size = 0;
   u32 layer;
   u32 level;

   *framebuffer = NULL;
   memset(&config, 0, sizeof(config));
   POINTER_WRAP_DO(p, config);
   data = pointer_wrap_do_external(p, &size);
   if (!pointer_wrap_is_read(p) || size == 0)
      return NULL;

   texture = allocate_texture(&config, framebuffer);
   if (!texture)
   {
      cache_alert("Failed to create texture for deserialization");
      return NULL;
   }
   for (layer = 0; layer < config.layers; layer++)
   {
      for (level = 0; level < config.levels; level++)
      {
         const u32 width = MAX(config.width >> level, 1u);
         const u32 height = MAX(config.height >> level, 1u);
         const u32 level_size = gfx_texture_config_stride(&config, level) * height;
         if (level_size > size)
         {
            common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
                  "Insufficient texture data for layer %u level %u", layer, level);
            return texture;
         }
         gfx_texture_load(texture, level, width, height, width, data, level_size, layer);
         data += level_size;
         size -= level_size;
      }
   }
   return texture;
}

static void do_entry_state(struct tcache_entry *entry, struct pointer_wrap *p)
{
   POINTER_WRAP_DO(p, entry->addr);
   POINTER_WRAP_DO(p, entry->size_in_bytes);
   POINTER_WRAP_DO(p, entry->base_hash);
   POINTER_WRAP_DO(p, entry->hash);
   POINTER_WRAP_DO(p, entry->format);
   POINTER_WRAP_DO(p, entry->tlut_format);
   POINTER_WRAP_DO(p, entry->memory_stride);
   pointer_wrap_do_bool(p, &entry->is_efb_copy);
   pointer_wrap_do_bool(p, &entry->is_custom_tex);
   pointer_wrap_do_bool(p, &entry->may_have_overlapping_textures);
   pointer_wrap_do_bool(p, &entry->invalidated);
   pointer_wrap_do_bool(p, &entry->has_arbitrary_mips);
   pointer_wrap_do_bool(p, &entry->force_safe_hashing);
   pointer_wrap_do_bool(p, &entry->is_xfb_copy);
   pointer_wrap_do_bool(p, &entry->is_xfb_container);
   POINTER_WRAP_DO(p, entry->id);
   pointer_wrap_do_bool(p, &entry->reference_changed);
   POINTER_WRAP_DO(p, entry->native_width);
   POINTER_WRAP_DO(p, entry->native_height);
   POINTER_WRAP_DO(p, entry->native_levels);
   POINTER_WRAP_DO(p, entry->frame);
}

/* The entries a save has, in the order they are met in: an entry's place in it is its ID */
struct saved_entries
{
   struct tcache_entry *first;
   struct tcache_entry *last;
   u32 count;
   u32 stamp;
};

/* Copies, and what is out of the cache: the rest can be decoded from the RAM of the state, and
 * would only make it larger and slower to compress */
static INLINE bool is_saved(const struct tcache_entry *entry)
{
   return tcache_entry_is_copy(entry) || entry->invalidated;
}

static void meet_entry(struct saved_entries *saved, struct tcache_entry *entry)
{
   if (entry->save_stamp == saved->stamp)
      return;
   entry->save_stamp = saved->stamp;
   entry->save_id = saved->count++;
   entry->save_next = NULL;
   if (saved->last)
      saved->last->save_next = entry;
   else
      saved->first = entry;
   saved->last = entry;
}

static u32 meet_index(struct saved_entries *saved, const struct texture_index *index)
{
   struct texture_index_node *node;
   u32 count = 0;
   for (node = texture_index_first(index); node; node = texture_index_next(node))
   {
      if (is_saved(node->entry))
      {
         meet_entry(saved, node->entry);
         count++;
      }
   }
   return count;
}

/* Writes the pairs of saved entries that refer to each other, or counts them: each once, from the
 * one of the lower ID, or from the other where only that refers to it */
static u32 save_references(const struct saved_entries *saved, struct pointer_wrap *p, bool writes)
{
   struct tcache_entry *entry;
   u32 count = 0;
   u32 i;
   for (entry = saved->first; entry; entry = entry->save_next)
   {
      for (i = 0; i < entry->num_references; i++)
      {
         struct tcache_entry *other = entry->references[i];
         if (other->save_stamp != saved->stamp
               || (entry->save_id > other->save_id && has_reference(other, entry)))
            continue;
         count++;
         if (writes)
         {
            POINTER_WRAP_DO(p, entry->save_id);
            POINTER_WRAP_DO(p, other->save_id);
         }
      }
   }
   return count;
}

static void save_state(struct pointer_wrap *p)
{
   const bool saves_cache = config_get_bool(&GFX_SAVE_TEXTURE_CACHE_TO_STATE);
   struct saved_entries saved;
   struct texture_index_node *node;
   struct tcache_entry *entry;
   u32 num_by_address = 0;
   u32 num_by_hash = 0;
   u32 num_bound = 0;
   u32 num_pairs;
   u32 i;

   texture_cache_flush_stale_binds();

   memset(&saved, 0, sizeof(saved));
   saved.stamp = ++s_cache.save_stamp;
   if (saves_cache)
   {
      num_by_address = meet_index(&saved, &s_cache.by_address);
      num_by_hash = meet_index(&saved, &s_cache.by_hash);
      for (i = 0; i < NUM_STAGES; i++)
      {
         if (s_cache.bound[i] && is_saved(s_cache.bound[i]))
         {
            meet_entry(&saved, s_cache.bound[i]);
            num_bound++;
         }
      }
   }

   POINTER_WRAP_DO(p, saved.count);
   for (entry = saved.first; entry; entry = entry->save_next)
   {
      texture_cache_serialize_texture(entry->texture, &entry->texture->config, p);
      do_entry_state(entry, p);
   }
   pointer_wrap_do_marker(p, "TextureCacheEntries");

   num_pairs = save_references(&saved, p, false);
   POINTER_WRAP_DO(p, num_pairs);
   save_references(&saved, p, true);

   /* The indexes and the stages, as key and ID */
   POINTER_WRAP_DO(p, num_by_address);
   for (node = texture_index_first(&s_cache.by_address); saves_cache && node;
         node = texture_index_next(node))
   {
      if (is_saved(node->entry))
      {
         u32 address = (u32)node->key;
         POINTER_WRAP_DO(p, address);
         POINTER_WRAP_DO(p, node->entry->save_id);
      }
   }
   POINTER_WRAP_DO(p, num_by_hash);
   for (node = texture_index_first(&s_cache.by_hash); saves_cache && node;
         node = texture_index_next(node))
   {
      if (is_saved(node->entry))
      {
         POINTER_WRAP_DO(p, node->key);
         POINTER_WRAP_DO(p, node->entry->save_id);
      }
   }
   POINTER_WRAP_DO(p, num_bound);
   for (i = 0; saves_cache && i < NUM_STAGES; i++)
   {
      if (s_cache.bound[i] && is_saved(s_cache.bound[i]))
      {
         u32 stage = i;
         POINTER_WRAP_DO(p, stage);
         POINTER_WRAP_DO(p, s_cache.bound[i]->save_id);
      }
   }
}

/* The entries a state has, held, by their IDs: in place while they are few */
#define FEW_ENTRIES 32
struct loaded_entries
{
   struct tcache_entry **entries;
   u32 count;
   struct tcache_entry *few[FEW_ENTRIES];
};

/* NULL for one that could not be loaded */
static struct tcache_entry *read_loaded(struct loaded_entries *loaded, struct pointer_wrap *p)
{
   u32 id = 0;
   POINTER_WRAP_DO(p, id);
   return id < loaded->count ? loaded->entries[id] : NULL;
}

static void load_state(struct pointer_wrap *p)
{
   struct loaded_entries loaded;
   struct tcache_entry *entry;
   u32 count = 0;
   u32 i;

   if (pointer_wrap_is_read(p))
      drop_everything();

   memset(&loaded, 0, sizeof(loaded));
   POINTER_WRAP_DO(p, count);
   if (pointer_wrap_is_read(p) && count)
   {
      loaded.entries = count <= FEW_ENTRIES ?
            loaded.few :
            (struct tcache_entry **)calloc(count, sizeof(*loaded.entries));
      if (loaded.entries)
         loaded.count = count;
   }
   for (i = 0; i < count; i++)
   {
      struct gfx_framebuffer *framebuffer;
      struct gfx_texture *texture = texture_cache_deserialize_texture(p, &framebuffer);
      entry = new_entry(texture, framebuffer);
      if (!entry)
      {
         /* passed over */
         struct tcache_entry unread;
         do_entry_state(&unread, p);
         continue;
      }
      do_entry_state(entry, p);
      entry->hash_from_state = tcache_entry_is_copy(entry);
      if (texture && i < loaded.count)
         tcache_entry_set(&loaded.entries[i], entry);
      else
         free_entry(entry);
   }
   pointer_wrap_do_marker(p, "TextureCacheEntries");

   POINTER_WRAP_DO(p, count);
   for (i = 0; i < count; i++)
   {
      struct tcache_entry *a = read_loaded(&loaded, p);
      struct tcache_entry *b = read_loaded(&loaded, p);
      if (a && b)
         link_entries(a, b);
   }

   POINTER_WRAP_DO(p, count);
   for (i = 0; i < count; i++)
   {
      u32 address = 0;
      POINTER_WRAP_DO(p, address);
      entry = read_loaded(&loaded, p);
      if (entry)
         texture_index_insert(&s_cache.by_address, address, entry);
   }

   POINTER_WRAP_DO(p, count);
   for (i = 0; i < count; i++)
   {
      u64 hash = 0;
      POINTER_WRAP_DO(p, hash);
      entry = read_loaded(&loaded, p);
      if (entry)
         entry->hash_node = texture_index_insert(&s_cache.by_hash, hash, entry);
   }

   for (i = 0; i < NUM_STAGES; i++)
      tcache_entry_set(&s_cache.bound[i], NULL);
   POINTER_WRAP_DO(p, count);
   for (i = 0; i < count; i++)
   {
      u32 stage = 0;
      POINTER_WRAP_DO(p, stage);
      entry = read_loaded(&loaded, p);
      if (entry && stage < NUM_STAGES)
         tcache_entry_set(&s_cache.bound[stage], entry);
   }

   for (i = 0; i < loaded.count; i++)
      tcache_entry_set(&loaded.entries[i], NULL);
   if (loaded.entries != loaded.few)
      free(loaded.entries);
}

void texture_cache_do_state(struct pointer_wrap *p)
{
   texture_cache_flush_efb_copies();
   POINTER_WRAP_DO(p, s_cache.next_id);
   if (p->mode == POINTER_WRAP_WRITE || p->mode == POINTER_WRAP_MEASURE)
      save_state(p);
   else
      load_state(p);
}
