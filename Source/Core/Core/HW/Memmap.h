// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>

#include "Common/CommonTypes.h"
#include "Common/MathUtil.h"
#include "Common/MemArena.h"
#include "Common/Swap.h"
#include "Core/PowerPC/MMU.h"

// Global declarations
struct pointer_wrap;
namespace Core
{
class System;
}
typedef struct mmio_mapping mmio_mapping_t;

namespace Memory
{
constexpr u32 MEM1_BASE_ADDR = 0x80000000U;
constexpr u32 MEM2_BASE_ADDR = 0x90000000U;
constexpr u32 MEM1_SIZE_RETAIL = 0x01800000U;
constexpr u32 MEM1_SIZE_GDEV = 0x04000000U;
constexpr u32 MEM1_SIZE_MAX = 0x04000000U;
constexpr u32 MEM2_SIZE_RETAIL = 0x04000000U;
constexpr u32 MEM2_SIZE_NDEV = 0x08000000U;
constexpr u32 MEM2_SIZE_MAX = 0x08000000U;

}  // namespace Memory

/* A region of the emulated machine's physical memory, and the view of it backing it */
typedef struct mem_physical_region
{
  u8** out_pointer;
  u32 physical_address;
  u32 size;
  u32 flags; /* MEM_REGION_* */
  u32 shm_position;
  bool active;
} mem_physical_region_t;

#define MEM_REGION_ALWAYS 0
#define MEM_REGION_FAKE_VMEM 1
#define MEM_REGION_WII_ONLY 2

typedef struct mem_logical_view
{
  void* mapped_pointer;
  u32 mapped_size;
  bool writeable;
} mem_logical_view_t;

typedef enum mem_host_page_type
{
  /* 4K or smaller */
  MEM_HOST_PAGES_SMALL,
  /* 8K or larger */
  MEM_HOST_PAGES_LARGE,
  /* the APIs needed are not there, or the page size is not a power of 2 */
  MEM_HOST_PAGES_UNSUPPORTED
} mem_host_page_type_t;

/* Views mapped for the DBATs: a handful of runs, one per BAT range and region */
#define MEM_MAX_DBAT_VIEWS 256

/* Per logical guest page (4 KiB), in a two-level table: a block covers MEM_PAGE_BLOCK_SIZE
 * pages. The blocks are one allocation made with the fastmem arena, taking memory as their pages
 * are used, and kept until shutdown. */
#define MEM_PAGE_BLOCK_SHIFT 10
#define MEM_PAGE_BLOCK_SIZE (1u << MEM_PAGE_BLOCK_SHIFT)
#define MEM_PAGE_BLOCKS (1u << (32 - 12 - MEM_PAGE_BLOCK_SHIFT))

/* A guest page with no translation, in the large page tables */
#define MEM_INVALID_MAPPING 0xFFFFFFFFu

/* The emulated machine's memory and its maps in host memory. A plain struct and functions on
 * it, as everything here is to be. */
