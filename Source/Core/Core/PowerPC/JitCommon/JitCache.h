/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The blocks a JIT has compiled: where they are looked up by the dispatcher, how their exits are
 * linked to each other, and what a guest invalidation does to them. */

#ifndef CORE_POWERPC_JITCOMMON_JIT_CACHE_H
#define CORE_POWERPC_JITCOMMON_JIT_CACHE_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CodePtrMap.h"
#include "Common/CommonTypes.h"
#include "Common/MemArena.h"
#include "Common/SmallRangeSet.h"
#include "Core/PowerPC/Gekko.h"
#include "Core/PowerPC/PPCAnalyst.h"

RETRO_BEGIN_DECLS

struct jit_base;
struct jit_block;

/* Information about an exit to a known address from a block.
 * This is used to implement block linking. */
typedef struct jit_exit
{
   u8 *code; /* to be able to rewrite the exit jump */
#ifdef _M_ARM_64
   const u8 *far_code;
#endif
   u32 address;
   bool linked; /* is it already linked? */
   bool call;

   /* While the block is in the cache, the other exits to address, in a list the cache finds by it:
    * owner is the block, NULL when this exit is in no list. */
   struct jit_block *owner;
   struct jit_exit *next_to;
   struct jit_exit *prev_to;
} jit_exit_t;

/* Where the blocks' exits are kept: chunks of JIT_EXIT_CHUNK bytes, handed out in turn, kept when
 * the cache is cleared and handed out again from the first. The first JIT_EXIT_CHUNKS_START are
 * one allocation made with the cache. */
enum
{
   JIT_EXIT_CHUNK        = 256 * 1024,
   JIT_EXIT_CHUNKS_START = 32
};
typedef struct jit_exit_arena
{
   u8 **chunks;
   size_t num_chunks;
   size_t chunks_cap;
   size_t current; /* the chunk handed out from */
   size_t used;    /* bytes of it handed out */
   u8 *start;      /* the first JIT_EXIT_CHUNKS_START chunks */
} jit_exit_arena_t;

/* Code space destroyed blocks took, given back when the JIT next compiles; room for
 * JIT_CODE_RANGES_START from the start */
enum
{
   JIT_CODE_RANGES_START = 4096
};
typedef struct jit_code_range
{
   u8 *from;
   u8 *to;
} jit_code_range_t;
typedef struct jit_code_ranges
{
   jit_code_range_t *data;
   size_t count;
   size_t cap;
} jit_code_ranges_t;

/* A block's place in one macro block's list of the blocks it holds (the cache's by_range), and the
 * next of the block's own. */
typedef struct jit_range_node
{
   struct jit_block *block;
   struct jit_range_node *next_in_range;
   struct jit_range_node *prev_in_range;
   struct jit_range_node *next_of_block;
   u32 macro_block;
} jit_range_node_t;

/* A block of compiled code which corresponds to the PowerPC
 * code at a given address.
 *
 * The notion of the address of a block is a bit complicated because of the
 * way address translation works, but basically it's the combination of an
 * effective address, the address translation bits in MSR, and the physical
 * address. */
