/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What the GPU has finished, as the command buffers' completion handlers
 * report it: the last draw, the occlusion queries' sums and the query
 * buffers it is done with. The handlers run on Metal's own threads and take
 * no lock; the video thread and the CPU thread read the results.
 *
 * Whoever may still report holds a reference, so a handler that runs after
 * the state tracker is gone reports to memory that is still there. */

#ifndef DOLPHIN_METAL_MTLPROGRESS_H
#define DOLPHIN_METAL_MTLPROGRESS_H

#include <stdint.h>
#include <stdlib.h>

#include <boolean.h>
#include <queues/mpsc_stack.h>
#include <retro_atomic.h>
#include <retro_inline.h>
#include <rthreads/retro_eventcount.h>

/* PQG_ZCOMP_ZCOMPLOC and PQG_ZCOMP, the groups that are counted */
#define MTL_PROGRESS_GROUPS 2

typedef void (*mtl_progress_free_fn)(mpsc_stack_node_t *buffer);

typedef struct mtl_progress
{
   retro_atomic_64_t    last_draw;
   /* The query id the sum is for in the high half, the sum in the low */
   retro_atomic_64_t    sums[MTL_PROGRESS_GROUPS];
   retro_atomic_int_t   pending; /* query buffers whose results are out */
   retro_atomic_int_t   refs;
   retro_eventcount_t   wake;    /* pending reached 0 */
   mpsc_stack_t         done;    /* query buffers handed back */
   mtl_progress_free_fn free_buffer;
} mtl_progress_t;

/* With one reference; NULL when out of memory */
static INLINE mtl_progress_t *mtl_progress_new(mtl_progress_free_fn free_buffer)
{
   int i;
   mtl_progress_t *progress = (mtl_progress_t*)calloc(1, sizeof(*progress));
   if (!progress)
      return NULL;
   retro_atomic_64_init(&progress->last_draw, 0);
   for (i = 0; i < MTL_PROGRESS_GROUPS; i++)
      retro_atomic_64_init(&progress->sums[i], 0);
   retro_atomic_int_init(&progress->pending, 0);
   retro_atomic_int_init(&progress->refs, 1);
   mpsc_stack_init(&progress->done);
   progress->free_buffer = free_buffer;
   if (!retro_eventcount_init(&progress->wake))
   {
      free(progress);
      return NULL;
   }
   return progress;
}

static INLINE void mtl_progress_ref(mtl_progress_t *progress)
{
   retro_atomic_fetch_add_int(&progress->refs, 1);
}

static INLINE void mtl_progress_unref(mtl_progress_t *progress)
{
   mpsc_stack_node_t *buffer;
   if (retro_atomic_fetch_sub_int(&progress->refs, 1) != 1)
      return;
   buffer = mpsc_stack_drain(&progress->done);
   while (buffer)
   {
      mpsc_stack_node_t *next = buffer->next;
      progress->free_buffer(buffer);
      buffer = next;
   }
   retro_eventcount_free(&progress->wake);
   free(progress);
}

/* Any thread. Handlers may run out of order: the draw only goes up. */
static INLINE void mtl_progress_finish_draw(mtl_progress_t *progress, int64_t draw)
{
   int64_t last;
   do
   {
      last = retro_atomic_load_acquire_64(&progress->last_draw);
      if (last >= draw)
         return;
   } while (!retro_atomic_cas_64(&progress->last_draw, last, draw));
}

static INLINE int64_t mtl_progress_last_draw(mtl_progress_t *progress)
{
   return retro_atomic_load_acquire_64(&progress->last_draw);
}

/* Zeroes the sums: what is still out for an earlier query id no longer counts */
static INLINE void mtl_progress_reset_queries(mtl_progress_t *progress, uint32_t query_id)
{
   int i;
   for (i = 0; i < MTL_PROGRESS_GROUPS; i++)
      retro_atomic_store_release_64(&progress->sums[i], (int64_t)((uint64_t)query_id << 32));
}

/* Any thread. Adds to the group's sum where it is still for this query id. */
static INLINE void mtl_progress_add_query(mtl_progress_t *progress, unsigned group,
      uint32_t query_id, uint32_t value)
{
   int64_t old_sum, new_sum;
   do
   {
      old_sum = retro_atomic_load_acquire_64(&progress->sums[group]);
      if ((uint32_t)((uint64_t)old_sum >> 32) != query_id)
         return;
      new_sum = (int64_t)(((uint64_t)query_id << 32) | (uint32_t)((uint32_t)old_sum + value));
   } while (!retro_atomic_cas_64(&progress->sums[group], old_sum, new_sum));
}

static INLINE uint32_t mtl_progress_query_sum(mtl_progress_t *progress, unsigned group)
{
   return (uint32_t)retro_atomic_load_acquire_64(&progress->sums[group]);
}

/* A query buffer goes to the GPU: one mtl_progress_end_query answers it */
static INLINE void mtl_progress_begin_query(mtl_progress_t *progress)
{
   retro_atomic_fetch_add_int(&progress->pending, 1);
}

/* Any thread. The buffer's results are added and it is handed back: the
 * caller may not touch it any more. */
static INLINE void mtl_progress_end_query(mtl_progress_t *progress, mpsc_stack_node_t *buffer)
{
   mpsc_stack_push(&progress->done, buffer);
   if (retro_atomic_fetch_sub_int(&progress->pending, 1) == 1)
      retro_eventcount_notify(&progress->wake);
}

static INLINE bool mtl_progress_queries_done(mtl_progress_t *progress)
{
   return retro_atomic_load_acquire_int(&progress->pending) == 0;
}

/* Until every query buffer's results are in */
static INLINE void mtl_progress_wait_queries(mtl_progress_t *progress)
{
   while (!mtl_progress_queries_done(progress))
   {
      const int key = retro_eventcount_prepare_wait(&progress->wake);
      if (mtl_progress_queries_done(progress))
      {
         retro_eventcount_cancel_wait(&progress->wake);
         return;
      }
      retro_eventcount_commit_wait(&progress->wake, key);
   }
}

/* The video thread. The query buffers handed back since, a chain it owns. */
static INLINE mpsc_stack_node_t *mtl_progress_take_buffers(mtl_progress_t *progress)
{
   return mpsc_stack_drain(&progress->done);
}

#endif
