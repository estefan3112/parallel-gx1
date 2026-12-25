/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The deko3d backend's queue and memory (DKContext.h). */

#include <stdlib.h>
#include <string.h>

#include "VideoBackends/Deko3D/DKContext.h"

#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "VideoCommon/GfxBackend.h"
#include "VideoCommon/GfxState.h"

/* Lists recorded and in flight */
#define DEKO_LISTS 8
/* Command memory is given to a list this much at a time */
#define DEKO_CMD_CHUNK (128u * 1024u)
/* Full barriers in a list, of two entries each (deko_list_full) */
#define DEKO_LIST_BARRIERS 24
/* An L2 cache line's worth: what the CPU and the GPU write in turn does
 * not share one */
#define DEKO_MIN_ALIGN 256u

struct deko_context deko;

/* The free ranges of a memory block, in order and never touching */
struct deko_range
{
   uint32_t from;
   uint32_t to;
};

struct deko_chunk
{
   DkMemBlock         block;
   void              *storage; /* what it is on, from malloc() */
   uint32_t           size;
   uint32_t           usable;
   uint32_t           largest; /* no free range is larger */
   struct deko_range *free;
   uint32_t           count;
   uint32_t           cap;
};

struct deko_pool
{
   struct deko_chunk *chunks;
   uint32_t           count;
   uint32_t           cap;
};

/* The command memory of a list's command buffer: used from cur on, round
 * the array, as dkCmdBufClear leaves it at the last chunk given */
struct deko_cmd_mem
{
   DkCmdBuf           cmd;
   struct deko_alloc *chunks;
   uint32_t           count;
   uint32_t           cap;
   uint32_t           cur;
   uint32_t           used;
};

struct deko_deferred
{
   struct deko_alloc mem;    /* or, without a block, */
   uint32_t          image;  /* an image descriptor */
   uint32_t          held;   /* sync indices the frontend reads it under */
};

struct deko_deferred_list
{
   struct deko_deferred *items;
   uint32_t              count;
   uint32_t              cap;
};

struct deko_list
{
   struct deko_cmd_mem       draws;
   struct deko_cmd_mem       uploads;
   DkFence                   fence;
   uint64_t                  number;
   uint64_t                  marks[DEKO_RING_COUNT];
   struct deko_deferred_list deferred;
   bool                      uploading;
   bool                      uploads_idle;
};

struct deko_sampler
{
   uint32_t tm0;
   uint32_t tm1;
   uint32_t id;  /* 0 where free */
};

static struct
{
   struct deko_pool          pools[DEKO_POOL_COUNT];
   struct deko_list          lists[DEKO_LISTS];
   struct deko_deferred_list held;
   struct deko_alloc         descriptors;
   DkImageDescriptor        *images;
   DkSamplerDescriptor      *samplers;
   uint32_t                  free_images[DEKO_IMAGE_DESCRIPTORS];
   uint32_t                  num_free_images;
   struct deko_sampler       sampler_map[DEKO_SAMPLER_DESCRIPTORS * 2];
   uint32_t                  num_samplers;
   DkFence                   last_fence;
   bool                      failed;
} s_ctx;

static const struct
{
   uint32_t chunk;
   uint32_t flags;
   uint32_t unusable;
} s_pool_info[DEKO_POOL_COUNT] = {
   {32u * 1024u * 1024u, DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image, 0},
   {4u * 1024u * 1024u, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached
      | DkMemBlockFlags_Code, DK_SHADER_CODE_UNUSABLE_SIZE},
   {4u * 1024u * 1024u, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached, 0},
   {4u * 1024u * 1024u, DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuCached, 0}
};

static const uint32_t s_ring_sizes[DEKO_RING_COUNT] = {
   48u * 1024u * 1024u, 4u * 1024u * 1024u, 16u * 1024u * 1024u, 16u * 1024u * 1024u,
   32u * 1024u * 1024u
};

static void deko_context_error(const char *what)
{
   common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__, "%s", what);
}