typedef struct jit_block
{
   /* Memory range this code block takes up in near and far code caches. */
   u8 *near_begin;
   u8 *near_end;
   u8 *far_begin;
   u8 *far_end;

   /* The normal entry point for the block, returned by jit_blocks_dispatch(). The dispatchers the
    * JITs generate read this and the next two. */
   u8 *normal_entry;

   /* The features that this block was compiled with support for. */
   u32 feature_flags;
   /* The effective address (PC) for the beginning of the block. */
   u32 effective_address;
   /* The physical address of the code represented by this block.
    * Various maps in the cache are indexed by this (by_address
    * and valid_lines in particular). This is useful because of
    * of the way the instruction cache works on PowerPC. */
   u32 physical_address;
   /* The number of PPC instructions represented by this block. Mostly
    * useful for logging. */
   u32 original_size;
   /* This tracks the position of this block within the fast block cache.
    * We only allow each block to have one map entry. */
   size_t fast_index;

   /* The block's exits, in the cache's arena: the list being compiled is the arena's last, and
    * grows in place; a block made in a destroyed one's place keeps its room. */
   jit_exit_t *exits;
   u32 num_exits;
   u32 exits_cap;

   /* This set stores all physical addresses of all occupied instructions. */
   small_range_set_t physical_addresses;

   /* A hash of the code it was made from, at physical_addresses taken from physical_address; 0
    * when that code was not in RAM. A guest invalidation only suspends a block with one: out of
    * the lookups and the lists by physical address, in the cache's list of those at its effective
    * address, physical_addresses where it was. The JIT takes it
    * back before it compiles that address, wherever its page is in RAM now, if the code there is
    * the same. */
   u64 code_hash;
   /* The instructions it was made from as they were fetched, which is through the emulated
    * instruction cache: where from, as runs of effective addresses, and a hash of the words. A
    * block is taken back only where a fetch would give those words now, and the fetches are
    * then made, so that the instruction cache is left as a compile would leave it. With two
    * lines of the code in one of the cache's sets the order of the fetches counts: the runs are
    * then every fetch in order, fetch_ordered. No runs: more of them than fit, and such a block
    * is not suspended. */
   u32 fetch_from[PPC_CODE_BLOCK_FETCH_RUNS];
   u32 fetch_count[PPC_CODE_BLOCK_FETCH_RUNS];
   u32 num_fetch_runs;
   u64 fetch_hash;
   bool fetch_ordered;
   /* Compiled with what profiling found of the gather pipe writes in it: an exception check
    * after them that a compile without it would not have made */
   bool learned_fifo;
   struct jit_block *next_suspended;
   struct jit_block *prev_suspended;
   /* In the cache's list of all suspended blocks, oldest first */
   struct jit_block *newer_suspended;
   struct jit_block *older_suspended;

   /* The next block at the same physical address, in the cache's list of them; the next free one
    * while this one is free. A block goes back to the cache's pool when it is destroyed, keeping
    * the room of its exits for the next block made in its place. */
   struct jit_block *next_at_address;
   /* The macro blocks it is in, one node each */
   jit_range_node_t *range_nodes;
   /* Code that runs on into the next page, in one page each side: that page's effective address
    * and the physical page it is at, which can be anywhere in RAM apart from the first */
   u32 second_page_ea;
   u32 second_page_pa;
   bool two_pages;
   bool suspended;
   bool in_use;
   /* Suspended with its entry sending whatever comes in to the dispatcher, links kept: the first
    * bytes of its code, kept here, are put back when it is taken back */
   bool entry_closed;
   /* An exit to it may have been left unlinked since it last linked those coming in */
   bool incoming_unlinked;
   u8 entry_code[8];
} jit_block_t;

CODE_PTR_MAP_DEFINE(jit_exit_lists, jit_exit_t *);
CODE_PTR_MAP_DEFINE(jit_block_lists, jit_block_t *);
CODE_PTR_MAP_DEFINE(jit_range_lists, jit_range_node_t *);

/* A bit for each 32-byte line of the whole 32-bit address space: the lines that overlap with any
 * block, to know fast that no icache invalidation is needed.
 * FIXME: Maybe we can get away with less? There isn't any actual RAM in most of this space. */
#define JIT_VALID_LINES_WORDS (1u << 22)
typedef struct jit_valid_lines
{
   /* Read by the JITs' code. 16 MiB of pages the system hands over zeroed and untouched: only the
    * pages a block sets are written. */
   u32 *words;
   /* the words set since the last clear: [lo, hi) */
   u32 lo;
   u32 hi;
} jit_valid_lines_t;

/* The size of the entry points' map is determined like this:
 * ((4 GiB guest memory space) / (4-byte alignment) * sizeof(u8*)) << (3 feature flag bits) */
#define JIT_ENTRY_POINTS_SIZE UINT64_C(0x1000000000)
#define JIT_FALLBACK_ELEMENTS 0x10000u
#define JIT_FALLBACK_MASK (JIT_FALLBACK_ELEMENTS - 1)

