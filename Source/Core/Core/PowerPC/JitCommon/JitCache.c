/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/JitCommon/JitCache.h"

#include <stdlib.h>
#include <string.h>

#include "Common/CommonTypes.h"
#include "Common/JitRegister.h"
#include "Common/MemoryUtil.h"
#include "Core/Config/MainSettings.h"
#include "Core/HW/Memmap.h"
#include "Core/PowerPC/JitCommon/JitBase.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PPCSymbolDB.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/SystemC.h"

/* A page's offset bits */
#define PAGE_OFFSET_MASK ((u32)PPC_HW_PAGE_MASK)

/* Blocks and macro blocks' nodes in a chunk, and the chunks of the first allocation */
#define BLOCK_CHUNK 1024
#define BLOCK_CHUNKS_START 32
#define NODE_CHUNK 4096
#define NODE_CHUNKS_START 16

#define MACRO_BLOCK_SIZE 0x100u
#define MACRO_BLOCK_MASK (~(MACRO_BLOCK_SIZE - 1))

/* The versions of the code at one effective address kept suspended, and the blocks suspended
 * in all: past that the oldest are destroyed, so their code space is used again */
#define SUSPENDED_VERSIONS 3
#define SUSPENDED_BLOCKS 16384

/* An address as the key of a code address map */
static INLINE const void *address_key(u32 address)
{
   return (const void*)(uintptr_t)address;
}

/* Allocations here can't be done without */
static void *check(void *allocated)
{
   if (!allocated)
      abort();
   return allocated;
}

/* chunks, a table of pointers, with room for one more */
static void *grow_chunks(void *chunks, size_t num_chunks, size_t *cap)
{
   if (num_chunks < *cap)
      return chunks;
   *cap = *cap ? *cap * 2 : 8;
   return check(realloc(chunks, *cap * sizeof(void*)));
}

/* ---- The exits' arena */

static INLINE size_t align_exits(size_t bytes)
{
   return (bytes + 15) & ~(size_t)15;
}

/* bytes from the arena, 16-aligned; a new chunk once the one handed out from is used up */
static void *exit_arena_alloc(jit_exit_arena_t *arena, size_t bytes)
{
   void *region;
   bytes = align_exits(bytes);
   if (bytes > JIT_EXIT_CHUNK)
      abort();
   if (!arena->num_chunks || arena->used + bytes > JIT_EXIT_CHUNK)
   {
      if (arena->num_chunks)
         arena->current++;
      arena->used = 0;
      if (arena->current == arena->num_chunks)
      {
         arena->chunks = (u8**)grow_chunks(arena->chunks, arena->num_chunks, &arena->chunks_cap);
         arena->chunks[arena->num_chunks++] = (u8*)check(malloc(JIT_EXIT_CHUNK));
      }
   }
   region       = arena->chunks[arena->current] + arena->used;
   arena->used += bytes;
   return region;
}

/* region, old_bytes long, made new_bytes long where it is: when it is the last handed out and
 * its chunk has the room */
static bool exit_arena_extend(jit_exit_arena_t *arena, const void *region, size_t old_bytes,
      size_t new_bytes)
{
   const u8 *chunk = arena->num_chunks ? arena->chunks[arena->current] : NULL;
   old_bytes       = align_exits(old_bytes);
   new_bytes       = align_exits(new_bytes);
   if (     !chunk || (const u8*)region + old_bytes != chunk + arena->used
         || arena->used - old_bytes + new_bytes > JIT_EXIT_CHUNK)
      return false;
   arena->used = arena->used - old_bytes + new_bytes;
   return true;
}

void jit_blocks_add_exit(jit_block_cache_t *cache, jit_block_t *block, const jit_exit_t *exit)
{
   jit_exit_t *added;
   if (block->num_exits == block->exits_cap)
   {
      const u32 cap = block->exits_cap ? block->exits_cap * 2 : 8;
      if (!block->exits || !exit_arena_extend(&cache->exits, block->exits,
            block->exits_cap * sizeof(*exit), cap * sizeof(*exit)))
      {
         jit_exit_t *moved = (jit_exit_t*)exit_arena_alloc(&cache->exits, cap * sizeof(*exit));
         if (block->num_exits)
            memcpy(moved, block->exits, block->num_exits * sizeof(*exit));
         block->exits = moved;
      }
      block->exits_cap = cap;
   }
   added          = &block->exits[block->num_exits++];
   *added         = *exit;
   added->owner   = NULL;
   added->next_to = NULL;
   added->prev_to = NULL;
}

/* ---- The code space to free */

static void code_ranges_init(jit_code_ranges_t *ranges)
{
   ranges->data  = (jit_code_range_t*)malloc(JIT_CODE_RANGES_START * sizeof(*ranges->data));
   ranges->count = 0;
   ranges->cap   = ranges->data ? JIT_CODE_RANGES_START : 0;
}

/* With join, where the code is one region: a range next to the last one pushed joins it, so the
 * blocks of a whole cache being cleared, made one after the other, take a few ranges and not one
 * each. */
static void code_ranges_push(jit_code_ranges_t *ranges, u8 *from, u8 *to, bool join)
{
   if (from == to)
      return;
   if (join && ranges->count)
   {
      jit_code_range_t *last = &ranges->data[ranges->count - 1];
      if (last->to == from)
      {
         last->to = to;
         return;
      }
      if (last->from == to)
      {
         last->from = from;
         return;
      }
   }
   if (ranges->count == ranges->cap)
   {
      ranges->cap  = ranges->cap ? ranges->cap * 2 : JIT_CODE_RANGES_START;
      ranges->data = (jit_code_range_t*)check(
            realloc(ranges->data, ranges->cap * sizeof(*ranges->data)));
   }
   ranges->data[ranges->count].from = from;
   ranges->data[ranges->count].to   = to;
   ranges->count++;
}

/* ---- The lines with blocks */

static INLINE void valid_lines_set(jit_valid_lines_t *lines, u32 line)
{
   const u32 word      = line / 32;
   lines->words[word] |= 1u << (line % 32);
   if (word < lines->lo)
      lines->lo = word;
   if (word >= lines->hi)
      lines->hi = word + 1;
}

static INLINE void valid_lines_reset(jit_valid_lines_t *lines, u32 line)
{
   lines->words[line / 32] &= ~(1u << (line % 32));
}

/* only the words set since the last: the rest are zero already */
static void valid_lines_clear(jit_valid_lines_t *lines)
{
   if (lines->lo < lines->hi)
      memset(lines->words + lines->lo, 0, sizeof(u32) * (lines->hi - lines->lo));
   lines->lo = JIT_VALID_LINES_WORDS;
   lines->hi = 0;
}

/* Those the block's code is in */
static void valid_lines_set_block(jit_valid_lines_t *lines, const jit_block_t *block)
{
   u32 r, i;
   for (r = 0; r < block->physical_addresses.count; r++)
   {
      const small_range_t *range = &block->physical_addresses.ranges[r];
      for (i = range->from & ~31u; i < range->to; i += 32)
         valid_lines_set(lines, i / 32);
   }
}

/* ---- What the JIT this is does to the code it wrote */

