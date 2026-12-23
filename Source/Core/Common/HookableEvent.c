/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/HookableEvent.h"

#include <stddef.h>
#include <stdlib.h>

#include <retro_atomic.h>

#include "Common/CallGate.h"
#include "Common/Quiesce.h"

struct hook_listener
{
   quiesce_node_t node; /* first: free_node frees the whole by it */
   event_hook_fn callback;
   void *user;
   call_gate_t gate;
};

/* The listeners, an immutable array replaced whole on every register and
 * remove */
struct hook_list
{
   quiesce_node_t node; /* first, as above */
   size_t count;
   struct hook_listener *items[1]; /* count of them */
};

/* Counted: the event holds it, and each hook */
struct hook_storage
{
   quiesce_t quiesce;
   retro_atomic_ptr_t list; /* struct hook_list */
   retro_atomic_int_t refs;
};

static void free_node(quiesce_node_t *node)
{
   free(node);
}

static void hook_storage_release(struct hook_storage *storage)
{
   struct hook_list *list;
   size_t i;

   if (retro_atomic_fetch_sub_int(&storage->refs, 1) != 1)
      return;
   quiesce_deinit(&storage->quiesce);
   list = (struct hook_list*)retro_atomic_load_acquire_ptr(&storage->list);
   if (list)
   {
      for (i = 0; i < list->count; i++)
         free(list->items[i]);
      free(list);
   }
   free(storage);
}

/* Publishes the list with remove taken out and add put in; false where there
 * is no memory for one, the old one staying */
static bool hook_storage_replace(struct hook_storage *storage,
      const struct hook_listener *remove, struct hook_listener *add)
{
   bool replaced = false;

   quiesce_enter(&storage->quiesce);
   while (!replaced)
   {
      void *cur             = retro_atomic_load_acquire_ptr(&storage->list);
      struct hook_list *old = (struct hook_list*)cur;
      const size_t count    = old ? old->count : 0;
      size_t n              = 0;
      size_t i;
      struct hook_list *next = (struct hook_list*)calloc(1,
            sizeof(*next) + count * sizeof(next->items[0]));

      if (!next)
         break;
      for (i = 0; i < count; i++)
      {
         if (old->items[i] != remove)
            next->items[n++] = old->items[i];
      }
      if (add)
         next->items[n++] = add;
      next->count = n;
      if (!retro_atomic_cas_ptr(&storage->list, cur, next))
      {
         free(next);
         continue;
      }
      if (old)
         quiesce_retire(&storage->quiesce, &old->node, free_node);
      replaced = true;
   }
   quiesce_exit(&storage->quiesce);
   return replaced;
}

void hookable_event_init(hookable_event_t *event)
{
   event->storage = (struct hook_storage*)calloc(1, sizeof(*event->storage));
   if (!event->storage)
      return;
   quiesce_init(&event->storage->quiesce);
   retro_atomic_ptr_init(&event->storage->list, NULL);
   retro_atomic_int_init(&event->storage->refs, 1);
}

void hookable_event_free(hookable_event_t *event)
{
   if (event->storage)
      hook_storage_release(event->storage);
   event->storage = NULL;
}

void hookable_event_trigger(hookable_event_t *event, void *arg)
{
   struct hook_storage *const storage = event->storage;
   const struct hook_list *list;
   size_t i;

   if (!storage)
      return;
   quiesce_enter(&storage->quiesce);
   list = (const struct hook_list*)retro_atomic_load_acquire_ptr(&storage->list);
   for (i = 0; list && i < list->count; i++)
   {
      struct hook_listener *const listener = list->items[i];
      call_gate_frame_t frame;
      if (!call_gate_enter(&listener->gate, &frame))
         continue;
      listener->callback(listener->user, arg);
      call_gate_exit(&listener->gate, &frame);
   }
   quiesce_exit(&storage->quiesce);
}

bool event_hook_register(event_hook_t *hook, hookable_event_t *event,
      event_hook_fn callback, void *user)
{
   struct hook_storage *const storage = event->storage;
   struct hook_listener *listener;

   event_hook_remove(hook);
   if (!storage)
      return false;
   listener = (struct hook_listener*)calloc(1, sizeof(*listener));
   if (!listener)
      return false;
   listener->callback = callback;
   listener->user     = user;
   if (!hook_storage_replace(storage, NULL, listener))
   {
      free(listener);
      return false;
   }
   retro_atomic_fetch_add_int(&storage->refs, 1);
   hook->storage  = storage;
   hook->listener = listener;
   return true;
}

void event_hook_remove(event_hook_t *hook)
{
   struct hook_storage *const storage = hook->storage;
   bool removed;

   if (!storage)
      return;
   removed = hook_storage_replace(storage, hook->listener, NULL);
   call_gate_close(&hook->listener->gate);
   /* still in the list, it is freed with that */
   if (removed)
      quiesce_retire(&storage->quiesce, &hook->listener->node, free_node);
   hook->storage  = NULL;
   hook->listener = NULL;
   hook_storage_release(storage);
}