/* Room for one more in an array that grows by doubling */
static bool deko_grow(void **items, uint32_t count, uint32_t *cap, size_t size)
{
   uint32_t new_cap;
   void *grown;
   if (count < *cap)
      return true;
   new_cap = *cap ? *cap * 2 : 16;
   grown   = realloc(*items, new_cap * size);
   if (!grown)
   {
      deko_context_error("Out of memory");
      return false;
   }
   *items = grown;
   *cap   = new_cap;
   return true;
}

/* ---- memory */

/* On storage of our own: deko3d ends the process where it can't allocate any */
static bool deko_block_create(struct deko_chunk *chunk, enum deko_pool_kind pool, uint32_t size)
{
   const size_t page = DK_MEMBLOCK_ALIGNMENT;
   DkMemBlockMaker maker;
   chunk->storage = malloc((size_t)size + page - 1);
   if (!chunk->storage)
      return false;
   dkMemBlockMakerDefaults(&maker, deko.device, size);
   maker.flags   = s_pool_info[pool].flags;
   maker.storage = (void*)(((size_t)chunk->storage + page - 1) & ~(page - 1));
   chunk->block  = dkMemBlockCreate(&maker);
   if (!chunk->block)
      free(chunk->storage);
   return chunk->block != NULL;
}

static void deko_chunk_destroy(const struct deko_chunk *chunk)
{
   dkMemBlockDestroy(chunk->block);
   free(chunk->storage);
   free(chunk->free);
}

static struct deko_chunk *deko_chunk_add(enum deko_pool_kind kind, uint32_t size)
{
   struct deko_pool *pool  = &s_ctx.pools[kind];
   const uint32_t unusable = s_pool_info[kind].unusable;
   uint32_t block_size     = s_pool_info[kind].chunk;
   struct deko_chunk *chunk;
   if (size + unusable > block_size)
      block_size = (size + unusable + DK_MEMBLOCK_ALIGNMENT - 1) & ~(DK_MEMBLOCK_ALIGNMENT - 1u);
   if (!deko_grow((void**)&pool->chunks, pool->count, &pool->cap, sizeof(*pool->chunks)))
      return NULL;
   chunk = &pool->chunks[pool->count];
   memset(chunk, 0, sizeof(*chunk));
   if (!deko_grow((void**)&chunk->free, 0, &chunk->cap, sizeof(*chunk->free)))
      return NULL;
   if (!deko_block_create(chunk, kind, block_size))
   {
      free(chunk->free);
      common_log(COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__, __LINE__,
            "Could not allocate %u bytes of GPU memory", (unsigned)block_size);
      return NULL;
   }
   chunk->size         = block_size;
   chunk->usable       = block_size - unusable;
   chunk->largest      = chunk->usable;
   chunk->free[0].from = 0;
   chunk->free[0].to   = chunk->usable;
   chunk->count        = 1;
   pool->count++;
   return chunk;
}

/* size bytes of the first free range they fit in */
static bool deko_chunk_take(struct deko_chunk *chunk, uint32_t size, uint32_t align,
      uint32_t *offset)
{
   uint32_t largest = 0;
   uint32_t i;
   if (size > chunk->largest)
      return false;
   for (i = 0; i < chunk->count; i++)
   {
      struct deko_range *r = &chunk->free[i];
      const uint32_t from  = (r->from + align - 1) / align * align;
      if (r->to - r->from > largest)
         largest = r->to - r->from;
      if (from < r->from || from > r->to || r->to - from < size)
         continue;
      if (from != r->from && from + size != r->to)
      {
         /* room left on both sides */
         if (!deko_grow((void**)&chunk->free, chunk->count, &chunk->cap, sizeof(*chunk->free)))
            return false;
         r = &chunk->free[i];
         memmove(r + 2, r + 1, (chunk->count - i - 1) * sizeof(*r));
         r[1].from = from + size;
         r[1].to   = r->to;
         r->to     = from;
         chunk->count++;
      }
      else if (from != r->from)
         r->to = from;
      else if (from + size != r->to)
         r->from = from + size;
      else
      {
         memmove(r, r + 1, (chunk->count - i - 1) * sizeof(*r));
         chunk->count--;
      }
      *offset = from;
      return true;
   }
   /* none fits: what the largest is, for the next to ask */
   chunk->largest = largest;
   return false;
}