/* The exit made to go to dest, or for NULL to the dispatcher */
static void write_link(jit_block_cache_t *cache, const jit_exit_t *exit, const jit_block_t *dest)
{
#if defined(_M_X86_64)
   if (cache->jit->core.kind == CPU_CORE_JIT64)
      jit64_write_link(cache->jit, exit, dest);
#elif defined(_M_ARM_64)
   if (cache->jit->core.kind == CPU_CORE_JITARM64)
      jit_arm64_write_link(cache->jit, exit, dest);
#else
   (void)cache;
   (void)exit;
   (void)dest;
#endif
}

/* The block's entry made to stop whatever would still run it */
static void write_destroyed(jit_block_cache_t *cache, const jit_block_t *block)
{
   switch (cache->jit->core.kind)
   {
      case CPU_CORE_CACHED_INTERPRETER:
         cached_interp_write_destroyed(block);
         break;
#ifdef _M_X86_64
      case CPU_CORE_JIT64:
         jit64_write_destroyed(block);
         break;
#endif
#ifdef _M_ARM_64
      case CPU_CORE_JITARM64:
         jit_arm64_write_destroyed(cache->jit, block);
         break;
#endif
   }
}

/* The block's entry sent to the dispatcher, the code there kept; false, nothing done, for a JIT
 * that cannot */
static bool write_close_entry(jit_block_cache_t *cache, jit_block_t *block)
{
#ifdef _M_X86_64
   if (cache->jit->core.kind == CPU_CORE_JIT64)
   {
      jit64_write_close_entry(cache->jit, block);
      block->entry_closed = true;
      return true;
   }
#else
   (void)cache;
   (void)block;
#endif
   return false;
}

static void write_open_entry(jit_block_cache_t *cache, jit_block_t *block)
{
#ifdef _M_X86_64
   if (cache->jit->core.kind == CPU_CORE_JIT64)
      jit64_write_open_entry(block);
#else
   (void)cache;
#endif
   block->entry_closed = false;
}

/* ---- The pool of blocks */

static INLINE jit_block_t *block_at(const jit_block_cache_t *cache, size_t index)
{
   return &cache->block_chunks[index / BLOCK_CHUNK][index % BLOCK_CHUNK];
}

static jit_block_t *take_block(jit_block_cache_t *cache)
{
   jit_block_t *block = cache->free_blocks;
   if (block)
      cache->free_blocks = block->next_at_address;
   else
   {
      /* a new one, all zero */
      if (cache->blocks_made == cache->num_block_chunks * BLOCK_CHUNK)
      {
         cache->block_chunks = (jit_block_t**)grow_chunks(cache->block_chunks,
               cache->num_block_chunks, &cache->block_chunks_cap);
         cache->block_chunks[cache->num_block_chunks++] =
            (jit_block_t*)check(calloc(BLOCK_CHUNK, sizeof(jit_block_t)));
      }
      block = block_at(cache, cache->blocks_made++);
   }
   block->next_at_address = NULL;
   block->in_use          = true;
   return block;
}

static void release_block(jit_block_cache_t *cache, jit_block_t *block)
{
   block->in_use          = false;
   block->next_at_address = cache->free_blocks;
   cache->free_blocks     = block;
}

/* ---- The lists by physical address and macro block */

static void add_to_macro_block(jit_block_cache_t *cache, jit_block_t *block, u32 macro_block)
{
   jit_range_node_t *node;
   jit_range_node_t **head;
   /* once in each */
   for (node = block->range_nodes; node; node = node->next_of_block)
   {
      if (node->macro_block == macro_block)
         return;
   }
   node = cache->free_nodes;
   if (node)
      cache->free_nodes = node->next_of_block;
   else
   {
      if (cache->nodes_made == cache->num_node_chunks * NODE_CHUNK)
      {
         cache->node_chunks = (jit_range_node_t**)grow_chunks(cache->node_chunks,
               cache->num_node_chunks, &cache->node_chunks_cap);
         cache->node_chunks[cache->num_node_chunks++] =
            (jit_range_node_t*)check(malloc(NODE_CHUNK * sizeof(jit_range_node_t)));
      }
      node = &cache->node_chunks[cache->nodes_made / NODE_CHUNK][cache->nodes_made % NODE_CHUNK];
      cache->nodes_made++;
   }

   head                = jit_range_lists_get(&cache->by_range, address_key(macro_block));
   node->block         = block;
   node->macro_block   = macro_block;
   node->prev_in_range = NULL;
   node->next_in_range = *head;
   if (*head)
      (*head)->prev_in_range = node;
   *head               = node;
   node->next_of_block = block->range_nodes;
   block->range_nodes  = node;
}

/* Those the block's code is in */
static void add_to_macro_blocks(jit_block_cache_t *cache, jit_block_t *block)
{
   u32 r, i;
   for (r = 0; r < block->physical_addresses.count; r++)
   {
      const small_range_t *range = &block->physical_addresses.ranges[r];
      for (i = range->from & MACRO_BLOCK_MASK; i < range->to; i += MACRO_BLOCK_SIZE)
         add_to_macro_block(cache, block, i);
   }
}

static void leave_macro_blocks(jit_block_cache_t *cache, jit_block_t *block)
{
   jit_range_node_t *node = block->range_nodes;
   while (node)
   {
      jit_range_node_t *next = node->next_of_block;
      if (node->prev_in_range)
         node->prev_in_range->next_in_range = node->next_in_range;
      else
      {
         jit_range_node_t **head =
            jit_range_lists_find(&cache->by_range, address_key(node->macro_block));
         if (head && *head == node)
            *head = node->next_in_range;
      }
      if (node->next_in_range)
         node->next_in_range->prev_in_range = node->prev_in_range;
      node->next_of_block = cache->free_nodes;
      cache->free_nodes   = node;
      node                = next;
   }
   block->range_nodes = NULL;
}

/* last in its address's list: the first made is found first */
static void add_at_address(jit_block_cache_t *cache, jit_block_t *block)
{
   jit_block_t **at =
      jit_block_lists_get(&cache->by_address, address_key(block->physical_address));
   while (*at)
      at = &(*at)->next_at_address;
   *at                    = block;
   block->next_at_address = NULL;
}

/* Out of the cache's lists by physical address, if it is in them */
static void leave_physical_lists(jit_block_cache_t *cache, jit_block_t *block)
{
   jit_block_t **at =
      jit_block_lists_find(&cache->by_address, address_key(block->physical_address));
   for (; at && *at; at = &(*at)->next_at_address)
   {
      if (*at == block)
      {
         *at = block->next_at_address;
         break;
      }
   }
   leave_macro_blocks(cache, block);
}

/* ---- The lookups */

static INLINE size_t get_fast_index(const jit_block_cache_t *cache, u32 address,
      u32 feature_flags)
{
   if (cache->entry_points)
      return ((size_t)feature_flags << 30) | (address >> 2);
   return (address >> 2) & JIT_FALLBACK_MASK;
}