typedef struct memory_manager
{
  /* Base is a pointer to the base of the memory map. Yes, some MMU tricks are used to set up a
   * full GC or Wii memory map in process memory. In 64-bit, this might point to "high memory"
   * (above the 32-bit limit), so be sure to load it into a 64-bit register. */
  u8* fastmem_arena;
  size_t fastmem_arena_size;
  u8* physical_base;
  u8* logical_base;

  /* This page table is used for a "soft MMU" implementation when setting up the full memory map
   * in process memory isn't possible. */
  u8* physical_page_mappings_base;
  u8* logical_page_mappings_base;

  /* The actual memory used for backing the memory map. */
  u8* ram;
  u8* exram;
  u8* l1_cache;
  u8* fake_vmem;

  /* ram_size is the amount allocated by the emulator, whereas ram_size_real is what will be
   * reported in lowmem, and thus used by emulated software. Note: Writing to lowmem is done by
   * IPL. If using retail IPL, it will always be set to 24MB. */
  u32 ram_size_real;
  u32 ram_size;
  u32 ram_mask;
  u32 fakevmem_size;
  u32 fakevmem_mask;
  u32 l1_cache_size;
  u32 l1_cache_mask;
  /* exram_size is the amount allocated by the emulator, whereas exram_size_real is what gets
   * used by emulated software. If using retail IOS, it will always be set to 64MB. */
  u32 exram_size_real;
  u32 exram_size;
  u32 exram_mask;

  bool is_fastmem_arena_initialized;

  /* Init() to Shutdown() */
  bool is_initialized;

  /* made at Init, deleted at Shutdown */
  mmio_mapping_t* mmio_mapping;

  mem_arena_t arena;

  u32 page_size;
  u32 guest_pages_per_host_page;
  mem_host_page_type_t host_page_type;

  /* Dolphin allocates memory to represent four regions:
   * - 32MB RAM (actually 24MB on hardware), available on GameCube and Wii
   * - 64MB "EXRAM", RAM only available on Wii
   * - 32MB FakeVMem, allocated in GameCube mode when MMU support is turned off.
   *   This is used to approximate the behavior of a common library which pages
   *   memory to and from the DSP's dedicated RAM. The DSP's RAM (ARAM) isn't
   *   directly addressable on GameCube.
   * - 256KB Locked L1, to represent cache lines allocated out of the L1 data
   *   cache in Locked L1 mode.  Dolphin does not emulate this hardware feature
   *   accurately; it just pretends there is extra memory at 0xE0000000.
   *
   * The 4GB starting at physical_base represents access from the CPU
   * with address translation turned off. (This is only used by the CPU;
   * other devices, like the GPU, use other rules, approximated by
   * mem_get_pointer_and_size.) This memory is laid out as follows:
   * [0x00000000, 0x02000000) - 32MB RAM
   * [0x02000000, 0x08000000) - Mirrors of 32MB RAM (not handled here)
   * [0x08000000, 0x0C000000) - EFB "mapping" (not handled here)
   * [0x0C000000, 0x0E000000) - MMIO etc. (not handled here)
   * [0x10000000, 0x14000000) - 64MB RAM (Wii-only; slightly slower)
   * [0x7E000000, 0x80000000) - FakeVMEM
   * [0xE0000000, 0xE0040000) - 256KB locked L1
   *
   * The 4GB starting at logical_base represents access from the CPU
   * with address translation turned on.  This mapping is computed based
   * on the BAT registers.
   *
   * Each of these 4GB regions is surrounded by 2GB of empty space so overflows
   * in address computation in the JIT don't access unrelated memory.
   *
   * The neighboring mirrors of RAM ([0x02000000, 0x08000000), etc.) exist because
   * the bus masks off the bits in question for RAM accesses; using them is a
   * terrible idea because the CPU cache won't handle them correctly, but a
   * few buggy games (notably Rogue Squadron 2) use them by accident. They
   * aren't backed by memory mappings because they are used very rarely.
   *
   * TODO: The actual size of RAM is 24MB; the other 8MB shouldn't be backed by actual memory.
   * TODO: Do we want to handle the mirrors of the GC RAM? */
  mem_physical_region_t physical_regions[4];

  mem_logical_view_t dbat_views[MEM_MAX_DBAT_VIEWS];
  u32 dbat_view_count;

  /* the view mapped for a page table entry, mapped_pointer NULL when none */
  mem_logical_view_t* page_table_views[MEM_PAGE_BLOCKS];
  mem_logical_view_t* page_table_view_pool;
  u32 page_table_view_counts[MEM_PAGE_BLOCKS];

  void* physical_page_mappings[PowerPC::BAT_PAGE_COUNT];
  void* logical_page_mappings[PowerPC::BAT_PAGE_COUNT];

  /* If the host page size is larger than the guest page size, these two tables keep the
   * translation of each guest page, MEM_INVALID_MAPPING when none, to tell which guest pages can
   * be combined and mapped as one host page; same blocks as above, one u32 per guest page. */
  u32* large_readable_pages[MEM_PAGE_BLOCKS];
  u32* large_writeable_pages[MEM_PAGE_BLOCKS];

  Core::System* system;
} memory_manager_t;