typedef struct jit_block_cache
{
   struct jit_base *jit;

   /* All exits of all valid blocks in a reverse way: by the address they go to, the list of the
    * exits to it (jit_exit_t's next_to). */
   jit_exit_lists_t links_to;
   /* By physical address, the list of the blocks there */
   jit_block_lists_t by_address;
   /* By effective address, the list of the blocks suspended there, newest first */
   jit_block_lists_t suspended;
   jit_block_t *oldest_suspended;
   jit_block_t *newest_suspended;
   u32 num_suspended;
   bool clearing;
   /* place_block's: where the block being placed has its code now */
   small_range_set_t placed_ranges;

   /* Where the blocks live: chunks of them, never given back while the cache is, and the free
    * ones in a list. A block made where one was destroyed allocates nothing. The first chunks
    * are one allocation made with the cache, its blocks handed out in turn: blocks_made of all
    * the chunks' have been. */
   jit_block_t **block_chunks;
   size_t num_block_chunks;
   size_t block_chunks_cap;
   size_t blocks_made;
   jit_block_t *block_start;
   jit_block_t *free_blocks;

   jit_exit_arena_t exits;

   /* By macro block, JIT_MACRO_BLOCK_SIZE bytes of physical addresses, the list of the blocks in
    * it. This is used for invalidation of memory regions. */
   jit_range_lists_t by_range;
   /* Its nodes, like the blocks */
   jit_range_node_t **node_chunks;
   size_t num_node_chunks;
   size_t node_chunks_cap;
   size_t nodes_made;
   jit_range_node_t *node_start;
   jit_range_node_t *free_nodes;

   jit_valid_lines_t valid_lines;

   /* Code space to be given back when the JIT next compiles */
   jit_code_ranges_t free_near;
   jit_code_ranges_t free_far;

   /* This contains the entry points for each block.
    * It is used by the assembly dispatcher to quickly
    * know where to jump based on pc and msr bits. */
   lazy_region_t entry_points_arena;
   u8 **entry_points;
   /* An alternative for the above but without a shm segment
    * in case the shm memory region couldn't be allocated: start_addr & mask -> block */
   jit_block_t *fallback[JIT_FALLBACK_ELEMENTS];
} jit_block_cache_t;

/* cache is all zero */
void jit_blocks_construct(jit_block_cache_t *cache, struct jit_base *jit);
void jit_blocks_destroy(jit_block_cache_t *cache);

void jit_blocks_init(jit_block_cache_t *cache);
void jit_blocks_shutdown(jit_block_cache_t *cache);
/* Every block destroyed, its code space in the ranges to free: a JIT that clears that space whole
 * drops those too */
void jit_blocks_clear(jit_block_cache_t *cache);
/* Every block suspended, its code kept: each is taken back where its code is in RAM again
 * at its address, as one the game invalidated is. For when all of RAM may have changed.
 * With what profiling found of the code forgotten, the blocks made with it go: a loaded state
 * runs as it does from a cleared cache. Kept, a compile makes what it made before. */
void jit_blocks_suspend_all(jit_block_cache_t *cache, bool forget_learned);

/* A compile: a block, its exits, and the lookups once its code is written, or the block given up
 * where there was no room for that */
jit_block_t *jit_blocks_allocate(jit_block_cache_t *cache, u32 em_address);
void jit_blocks_add_exit(jit_block_cache_t *cache, jit_block_t *block, const jit_exit_t *exit);
void jit_blocks_finalize(jit_block_cache_t *cache, jit_block_t *block, bool block_link,
      const ppc_code_block_t *code_block, const ppc_code_op_t *code_buffer);

void jit_blocks_abandon(jit_block_cache_t *cache, jit_block_t *block);

/* Get the normal entry for the block associated with the current program
 * counter, NULL where there is none. (This is the reference
 * implementation; high-performance JITs will want to use a custom
 * assembly version.) */
const u8 *jit_blocks_dispatch(jit_block_cache_t *cache);

/* The block suspended at the address whose code is there again, back in the lookups and
 * linked: what a JIT tries before it compiles */
bool jit_blocks_resume(jit_block_cache_t *cache, u32 em_address, u32 feature_flags);

void jit_blocks_invalidate_icache(jit_block_cache_t *cache, u32 address, u32 length, bool forced);
void jit_blocks_invalidate_icache_line(jit_block_cache_t *cache, u32 address);

static INLINE void jit_blocks_clear_ranges_to_free(jit_block_cache_t *cache)
{
   cache->free_near.count = 0;
   cache->free_far.count  = 0;
}

RETRO_END_DECLS

#endif
