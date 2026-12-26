/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VIDEOCOMMON_ASYNC_SHADER_COMPILER_H
#define VIDEOCOMMON_ASYNC_SHADER_COMPILER_H

#include <boolean.h>
#include <queues/mpsc_stack.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"

RETRO_BEGIN_DECLS

/* The threads shaders and pipelines compile on, off the video thread, and what waits for them.
 * Everything here is the video thread's to call. */

/* A shader or pipeline to compile. The owner embeds this first in its own item and keeps the
 * items; the compiler only moves them between its queues. */
struct async_shader_work
{
   mpsc_stack_node_t link; /* first: a drained chain is cast back */
   /* on a worker thread, or on the video thread when there are none */
   void (*compile)(struct async_shader_work *work);
   /* on the video thread: takes the item back, to insert what it compiled and release it, or to
    * queue it again */
   void (*retrieve)(struct async_shader_work *work);
   /* on the video thread: takes the item back unretrieved */
   void (*discard)(struct async_shader_work *work);
   u32 priority;
   u32 seq; /* the order queued, among equal priorities */
};

void async_shader_compiler_init(void);
/* With the workers stopped. What still waits goes back to its owner. */
void async_shader_compiler_free(void);

/* Queues an item for the workers: the lower the priority, the sooner it is compiled */
void async_shader_compiler_queue(struct async_shader_work *work, u32 priority);
/* Hands the items compiled since back to their owner */
void async_shader_compiler_retrieve(void);
/* Whether items wait or are being compiled, and whether some are to be retrieved */
bool async_shader_compiler_has_pending(void);
bool async_shader_compiler_has_completed(void);
/* Gives back every item, compiled or not */
void async_shader_compiler_clear(void);
/* Until every queued item is compiled; false when the core stops first */
bool async_shader_compiler_wait(void);

/* Without workers, queued items wait and each retrieval compiles a few of them, for a backend
 * whose compiles only start work the driver does on threads of its own (its pipelines then tell
 * when they are ready, gfx_pipeline_is_ready). */
void async_shader_compiler_set_deferred(bool deferred);
bool async_shader_compiler_is_deferred(void);

/* So many workers, or as many as there can be */
void async_shader_compiler_resize(u32 num_workers);
bool async_shader_compiler_has_workers(void);
void async_shader_compiler_stop(void);

RETRO_END_DECLS

#endif