static void enter_lookup(jit_block_cache_t *cache, jit_block_t *block)
{
   const size_t index =
      get_fast_index(cache, block->effective_address, block->feature_flags);
   if (cache->entry_points)
   {
      lazy_region_ensure_page_writable(&cache->entry_points_arena, index * sizeof(u8*));
      cache->entry_points[index] = block->normal_entry;
   }
   else
      cache->fallback[index] = block;
   block->fast_index = index;
}

static void leave_lookup(jit_block_cache_t *cache, const jit_block_t *block)
{
   if (cache->entry_points)
   {
      if (cache->entry_points[block->fast_index] == block->normal_entry)
         cache->entry_points[block->fast_index] = NULL;
   }
   else if (cache->fallback[block->fast_index] == block)
      cache->fallback[block->fast_index] = NULL;
}

/* The physical address the code at the effective address is at, false when it does not translate */
static bool translate_code_address(const jit_block_cache_t *cache, u32 address, u32 feature_flags,
      u32 *physical_address)
{
   if (feature_flags & FEATURE_FLAG_MSR_IR)
   {
      const mmu_translation_t translated =
         mmu_jit_cache_translate_address(cache->jit->m_mmu, address);
      if (!translated.valid)
         return false;
      *physical_address = translated.address;
      return true;
   }
   *physical_address = address;
   return true;
}

/* The block that runs at the effective address, its code at the physical address */
static jit_block_t *find_block(const jit_block_cache_t *cache, u32 address, u32 physical_address,
      u32 feature_flags)
{
   jit_block_t *const *head =
      jit_block_lists_find(&cache->by_address, address_key(physical_address));
   jit_block_t *b = head ? *head : NULL;
   for (; b; b = b->next_at_address)
   {
      if (     b->effective_address == address && b->feature_flags == feature_flags
            && !b->suspended)
         break;
   }
   return b;
}

/* The slow but accurate way; NULL if there is no such block */
static jit_block_t *find_block_from_start(const jit_block_cache_t *cache, u32 address,
      u32 feature_flags)
{
   u32 physical_address;
   if (!translate_code_address(cache, address, feature_flags, &physical_address))
      return NULL;
   return find_block(cache, address, physical_address, feature_flags);
}

/* ---- Links between blocks */

/* An exit to the effective address left unlinked: the blocks suspended there link those coming in
 * when they are taken back */
static void note_unlinked_exits(jit_block_cache_t *cache, u32 address, u32 feature_flags)
{
   jit_block_t *const *head = jit_block_lists_find(&cache->suspended, address_key(address));
   jit_block_t *b           = head ? *head : NULL;
   for (; b; b = b->next_suspended)
   {
      if (b->feature_flags == feature_flags)
         b->incoming_unlinked = true;
   }
}

static void link_exits(jit_block_cache_t *cache, jit_block_t *block)
{
   u32 i;
   for (i = 0; i < block->num_exits; i++)
   {
      jit_exit_t *e = &block->exits[i];
      if (!e->linked)
      {
         const jit_block_t *dest =
            find_block_from_start(cache, e->address, block->feature_flags);
         if (dest)
         {
            write_link(cache, e, dest);
            e->linked = true;
         }
         else
            note_unlinked_exits(cache, e->address, block->feature_flags);
      }
   }
}

static jit_exit_t *get_exits_to(const jit_block_cache_t *cache, const jit_block_t *block)
{
   jit_exit_t *const *head =
      jit_exit_lists_find(&cache->links_to, address_key(block->effective_address));
   return head ? *head : NULL;
}

static void link_incoming(jit_block_cache_t *cache, jit_block_t *block)
{
   jit_exit_t *e            = get_exits_to(cache, block);
   block->incoming_unlinked = false;

   /* each unlinked exit here of a block that can run goes to this block; its owner's other exits
    * were linked when it or their blocks came */
   for (; e; e = e->next_to)
   {
      if (     e->linked || e->owner->suspended
            || block->feature_flags != e->owner->feature_flags)
         continue;
      write_link(cache, e, block);
      e->linked = true;
   }
}

/* true when it unlinked an exit to it */
static bool unlink_block(jit_block_cache_t *cache, const jit_block_t *block)
{
   bool unlinked = false;
   jit_exit_t *e;
   u32 i;

   /* Unlink all exits of this block. */
   for (i = 0; i < block->num_exits; i++)
      write_link(cache, &block->exits[i], NULL);

   /* Unlink all exits of other blocks which points to this block */
   for (e = get_exits_to(cache, block); e; e = e->next_to)
   {
      if (e->owner->feature_flags != block->feature_flags)
         continue;
      write_link(cache, e, NULL);
      e->linked = false;
      unlinked  = true;
   }
   return unlinked;
}

/* The block's exits in the lists of those to each address, and out of them */
static void enter_exit_lists(jit_block_cache_t *cache, jit_block_t *block)
{
   u32 i;
   for (i = 0; i < block->num_exits; i++)
   {
      jit_exit_t *e     = &block->exits[i];
      jit_exit_t **head = jit_exit_lists_get(&cache->links_to, address_key(e->address));
      e->owner          = block;
      e->prev_to        = NULL;
      e->next_to        = *head;
      if (*head)
         (*head)->prev_to = e;
      *head = e;
   }
}

static void leave_exit_lists(jit_block_cache_t *cache, jit_block_t *block)
{
   u32 i;
   for (i = 0; i < block->num_exits; i++)
   {
      jit_exit_t *e = &block->exits[i];
      if (!e->owner)
         continue;
      if (e->prev_to)
         e->prev_to->next_to = e->next_to;
      else
      {
         jit_exit_t **head = jit_exit_lists_find(&cache->links_to, address_key(e->address));
         if (head && *head == e)
            *head = e->next_to;
      }
      if (e->next_to)
         e->next_to->prev_to = e->prev_to;
      e->owner   = NULL;
      e->next_to = NULL;
      e->prev_to = NULL;
   }
}

/* ---- The lists of suspended blocks */

static void add_suspended(jit_block_t **head, jit_block_t *block)
{
   block->prev_suspended = NULL;
   block->next_suspended = *head;
   if (*head)
      (*head)->prev_suspended = block;
   *head = block;
}

/* The map of suspended blocks by address keeps an address whose list has emptied: once those are
 * half of it, it is made again from the blocks suspended now, oldest first so each address's list
 * is newest first again */
static void relist_suspended(jit_block_cache_t *cache)
{
   jit_block_t *b;
   jit_block_lists_clear(&cache->suspended);
   for (b = cache->oldest_suspended; b; b = b->newer_suspended)
   {
      jit_block_t **head =
         jit_block_lists_get(&cache->suspended, address_key(b->effective_address));
      b->prev_suspended = NULL;
      b->next_suspended = NULL;
      if (head)
         add_suspended(head, b);
   }
}

/* Out of the lookups and the lists by physical address, its code kept, first in the list of those
 * suspended at its effective address; false, and nothing done, without room for that list */
