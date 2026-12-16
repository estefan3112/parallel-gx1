/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_MEM_ARENA_H
#define COMMON_MEM_ARENA_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_inline.h>

#ifdef __APPLE__
#include <mach/mach.h>
#endif

#include "Common/DynamicLibrary.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifdef _WIN32
/* A part of the reserved region: a placeholder, free, or a view mapped there */
struct common_windows_memory_region;

/* The placeholder functions, where the system has them (VirtualAlloc2 and the rest) */
typedef struct common_windows_memory_functions
{
   common_dynamic_library_t m_kernel32_handle;
   common_dynamic_library_t m_api_ms_win_core_memory_l1_1_6_handle;
   void *m_address_UnmapViewOfFileEx;
   void *m_address_VirtualAlloc2;
   void *m_address_MapViewOfFile3;
} common_windows_memory_functions_t;
#endif

/* A block of anonymous RAM, with views mapped into it at will: several views can mirror the
 * same part of the block, which emulates memory mirrors. */
typedef struct mem_arena
{
#ifdef _WIN32
   /* What the reserved region is split into, in address order; room for a first lot from the
    * time it is reserved */
   struct common_windows_memory_region *regions;
   size_t num_regions;
   size_t regions_capacity;
   void *reserved_region;
   void *memory_handle;
   common_windows_memory_functions_t memory_functions;
#elif defined(__APPLE__)
   vm_address_t shm_address;
   vm_size_t shm_size;
   mem_entry_name_port_t shm_entry;
   vm_address_t region_address;
   vm_size_t region_size;
#else
   void *reserved_region;
   size_t reserved_region_size;
   int shm_fd;
#endif
} mem_arena_t;

void mem_arena_construct(mem_arena_t *arena);
void mem_arena_destroy(mem_arena_t *arena);

/* Allocates the arena's one memory segment, size bytes: its 'physical' memory, which views are
 * then made of and released (mem_arena_create_view, mem_arena_release_view). base_name names
 * the shared memory, where the platform has names, with the process ID added. */
void mem_arena_grab_shm_segment(mem_arena_t *arena, size_t size, const char *base_name);
/* Releases the segment; not before all its views are released. */
void mem_arena_release_shm_segment(mem_arena_t *arena);

/* A view of size bytes of the segment, from offset; NULL on failure. */
void *mem_arena_create_view(mem_arena_t *arena, int64_t offset, size_t size);
/* Unmaps a view mem_arena_create_view made, given its size; not while it is still mapped into
 * the reserved region. */
void mem_arena_release_view(mem_arena_t *arena, void *view, size_t size);

/* Reserves the arena's one 'virtual' memory region, memory_size bytes: the fastmem area
 * emulated code accesses directly. NULL on failure. */
uint8_t *mem_arena_reserve_memory_region(mem_arena_t *arena, size_t memory_size);
/* Releases the region; not while any of it is mapped. */
void mem_arena_release_memory_region(mem_arena_t *arena);

/* Maps size bytes of the segment, from offset, into the reserved region at base, writeable or
 * only readable. Returns the address mapped, which should be base. */
void *mem_arena_map_in_memory_region(mem_arena_t *arena, int64_t offset, size_t size,
                                     void *base, bool writeable);
/* Whether a mapping mem_arena_map_in_memory_region made, given its address and size, can be
 * written to; false on failure. */
bool mem_arena_change_mapping_protection(mem_arena_t *arena, void *view, size_t size,
                                         bool writeable);
/* Unmaps a mapping mem_arena_map_in_memory_region made, given its address and size. */
void mem_arena_unmap_from_memory_region(mem_arena_t *arena, void *view, size_t size);

/* The system's page size or required page alignment, whichever is larger. */
size_t mem_arena_page_size(const mem_arena_t *arena);

/* A single fixed-size memory region whose pages are only allocated when first used, and read
 * as zero until written. */
#ifdef _WIN32
/* the region's blocks, each taken from the page file when first written */
#define LAZY_REGION_BLOCK_SIZE (8 * 1024 * 1024)
#endif

typedef struct lazy_region
{
   void *memory;
   size_t size;
#ifdef _WIN32
   void *zero_block;
   /* a handle per block, NULL while it is still the zero block */
   void **writable_block_handles;
   size_t num_writable_blocks;
   common_windows_memory_functions_t memory_functions;
#endif
} lazy_region_t;

void lazy_region_construct(lazy_region_t *region);
/* releases it */
void lazy_region_destroy(lazy_region_t *region);
/* Reserves the region, size bytes; the address it is at, NULL on failure. */
void *lazy_region_create(lazy_region_t *region, size_t size);
/* Back to zero, the pages used thrown away; after a lazy_region_create that succeeded. */
void lazy_region_clear(lazy_region_t *region);
/* Releases what lazy_region_create reserved: the address it gave is no longer valid. */
void lazy_region_release(lazy_region_t *region);

#ifdef _WIN32
void lazy_region_make_block_writable(lazy_region_t *region, size_t block_index);
#endif

/* Makes the page at offset in the region writable, where the system commits pages only as they
 * are written to (Windows); nothing elsewhere. */
static INLINE void lazy_region_ensure_page_writable(lazy_region_t *region, size_t offset)
{
#ifdef _WIN32
   const size_t block_index = offset / LAZY_REGION_BLOCK_SIZE;
   if (region->writable_block_handles[block_index] == NULL)
      lazy_region_make_block_writable(region, block_index);
#else
   (void)region;
   (void)offset;
#endif
}

static INLINE void lazy_region_ensure_pages_writable(lazy_region_t *region, size_t offset,
                                                     size_t size)
{
#ifdef _WIN32
   const size_t end_offset = offset + size;
   for (; offset < end_offset; offset += LAZY_REGION_BLOCK_SIZE)
      lazy_region_ensure_page_writable(region, offset);
#else
   (void)region;
   (void)offset;
   (void)size;
#endif
}

#ifdef __cplusplus
}
#endif

#endif