static void deko_chunk_give(struct deko_chunk *chunk, uint32_t from, uint32_t to)
{
   struct deko_range *r = chunk->free;
   uint32_t i           = 0;
   uint32_t end         = chunk->count;
   bool before, after;
   while (i < end)
   {
      const uint32_t mid = (i + end) / 2;
      if (r[mid].from < from)
         i = mid + 1;
      else
         end = mid;
   }
   before = i && r[i - 1].to == from;
   after  = i < chunk->count && r[i].from == to;
   if (before && after)
   {
      r[i - 1].to = r[i].to;
      memmove(&r[i], &r[i + 1], (chunk->count - i - 1) * sizeof(*r));
      chunk->count--;
      i--;
   }
   else if (before)
      r[--i].to = to;
   else if (after)
      r[i].from = from;
   else
   {
      /* without room to note it the range is lost until the backend goes */
      if (!deko_grow((void**)&chunk->free, chunk->count, &chunk->cap, sizeof(*chunk->free)))
         return;
      r = chunk->free;
      memmove(&r[i + 1], &r[i], (chunk->count - i) * sizeof(*r));
      r[i].from = from;
      r[i].to   = to;
      chunk->count++;
   }
   if (r[i].to - r[i].from > chunk->largest)
      chunk->largest = r[i].to - r[i].from;
}

bool deko_alloc(struct deko_alloc *mem, enum deko_pool_kind kind, uint32_t size, uint32_t align)
{
   struct deko_pool *pool   = &s_ctx.pools[kind];
   struct deko_chunk *chunk = NULL;
   uint32_t offset          = 0;
   uint32_t i;
   if (align < DEKO_MIN_ALIGN)
      align = DEKO_MIN_ALIGN;
   size       = (size + DEKO_MIN_ALIGN - 1) & ~(DEKO_MIN_ALIGN - 1);
   mem->block = NULL;
   for (i = 0; i < pool->count; i++)
   {
      if (deko_chunk_take(&pool->chunks[i], size, align, &offset))
      {
         chunk = &pool->chunks[i];
         break;
      }
   }
   if (!chunk)
   {
      chunk = deko_chunk_add(kind, size);
      if (!chunk || !deko_chunk_take(chunk, size, align, &offset))
         return false;
   }
   mem->block  = chunk->block;
   mem->offset = offset;
   mem->size   = size;
   mem->pool   = kind;
   return true;
}

/* The GPU is done with it. A block made for one large allocation goes. */
static void deko_alloc_release(const struct deko_alloc *mem)
{
   struct deko_pool *pool = &s_ctx.pools[mem->pool];
   uint32_t i;
   for (i = 0; i < pool->count; i++)
   {
      struct deko_chunk *chunk = &pool->chunks[i];
      if (chunk->block != mem->block)
         continue;
      deko_chunk_give(chunk, mem->offset, mem->offset + mem->size);
      if (chunk->size > s_pool_info[mem->pool].chunk && chunk->largest == chunk->usable)
      {
         deko_chunk_destroy(chunk);
         *chunk = pool->chunks[--pool->count];
      }
      return;
   }
}

static void deko_pool_destroy(struct deko_pool *pool)
{
   uint32_t i;
   for (i = 0; i < pool->count; i++)
      deko_chunk_destroy(&pool->chunks[i]);
   free(pool->chunks);
}

uint8_t *deko_alloc_cpu(const struct deko_alloc *mem)
{
   return (uint8_t*)dkMemBlockGetCpuAddr(mem->block) + mem->offset;
}

DkGpuAddr deko_alloc_gpu(const struct deko_alloc *mem)
{
   return dkMemBlockGetGpuAddr(mem->block) + mem->offset;
}

/* ---- what goes once the GPU is done with it */

static struct deko_list *deko_list_current(void)
{
   return &s_ctx.lists[deko.current % DEKO_LISTS];
}

static bool deko_defer(struct deko_deferred_list *list, const struct deko_deferred *item)
{
   if (!deko_grow((void**)&list->items, list->count, &list->cap, sizeof(*list->items)))
      return false;
   list->items[list->count++] = *item;
   return true;
}