static bool suspend_block(jit_block_cache_t *cache, jit_block_t *block)
{
   jit_block_t **head;
   u32 i;

   if (     cache->suspended.count >= 2 * SUSPENDED_BLOCKS
         && cache->suspended.count >= 2 * (size_t)cache->num_suspended)
      relist_suspended(cache);
   head = jit_block_lists_get(&cache->suspended, address_key(block->effective_address));
   if (!head)
      return false;

   leave_lookup(cache, block);
   /* closed, a block keeps its links and is linked to while suspended: taken back, it opens again
    * and only links what was left unlinked */
   if (!write_close_entry(cache, block))
   {
      unlink_block(cache, block);
      for (i = 0; i < block->num_exits; i++)
         block->exits[i].linked = false;
      block->incoming_unlinked = true;
   }

   /* the code where it was is another's now: it is placed again wherever its code is when it is
    * taken back */
   leave_physical_lists(cache, block);

   block->suspended = true;
   add_suspended(head, block);

   block->newer_suspended = NULL;
   block->older_suspended = cache->newest_suspended;
   if (cache->newest_suspended)
      cache->newest_suspended->newer_suspended = block;
   else
      cache->oldest_suspended = block;
   cache->newest_suspended = block;
   cache->num_suspended++;
   return true;
}

static void leave_suspended(jit_block_cache_t *cache, jit_block_t *block)
{
   if (!block->suspended)
      return;
   if (block->prev_suspended)
      block->prev_suspended->next_suspended = block->next_suspended;
   else
   {
      jit_block_t **head =
         jit_block_lists_find(&cache->suspended, address_key(block->effective_address));
      if (head && *head == block)
         *head = block->next_suspended;
   }
   if (block->next_suspended)
      block->next_suspended->prev_suspended = block->prev_suspended;
   block->next_suspended = NULL;
   block->prev_suspended = NULL;

   if (block->newer_suspended)
      block->newer_suspended->older_suspended = block->older_suspended;
   else
      cache->newest_suspended = block->older_suspended;
   if (block->older_suspended)
      block->older_suspended->newer_suspended = block->newer_suspended;
   else
      cache->oldest_suspended = block->newer_suspended;
   block->newer_suspended = NULL;
   block->older_suspended = NULL;
   cache->num_suspended--;
   block->suspended = false;
}

/* ---- Blocks destroyed */

static void destroy_block(jit_block_cache_t *cache, jit_block_t *block)
{
   /* JitArm64 has two regions of each, next to each other, whose ranges are to stay apart */
   const bool join = cache->jit->core.kind != CPU_CORE_JITARM64;

   leave_suspended(cache, block);
   leave_lookup(cache, block);

   /* some were linked to another block there, which links them again when it is taken back; a
    * clear destroys them all */
   if (unlink_block(cache, block) && !cache->clearing)
   {
      jit_block_t *other =
         find_block_from_start(cache, block->effective_address, block->feature_flags);
      if (other && other != block)
         other->incoming_unlinked = true;
      note_unlinked_exits(cache, block->effective_address, block->feature_flags);
   }

   leave_exit_lists(cache, block);

   /* Raise an signal if we are going to call this block again */
   write_destroyed(cache, block);

   code_ranges_push(&cache->free_near, block->near_begin, block->near_end, join);
   code_ranges_push(&cache->free_far, block->far_begin, block->far_end, join);
}

/* Destroyed and out of every list, back in the pool */
static void erase_block(jit_block_cache_t *cache, jit_block_t *block)
{
   leave_physical_lists(cache, block);
   destroy_block(cache, block);
   release_block(cache, block);
}

/* The same with the block still in the lists as it is unlinked: it is not another to itself */
static void erase_listed_block(jit_block_cache_t *cache, jit_block_t *block)
{
   destroy_block(cache, block);
   leave_physical_lists(cache, block);
   release_block(cache, block);
}

/* What profiling found of the code */
static void forget_learned_addresses(struct jit_base *jit)
{
   address_set_clear(&jit->js.fifoWriteAddresses);
   address_set_clear(&jit->js.pairedQuantizeAddresses);
   address_set_clear(&jit->js.noSpeculativeConstantsAddresses);
}

/* ---- The code a block was made from */

/* Where a physical address of the block's code is with its pages at first_page and second_page,
 * and a key for it the same wherever they are; false for code outside its pages when they moved */
static bool map_code_address(const jit_block_t *block, u32 address, u32 first_page,
      u32 second_page, u32 *mapped, u32 *key)
{
   const u32 page      = address & ~PAGE_OFFSET_MASK;
   const u32 old_first = block->physical_address & ~PAGE_OFFSET_MASK;
   if (page == old_first)
   {
      *mapped = first_page | (address & PAGE_OFFSET_MASK);
      *key    = address & PAGE_OFFSET_MASK;
      return true;
   }
   if (block->two_pages && page == block->second_page_pa)
   {
      *mapped = second_page | (address & PAGE_OFFSET_MASK);
      *key    = (PAGE_OFFSET_MASK + 1) | (address & PAGE_OFFSET_MASK);
      return true;
   }
   if (first_page != old_first)
      return false;
   *mapped = address;
   *key    = address;
   return true;
}

/* The end of the part of [from, to) in from's page */
static INLINE u32 get_page_part_end(u32 from, u32 to)
{
   const u32 page_end = (from | PAGE_OFFSET_MASK) + 1;
   return page_end && page_end < to ? page_end : to;
}

/* size bytes of RAM at a physical address, NULL when they are not all in it */
static const u8 *get_ram(const memory_manager_t *memory, u32 address, u32 size)
{
   address &= 0x3FFFFFFF;
   if (address < memory->ram_size_real && size <= memory->ram_size_real - address)
      return memory->ram + address;
   if (memory->exram && (address >> 28) == 0x1)
   {
      const u32 offset = address & 0x0fffffff;
      if (offset < memory->exram_size_real && size <= memory->exram_size_real - offset)
         return memory->exram + (address & memory->exram_mask);
   }
   return NULL;
}

/* A hash of the block's code with its pages at first_page and second_page; false when part of it
 * is not in RAM there */
static bool hash_code(const jit_block_cache_t *cache, const jit_block_t *block, u32 first_page,
      u32 second_page, u64 *hash_out)
{
   const memory_manager_t *memory = core_system_memory(cache->jit->m_system);
   u64 hash                       = UINT64_C(0x9E3779B97F4A7C15);
   u32 r;
   for (r = 0; r < block->physical_addresses.count; r++)
   {
      const small_range_t *range = &block->physical_addresses.ranges[r];
      u32 from                   = range->from;
      while (from < range->to)
      {
         const u32 to   = get_page_part_end(from, range->to);
         const u32 size = to - from;
         const u8 *code;
         u32 mapped, key, i;
         if (!map_code_address(block, from, first_page, second_page, &mapped, &key))
            return false;
         code = get_ram(memory, mapped, size);
         if (!code)
            return false;
         hash = (hash ^ key) * UINT64_C(0xFF51AFD7ED558CCD);
         for (i = 0; i + 4 <= size; i += 4)
         {
            u32 word;
            memcpy(&word, code + i, sizeof(word));
            hash  = (hash ^ word) * UINT64_C(0xC4CEB9FE1A85EC53);
            hash ^= hash >> 31;
         }
         from = to;
      }
   }
   *hash_out = hash ? hash : 1;
   return true;
}

