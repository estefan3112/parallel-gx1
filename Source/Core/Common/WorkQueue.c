/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/WorkQueue.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>

/* The item's bytes follow, aligned for anything one is made of */
typedef struct work_queue_node
{
   mpsc_stack_node_t link; /* first: chains are cast back */
   bool kept;              /* by work_queue_keep_item's caller */
   union
   {
      void *pointer;
      double real;
      int64_t integer;
   } item;
} work_queue_node_t;

#define NODE_ITEM_OFFSET offsetof(work_queue_node_t, item)
#define ITEM_NODE(item)  ((work_queue_node_t*)((char*)(item) - NODE_ITEM_OFFSET))
#define NODE_NEXT(node)  ((work_queue_node_t*)(node)->link.next)

static void free_chain(work_queue_node_t *node)
{
   while (node)
   {
      work_queue_node_t *const next = NODE_NEXT(node);
      free(node);
      node = next;
   }
}

static work_queue_node_t *drain(mpsc_stack_t *stack)
{
   return (work_queue_node_t*)mpsc_stack_drain(stack);
}

static work_queue_node_t *new_node(const work_queue_t *queue)
{
   const size_t least      = sizeof(work_queue_node_t);
   const size_t size       = NODE_ITEM_OFFSET + queue->item_size;
   work_queue_node_t *node = (work_queue_node_t*)malloc(size > least ? size : least);
   if (node)
      node->kept = false;
   return node;
}

/* Whether item number at, or a later one, is done: they are numbered from 1 as
 * they are pushed, and the numbers may wrap */
static bool is_done(work_queue_t *queue, size_t at)
{
   return (ptrdiff_t)(retro_atomic_load_acquire_size(&queue->done) - at) >= 0;
}

static void wait_until_done(work_queue_t *queue, size_t at)
{
   while (!is_done(queue, at))
   {
      const int key = retro_eventcount_prepare_wait(&queue->progress);
      if (is_done(queue, at))
      {
         retro_eventcount_cancel_wait(&queue->progress);
         break;
      }
      retro_eventcount_commit_wait(&queue->progress, key);
   }
}

static void work_queue_thread(void *data)
{
   work_queue_t *const queue = (work_queue_t*)data;
   work_queue_node_t *chain  = NULL;
   size_t at                 = retro_atomic_load_relaxed_size(&queue->done);

   sthread_setname(queue->name);

   for (;;)
   {
      int key;

      if (!chain)
         chain = (work_queue_node_t*)mpsc_stack_reverse(mpsc_stack_drain(&queue->items));
      if (chain)
      {
         work_queue_node_t *const node = chain;
         const bool kept               = node->kept;
         chain                         = NODE_NEXT(node);
         at++;
         if ((ptrdiff_t)(at - retro_atomic_load_acquire_size(&queue->cancel_to)) > 0)
            queue->run(queue->user, &node->item);
         /* one that is kept may be queued again by now */
         if (!kept)
            mpsc_stack_push(&queue->done_nodes, &node->link);
         retro_atomic_store_release_size(&queue->done, at);
         retro_eventcount_notify(&queue->progress);
         continue;
      }

      if (retro_atomic_load_acquire_int(&queue->stop))
         break;

      key = retro_eventcount_prepare_wait(&queue->wake);
      if (      !mpsc_stack_empty(&queue->items)
            || retro_atomic_load_acquire_int(&queue->stop))
         retro_eventcount_cancel_wait(&queue->wake);
      else
         retro_eventcount_commit_wait(&queue->wake, key);
   }
}

void work_queue_init(work_queue_t *queue, size_t item_size)
{
   memset(queue, 0, sizeof(*queue));
   queue->item_size = item_size;
   mpsc_stack_init(&queue->items);
   mpsc_stack_init(&queue->done_nodes);
   retro_eventcount_init(&queue->wake);
   retro_eventcount_init(&queue->progress);
   retro_atomic_size_init(&queue->pushed, 0);
   retro_atomic_size_init(&queue->done, 0);
   retro_atomic_size_init(&queue->cancel_to, 0);
   retro_atomic_int_init(&queue->stop, 0);
}