static void deko_deferred_release(const struct deko_deferred *item)
{
   if (item->mem.block)
      deko_alloc_release(&item->mem);
   else
      s_ctx.free_images[s_ctx.num_free_images++] = item->image;
}

void deko_free(struct deko_alloc *mem, uint32_t held)
{
   struct deko_deferred item;
   if (!mem->block)
      return;
   item.mem   = *mem;
   item.image = 0;
   item.held  = held;
   deko_defer(&deko_list_current()->deferred, &item);
   mem->block = NULL;
}

void deko_image_id_free(uint32_t id)
{
   struct deko_deferred item;
   if (!id)
      return;
   memset(&item, 0, sizeof(item));
   item.image = id;
   deko_defer(&deko_list_current()->deferred, &item);
}

void deko_held_release(uint32_t index)
{
   struct deko_deferred_list *held = &s_ctx.held;
   const uint32_t bit              = 1u << index;
   uint32_t kept                   = 0;
   uint32_t i;
   unsigned l;
   for (l = 0; l < DEKO_LISTS; l++)
   {
      struct deko_deferred_list *d = &s_ctx.lists[l].deferred;
      for (i = 0; i < d->count; i++)
         d->items[i].held &= ~bit;
   }
   for (i = 0; i < held->count; i++)
   {
      held->items[i].held &= ~bit;
      if (held->items[i].held)
         held->items[kept++] = held->items[i];
      else
         deko_deferred_release(&held->items[i]);
   }
   held->count = kept;
}

/* ---- the command lists */

static void deko_cmd_add_memory(void *data, DkCmdBuf cmd, size_t size)
{
   struct deko_cmd_mem *m = (struct deko_cmd_mem*)data;
   struct deko_alloc chunk;
   uint32_t next = m->count ? m->cur + 1 : 0;
   if (next == m->count)
      next = 0;
   if (m->used == m->count || m->chunks[next].size < size)
   {
      /* one more, after the last one given; short of memory deko3d reports it */
      const uint32_t at = m->count ? m->cur + 1 : 0;
      if (!deko_grow((void**)&m->chunks, m->count, &m->cap, sizeof(*m->chunks))
            || !deko_alloc(&chunk, DEKO_POOL_WRITE,
               size > DEKO_CMD_CHUNK ? (uint32_t)size : DEKO_CMD_CHUNK, DEKO_MIN_ALIGN))
         return;
      memmove(&m->chunks[at + 1], &m->chunks[at], (m->count - at) * sizeof(*m->chunks));
      m->chunks[at] = chunk;
      m->count++;
      next = at;
   }
   m->cur = next;
   m->used++;
   dkCmdBufAddMemory(cmd, m->chunks[next].block, m->chunks[next].offset, m->chunks[next].size);
}

static bool deko_cmd_create(struct deko_cmd_mem *m)
{
   DkCmdBufMaker maker;
   memset(m, 0, sizeof(*m));
   dkCmdBufMakerDefaults(&maker, deko.device);
   maker.userData = m;
   maker.cbAddMem = deko_cmd_add_memory;
   m->cmd         = dkCmdBufCreate(&maker);
   return m->cmd != NULL;
}

static void deko_cmd_clear(struct deko_cmd_mem *m)
{
   dkCmdBufClear(m->cmd);
   m->used = m->count ? 1 : 0;
}

static void deko_cmd_destroy(struct deko_cmd_mem *m)
{
   if (m->cmd)
      dkCmdBufDestroy(m->cmd);
   free(m->chunks);
   memset(m, 0, sizeof(*m));
}

/* The GPU is done with a list: its ring space and what waited for it */
static void deko_list_finish(struct deko_list *list)
{
   uint32_t i;
   for (i = 0; i < DEKO_RING_COUNT; i++)
      deko.rings[i].tail = list->marks[i];
   for (i = 0; i < list->deferred.count; i++)
   {
      const struct deko_deferred *item = &list->deferred.items[i];
      if (!item->held || !deko_defer(&s_ctx.held, item))
         deko_deferred_release(item);
   }
   list->deferred.count = 0;
   deko.completed       = list->number;
}

