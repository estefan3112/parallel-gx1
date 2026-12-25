/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_PPC_CACHE_H
#define CORE_POWERPC_PPC_CACHE_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"

RETRO_BEGIN_DECLS

struct jit_interface;
struct memory_manager;
struct pointer_wrap;
struct ppc_state;

#define PPC_CACHE_SETS 128u
#define PPC_CACHE_WAYS 8u
/* The size of a cache block, in words */
#define PPC_CACHE_BLOCK_SIZE 8u

/* A cache of the CPU: its blocks, and where each block of memory is in it. All zeroes, with
 * ppc_cache_construct(), is an empty one with no tables yet. */
typedef struct ppc_cache
{
   u32 data[PPC_CACHE_SETS][PPC_CACHE_WAYS][PPC_CACHE_BLOCK_SIZE];

   /* Stores the 32-byte aligned address of the start of each cache block. This consists of the
    * cache set and tag. Real hardware only needs to store the tag, but also including the set
    * simplifies debugging and getting the actual address in the cache, without changing behavior
    * (as the set portion of the address is by definition the same for all addresses in a set). */
   u32 addrs[PPC_CACHE_SETS][PPC_CACHE_WAYS];

   u8 plru[PPC_CACHE_SETS];
   u8 valid[PPC_CACHE_SETS];
   u8 modified[PPC_CACHE_SETS];

   /* Note: This is only for performance purposes; this same data could be computed at runtime
    * from the tags and valid fields (and that's how it's done on the actual cache)
    * Each 32-byte block's way + 1, 0 where it is not cached: the tables, in one block of pages,
    * start as the system's zeroed pages, touched only where a block is cached. */
   u8 *lookup_table;
   u8 *lookup_table_ex;
   u8 *lookup_table_vmem;
   size_t lookup_size;
} ppc_cache_t;

/* The instruction cache: a cache, and whether the setting turns it off */
typedef struct ppc_icache
{
   ppc_cache_t cache;
   size_t config_callback_id;
   bool has_config_callback;
   bool disable_icache;
} ppc_icache_t;

void ppc_cache_construct(ppc_cache_t *cache);
/* its tables freed */
void ppc_cache_destroy(ppc_cache_t *cache);

void ppc_cache_store(ppc_cache_t *cache, struct memory_manager *memory, u32 addr);
void ppc_cache_invalidate(ppc_cache_t *cache, struct memory_manager *memory, u32 addr);
void ppc_cache_flush(ppc_cache_t *cache, struct memory_manager *memory, u32 addr);
void ppc_cache_flush_all(ppc_cache_t *cache, struct memory_manager *memory);

/* With locked, what is not in the cache stays out of it */
void ppc_cache_read(ppc_cache_t *cache, struct memory_manager *memory, u32 addr, void *buffer,
      u32 len, bool locked);
void ppc_cache_write(ppc_cache_t *cache, struct memory_manager *memory, u32 addr,
      const void *buffer, u32 len, bool locked);

void ppc_cache_init(ppc_cache_t *cache, struct memory_manager *memory);
void ppc_cache_reset(ppc_cache_t *cache, struct memory_manager *memory);

void ppc_cache_do_state(ppc_cache_t *cache, struct memory_manager *memory,
      struct pointer_wrap *p);

void ppc_icache_construct(ppc_icache_t *icache);
/* its tables freed and its setting no longer followed */
void ppc_icache_destroy(ppc_icache_t *icache);
void ppc_icache_init(ppc_icache_t *icache, struct memory_manager *memory);
/* addr is an instruction's: aligned */
u32 ppc_icache_read_instruction(ppc_icache_t *icache, struct memory_manager *memory,
      const struct ppc_state *ppc_state, u32 addr);
/* What ppc_icache_read_instruction would give, with the cache left as it is */
u32 ppc_icache_peek_instruction(const ppc_icache_t *icache, struct memory_manager *memory,
      const struct ppc_state *ppc_state, u32 addr);
/* These have the JIT read the instructions again too: those in the cache set of addr, or all */
void ppc_icache_invalidate(ppc_icache_t *icache, struct memory_manager *memory,
      struct jit_interface *jit_interface, u32 addr);
void ppc_icache_reset(ppc_icache_t *icache, struct memory_manager *memory,
      struct jit_interface *jit_interface);

RETRO_END_DECLS

#endif
