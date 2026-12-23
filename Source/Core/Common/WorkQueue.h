/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_WORKQUEUE_H
#define COMMON_WORKQUEUE_H

#include <stddef.h>

#include <boolean.h>
#include <queues/mpsc_stack.h>
#include <retro_atomic.h>
#include <retro_common_api.h>
#include <rthreads/retro_eventcount.h>
#include <rthreads/rthreads.h>

RETRO_BEGIN_DECLS

/* A worker thread fed by a lock-free queue, one item after the other in the
 * order they were pushed. An item is written where the queue keeps it, and
 * handed to the worker there: nothing copies it on the way.
 *
 * One thread produces, but for items kept apart (work_queue_keep_item), and
 * pushing never blocks. The control calls (start,
 * cancel, shutdown, wait) are made from one thread. */

/* item is the queue's: gone once this returns */
typedef void (*work_queue_fn)(void *user, void *item);

struct work_queue_node;

typedef struct work_queue
{
   sthread_t *thread;
   work_queue_fn run;
   void *user;
   size_t item_size;
   char name[32];

   mpsc_stack_t items;
   mpsc_stack_t done_nodes;                /* from the worker, for the producer to fill again */
   struct work_queue_node *producer_nodes; /* what the producer took of those */

   retro_eventcount_t wake;
   retro_eventcount_t progress;
   retro_atomic_size_t pushed;
   retro_atomic_size_t done;
   retro_atomic_size_t cancel_to;          /* the items pushed up to here are dropped */
   retro_atomic_int_t stop;
} work_queue_t;

void work_queue_init(work_queue_t *queue, size_t item_size);
/* Shuts the worker down first */
void work_queue_free(work_queue_t *queue);

/* A thread called name calls run(user, item) for each item, those pushed
 * before included. Only while there is none; false where there cannot be. */
bool work_queue_start(work_queue_t *queue, const char *name, work_queue_fn run, void *user);

/* Producer: memory for count items queued at once, so pushing that deep takes
 * none. False where there is less. */
bool work_queue_reserve(work_queue_t *queue, size_t count);

/* Producer: where the next item is written, for work_queue_push to queue it.
 * Never NULL while the worker runs: without memory for one more, it waits for
 * one to be done with. */
void *work_queue_item(work_queue_t *queue);
void work_queue_push(work_queue_t *queue, void *item);

/* An item its maker keeps, freed with work_queue_drop_item once the queue is
 * shut down: any thread may write and push it, again once the worker has
 * begun on it. NULL without memory. */
void *work_queue_keep_item(work_queue_t *queue);
void work_queue_drop_item(void *item);

/* Returns once every item pushed is done; at once without a worker */
void work_queue_wait(work_queue_t *queue);
/* As work_queue_wait, but the items not begun are dropped */
void work_queue_cancel(work_queue_t *queue);
/* Returns once every item pushed is done and the worker gone */
void work_queue_shutdown(work_queue_t *queue);

RETRO_END_DECLS

#endif