/* Code from two pages, the effective one after the first and its physical page not the first's,
 * every range in one of them: the block keeps the second page, to be taken back with its code
 * wherever each page is in RAM then */
static void find_second_page(const jit_block_cache_t *cache, jit_block_t *block,
      const ppc_code_block_t *code_block, const ppc_code_op_t *code_buffer)
{
   const u32 first_ea  = block->effective_address & ~PAGE_OFFSET_MASK;
   const u32 first_pa  = block->physical_address & ~PAGE_OFFSET_MASK;
   const u32 second_ea = first_ea + PAGE_OFFSET_MASK + 1;
   bool other          = false;
   u32 second_pa, i, r;

   for (i = 0; i < code_block->num_instructions; i++)
   {
      const u32 page = code_buffer[i].address & ~PAGE_OFFSET_MASK;
      if (page == second_ea)
         other = true;
      else if (page != first_ea)
         return;
   }
   if (!other || !translate_code_address(cache, second_ea, block->feature_flags, &second_pa))
      return;
   second_pa &= ~PAGE_OFFSET_MASK;
   if (second_pa == first_pa)
      return;
   for (r = 0; r < block->physical_addresses.count; r++)
   {
      const small_range_t *range = &block->physical_addresses.ranges[r];
      u32 from                   = range->from;
      for (; from < range->to; from = get_page_part_end(from, range->to))
      {
         const u32 page = from & ~PAGE_OFFSET_MASK;
         if (page != first_pa && page != second_pa)
            return;
      }
   }
   block->second_page_ea = second_ea;
   block->second_page_pa = second_pa;
   block->two_pages      = true;
}

/* ---- The fetches a block was made from */

/* One fetched instruction, for a sum that does not depend on the order of them */
static u64 fetch_term(u32 address, u32 word)
{
   u64 x = (u64)address << 32 | word;
   x    ^= x >> 33;
   x    *= UINT64_C(0xFF51AFD7ED558CCD);
   x    ^= x >> 33;
   x    *= UINT64_C(0xC4CEB9FE1A85EC53);
   return x ^ (x >> 33);
}

/* Whether the address is in one of the first runs of the block's fetches */
static INLINE bool is_in_runs(const jit_block_t *block, u32 runs, u32 address)
{
   u32 r;
   for (r = 0; r < runs; r++)
   {
      if (     address >= block->fetch_from[r]
            && address < block->fetch_from[r] + 4 * block->fetch_count[r])
         return true;
   }
   return false;
}

/* For a block with two lines of its code in one of the instruction cache's sets: every fetch
 * as it was made, which the analyzer kept, so that they can be made again in that order. */
static void note_fetches_in_order(jit_block_t *block, const ppc_code_block_t *code_block,
      const ppc_code_op_t *code_buffer)
{
   u64 hash = 0;
   u32 i;
   if (     !code_block->fetch_runs_fit || !code_block->num_fetch_runs
         || code_block->num_fetch_runs > PPC_CODE_BLOCK_FETCH_RUNS)
      return;
   for (i = 0; i < code_block->num_instructions; i++)
      hash += fetch_term(code_buffer[i].address, code_buffer[i].inst.hex);
   for (i = 0; i < code_block->num_fetch_runs; i++)
   {
      block->fetch_from[i]  = code_block->fetch_from[i];
      block->fetch_count[i] = code_block->fetch_count[i];
   }
   block->num_fetch_runs = code_block->num_fetch_runs;
   block->fetch_hash     = hash;
   block->fetch_ordered  = true;
}

static void note_fetches(jit_block_t *block, const ppc_code_block_t *code_block,
      const ppc_code_op_t *code_buffer)
{
   /* the line of the code in each of the instruction cache's sets, the line's number + 1 */
   u32 line_in_set[128];
   u32 runs = 0;
   u64 hash = 0;
   u32 i, r;

   memset(line_in_set, 0, sizeof(line_in_set));
   for (i = 0; i < code_block->num_instructions; i++)
   {
      const u32 address = code_buffer[i].address;
      const u32 line    = address >> 5;
      u32 *in_set       = &line_in_set[line & 0x7f];

      /* fetched before, where the code runs back into itself: once is enough */
      if (is_in_runs(block, runs, address))
         continue;
      hash += fetch_term(address, code_buffer[i].inst.hex);

      /* two lines of the code in one set: a fetch of the one could put the other out, and the
       * cache after the fetches would depend on their order and on how often they are made */
      if (*in_set && *in_set != line + 1)
      {
         note_fetches_in_order(block, code_block, code_buffer);
         return;
      }
      *in_set = line + 1;

      /* at the end of a run, or before the start of one; else a run of its own */
      for (r = 0; r < runs; r++)
      {
         if (address == block->fetch_from[r] + 4 * block->fetch_count[r])
         {
            block->fetch_count[r]++;
            break;
         }
         if (address + 4 == block->fetch_from[r])
         {
            block->fetch_from[r] = address;
            block->fetch_count[r]++;
            break;
         }
      }
      if (r < runs)
      {
         /* grown up to another run: the two are one */
         u32 o;
         for (o = 0; o < runs; o++)
         {
            const u32 first  = block->fetch_from[o] < block->fetch_from[r] ? o : r;
            const u32 second = first == o ? r : o;
            if (     o == r || block->fetch_from[first] + 4 * block->fetch_count[first]
                  != block->fetch_from[second])
               continue;
            block->fetch_count[first] += block->fetch_count[second];
            runs--;
            block->fetch_from[second]  = block->fetch_from[runs];
            block->fetch_count[second] = block->fetch_count[runs];
            break;
         }
      }
      else
      {
         if (runs == PPC_CODE_BLOCK_FETCH_RUNS)
            return;
         block->fetch_from[runs]  = address;
         block->fetch_count[runs] = 1;
         runs++;
      }
   }
   if (!runs)
      return;
   block->num_fetch_runs = runs;
   block->fetch_hash     = hash;
}

/* Whether a fetch of each of the block's instructions would give the word it was made from. Runs
 * that grew into each other share addresses, each of which counts once. */
static bool fetches_match(const jit_block_cache_t *cache, const jit_block_t *block)
{
   mmu_t *mmu = cache->jit->m_mmu;
   u64 hash   = 0;
   u32 r, i;
   for (r = 0; r < block->num_fetch_runs; r++)
   {
      for (i = 0; i < block->fetch_count[r]; i++)
      {
         const u32 address = block->fetch_from[r] + 4 * i;
         u32 word, in_memory;
         if (block->fetch_ordered)
         {
            /* A fetch can put the line of an earlier one out of the cache, and a later fetch of
             * that line reads memory: only with the cache and memory the same at each address is
             * every fetch known. */
            if (!mmu_peek_instruction(mmu, address, &word, &in_memory) || word != in_memory)
               return false;
         }
         /* an address of an earlier run was counted with it */
         else if (is_in_runs(block, r, address))
            continue;
         else if (!mmu_peek_instruction(mmu, address, &word, NULL))
            return false;
         hash += fetch_term(address, word);
      }
   }
   return hash == block->fetch_hash;
}

/* The fetches a compile of the block would make. An address two runs share is fetched twice: the
 * same word both times, and the cache after as after once. The runs of a block with two lines in
 * one set are its fetches in the order they were made. */