/* The lists the GPU is done with, in order, waiting for the ones up to a
 * number */
static void deko_reap(uint64_t wait_for)
{
   while (deko.completed + 1 < deko.current)
   {
      struct deko_list *list = &s_ctx.lists[(deko.completed + 1) % DEKO_LISTS];
      const bool wait        = list->number <= wait_for;
      const DkResult result  = dkFenceWait(&list->fence, wait ? -1 : 0);
      if (result == DkResult_Timeout && !wait)
         return;
      if (result != DkResult_Success && !s_ctx.failed)
      {
         s_ctx.failed = true;
         deko_context_error("Waiting for the GPU failed");
      }
      deko_list_finish(list);
   }
}

bool deko_done(uint64_t list)
{
   if (list > deko.completed)
      deko_reap(0);
   return list <= deko.completed;
}

void deko_wait(uint64_t list)
{
   if (list == deko.current)
      deko_submit(true);
   else if (list > deko.completed)
      deko_reap(list);
}

/* The list being recorded starts over the oldest one's memory */
static void deko_list_begin(void)
{
   struct deko_list *list = deko_list_current();
   if (deko.current > DEKO_LISTS)
      deko_reap(deko.current - DEKO_LISTS);
   deko_cmd_clear(&list->draws);
   deko_cmd_clear(&list->uploads);
   list->number       = deko.current;
   list->uploading    = false;
   list->uploads_idle = false;
   deko.cmd           = list->draws.cmd;
   deko.list_barriers = 0;
}

void deko_submit(bool wait)
{
   struct deko_list *list = deko_list_current();
   const uint64_t number  = deko.current;
   unsigned i;
   /* the fence is the 3D engine's to signal: what was copied is done before it,
    * for the CPU or the frontend to read */
   if (deko.copied)
      deko_barrier(DEKO_BARRIER_FULL);
   if (list->uploading)
   {
      dkCmdBufBarrier(list->uploads.cmd, DkBarrier_Full, DkInvalidateFlags_Image);
      dkQueueSubmitCommands(deko.queue, dkCmdBufFinishList(list->uploads.cmd));
   }
   dkQueueSubmitCommands(deko.queue, dkCmdBufFinishList(list->draws.cmd));
   /* flushed out of the GPU's caches, for the CPU to read */
   dkQueueSignalFence(deko.queue, &list->fence, true);
   dkQueueFlush(deko.queue);
   if (dkQueueIsInErrorState(deko.queue) && !s_ctx.failed)
   {
      s_ctx.failed = true;
      deko_context_error("The GPU stopped with an error");
   }
   s_ctx.last_fence = list->fence;
   /* what was committed last may only be drawn with in the next list */
   for (i = 0; i < DEKO_RING_COUNT; i++)
      list->marks[i] = deko.rings[i].last;
   deko.current++;
   deko_list_begin();
   deko_reap(wait ? number : 0);
   gfx_vertex_manager_invalidate_constants();
}

const DkFence *deko_last_fence(void)
{
   return &s_ctx.last_fence;
}

void deko_barrier(enum deko_barrier kind)
{
   static const DkBarrier modes[DEKO_BARRIER_COUNT] = {
      DkBarrier_Fragments, DkBarrier_Primitives, DkBarrier_Full
   };
   int i;
   dkCmdBufBarrier(deko.cmd, modes[kind], DkInvalidateFlags_Image);
   for (i = 0; i <= (int)kind; i++)
      deko.barriers[i]++;
   if (kind != DEKO_BARRIER_FULL)
      return;
   deko.copied = false;
   deko.list_barriers++;
}

bool deko_list_full(void)
{
   return deko.list_barriers >= DEKO_LIST_BARRIERS;
}

DkCmdBuf deko_upload_cmd(bool idle)
{
   struct deko_list *list = deko_list_current();
   list->uploading = true;
   if (idle && !list->uploads_idle)
   {
      dkCmdBufBarrier(list->uploads.cmd, DkBarrier_Primitives, 0);
      list->uploads_idle = true;
   }
   return list->uploads.cmd;
}

