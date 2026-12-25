/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_JIT64COMMON_CONSTANT_POOL_H
#define CORE_POWERPC_JIT64COMMON_CONSTANT_POOL_H

#include <stddef.h>

#include <retro_common_api.h>

#include "Common/CodePtrMap.h"
#include "Common/CommonTypes.h"

RETRO_BEGIN_DECLS

#define CONST_POOL_SIZE (1024 * 32)
#define CONST_POOL_ALIGNMENT 16

typedef struct constant_pool_info
{
   void *location; /* NULL while not copied */
   size_t size;
} constant_pool_info_t;

CODE_PTR_MAP_DEFINE(constant_pool_infos, constant_pool_info_t);

/* Constants are copied into this pool so that they live at a memory location
 * that is close to the code that references it. This ensures that the 32-bit
 * limitation on RIP addressing is not an issue. All zero is a pool without memory. */
typedef struct constant_pool
{
   u8 *region;
   size_t region_size;
   size_t used;
   /* made with the pool, as large as a full pool needs (each constant takes CONST_POOL_ALIGNMENT
    * bytes at least), so copying one in allocates nothing */
   constant_pool_infos_t infos;
} constant_pool_t;

/* The memory is the caller's, aligned to CONST_POOL_ALIGNMENT */
void constant_pool_init(constant_pool_t *pool, void *memory, size_t size);
void constant_pool_free(constant_pool_t *pool);
/* Forgets the copies: the code that reads them is gone */
void constant_pool_clear(constant_pool_t *pool);

/* Copies the value into the pool if it doesn't exist. Returns a pointer
 * to existing values if they were already copied. Pointer equality is
 * used to determine if two constants are the same. */
const u8 *constant_pool_get(constant_pool_t *pool, const void *value, size_t size);

RETRO_END_DECLS

#endif