static void fetch_again(jit_block_cache_t *cache, const jit_block_t *block)
{
   u32 r, i;
   for (r = 0; r < block->num_fetch_runs; r++)
   {
      for (i = 0; i < block->fetch_count[r]; i++)
         mmu_try_read_instruction(cache->jit->m_mmu, block->fetch_from[r] + 4 * i);
   }
}

/* ---- Suspended blocks taken back */

/* Back in the cache's lists by physical address, with its pages at first_page and second_page,
 * where its code is in RAM now. The code's hash is keyed by offset within its pages, so
 * code_hash, found there, stays as it is. */
static void place_block(jit_block_cache_t *cache, jit_block_t *block, u32 first_page,
      u32 second_page)
{
   small_range_set_t *moved = &cache->placed_ranges;
   u32 r;

   moved->count = 0;
   for (r = 0; r < block->physical_addresses.count; r++)
   {
      const small_range_t *range = &block->physical_addresses.ranges[r];
      u32 from                   = range->from;
      while (from < range->to)
      {
         const u32 to = get_page_part_end(from, range->to);
         u32 mapped, key;
         if (map_code_address(block, from, first_page, second_page, &mapped, &key))
            small_range_set_insert(moved, mapped, mapped + (to - from));
         from = to;
      }
   }
   block->physical_addresses = *moved;
   block->physical_address   = first_page | (block->physical_address & PAGE_OFFSET_MASK);
   if (block->two_pages)
      block->second_page_pa = second_page;

   add_at_address(cache, block);
   add_to_macro_blocks(cache, block);
}

/* The block suspended at the effective address whose code is in RAM where the address is now,
 * taken back, its page moved if the game paged it in elsewhere. Only a block all in one page of
 * its own can move. A game can load one of a few pieces of code into the same place in turn, so
 * the others stay suspended for when theirs is back, the newest few: older ones are destroyed, as
 * the invalidation would have done. */
static jit_block_t *resume_suspended_block(jit_block_cache_t *cache, u32 address,
      u32 physical_address, u32 feature_flags)
{
   const u32 first_page     = physical_address & ~PAGE_OFFSET_MASK;
   jit_block_t *const *head = jit_block_lists_find(&cache->suspended, address_key(address));
   u32 others               = 0;
   u32 second_ea            = 0;
   u32 second_pa            = 0;
   bool second_valid        = false;
   jit_block_t *b;
   if (!head || !*head)
      return NULL;

   for (b = *head; b; b = b->next_suspended)
   {
      u32 second_page = b->second_page_pa;
      u64 hash;
      if (b->feature_flags != feature_flags)
         continue;
      if (b->two_pages)
      {
         if (b->second_page_ea != second_ea)
         {
            second_ea    = b->second_page_ea;
            second_valid = translate_code_address(cache, second_ea, feature_flags, &second_pa);
            second_pa   &= ~PAGE_OFFSET_MASK;
         }
         second_page = second_pa;
      }
      if (     (!b->two_pages || second_valid) && b->code_hash
            && hash_code(cache, b, first_page, second_page, &hash) && hash == b->code_hash
            && fetches_match(cache, b))
      {
         fetch_again(cache, b);
         leave_suspended(cache, b);
         if (b->entry_closed)
            write_open_entry(cache, b);
         place_block(cache, b, first_page, second_page);
         valid_lines_set_block(&cache->valid_lines, b);
         if (cache->jit->jo.enableBlocklink)
         {
            link_exits(cache, b);
            if (b->incoming_unlinked)
               link_incoming(cache, b);
         }
         return b;
      }
      others++;
   }

   /* the oldest are last: room for the one about to be compiled */
   while (others >= SUSPENDED_VERSIONS)
   {
      jit_block_t *oldest = NULL;
      for (b = *head; b; b = b->next_suspended)
      {
         if (b->feature_flags == feature_flags)
            oldest = b;
      }
      if (!oldest)
         break;
      erase_block(cache, oldest);
      others--;
   }
   return NULL;
}

/* The block at the address, taken back if it is suspended, in the lookups */
static jit_block_t *move_block_into_lookup(jit_block_cache_t *cache, u32 address,
      u32 feature_flags)
{
   jit_block_t *block;
   u32 physical_address;
   if (!translate_code_address(cache, address, feature_flags, &physical_address))
      return NULL;
   block = find_block(cache, address, physical_address, feature_flags);
   if (!block)
      block = resume_suspended_block(cache, address, physical_address, feature_flags);
   if (!block)
      return NULL;

   leave_lookup(cache, block);
   enter_lookup(cache, block);
   return block;
}

bool jit_blocks_resume(jit_block_cache_t *cache, u32 em_address, u32 feature_flags)
{
   /* here, before a compile, nothing is walking the cache's lists: the oldest suspended past the
    * limit go */
   while (cache->num_suspended > SUSPENDED_BLOCKS)
      erase_block(cache, cache->oldest_suspended);
   return move_block_into_lookup(cache, em_address, feature_flags) != NULL;
}

/* ---- The cache as a whole */

void jit_blocks_construct(jit_block_cache_t *cache, struct jit_base *jit)
{
   size_t i;
   cache->jit = jit;
   lazy_region_construct(&cache->entry_points_arena);
   code_ranges_init(&cache->free_near);
   code_ranges_init(&cache->free_far);
   cache->valid_lines.words =
      (u32*)common_allocate_memory_pages(JIT_VALID_LINES_WORDS * sizeof(u32));
   cache->valid_lines.lo    = JIT_VALID_LINES_WORDS;

   /* Room from the start for what the heaviest games reach: these tables grow by moving every
    * entry into twice the room, a frame's worth of copying, and keep their room across clears.
    * Their room takes memory only as entries come. */
   jit_exit_lists_init(&cache->links_to, 16384);
   jit_block_lists_init(&cache->by_address, 262144);
   /* room for the addresses of twice the blocks kept suspended: it never grows
    * (relist_suspended) */
   jit_block_lists_init(&cache->suspended, 2 * SUSPENDED_BLOCKS);
   jit_range_lists_init(&cache->by_range, 8192);

   /* the blocks, their exits and their macro block nodes the heaviest games reach, past a few
    * thousand frames, in an allocation each that takes memory as they are handed out */
   cache->num_block_chunks = BLOCK_CHUNKS_START;
   cache->block_chunks_cap = 2 * BLOCK_CHUNKS_START;
   cache->block_start      = (jit_block_t*)check(
         calloc(BLOCK_CHUNKS_START * BLOCK_CHUNK, sizeof(jit_block_t)));
   cache->block_chunks     = (jit_block_t**)check(
         malloc(cache->block_chunks_cap * sizeof(jit_block_t*)));
   for (i = 0; i < BLOCK_CHUNKS_START; i++)
      cache->block_chunks[i] = cache->block_start + i * BLOCK_CHUNK;

   cache->exits.num_chunks = JIT_EXIT_CHUNKS_START;
   cache->exits.chunks_cap = 2 * JIT_EXIT_CHUNKS_START;
   cache->exits.start      = (u8*)check(calloc(JIT_EXIT_CHUNKS_START, JIT_EXIT_CHUNK));
   cache->exits.chunks     = (u8**)check(malloc(cache->exits.chunks_cap * sizeof(u8*)));
   for (i = 0; i < JIT_EXIT_CHUNKS_START; i++)
      cache->exits.chunks[i] = cache->exits.start + i * JIT_EXIT_CHUNK;

   cache->num_node_chunks = NODE_CHUNKS_START;
   cache->node_chunks_cap = 2 * NODE_CHUNKS_START;
   cache->node_start      = (jit_range_node_t*)check(
         calloc(NODE_CHUNKS_START * NODE_CHUNK, sizeof(jit_range_node_t)));
   cache->node_chunks     = (jit_range_node_t**)check(
         malloc(cache->node_chunks_cap * sizeof(jit_range_node_t*)));
   for (i = 0; i < NODE_CHUNKS_START; i++)
      cache->node_chunks[i] = cache->node_start + i * NODE_CHUNK;
}

