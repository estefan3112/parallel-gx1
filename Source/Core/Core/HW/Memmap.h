/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_MEMMAP_H
#define CORE_HW_MEMMAP_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Common/MemArena.h"
#include "Core/HW/MemmapC.h"
#include "Core/PowerPC/PowerPCC.h"
#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

struct mmio_mapping;
struct pointer_wrap;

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

/* The logical pages of 4 KiB, a table entry each in one allocation for them all, which takes memory
 * only where pages are used. What is counted for a block of them at a time says where the entries
 * in use are, for when all of them go. */
#define MEM_LOGICAL_PAGES (1u << (32 - PPC_HW_PAGE_INDEX_SHIFT))
#define MEM_PAGE_BLOCK_SHIFT 10
#define MEM_PAGE_BLOCK_SIZE (1u << MEM_PAGE_BLOCK_SHIFT)
#define MEM_PAGE_BLOCKS (MEM_LOGICAL_PAGES >> MEM_PAGE_BLOCK_SHIFT)

/* What the page table has for the guest pages, by what can be done with them */
enum
{
  MEM_PAGES_READABLE,
  MEM_PAGES_WRITEABLE,
  MEM_NUM_PAGE_KINDS
};

/* The emulated machine's memory and its maps in host memory. A plain struct and functions on
 * it, as everything here is to be. */
struct memory_manager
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
  struct mmio_mapping* mmio_mapping;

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

  /* the view mapped for each logical page, mapped_pointer NULL where none, and how many there are;
   * without the table, no page is mapped */
  mem_logical_view_t* page_table_views;
  u32 page_table_view_counts[MEM_PAGE_BLOCKS];
  u32 num_page_table_views;

  void* physical_page_mappings[PPC_BAT_PAGE_COUNT];
  void* logical_page_mappings[PPC_BAT_PAGE_COUNT];

  /* Where the host page size is larger than the guest page size, the translation of each guest
   * page, to tell which can be combined and mapped as one host page: 0 for none, else the address
   * with bit 0 set */
  u32* large_pages[MEM_NUM_PAGE_KINDS];
  bool has_large_pages[MEM_NUM_PAGE_KINDS][MEM_PAGE_BLOCKS];

  core_system_t* system;
};

void mem_construct(memory_manager_t* mem, core_system_t* system);
void mem_destroy(memory_manager_t* mem);

bool mem_is_address_in_fastmem_area(const memory_manager_t* mem, const u8* address);

/* Init and Shutdown */
/* The memory and the registers' map, empty. False, and nothing is mapped, where the host has no
 * memory for it. */
bool mem_init(memory_manager_t* mem);
void mem_shutdown(memory_manager_t* mem);
/* False, with nothing left mapped, where the host cannot */
bool mem_init_fastmem_arena(memory_manager_t* mem);
void mem_shutdown_fastmem_arena(memory_manager_t* mem);
void mem_do_state(memory_manager_t* mem, struct pointer_wrap* p);

/* @dbat_table: PPC_BAT_PAGE_COUNT entries */
void mem_update_dbat_mappings(memory_manager_t* mem, const u32* dbat_table);
void mem_add_page_table_mapping(memory_manager_t* mem, u32 logical_address, u32 translated_address,
                                bool writeable);
void mem_remove_page_table_mappings(memory_manager_t* mem, const u32* logical_addresses,
                                    size_t count);
bool mem_is_page_table_mapped(memory_manager_t* mem, u32 logical_address, bool* writeable);
void mem_remove_all_page_table_mappings(memory_manager_t* mem);

RETRO_END_DECLS

#endif
