/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Common/MemArena.h on the Switch: the segment is a block of the heap, and
 * a view of it a place in that. Memory cannot be mapped twice, so that there
 * is no fastmem region. */

#include "Common/MemArena.h"

#include <stdlib.h>

#include "Common/MemoryUtil.h"

/* A lazy region is all there from the start: larger ones are done without */
#define LAZY_REGION_MOST (64u * 1024u * 1024u)

void mem_arena_construct(mem_arena_t *arena)
{
   arena->reserved_region      = NULL;
   arena->reserved_region_size = 0;
   arena->shm_fd               = -1;
}

void mem_arena_destroy(mem_arena_t *arena)
{
   (void)arena;
}

void mem_arena_grab_shm_segment(mem_arena_t *arena, size_t size, const char *base_name)
{
   (void)base_name;
   arena->reserved_region      = common_allocate_memory_pages(size);
   arena->reserved_region_size = arena->reserved_region ? size : 0;
}

void mem_arena_release_shm_segment(mem_arena_t *arena)
{
   common_free_memory_pages(arena->reserved_region, arena->reserved_region_size);
   arena->reserved_region      = NULL;
   arena->reserved_region_size = 0;
}

void *mem_arena_create_view(mem_arena_t *arena, int64_t offset, size_t size)
{
   if (!arena->reserved_region || offset < 0
         || (uint64_t)offset + size > arena->reserved_region_size)
      return NULL;
   return (char*)arena->reserved_region + offset;
}

void mem_arena_release_view(mem_arena_t *arena, void *view, size_t size)
{
   (void)arena;
   (void)view;
   (void)size;
}

uint8_t *mem_arena_reserve_memory_region(mem_arena_t *arena, size_t memory_size)
{
   (void)arena;
   (void)memory_size;
   return NULL;
}

void mem_arena_release_memory_region(mem_arena_t *arena)
{
   (void)arena;
}

void *mem_arena_map_in_memory_region(mem_arena_t *arena, int64_t offset, size_t size,
      void *base, bool writeable)
{
   (void)arena;
   (void)offset;
   (void)size;
   (void)base;
   (void)writeable;
   return NULL;
}

bool mem_arena_change_mapping_protection(mem_arena_t *arena, void *view, size_t size,
      bool writeable)
{
   (void)arena;
   (void)view;
   (void)size;
   (void)writeable;
   return false;
}

void mem_arena_unmap_from_memory_region(mem_arena_t *arena, void *view, size_t size)
{
   (void)arena;
   (void)view;
   (void)size;
}

size_t mem_arena_page_size(const mem_arena_t *arena)
{
   (void)arena;
   return 0x1000;
}

void lazy_region_construct(lazy_region_t *region)
{
   region->memory = NULL;
   region->size   = 0;
}

void lazy_region_destroy(lazy_region_t *region)
{
   lazy_region_release(region);
}

void *lazy_region_create(lazy_region_t *region, size_t size)
{
   if (!size || size > LAZY_REGION_MOST)
      return NULL;
   region->memory = common_allocate_memory_pages(size);
   region->size   = region->memory ? size : 0;
   return region->memory;
}

void lazy_region_clear(lazy_region_t *region)
{
   const size_t size = region->size;
   lazy_region_release(region);
   lazy_region_create(region, size);
}

void lazy_region_release(lazy_region_t *region)
{
   if (region->memory)
      common_free_memory_pages(region->memory, region->size);
   region->memory = NULL;
   region->size   = 0;
}