void jit_blocks_destroy(jit_block_cache_t *cache)
{
   size_t i;
   for (i = BLOCK_CHUNKS_START; i < cache->num_block_chunks; i++)
      free(cache->block_chunks[i]);
   free(cache->block_start);
   free(cache->block_chunks);
   for (i = JIT_EXIT_CHUNKS_START; i < cache->exits.num_chunks; i++)
      free(cache->exits.chunks[i]);
   free(cache->exits.start);
   free(cache->exits.chunks);
   for (i = NODE_CHUNKS_START; i < cache->num_node_chunks; i++)
      free(cache->node_chunks[i]);
   free(cache->node_start);
   free(cache->node_chunks);
   jit_range_lists_free(&cache->by_range);
   jit_block_lists_free(&cache->by_address);
   jit_block_lists_free(&cache->suspended);
   jit_exit_lists_free(&cache->links_to);
   if (cache->valid_lines.words)
      common_free_memory_pages(cache->valid_lines.words, JIT_VALID_LINES_WORDS * sizeof(u32));
   free(cache->free_near.data);
   free(cache->free_far.data);
   lazy_region_destroy(&cache->entry_points_arena);
}

void jit_blocks_init(jit_block_cache_t *cache)
{
   char *perf_map_dir = config_get_string(&MAIN_PERF_MAP_DIR);
   common_jit_register_init(perf_map_dir);
   free(perf_map_dir);

   cache->entry_points = NULL;
#if defined(_ARCH_64) && !defined(IPHONEOS)
   if (config_get_bool(&MAIN_LARGE_ENTRY_POINTS_MAP))
      cache->entry_points =
         (u8**)lazy_region_create(&cache->entry_points_arena, (size_t)JIT_ENTRY_POINTS_SIZE);
#endif

   jit_blocks_clear(cache);
   jit_blocks_clear_ranges_to_free(cache);
}

void jit_blocks_shutdown(jit_block_cache_t *cache)
{
   common_jit_register_shutdown();
   lazy_region_release(&cache->entry_points_arena);
}

void jit_blocks_clear(jit_block_cache_t *cache)
{
   size_t i;
   forget_learned_addresses(cache->jit);

   /* the blocks handed out: the others are as they started */
   cache->clearing = true;
   for (i = 0; i < cache->blocks_made; i++)
   {
      if (block_at(cache, i)->in_use)
         destroy_block(cache, block_at(cache, i));
   }
   cache->clearing = false;
   for (i = 0; i < cache->blocks_made; i++)
   {
      jit_block_t *block = block_at(cache, i);
      if (block->in_use)
      {
         leave_macro_blocks(cache, block);
         release_block(cache, block);
      }
      /* every block's exits, the free ones' included, give their room back to the arena */
      block->exits     = NULL;
      block->num_exits = 0;
      block->exits_cap = 0;
   }
   cache->exits.current = 0;
   cache->exits.used    = 0;
   jit_block_lists_clear(&cache->by_address);
   jit_block_lists_clear(&cache->suspended);
   cache->oldest_suspended = NULL;
   cache->newest_suspended = NULL;
   cache->num_suspended    = 0;
   jit_exit_lists_clear(&cache->links_to);
   jit_range_lists_clear(&cache->by_range);

   valid_lines_clear(&cache->valid_lines);

   if (cache->entry_points)
      lazy_region_clear(&cache->entry_points_arena);
}

void jit_blocks_suspend_all(jit_block_cache_t *cache, bool forget_learned)
{
   size_t i;
   /* what was learned of the code at an address is not known of what is there now */
   if (forget_learned)
      forget_learned_addresses(cache->jit);
   for (i = 0; i < cache->blocks_made; i++)
   {
      jit_block_t *block = block_at(cache, i);
      if (!block->in_use || block->suspended)
         continue;
      /* one compiled with what profiling found is not what a compile makes with that forgotten */
      if (     !block->code_hash || (forget_learned && block->learned_fifo)
            || !suspend_block(cache, block))
         erase_listed_block(cache, block);
   }
   /* a block taken back sets its own again */
   valid_lines_clear(&cache->valid_lines);
}

/* ---- Compiles and the dispatcher */

jit_block_t *jit_blocks_allocate(jit_block_cache_t *cache, u32 em_address)
{
   struct jit_base *jit = cache->jit;
   jit_block_t *block   = take_block(cache);

   block->near_begin        = NULL;
   block->near_end          = NULL;
   block->far_begin         = NULL;
   block->far_end           = NULL;
   block->normal_entry      = NULL;
   block->effective_address = em_address;
   block->physical_address  = mmu_jit_cache_translate_address(jit->m_mmu, em_address).address;
   block->feature_flags     = jit->m_ppc_state->feature_flags;
   block->original_size     = 0;
   block->fast_index        = 0;
   block->num_exits         = 0;
   block->code_hash         = 0;
   block->num_fetch_runs    = 0;
   block->fetch_hash        = 0;
   block->fetch_ordered     = false;
   block->learned_fifo      = false;
   block->second_page_ea    = 0;
   block->second_page_pa    = 0;
   block->two_pages         = false;
   block->suspended         = false;
   block->entry_closed      = false;
   block->incoming_unlinked = false;
   block->next_suspended    = NULL;
   block->prev_suspended    = NULL;
   block->newer_suspended   = NULL;
   block->older_suspended   = NULL;
   add_at_address(cache, block);
   return block;
}

void jit_blocks_finalize(jit_block_cache_t *cache, jit_block_t *block, bool block_link,
      const ppc_code_block_t *code_block, const ppc_code_op_t *code_buffer)
{
   enter_lookup(cache, block);

   block->physical_addresses = code_block->physical_addresses;
   find_second_page(cache, block, code_block, code_buffer);
   note_fetches(block, code_block, code_buffer);
   if (!block->num_fetch_runs || !hash_code(cache, block,
         block->physical_address & ~PAGE_OFFSET_MASK, block->second_page_pa, &block->code_hash))
      block->code_hash = 0;

   block->original_size = code_block->num_instructions;
   valid_lines_set_block(&cache->valid_lines, block);
   add_to_macro_blocks(cache, block);

   if (block_link)
   {
      enter_exit_lists(cache, block);
      link_exits(cache, block);
      link_incoming(cache, block);
   }

   if (common_jit_register_is_enabled())
   {
      const symbol_t *symbol =
         ppc_symbols_from_addr(cache->jit->m_ppc_symbol_db, block->effective_address);
      if (symbol)
         common_jit_register(block->normal_entry, block->near_end, "JIT_PPC_%.*s_%08x",
               (int)symbol->function_name_length, symbol->name ? symbol->name : "",
               (unsigned)block->physical_address);
      else
         common_jit_register(block->normal_entry, block->near_end, "JIT_PPC_%08x",
               (unsigned)block->physical_address);
   }
}

