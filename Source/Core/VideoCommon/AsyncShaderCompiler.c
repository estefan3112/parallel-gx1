/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/AsyncShaderCompiler.h"

#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>
#include <rthreads/retro_eventcount.h>
#include <rthreads/rthreads.h>

#include "Common/Logging/LogC.h"
#include "Common/Thread.h"
#include "Core/SystemC.h"
#include "VideoCommon/ShaderArena.h"
#include "VideoCommon/ShaderText.h"
#include "VideoCommon/StutterStats.h"

/* A worker holds up to this many items the video thread handed over: one it may be compiling and
 * one to start right after, so it seldom idles until the next hand-over */
#define WORKER_SLOTS 2
/* How many waiting items each retrieval compiles, deferred */
#define DEFERRED_ITEMS_PER_RETRIEVE 2

struct worker
{
   sthread_t *thread;
   retro_atomic_ptr_t
         slots[WORKER_SLOTS]; /* struct async_shader_work*, filled by the video thread */
   retro_eventcount_t wake;   /* when a slot fills or on exit */
};

static struct
{
   struct worker *workers;
   u32 num_workers;

   /* The items that wait, a binary heap by priority, then the order queued */
   struct async_shader_work **pending;
   size_t num_pending;
   size_t pending_cap;
   u32 seq;

   /* Compiled by the video thread, without workers, in order */
   struct async_shader_work *sync_head;
   struct async_shader_work *sync_tail;
   bool deferred;

   retro_atomic_int_t exiting;
   retro_atomic_int_t busy_workers;
   retro_eventcount_t work_done; /* each time a worker finishes an item */
   mpsc_stack_t completed;
} s_compiler;

void async_shader_compiler_init(void)
{
   memset(&s_compiler, 0, sizeof(s_compiler));
   retro_atomic_int_init(&s_compiler.exiting, 0);
   retro_atomic_int_init(&s_compiler.busy_workers, 0);
   retro_eventcount_init(&s_compiler.work_done);
   mpsc_stack_init(&s_compiler.completed);
}

void async_shader_compiler_free(void)
{
   async_shader_compiler_clear();
   free(s_compiler.pending);
   s_compiler.pending = NULL;
   s_compiler.pending_cap = 0;
   retro_eventcount_free(&s_compiler.work_done);
}

void async_shader_compiler_set_deferred(bool deferred)
{
   s_compiler.deferred = deferred;
}

bool async_shader_compiler_is_deferred(void)
{
   return s_compiler.deferred && !s_compiler.num_workers;
}

bool async_shader_compiler_has_workers(void)
{
   return s_compiler.num_workers != 0;
}

static bool work_before(const struct async_shader_work *a, const struct async_shader_work *b)
{
   if (a->priority != b->priority)
      return a->priority < b->priority;
   return (s32)(a->seq - b->seq) < 0;
}

static bool pending_push(struct async_shader_work *work)
{
   size_t i;
   if (s_compiler.num_pending == s_compiler.pending_cap)
   {
      const size_t cap = s_compiler.pending_cap ? s_compiler.pending_cap * 2 : 256;
      struct async_shader_work **grown = (struct async_shader_work **)realloc(
            s_compiler.pending, cap * sizeof(*grown));
      if (!grown)
         return false;
      s_compiler.pending = grown;
      s_compiler.pending_cap = cap;
   }
   i = s_compiler.num_pending++;
   while (i)
   {
      const size_t parent = (i - 1) / 2;
      if (!work_before(work, s_compiler.pending[parent]))
         break;
      s_compiler.pending[i] = s_compiler.pending[parent];
      i = parent;
   }
   s_compiler.pending[i] = work;
   return true;
}

static struct async_shader_work *pending_pop(void)
{
   struct async_shader_work **const heap = s_compiler.pending;
   struct async_shader_work *top;
   struct async_shader_work *last;
   size_t i = 0;
   size_t count;
   if (!s_compiler.num_pending)
      return NULL;
   top = heap[0];
   count = --s_compiler.num_pending;
   last = heap[count];
   for (;;)
   {
      size_t child = i * 2 + 1;
      if (child >= count)
         break;
      if (child + 1 < count && work_before(heap[child + 1], heap[child]))
         child++;
      if (!work_before(heap[child], last))
         break;
      heap[i] = heap[child];
      i = child;
   }
   if (count)
      heap[i] = last;
   return top;
}

/* Hands the most urgent items to the workers' empty slots */
static void feed_workers(void)
{
   u32 w;
   for (w = 0; w < s_compiler.num_workers && s_compiler.num_pending; w++)
   {
      struct worker *const worker = &s_compiler.workers[w];
      bool filled = false;
      size_t s;
      for (s = 0; s < WORKER_SLOTS && s_compiler.num_pending; s++)
      {
         if (retro_atomic_load_acquire_ptr(&worker->slots[s]))
            continue;
         /* The worker clears a slot only after taking its item, so an empty one stays empty until
          * this thread fills it */
         retro_atomic_store_release_ptr(&worker->slots[s], pending_pop());
         filled = true;
      }
      if (filled)
         retro_eventcount_notify(&worker->wake);
   }
}

