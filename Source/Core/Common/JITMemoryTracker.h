/* Copyright 2022 DolphiniOS Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_JITMEMORYTRACKER_H
#define COMMON_JITMEMORYTRACKER_H

#include <stddef.h>

#include <retro_atomic.h>
#include <retro_common_api.h>

#include "Common/Quiesce.h"

RETRO_BEGIN_DECLS

/* JIT regions whose write and execute permissions are switched by hand, with nesting: on iOS
 * without a dual mapping. A zeroed tracker is empty. */
#define COMMON_JIT_TRACKER_MAX_REGIONS 64

typedef struct common_jit_tracker
{
   /* common_jit_region_t pointers, read inside quiesce */
   retro_atomic_ptr_t regions[COMMON_JIT_TRACKER_MAX_REGIONS];
   quiesce_t quiesce;
} common_jit_tracker_t;

void common_jit_tracker_register(common_jit_tracker_t *tracker, void *ptr, size_t size);
void common_jit_tracker_unregister(common_jit_tracker_t *tracker, void *ptr);

/* For the region holding ptr: the first enable makes it writable and not executable, the last
 * disable executable and not writable */
void common_jit_tracker_write_enable_execute_disable(common_jit_tracker_t *tracker, void *ptr);
void common_jit_tracker_write_disable_execute_enable(common_jit_tracker_t *tracker, void *ptr);

RETRO_END_DECLS

#endif