void jit_blocks_abandon(jit_block_cache_t *cache, jit_block_t *block)
{
   /* nothing leads to it but the list at its address, and its code is not to be touched */
   leave_physical_lists(cache, block);
   release_block(cache, block);
}

const u8 *jit_blocks_dispatch(jit_block_cache_t *cache)
{
   const ppc_state_t *state = cache->jit->m_ppc_state;
   const size_t index       = get_fast_index(cache, state->pc, state->feature_flags);
   const jit_block_t *block;

   if (cache->entry_points)
   {
      if (cache->entry_points[index])
         return cache->entry_points[index];
   }
   else
   {
      block = cache->fallback[index];
      if (     block && block->effective_address == state->pc
            && block->feature_flags == state->feature_flags)
         return block->normal_entry;
   }
   block = move_block_into_lookup(cache, state->pc, state->feature_flags);
   return block ? block->normal_entry : NULL;
}

/* ---- Invalidations */

static void erase_in_macro_block(jit_block_cache_t *cache, u32 macro_block, u32 address,
      u32 length, bool suspend)
{
   jit_range_node_t *const *head =
      jit_range_lists_find(&cache->by_range, address_key(macro_block));
   jit_range_node_t *node = head ? *head : NULL;
   while (node)
   {
      /* a block is in each macro block once: the next node is another block's */
      jit_range_node_t *next = node->next_in_range;
      jit_block_t *block     = node->block;
      /* one suspended instead is kept for when its code is in RAM again */
      if (     small_range_set_overlaps(&block->physical_addresses, address, address + length)
            && !(suspend && block->code_hash && suspend_block(cache, block)))
         erase_listed_block(cache, block);
      node = next;
   }
}

static void erase_physical_range(jit_block_cache_t *cache, u32 address, u32 length, bool suspend)
{
   /* Every macro block which overlaps the given range, and in each, every block that overlaps
    * it. */
   const u32 first        = address & MACRO_BLOCK_MASK;
   const u64 end          = (u64)address + length;
   const u64 macro_blocks = (end - first + MACRO_BLOCK_SIZE - 1) / MACRO_BLOCK_SIZE;

   /* what is forced goes, the suspended blocks whose code was there included */
   if (!suspend)
   {
      jit_block_t *b = cache->oldest_suspended;
      while (b)
      {
         jit_block_t *newer = b->newer_suspended;
         if (small_range_set_overlaps(&b->physical_addresses, address, address + length))
            erase_block(cache, b);
         b = newer;
      }
   }

   if (macro_blocks <= cache->by_range.mask + 1)
   {
      u64 i;
      for (i = first; i < end; i += MACRO_BLOCK_SIZE)
         erase_in_macro_block(cache, (u32)i, address, length, suspend);
   }
   else
   {
      /* a range larger than the table: the table's macro blocks in it, from the table. Erasing
       * leaves the table's keys as they are, empty lists included. */
      size_t slot;
      for (slot = 0; slot <= cache->by_range.mask; slot++)
      {
         uintptr_t key;
         if (jit_range_lists_slot_key(&cache->by_range, slot, &key) && key >= first && key < end)
            erase_in_macro_block(cache, (u32)key, address, length, suspend);
      }
   }
}

static void invalidate_physical_range(jit_block_cache_t *cache, u32 physical_address, u32 address,
      u32 length, bool forced)
{
   jit_valid_lines_t *lines = &cache->valid_lines;
   u32 i;

   /* Optimization for the case of invalidating a single cache line, which is used by the dcb*
    * instructions. If the valid_lines bit for that cacheline is not set, we can safely skip
    * the remaining invalidation logic. */
   if (length == 32 && (physical_address & 0x1f) == 0)
   {
      const u32 line = physical_address / 32;
      if (!(lines->words[line / 32] & (1u << (line % 32))))
         return;
      valid_lines_reset(lines, line);
   }
   else if (length > 32)
   {
      /* Even if we can't check the set for optimization, we still want to remove all fully covered
       * cache lines from the set so that later calls don't try to invalidate already
       * cleared regions. */
      const u32 covered_end = (physical_address + length) / 32;
      for (i = (physical_address + 0x1f) / 32; i < covered_end; ++i)
         valid_lines_reset(lines, i);
   }

   /* destroy JIT blocks; what the game invalidates is only suspended, and taken back when its
    * code is in RAM again: a game that pages the same code back in, or loads one of a few pieces
    * of code into the same place in turn, gets the blocks it had, not a recompile of all of it.
    * What is forced is destroyed. */
   erase_physical_range(cache, physical_address, length, !forced);

   /* If the code was actually modified, we need to clear the relevant entries from the
    * FIFO write address cache, so we don't end up with FIFO checks in places they shouldn't
    * be (this can clobber flags, and thus break any optimization that relies on flags
    * being in the right place between instructions). */
   if (!forced)
   {
      struct jit_base *jit = cache->jit;
      for (i = address; i < address + length; i += 4)
      {
         address_set_erase(&jit->js.fifoWriteAddresses, i);
         address_set_erase(&jit->js.pairedQuantizeAddresses, i);
         address_set_erase(&jit->js.noSpeculativeConstantsAddresses, i);
      }
   }
}

void jit_blocks_invalidate_icache_line(jit_block_cache_t *cache, u32 address)
{
   const u32 line                     = address & ~0x1fu;
   const mmu_translation_t translated =
      mmu_jit_cache_translate_address(cache->jit->m_mmu, line);
   if (translated.valid)
      invalidate_physical_range(cache, translated.address, line, 32, false);
}

void jit_blocks_invalidate_icache(jit_block_cache_t *cache, u32 address, u32 length, bool forced)
{
   while (length > 0)
   {
      const mmu_translation_t translated =
         mmu_jit_cache_translate_address(cache->jit->m_mmu, address);
      const bool from_bat     = translated.valid && translated.translated && translated.from_bat;
      const int shift         = from_bat ? PPC_BAT_INDEX_SHIFT : PPC_HW_PAGE_INDEX_SHIFT;
      const u32 mask          = ~((1u << shift) - 1u);
      const u32 last_address  = address + (length - 1u);
      u32 length_this_page    = length;
      if ((address & mask) != (last_address & mask))
         length_this_page = ((address + (1u << shift)) & mask) - address;
      if (translated.valid)
         invalidate_physical_range(cache, translated.address, address, length_this_page, forced);
      address += length_this_page;
      length  -= length_this_page;
   }
}