/* ---- the rings */

bool deko_ring_reserve(struct deko_ring *ring, uint32_t size, uint32_t align)
{
   const uint32_t at = (uint32_t)(ring->head % ring->size);
   uint32_t offset   = (at + align - 1) / align * align;
   uint64_t start    = ring->head - at + offset;
   if (size > ring->size)
      return false;
   if (offset > ring->size - size)
   {
      start  = ring->head - at + ring->size;
      offset = 0;
   }
   if (start + size - ring->tail > ring->size)
   {
      /* the oldest lists first, as many as it takes */
      deko_reap(0);
      while (start + size - ring->tail > ring->size)
      {
         if (deko.completed + 1 >= deko.current)
            return false;
         deko_reap(deko.completed + 1);
      }
   }
   ring->start  = start;
   ring->offset = offset;
   return true;
}

bool deko_ring_room(struct deko_ring *ring, uint32_t size, uint32_t align)
{
   if (deko_ring_reserve(ring, size, align))
      return true;
   deko_submit(false);
   if (deko_ring_reserve(ring, size, align))
      return true;
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
         "Failed to allocate %u bytes in a streaming buffer", (unsigned)size);
   return false;
}

void deko_ring_commit(struct deko_ring *ring, uint32_t size)
{
   ring->last = ring->start;
   ring->head = ring->start + size;
}

static bool deko_ring_create(struct deko_ring *ring, uint32_t size)
{
   memset(ring, 0, sizeof(*ring));
   if (!deko_alloc(&ring->mem, DEKO_POOL_WRITE, size, DK_MEMBLOCK_ALIGNMENT))
      return false;
   ring->cpu  = deko_alloc_cpu(&ring->mem);
   ring->gpu  = deko_alloc_gpu(&ring->mem);
   ring->size = size;
   return true;
}

/* ---- the descriptor sets */

uint32_t deko_image_id(const DkImageView *view)
{
   uint32_t id;
   if (!s_ctx.num_free_images)
      deko_wait(deko.current);
   if (!s_ctx.num_free_images)
   {
      deko_context_error("Out of image descriptors");
      return 0;
   }
   id = s_ctx.free_images[--s_ctx.num_free_images];
   dkImageDescriptorInitialize(&s_ctx.images[id], view, false, false);
   return id;
}

static void deko_sampler_write(DkSamplerDescriptor *out, uint32_t tm0, uint32_t tm1)
{
   static const DkWrapMode wraps[4] = {
      DkWrapMode_ClampToEdge, DkWrapMode_Repeat, DkWrapMode_MirroredRepeat,
      DkWrapMode_ClampToEdge
   };
   const uint32_t anisotropy = TM0_ANISOTROPY(tm0) < 4 ? TM0_ANISOTROPY(tm0) : 4;
   DkSampler sampler;
   dkSamplerDefaults(&sampler);
   sampler.minFilter     = TM0_MIN_LINEAR(tm0) ? DkFilter_Linear : DkFilter_Nearest;
   sampler.magFilter     = TM0_MAG_LINEAR(tm0) ? DkFilter_Linear : DkFilter_Nearest;
   sampler.mipFilter     = TM0_MIP_LINEAR(tm0) ? DkMipFilter_Linear : DkMipFilter_Nearest;
   sampler.wrapMode[0]   = wraps[TM0_WRAP_U(tm0)];
   sampler.wrapMode[1]   = wraps[TM0_WRAP_V(tm0)];
   sampler.wrapMode[2]   = DkWrapMode_ClampToEdge;
   sampler.lodBias       = TM0_LOD_BIAS(tm0);
   sampler.lodClampMin   = TM1_MIN_LOD(tm1);
   sampler.lodClampMax   = TM1_MAX_LOD(tm1);
   sampler.maxAnisotropy = (float)(1u << anisotropy);
   dkSamplerDescriptorInitialize(out, &sampler);
}