void mem_construct(memory_manager_t* mem, Core::System* system);
void mem_destroy(memory_manager_t* mem);

bool mem_is_address_in_fastmem_area(const memory_manager_t* mem, const u8* address);

/* Init and Shutdown */
void mem_init_mmio(memory_manager_t* mem, Core::System& system);
void mem_init(memory_manager_t* mem);
void mem_shutdown(memory_manager_t* mem);
bool mem_init_fastmem_arena(memory_manager_t* mem);
void mem_shutdown_fastmem_arena(memory_manager_t* mem);
void mem_do_state(memory_manager_t* mem, struct pointer_wrap* p);

void mem_update_dbat_mappings(memory_manager_t* mem, const PowerPC::BatTable& dbat_table);
void mem_add_page_table_mapping(memory_manager_t* mem, u32 logical_address, u32 translated_address,
                                bool writeable);
void mem_remove_page_table_mappings(memory_manager_t* mem, const u32* logical_addresses,
                                    size_t count);
bool mem_is_page_table_mapped(memory_manager_t* mem, u32 logical_address, bool* writeable);
void mem_remove_all_page_table_mappings(memory_manager_t* mem);

/* Routines to access physically addressed memory, designed for use by emulated hardware outside
 * the CPU. */
std::string mem_get_string(const memory_manager_t* mem, u32 em_address, size_t size);
/* A fixed size string, potentially null terminated or null padded, into out of size + 1 chars */
void mem_copy_string_from_emu(const memory_manager_t* mem, char* out, u32 em_address, size_t size);

/* If the specified guest address is within a valid memory region, returns the host address
 * corresponding to it, lent, and stores how many bytes follow it in that region. Otherwise
 * returns NULL and stores 0. */
u8* mem_get_pointer_and_size(const memory_manager_t* mem, u32 address, size_t* size);

/* If the specified range is within a single valid memory region, returns a pointer to the start
 * of the corresponding range in host memory. Otherwise, returns NULL. */
u8* mem_get_pointer_for_range(const memory_manager_t* mem, u32 address, size_t size);
void mem_copy_from_emu(const memory_manager_t* mem, void* data, u32 address, size_t size);
void mem_copy_to_emu(memory_manager_t* mem, u32 address, const void* data, size_t size);
void mem_memset(memory_manager_t* mem, u32 address, u8 value, size_t size);
u8 mem_read_u8(const memory_manager_t* mem, u32 address);
u16 mem_read_u16(const memory_manager_t* mem, u32 address);
u32 mem_read_u32(const memory_manager_t* mem, u32 address);
u64 mem_read_u64(const memory_manager_t* mem, u32 address);
u32 mem_read_u32_swap(const memory_manager_t* mem, u32 address);
void mem_write_u8(memory_manager_t* mem, u8 var, u32 address);
void mem_write_u16(memory_manager_t* mem, u16 var, u32 address);
void mem_write_u32(memory_manager_t* mem, u32 var, u32 address);
void mem_write_u64(memory_manager_t* mem, u64 var, u32 address);
void mem_write_u32_swap(memory_manager_t* mem, u32 var, u32 address);
void mem_write_u64_swap(memory_manager_t* mem, u64 var, u32 address);

/* Byteswapped copies of 16- and 32-bit words, size in bytes */
void mem_copy_from_emu_swapped16(const memory_manager_t* mem, void* data, u32 address, size_t size);
void mem_copy_from_emu_swapped32(const memory_manager_t* mem, void* data, u32 address, size_t size);
void mem_copy_to_emu_swapped16(memory_manager_t* mem, u32 address, const void* data, size_t size);
void mem_copy_to_emu_swapped32(memory_manager_t* mem, u32 address, const void* data, size_t size);