static bool any_slot_filled(void)
{
   u32 w;
   for (w = 0; w < s_compiler.num_workers; w++)
   {
      size_t s;
      for (s = 0; s < WORKER_SLOTS; s++)
      {
         if (retro_atomic_load_acquire_ptr(&s_compiler.workers[w].slots[s]))
            return true;
      }
   }
   return false;
}

bool async_shader_compiler_has_pending(void)
{
   feed_workers();
   return s_compiler.num_pending || any_slot_filled()
         || retro_atomic_load_acquire_int(&s_compiler.busy_workers) != 0;
}

bool async_shader_compiler_has_completed(void)
{
   return s_compiler.sync_head || !mpsc_stack_empty(&s_compiler.completed);
}

/* Compiled by this thread, whichever it is for */
static void compile_here(struct async_shader_work *work)
{
   STUTTER_DRAW_MARK(t);
   work->compile(work);
   STUTTER_DRAW_SINCE(STUTTER_DRAW_QUEUED_COMPILE, t);
}

void async_shader_compiler_queue(struct async_shader_work *work, u32 priority)
{
   const bool deferred = async_shader_compiler_is_deferred();

   work->priority = priority;
   work->seq = s_compiler.seq++;
   work->link.next = NULL;

   /* Without workers, compiled right here, or later when deferred */
   if (!deferred && !s_compiler.num_workers)
   {
      compile_here(work);
      if (s_compiler.sync_tail)
         s_compiler.sync_tail->link.next = &work->link;
      else
         s_compiler.sync_head = work;
      s_compiler.sync_tail = work;
      return;
   }

   if (!pending_push(work))
   {
      /* no room to wait in: compiled here, as without workers */
      compile_here(work);
      work->retrieve(work);
      return;
   }
   if (!deferred)
      feed_workers();
}

/* Hands every item of a chain back to its owner: retrieved, or discarded */
static void give_back(mpsc_stack_node_t *node, bool retrieve)
{
   while (node)
   {
      struct async_shader_work *const work = (struct async_shader_work *)node;
      node = node->next;
      if (retrieve)
         work->retrieve(work);
      else
         work->discard(work);
   }
}

static mpsc_stack_node_t *take_sync_completed(void)
{
   mpsc_stack_node_t *const node = s_compiler.sync_head ? &s_compiler.sync_head->link : NULL;
   s_compiler.sync_head = NULL;
   s_compiler.sync_tail = NULL;
   return node;
}

void async_shader_compiler_retrieve(void)
{
   if (!s_compiler.num_workers)
   {
      /* deferred, or waiting since there were workers: the most urgent few; an item may queue
       * others, which wait their turn */
      size_t i;
      for (i = 0; i < DEFERRED_ITEMS_PER_RETRIEVE && s_compiler.num_pending; i++)
      {
         struct async_shader_work *const work = pending_pop();
         compile_here(work);
         work->retrieve(work);
      }
   }

   /* Workers that finished take their next items now, before this thread runs the retrievals */
   feed_workers();

   /* those a retrieval queues wait for the next call */
   if (s_compiler.sync_head)
      give_back(take_sync_completed(), true);

   /* The stack hands them back newest first; retrieved in the order they finished */
   give_back(mpsc_stack_reverse(mpsc_stack_drain(&s_compiler.completed)), true);
}

void async_shader_compiler_clear(void)
{
   u32 w;

   while (s_compiler.num_pending)
   {
      struct async_shader_work *const work = pending_pop();
      work->discard(work);
   }

   for (w = 0; w < s_compiler.num_workers; w++)
   {
      size_t s;
      for (s = 0; s < WORKER_SLOTS; s++)
      {
         struct async_shader_work *const work = (struct async_shader_work *)
               retro_atomic_exchange_ptr(&s_compiler.workers[w].slots[s], NULL);
         if (work)
            work->discard(work);
      }
   }

   give_back(take_sync_completed(), false);
   give_back(mpsc_stack_drain(&s_compiler.completed), false);
}

bool async_shader_compiler_wait(void)
{
   core_system_t *const system = core_system_instance();

   if (!s_compiler.num_workers)
   {
      while (s_compiler.num_pending)
         async_shader_compiler_retrieve();
      return true;
   }

   if (!async_shader_compiler_has_pending())
      return true;

   /* Woken as each item finishes */
   while (!core_is_stopping(system))
   {
      const int key = retro_eventcount_prepare_wait(&s_compiler.work_done);
      if (!async_shader_compiler_has_pending())
      {
         retro_eventcount_cancel_wait(&s_compiler.work_done);
         return true;
      }
      retro_eventcount_commit_wait(&s_compiler.work_done, key);
      if (!async_shader_compiler_has_pending())
         return true;
   }
   return false;
}