uint32_t deko_sampler_id(uint32_t tm0, uint32_t tm1)
{
   const uint32_t mask = DEKO_SAMPLER_DESCRIPTORS * 2 - 1;
   uint32_t h          = (tm0 ^ (tm0 >> 15)) * 0x9e3779b1u ^ tm1 * 0x85ebca6bu;
   struct deko_sampler *s;
   h ^= h >> 13;
   for (;; h++)
   {
      s = &s_ctx.sampler_map[h & mask];
      if (!s->id)
         break;
      if (s->tm0 == tm0 && s->tm1 == tm1)
         return s->id;
   }
   /* more states than descriptors: the last one is shared by the rest,
    * written over once nothing reads it */
   if (s_ctx.num_samplers == DEKO_SAMPLER_DESCRIPTORS - 1)
   {
      deko_wait(deko.current);
      deko_sampler_write(&s_ctx.samplers[DEKO_SAMPLER_DESCRIPTORS - 1], tm0, tm1);
      return DEKO_SAMPLER_DESCRIPTORS - 1;
   }
   s->tm0 = tm0;
   s->tm1 = tm1;
   s->id  = s_ctx.num_samplers++;
   deko_sampler_write(&s_ctx.samplers[s->id], tm0, tm1);
   return s->id;
}

/* ---- the context */

bool deko_context_create(DkDevice device)
{
   const uint32_t images   = DEKO_IMAGE_DESCRIPTORS * (uint32_t)sizeof(DkImageDescriptor);
   const uint32_t samplers = DEKO_SAMPLER_DESCRIPTORS * (uint32_t)sizeof(DkSamplerDescriptor);
   DkQueueMaker maker;
   uint32_t i;
   memset(&deko, 0, sizeof(deko));
   memset(&s_ctx, 0, sizeof(s_ctx));
   deko.device  = device;
   deko.current = 1;
   /* a stamp of 0 is before any barrier */
   for (i = 0; i < DEKO_BARRIER_COUNT; i++)
      deko.barriers[i] = 1;
   dkQueueMakerDefaults(&maker, device);
   maker.flags = DkQueueFlags_Graphics;
   maker.perWarpScratchMemorySize = DEKO_WARP_SCRATCH;
   deko.queue  = dkQueueCreate(&maker);
   if (!deko.queue)
      return false;
   for (i = 0; i < DEKO_LISTS; i++)
      if (!deko_cmd_create(&s_ctx.lists[i].draws) || !deko_cmd_create(&s_ctx.lists[i].uploads))
         return false;
   for (i = 0; i < DEKO_RING_COUNT; i++)
      if (!deko_ring_create(&deko.rings[i], s_ring_sizes[i]))
         return false;
   if (!deko_alloc(&s_ctx.descriptors, DEKO_POOL_WRITE, images + samplers, DEKO_MIN_ALIGN))
      return false;
   s_ctx.images     = (DkImageDescriptor*)(void*)deko_alloc_cpu(&s_ctx.descriptors);
   s_ctx.samplers   = (DkSamplerDescriptor*)(void*)(deko_alloc_cpu(&s_ctx.descriptors) + images);
   deko.image_set   = deko_alloc_gpu(&s_ctx.descriptors);
   deko.sampler_set = deko.image_set + images;
   for (i = DEKO_IMAGE_DESCRIPTORS; i > 0; i--)
      s_ctx.free_images[s_ctx.num_free_images++] = i - 1;
   s_ctx.num_samplers = 1;
   deko_sampler_write(&s_ctx.samplers[0], 0, 0);
   deko_list_begin();
   return true;
}

void deko_context_destroy(void)
{
   unsigned i;
   if (deko.queue)
   {
      dkQueueWaitIdle(deko.queue);
      dkQueueDestroy(deko.queue);
   }
   for (i = 0; i < DEKO_LISTS; i++)
   {
      deko_cmd_destroy(&s_ctx.lists[i].draws);
      deko_cmd_destroy(&s_ctx.lists[i].uploads);
      free(s_ctx.lists[i].deferred.items);
   }
   free(s_ctx.held.items);
   for (i = 0; i < DEKO_POOL_COUNT; i++)
      deko_pool_destroy(&s_ctx.pools[i]);
   memset(&deko, 0, sizeof(deko));
   memset(&s_ctx, 0, sizeof(s_ctx));
}