void work_queue_free(work_queue_t *queue)
{
   work_queue_shutdown(queue);
   work_queue_cancel(queue);
   free_chain(drain(&queue->done_nodes));
   free_chain(queue->producer_nodes);
   queue->producer_nodes = NULL;
   retro_eventcount_free(&queue->progress);
   retro_eventcount_free(&queue->wake);
}

bool work_queue_start(work_queue_t *queue, const char *name, work_queue_fn run, void *user)
{
   /* one there always is, for work_queue_item to wait for */
   if (      !queue->producer_nodes
         && mpsc_stack_empty(&queue->done_nodes)
         && mpsc_stack_empty(&queue->items))
   {
      work_queue_node_t *const node = new_node(queue);
      if (!node)
         return false;
      mpsc_stack_push(&queue->done_nodes, &node->link);
   }
   strlcpy(queue->name, name, sizeof(queue->name));
   queue->run    = run;
   queue->user   = user;
   queue->thread = sthread_create(work_queue_thread, queue);
   return queue->thread != NULL;
}

bool work_queue_reserve(work_queue_t *queue, size_t count)
{
   work_queue_node_t *node;
   size_t have = 0;

   if (!queue->producer_nodes)
      queue->producer_nodes = drain(&queue->done_nodes);
   for (node = queue->producer_nodes; node; node = NODE_NEXT(node))
      have++;
   for (; have < count; have++)
   {
      node = new_node(queue);
      if (!node)
         return false;
      node->link.next       = (mpsc_stack_node_t*)queue->producer_nodes;
      queue->producer_nodes = node;
   }
   return true;
}

void *work_queue_item(work_queue_t *queue)
{
   work_queue_node_t *node = queue->producer_nodes;

   if (!node)
      node = drain(&queue->done_nodes);
   if (!node)
   {
      node = new_node(queue);
      if (node)
         return &node->item;
      work_queue_wait(queue);
      node = drain(&queue->done_nodes);
      if (!node)
         return NULL;
   }
   queue->producer_nodes = NODE_NEXT(node);
   return &node->item;
}

void *work_queue_keep_item(work_queue_t *queue)
{
   work_queue_node_t *const node = new_node(queue);
   if (!node)
      return NULL;
   node->kept = true;
   return &node->item;
}

void work_queue_drop_item(void *item)
{
   if (item)
      free(ITEM_NODE(item));
}

void work_queue_push(work_queue_t *queue, void *item)
{
   work_queue_node_t *const node = ITEM_NODE(item);
   mpsc_stack_push(&queue->items, &node->link);
   retro_atomic_fetch_add_size(&queue->pushed, 1);
   retro_eventcount_notify(&queue->wake);
}

void work_queue_wait(work_queue_t *queue)
{
   if (queue->thread)
      wait_until_done(queue, retro_atomic_load_acquire_size(&queue->pushed));
}

void work_queue_cancel(work_queue_t *queue)
{
   const size_t pushed = retro_atomic_load_acquire_size(&queue->pushed);

   if (queue->thread)
   {
      retro_atomic_store_release_size(&queue->cancel_to, pushed);
      wait_until_done(queue, pushed);
      return;
   }

   /* no worker: the items are ours */
   {
      work_queue_node_t *node = drain(&queue->items);
      while (node)
      {
         work_queue_node_t *const next = NODE_NEXT(node);
         if (!node->kept)
            mpsc_stack_push(&queue->done_nodes, &node->link);
         retro_atomic_fetch_add_size(&queue->done, 1);
         node = next;
      }
   }
}

void work_queue_shutdown(work_queue_t *queue)
{
   if (!queue->thread)
      return;
   work_queue_wait(queue);
   retro_atomic_store_release_int(&queue->stop, 1);
   retro_eventcount_notify(&queue->wake);
   sthread_join(queue->thread);
   queue->thread = NULL;
   retro_atomic_store_release_int(&queue->stop, 0);
}