/* The worker's next item, or NULL: its slots are taken in turn, so items run in the order they
 * were handed over */
static struct async_shader_work *worker_take(struct worker *worker, size_t *next)
{
   size_t i;
   for (i = 0; i < WORKER_SLOTS; i++)
   {
      const size_t s = (*next + i) % WORKER_SLOTS;
      retro_atomic_ptr_t *const slot = &worker->slots[s];
      struct async_shader_work *work;
      if (!retro_atomic_load_acquire_ptr(slot))
         continue;
      /* Busy before the slot empties, so the video thread never sees neither */
      retro_atomic_fetch_add_int(&s_compiler.busy_workers, 1);
      work = (struct async_shader_work *)retro_atomic_exchange_ptr(slot, NULL);
      *next = (s + 1) % WORKER_SLOTS;
      if (work)
         return work;
      /* cleared by async_shader_compiler_clear meanwhile */
      retro_atomic_fetch_sub_int(&s_compiler.busy_workers, 1);
   }
   return NULL;
}

static void worker_wait(struct worker *worker)
{
   const int key = retro_eventcount_prepare_wait(&worker->wake);
   bool any = retro_atomic_load_acquire_int(&s_compiler.exiting) != 0;
   size_t s;
   for (s = 0; s < WORKER_SLOTS; s++)
      any |= retro_atomic_load_acquire_ptr(&worker->slots[s]) != NULL;
   if (any)
      retro_eventcount_cancel_wait(&worker->wake);
   else
      retro_eventcount_commit_wait(&worker->wake, key);
}

static void worker_thread(void *data)
{
   struct worker *const worker = (struct worker *)data;
   size_t next = 0;

   common_set_current_thread_name("AsyncShaderCompiler Worker");
   /* what is compiled in the background waits; the frame being emulated does not, on a machine
    * with fewer cores than busy threads */
   common_lower_current_thread_priority();
   /* its compile memory, now at boot: a pipeline's stages are alive at once */
   shader_arena_prepare(SHADER_TEXT_HEAD_ROOM + SHADER_TEXT_FIRST_CAP, 3);

   while (!retro_atomic_load_acquire_int(&s_compiler.exiting))
   {
      struct async_shader_work *const work = worker_take(worker, &next);
      if (!work)
      {
         worker_wait(worker);
         continue;
      }

      {
         STUTTER_MARK(t);
         work->compile(work);
         STUTTER_SINCE(STUTTER_WORKER_COMPILE, t);
      }
      mpsc_stack_push(&s_compiler.completed, &work->link);
      retro_atomic_fetch_sub_int(&s_compiler.busy_workers, 1);
      retro_eventcount_notify(&s_compiler.work_done);
   }
}

static void start_workers(u32 num_workers)
{
   u32 i;

   if (num_workers == 0)
      return;

   s_compiler.workers = (struct worker *)calloc(num_workers, sizeof(*s_compiler.workers));
   if (!s_compiler.workers)
      return;

   for (i = 0; i < num_workers; i++)
   {
      struct worker *const worker = &s_compiler.workers[i];
      size_t s;
      for (s = 0; s < WORKER_SLOTS; s++)
         retro_atomic_ptr_init(&worker->slots[s], NULL);
      retro_eventcount_init(&worker->wake);
      worker->thread = sthread_create(worker_thread, worker);
      if (!worker->thread)
      {
         retro_eventcount_free(&worker->wake);
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_VIDEO, __FILE__, __LINE__,
               "Failed to start shader compiler worker thread.");
         break;
      }
      s_compiler.num_workers++;
   }

   if (!s_compiler.num_workers)
   {
      free(s_compiler.workers);
      s_compiler.workers = NULL;
   }
}

void async_shader_compiler_resize(u32 num_workers)
{
   if (s_compiler.num_workers == num_workers)
      return;

   async_shader_compiler_stop();
   start_workers(num_workers);
}

void async_shader_compiler_stop(void)
{
   u32 w;

   if (!s_compiler.num_workers)
      return;

   retro_atomic_store_release_int(&s_compiler.exiting, 1);
   for (w = 0; w < s_compiler.num_workers; w++)
      retro_eventcount_notify(&s_compiler.workers[w].wake);

   /* What the workers still held waits again, first in line */
   for (w = 0; w < s_compiler.num_workers; w++)
   {
      struct worker *const worker = &s_compiler.workers[w];
      size_t s;
      common_join_thread(&worker->thread);
      retro_eventcount_free(&worker->wake);
      for (s = 0; s < WORKER_SLOTS; s++)
      {
         struct async_shader_work *const work =
               (struct async_shader_work *)retro_atomic_exchange_ptr(&worker->slots[s], NULL);
         if (!work)
            continue;
         work->priority = 0;
         if (!pending_push(work))
            work->discard(work);
      }
   }
   free(s_compiler.workers);
   s_compiler.workers = NULL;
   s_compiler.num_workers = 0;
   retro_atomic_store_release_int(&s_compiler.exiting, 0);
}
