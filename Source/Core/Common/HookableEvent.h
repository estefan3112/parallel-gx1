/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_HOOKABLEEVENT_H
#define COMMON_HOOKABLEEVENT_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* An event other code hangs callbacks on. Triggering takes no lock, on any
 * thread; what a trigger passes on is the event's own to define, NULL where
 * there is nothing. */
typedef void (*event_hook_fn)(void *user, void *arg);

struct hook_storage;
struct hook_listener;

typedef struct hookable_event
{
   struct hook_storage *storage;
} hookable_event_t;

/* What a registered callback's owner holds; zeros where it has none. It may
 * outlive its event. */
typedef struct event_hook
{
   struct hook_storage  *storage;
   struct hook_listener *listener;
} event_hook_t;

void hookable_event_init(hookable_event_t *event);
void hookable_event_free(hookable_event_t *event);

/* Calls what is registered. One registered from inside a callback is first
 * called by the next trigger. */
void hookable_event_trigger(hookable_event_t *event, void *arg);

/* hook lets go of what it had, and has the event call callback(user, arg) */
bool event_hook_register(event_hook_t *hook, hookable_event_t *event,
      event_hook_fn callback, void *user);

/* Removed from inside its callback, it is not called again; while another
 * thread is inside the callback, this waits for that call to return. Does
 * nothing without one. */
void event_hook_remove(event_hook_t *hook);

RETRO_END_DECLS

#endif
