/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/Memmap.h"

#include <stdlib.h>
#include <string.h>

#include "Common/Logging/LogC.h"
#include "Common/MathUtil.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/Config/MainSettings.h"
#include "Core/HW/MMIO.h"

#define MEM_ALERT false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__
#define MEM_LOG(level) level, COMMON_LOG_MEMMAP, __FILE__, __LINE__

#define MEM1_SIZE_RETAIL 0x01800000u
#define MEM1_SIZE_MAX 0x04000000u
#define MEM2_SIZE_RETAIL 0x04000000u

/* Fastmem: the views of the PowerPC's 4 GiB with address translation off and on, with room before,
 * between and after (mem_init_fastmem_arena) */
#define MEM_VIEW_SIZE ((size_t)1 << 32)
#define MEM_GUARD_SIZE ((size_t)1 << 31)
#define MEM_ARENA_SIZE (MEM_VIEW_SIZE * 2 + MEM_GUARD_SIZE * 3)

#define MEM_NUM_REGIONS 4

/* What a range of physical addresses and a region have in common */
typedef struct mem_overlap
{
   u32 start;
   u32 size;
} mem_overlap_t;

static mem_overlap_t mem_region_overlap(const mem_physical_region_t *region, u32 address, u32 size)
{
   const u64 region_end = (u64)region->physical_address + region->size;
   const u64 end        = (u64)address + size;
   mem_overlap_t overlap;
   overlap.start = region->physical_address > address ? region->physical_address : address;
   overlap.size  = 0;
   if (region->active && overlap.start < (region_end < end ? region_end : end))
      overlap.size = (u32)((region_end < end ? region_end : end) - overlap.start);
   return overlap;
}

void mem_construct(memory_manager_t *mem, core_system_t *system)
{
   memset(mem, 0, sizeof(*mem));
   mem->system = system;
   mem_arena_construct(&mem->arena);
   mem->page_size                 = (u32)mem_arena_page_size(&mem->arena);
   mem->guest_pages_per_host_page = mem->page_size / PPC_HW_PAGE_SIZE;
   if (!mem->page_size || (mem->page_size & (mem->page_size - 1)))
      mem->host_page_type = MEM_HOST_PAGES_UNSUPPORTED;
   else if (mem->page_size > PPC_HW_PAGE_SIZE)
      mem->host_page_type = MEM_HOST_PAGES_LARGE;
   else
      mem->host_page_type = MEM_HOST_PAGES_SMALL;
}

static void mem_free_page_tables(memory_manager_t *mem)
{
   int i;
   free(mem->page_table_views);
   mem->page_table_views     = NULL;
   mem->num_page_table_views = 0;
   memset(mem->page_table_view_counts, 0, sizeof(mem->page_table_view_counts));
   for (i = 0; i < MEM_NUM_PAGE_KINDS; i++)
   {
      free(mem->large_pages[i]);
      mem->large_pages[i] = NULL;
   }
   memset(mem->has_large_pages, 0, sizeof(mem->has_large_pages));
}

void mem_destroy(memory_manager_t *mem)
{
   mem_free_page_tables(mem);
   mmio_mapping_free(mem->mmio_mapping);
   mem->mmio_mapping = NULL;
   mem_arena_destroy(&mem->arena);
}

static u32 mem_mem1_size(const memory_manager_t *mem)
{
   u32 size;
   if (config_get_bool(&MAIN_RAM_OVERRIDE_ENABLE))
      return config_get_uint(&MAIN_MEM1_SIZE);
   /* The simulated memory size in the game's header was originally used to ask the Apploader to
    * simulate a smaller memory size than that in development systems. That is, it could make the
    * 48 MiB devkit act like a 24 MiB retail console during testing, or any other config.
    *
    * Dolphin is reusing this as a signal to automatically adjust the emulated memory size. The
    * upper bound is clamped to 64 MiB (maximum supported by Flipper's memory controller),
    * reflecting Apploader behaviour of clamping the simulated size to physical memory size. It is
    * never desired to emulate less than a retail console, so the lower bound is clamped to
    * 24 MiB. */
   size = core_system_simulated_memory_size(mem->system);
   if (size < MEM1_SIZE_RETAIL)
      return MEM1_SIZE_RETAIL;
   return size > MEM1_SIZE_MAX ? MEM1_SIZE_MAX : size;
}

static u32 mem_mem2_size(void)
{
   if (config_get_bool(&MAIN_RAM_OVERRIDE_ENABLE))
      return config_get_uint(&MAIN_MEM2_SIZE);
   return MEM2_SIZE_RETAIL;
}

/* The views of the physical memory, and what they are of */
static void mem_release_views(memory_manager_t *mem)
{
   int i;
   for (i = 0; i < MEM_NUM_REGIONS; i++)
   {
      const mem_physical_region_t *const region = &mem->physical_regions[i];
      if (!region->active || !*region->out_pointer)
         continue;
      mem_arena_release_view(&mem->arena, *region->out_pointer, region->size);
      *region->out_pointer = NULL;
   }
   mem_arena_release_shm_segment(&mem->arena);
}

static void mem_set_region(mem_physical_region_t *region, u8 **out_pointer, u32 address, u32 size,
      bool active, u32 *position)
{
   region->out_pointer      = out_pointer;
   region->physical_address = address;
   region->size             = size;
   region->shm_position     = active ? *position : 0;
   region->active           = active;
   if (active)
      *position += size;
}

bool mem_init(memory_manager_t *mem)
{
   const bool is_wii = core_system_is_wii();
   /* without the MMU, a GameCube has the fake VMEM hack */
   const bool has_fake_vmem = !is_wii && !core_system_is_mmu_enabled(mem->system);
   u32 mem_size             = 0;
   int i;

   mem->ram_size_real   = mem_mem1_size(mem);
   mem->ram_size        = common_next_pow2(mem->ram_size_real);
   mem->ram_mask        = mem->ram_size - 1;
   mem->fakevmem_size   = 0x02000000;
   mem->fakevmem_mask   = mem->fakevmem_size - 1;
   mem->l1_cache_size   = 0x00040000;
   mem->l1_cache_mask   = mem->l1_cache_size - 1;
   mem->exram_size_real = mem_mem2_size();
   mem->exram_size      = common_next_pow2(mem->exram_size_real);
   mem->exram_mask      = mem->exram_size - 1;

   mmio_mapping_free(mem->mmio_mapping);
   mem->mmio_mapping = mmio_mapping_new();
   if (!mem->mmio_mapping)
      return false;

   mem_set_region(&mem->physical_regions[0], &mem->ram, 0x00000000, mem->ram_size, true,
         &mem_size);
   mem_set_region(&mem->physical_regions[1], &mem->l1_cache, 0xE0000000, mem->l1_cache_size, true,
         &mem_size);
   mem_set_region(&mem->physical_regions[2], &mem->fake_vmem, 0x7E000000, mem->fakevmem_size,
         has_fake_vmem, &mem_size);
   mem_set_region(&mem->physical_regions[3], &mem->exram, 0x10000000, mem->exram_size, is_wii,
         &mem_size);
   mem_arena_grab_shm_segment(&mem->arena, mem_size, "dolphin-emu");

   memset(mem->physical_page_mappings, 0, sizeof(mem->physical_page_mappings));

   for (i = 0; i < MEM_NUM_REGIONS; i++)
   {
      const mem_physical_region_t *const region = &mem->physical_regions[i];
      const u32 first                           = region->physical_address >> PPC_BAT_INDEX_SHIFT;
      u8 *view;
      u32 k;
      if (!region->active)
         continue;

      view = (u8*)mem_arena_create_view(&mem->arena, region->shm_position, region->size);
      *region->out_pointer = view;
      if (!view)
      {
         common_msg_alert(MEM_ALERT,
               "Failed to create a view for the physical region at 0x%08X (size 0x%08X).",
               (unsigned)region->physical_address, (unsigned)region->size);
         mem_release_views(mem);
         mmio_mapping_free(mem->mmio_mapping);
         mem->mmio_mapping = NULL;
         return false;
      }
      for (k = 0; k < region->size / PPC_BAT_PAGE_SIZE; k++)
         mem->physical_page_mappings[first + k] = view + (size_t)k * PPC_BAT_PAGE_SIZE;
   }

   mem->physical_page_mappings_base = (u8*)mem->physical_page_mappings;
   mem->logical_page_mappings_base  = (u8*)mem->logical_page_mappings;
   /* every view is of a segment the system just made, which it fills with zeroes: the memory is
    * not written here, so no page is touched before the game touches it */

   common_log(MEM_LOG(COMMON_LOG_LINFO), "Memory system initialized. RAM at %p",
         (const void*)mem->ram);
   mem->is_initialized = true;
   return true;
}

void mem_shutdown(memory_manager_t *mem)
{
   mem_shutdown_fastmem_arena(mem);

   mem->is_initialized = false;
   mem_release_views(mem);
   mmio_mapping_free(mem->mmio_mapping);
   mem->mmio_mapping = NULL;
   common_log(MEM_LOG(COMMON_LOG_LINFO), "Memory system shut down.");
}

/* Fastmem */

bool mem_is_address_in_fastmem_area(const memory_manager_t *mem, const u8 *address)
{
   return address >= mem->fastmem_arena && address < mem->fastmem_arena + mem->fastmem_arena_size;
}

/* The first @count regions out of the physical view, and the arena given back */
static void mem_release_arena(memory_manager_t *mem, int count)
{
   while (count-- > 0)
   {
      const mem_physical_region_t *const region = &mem->physical_regions[count];
      if (region->active)
         mem_arena_unmap_from_memory_region(&mem->arena,
               mem->physical_base + region->physical_address, region->size);
   }
   mem_arena_release_memory_region(&mem->arena);
   mem->fastmem_arena      = NULL;
   mem->fastmem_arena_size = 0;
   mem->physical_base      = NULL;
   mem->logical_base       = NULL;
}

/* Here we set up memory mappings for fastmem. The basic idea of fastmem is that we reserve 4 GiB
 * of virtual memory and lay out the addresses within that 4 GiB range just like the memory map of
 * the emulated system. This lets the JIT emulate PPC load/store instructions by translating a PPC
 * address to a host address as follows and then using a regular load/store instruction:
 *
 * RMEM = ppcState.msr.DR ? mem->logical_base : mem->physical_base
 * host_address = RMEM + u32(ppc_address_base + ppc_address_offset)
 *
 * If the resulting host address is backed by real memory, the memory access will simply work.
 * If not, a segfault handler will backpatch the JIT code to instead call functions in MMU.cpp.
 * This way, most memory accesses will be super fast. We do pay a performance penalty for memory
 * accesses that need special handling, but they're rare enough that it's very beneficial overall.
 *
 * Note: Jit64 (but not JitArm64) sometimes takes a shortcut when computing addresses and skips
 * the cast to u32 that you see in the pseudocode above. When this happens, ppc_address_base
 * is a 32-bit value stored in a 64-bit register (which effectively makes it behave like an
 * unsigned 32-bit value), and ppc_address_offset is a signed 32-bit integer encoded directly
 * into the load/store instruction. This can cause us to undershoot or overshoot the intended
 * 4 GiB range by at most 2 GiB in either direction. So, make sure we have 2 GiB of guard pages
 * on each side of each 4 GiB range.
 *
 * We need two 4 GiB ranges, one for PPC addresses with address translation disabled
 * (mem->physical_base) and one for PPC addresses with address translation enabled
 * (mem->logical_base), so our memory map ends up looking like this:
 *
 * 2 GiB guard
 * 4 GiB view for disabled address translation
 * 2 GiB guard
 * 4 GiB view for enabled address translation
 * 2 GiB guard */
bool mem_init_fastmem_arena(memory_manager_t *mem)
{
   int i;

   mem->fastmem_arena = mem_arena_reserve_memory_region(&mem->arena, MEM_ARENA_SIZE);
   if (!mem->fastmem_arena)
   {
      common_msg_alert(MEM_ALERT, "Fastmem: failed finding a memory base.");
      return false;
   }
   mem->physical_base = mem->fastmem_arena + MEM_GUARD_SIZE;
   mem->logical_base  = mem->fastmem_arena + MEM_VIEW_SIZE + MEM_GUARD_SIZE * 2;

   for (i = 0; i < MEM_NUM_REGIONS; i++)
   {
      const mem_physical_region_t *const region = &mem->physical_regions[i];
      u8 *const base                            = mem->physical_base + region->physical_address;
      if (!region->active
            || mem_arena_map_in_memory_region(&mem->arena, region->shm_position, region->size,
                  base, true) == base)
         continue;
      common_msg_alert(MEM_ALERT, "Fastmem: failed to map the memory region at 0x%08X "
            "(size 0x%08X) into the physical region.", (unsigned)region->physical_address,
            (unsigned)region->size);
      mem_release_arena(mem, i);
      return false;
   }

   /* before the game maps any page, so that nothing is allocated in play */
   mem->page_table_views = (mem_logical_view_t*)calloc(MEM_LOGICAL_PAGES,
         sizeof(mem_logical_view_t));
   if (mem->host_page_type == MEM_HOST_PAGES_LARGE)
   {
      for (i = 0; i < MEM_NUM_PAGE_KINDS; i++)
         mem->large_pages[i] = (u32*)calloc(MEM_LOGICAL_PAGES, sizeof(u32));
   }

   mem->is_fastmem_arena_initialized = true;
   mem->fastmem_arena_size           = MEM_ARENA_SIZE;
   return true;
}

static void mem_unmap_dbat_views(memory_manager_t *mem)
{
   u32 i;
   for (i = 0; i < mem->dbat_view_count; i++)
      mem_arena_unmap_from_memory_region(&mem->arena, mem->dbat_views[i].mapped_pointer,
            mem->dbat_views[i].mapped_size);
   mem->dbat_view_count = 0;
}

void mem_shutdown_fastmem_arena(memory_manager_t *mem)
{
   if (!mem->is_fastmem_arena_initialized)
      return;
   mem_unmap_dbat_views(mem);
   mem_remove_all_page_table_mappings(mem);
   mem_release_arena(mem, MEM_NUM_REGIONS);
   mem_free_page_tables(mem);
   mem->is_fastmem_arena_initialized = false;
}

/* The DBATs */

/* A run of logical addresses into a region: into the arena, where there is one, and into the table
 * for where there is not */
static void mem_map_dbat_view(memory_manager_t *mem, const mem_physical_region_t *region,
      u32 logical_address, u32 translated_address, u32 size)
{
   const u32 position = translated_address - region->physical_address;
   u8 *const target   = *region->out_pointer + position;
   u32 k;

   if (mem->is_fastmem_arena_initialized)
   {
      void *const view = mem_arena_map_in_memory_region(&mem->arena,
            (int64_t)region->shm_position + position, size, mem->logical_base + logical_address,
            true);
      if (!view)
      {
         common_msg_alert(MEM_ALERT, "DBAT: failed to map the memory region at 0x%08X "
               "(size 0x%08X) into the logical region at 0x%08X.", (unsigned)translated_address,
               (unsigned)size, (unsigned)logical_address);
         return;
      }
      if (mem->dbat_view_count == MEM_MAX_DBAT_VIEWS)
      {
         /* it stays unmapped: accesses through it take the slow path */
         common_log(MEM_LOG(COMMON_LOG_LERROR), "Too many DBAT views; 0x%08X not mapped.",
               (unsigned)logical_address);
         mem_arena_unmap_from_memory_region(&mem->arena, view, size);
         return;
      }
      mem->dbat_views[mem->dbat_view_count].mapped_pointer = view;
      mem->dbat_views[mem->dbat_view_count].mapped_size    = size;
      mem->dbat_views[mem->dbat_view_count].writeable      = true;
      mem->dbat_view_count++;
   }

   for (k = 0; k < size / PPC_BAT_PAGE_SIZE; k++)
      mem->logical_page_mappings[(logical_address >> PPC_BAT_INDEX_SHIFT) + k] =
         target + (size_t)k * PPC_BAT_PAGE_SIZE;
}

void mem_update_dbat_mappings(memory_manager_t *mem, const u32 *dbat_table)
{
   u32 i = 0;

   mem_unmap_dbat_views(mem);
   mem_remove_all_page_table_mappings(mem);
   memset(mem->logical_page_mappings, 0, sizeof(mem->logical_page_mappings));

   while (i < PPC_BAT_PAGE_COUNT)
   {
      const u32 logical_address    = i << PPC_BAT_INDEX_SHIFT;
      const u32 translated_address = dbat_table[i] & PPC_BAT_RESULT_MASK;
      const u32 first              = i;
      u32 size;
      int k;

      if (!(dbat_table[i++] & PPC_BAT_PHYSICAL_BIT))
         continue;
#ifndef IPHONEOS
      /* what goes on from it, as one */
      while (i < PPC_BAT_PAGE_COUNT && (dbat_table[i] & PPC_BAT_PHYSICAL_BIT)
            && (dbat_table[i] & PPC_BAT_RESULT_MASK)
               == translated_address + (i - first) * PPC_BAT_PAGE_SIZE)
         i++;
#endif
      size = (i - first) * PPC_BAT_PAGE_SIZE;

      for (k = 0; k < MEM_NUM_REGIONS; k++)
      {
         const mem_overlap_t overlap = mem_region_overlap(&mem->physical_regions[k],
               translated_address, size);
         if (overlap.size)
            mem_map_dbat_view(mem, &mem->physical_regions[k],
                  logical_address + (overlap.start - translated_address), overlap.start,
                  overlap.size);
      }
   }
}

/* The page table */

static void mem_clear_view(memory_manager_t *mem, mem_logical_view_t *view)
{
   mem_arena_unmap_from_memory_region(&mem->arena, view->mapped_pointer, view->mapped_size);
   view->mapped_pointer = NULL;
   view->mapped_size    = 0;
   view->writeable      = false;
}

static void mem_add_host_page(memory_manager_t *mem, u32 logical_address, u32 translated_address,
      bool writeable, u32 size)
{
   const u32 page = logical_address >> PPC_HW_PAGE_INDEX_SHIFT;
   mem_logical_view_t *view;
   int i;

   if (!mem->page_table_views)
      return;
   view = &mem->page_table_views[page];
   for (i = 0; i < MEM_NUM_REGIONS; i++)
   {
      const mem_physical_region_t *const region = &mem->physical_regions[i];
      const mem_overlap_t overlap = mem_region_overlap(region, translated_address, size);
      u8 *base;
      if (!overlap.size)
         continue;

      base = mem->logical_base + logical_address + (overlap.start - translated_address);
      if (view->mapped_pointer)
      {
         /* the same again: only its protection */
         if (view->mapped_pointer != base || view->mapped_size != overlap.size)
            continue;
         if (mem_arena_change_mapping_protection(&mem->arena, base, overlap.size, writeable))
            view->writeable = writeable;
         else
            common_msg_alert(MEM_ALERT, "Page table: failed to change the protection of the "
                  "memory region at 0x%08X (size 0x%08X, logical region at 0x%08X).",
                  (unsigned)overlap.start, (unsigned)overlap.size, (unsigned)logical_address);
         continue;
      }

      view->mapped_pointer = mem_arena_map_in_memory_region(&mem->arena,
            (int64_t)region->shm_position + (overlap.start - region->physical_address),
            overlap.size, base, writeable);
      if (!view->mapped_pointer)
      {
         common_msg_alert(MEM_ALERT, "Page table: failed to map the memory region at 0x%08X "
               "(size 0x%08X) into the logical region at 0x%08X.", (unsigned)overlap.start,
               (unsigned)overlap.size, (unsigned)logical_address);
         continue;
      }
      view->mapped_size = overlap.size;
      view->writeable   = writeable;
      mem->page_table_view_counts[page >> MEM_PAGE_BLOCK_SHIFT]++;
      mem->num_page_table_views++;
   }
}

static void mem_remove_host_page(memory_manager_t *mem, u32 logical_address)
{
   const u32 page = logical_address >> PPC_HW_PAGE_INDEX_SHIFT;
   if (!mem->page_table_views || !mem->page_table_views[page].mapped_pointer)
      return;
   mem_clear_view(mem, &mem->page_table_views[page]);
   mem->page_table_view_counts[page >> MEM_PAGE_BLOCK_SHIFT]--;
   mem->num_page_table_views--;
}

/* A guest page into the table of large pages; whether its host page can be mapped then: all of its
 * guest pages are there, and in one host page */
static bool mem_add_large_page(memory_manager_t *mem, u32 logical_address, u32 translated_address,
      int kind)
{
   const u32 page  = logical_address >> PPC_HW_PAGE_INDEX_SHIFT;
   const u32 count = mem->guest_pages_per_host_page;
   const u32 *entries;
   u32 i;

   if (!mem->large_pages[kind])
      return false;
   mem->large_pages[kind][page]                            = translated_address | 1;
   mem->has_large_pages[kind][page >> MEM_PAGE_BLOCK_SHIFT] = true;

   entries = &mem->large_pages[kind][page & ~(count - 1)];
   if ((entries[0] & (mem->page_size - 1)) != 1)
      return false;
   for (i = 1; i < count; i++)
   {
      if (entries[i] != entries[0] + i * PPC_HW_PAGE_SIZE)
         return false;
   }
   return true;
}

void mem_add_page_table_mapping(memory_manager_t *mem, u32 logical_address, u32 translated_address,
      bool writeable)
{
   if (!mem->is_fastmem_arena_initialized)
      return;
   if (mem->host_page_type == MEM_HOST_PAGES_SMALL)
      mem_add_host_page(mem, logical_address, translated_address, writeable, PPC_HW_PAGE_SIZE);
   else if (mem->host_page_type == MEM_HOST_PAGES_LARGE)
   {
      const u32 mask          = ~(mem->page_size - 1);
      const bool is_readable  = mem_add_large_page(mem, logical_address, translated_address,
            MEM_PAGES_READABLE);
      const bool is_writeable = writeable && mem_add_large_page(mem, logical_address,
            translated_address, MEM_PAGES_WRITEABLE);
      if (is_readable || is_writeable)
         mem_add_host_page(mem, logical_address & mask, translated_address & mask, is_writeable,
               mem->page_size);
   }
}

void mem_remove_page_table_mappings(memory_manager_t *mem, const u32 *logical_addresses,
      size_t count)
{
   size_t i;
   for (i = 0; i < count; i++)
   {
      int kind;
      for (kind = 0; kind < MEM_NUM_PAGE_KINDS; kind++)
      {
         if (mem->large_pages[kind])
            mem->large_pages[kind][logical_addresses[i] >> PPC_HW_PAGE_INDEX_SHIFT] = 0;
      }
      mem_remove_host_page(mem, logical_addresses[i] & ~(mem->page_size - 1));
   }
}

bool mem_is_page_table_mapped(memory_manager_t *mem, u32 logical_address, bool *writeable)
{
   const mem_logical_view_t *view;
   if (!mem->page_table_views)
      return false;
   view = &mem->page_table_views[(logical_address & ~(mem->page_size - 1))
      >> PPC_HW_PAGE_INDEX_SHIFT];
   if (!view->mapped_pointer)
      return false;
   *writeable = view->writeable;
   return true;
}

void mem_remove_all_page_table_mappings(memory_manager_t *mem)
{
   u32 i, k;
   int kind;
   for (i = 0; i < MEM_PAGE_BLOCKS && mem->num_page_table_views; i++)
   {
      mem_logical_view_t *const block = &mem->page_table_views[(size_t)i << MEM_PAGE_BLOCK_SHIFT];
      mem->num_page_table_views -= mem->page_table_view_counts[i];
      for (k = 0; mem->page_table_view_counts[i]; k++)
      {
         if (!block[k].mapped_pointer)
            continue;
         mem_clear_view(mem, &block[k]);
         mem->page_table_view_counts[i]--;
      }
   }
   for (kind = 0; kind < MEM_NUM_PAGE_KINDS; kind++)
   {
      if (!mem->large_pages[kind])
         continue;
      for (i = 0; i < MEM_PAGE_BLOCKS; i++)
      {
         if (!mem->has_large_pages[kind][i])
            continue;
         memset(&mem->large_pages[kind][(size_t)i << MEM_PAGE_BLOCK_SHIFT], 0,
               MEM_PAGE_BLOCK_SIZE * sizeof(u32));
         mem->has_large_pages[kind][i] = false;
      }
   }
}

/* States */

void mem_do_state(memory_manager_t *mem, pointer_wrap_t *p)
{
   const bool has_fake_vmem_now = mem->fake_vmem != NULL;
   const bool has_exram_now     = mem->exram != NULL;
   const u32 fake_vmem_size_now = has_fake_vmem_now ? mem->fakevmem_size : 0;
   const u32 exram_size_now     = has_exram_now ? mem->exram_size : 0;
   u32 ram_size                 = mem->ram_size;
   u32 l1_cache_size            = mem->l1_cache_size;
   bool has_fake_vmem           = has_fake_vmem_now;
   u32 fake_vmem_size           = fake_vmem_size_now;
   bool has_exram               = has_exram_now;
   u32 exram_size               = exram_size_now;

   POINTER_WRAP_DO(p, ram_size);
   POINTER_WRAP_DO(p, l1_cache_size);
   pointer_wrap_do_bool(p, &has_fake_vmem);
   POINTER_WRAP_DO(p, fake_vmem_size);
   pointer_wrap_do_bool(p, &has_exram);
   POINTER_WRAP_DO(p, exram_size);

   /* One of other memory is refused: supporting it would require a bunch of reinitialization of
    * things that depend on these. */
   if (ram_size != mem->ram_size || l1_cache_size != mem->l1_cache_size
         || has_fake_vmem != has_fake_vmem_now || fake_vmem_size != fake_vmem_size_now
         || has_exram != has_exram_now || exram_size != exram_size_now)
   {
      core_display_message("State is incompatible with current memory settings (MMU and/or memory "
            "overrides). Aborting load state.");
      p->mode = POINTER_WRAP_VERIFY;
      return;
   }

   pointer_wrap_do(p, mem->ram, ram_size);
   pointer_wrap_do(p, mem->l1_cache, l1_cache_size);
   pointer_wrap_do_marker(p, "Memory RAM");
   if (has_fake_vmem)
      pointer_wrap_do(p, mem->fake_vmem, fake_vmem_size);
   pointer_wrap_do_marker(p, "Memory FakeVMEM");
   if (has_exram)
      pointer_wrap_do(p, mem->exram, exram_size);
   pointer_wrap_do_marker(p, "Memory EXRAM");
}

/* Accesses by the hardware */

u32 mem_mem1_size_real(const memory_manager_t *mem)
{
   return mem->ram_size_real;
}

u32 mem_mem2_size_real(const memory_manager_t *mem)
{
   return mem->exram_size_real;
}

mmio_mapping_t *mem_mmio(const memory_manager_t *mem)
{
   return mem->mmio_mapping;
}

u8 *mem_get_pointer_and_size(const memory_manager_t *mem, u32 address, size_t *size)
{
   const struct power_pc *ppc;
   /* TODO: Should we be masking off more bits here? Can all devices access EXRAM? */
   address &= 0x3FFFFFFF;
   if (address < mem->ram_size_real)
   {
      *size = mem->ram_size_real - address;
      return mem->ram + address;
   }
   if (mem->exram && (address >> 28) == 0x1 && (address & 0x0FFFFFFF) < mem->exram_size_real)
   {
      const u32 offset = address & 0x0FFFFFFF;
      *size = mem->exram_size_real - offset;
      return mem->exram + offset;
   }

   ppc = core_system_ppc(mem->system);
   common_msg_alert(MEM_ALERT, "Unknown Pointer %#010x PC %#010x LR %#010x", (unsigned)address,
         (unsigned)ppc->ppc_state.pc, (unsigned)LR(ppc->ppc_state));
   *size = 0;
   return NULL;
}

u8 *mem_get_pointer_for_range(const memory_manager_t *mem, u32 address, size_t size)
{
   size_t available;
   u8 *const pointer = mem_get_pointer_and_size(mem, address, &available);
   /* that raised an alert itself */
   if (!pointer)
      return NULL;
   if (available < size)
   {
      common_msg_alert(MEM_ALERT, "Oversized range: %#lx bytes at %#010x", (unsigned long)size,
            (unsigned)address);
      return NULL;
   }
   return pointer;
}

/* The same for the copies, whose size may be 0 */
static u8 *mem_get_copy_pointer(const memory_manager_t *mem, u32 address, size_t size,
      const char *what)
{
   u8 *pointer;
   if (!size)
      return NULL;
   pointer = mem_get_pointer_for_range(mem, address, size);
   if (!pointer)
      common_msg_alert(MEM_ALERT, "Invalid range to %s: %#lx bytes at %#010x", what,
            (unsigned long)size, (unsigned)address);
   return pointer;
}

void mem_copy_from_emu(const memory_manager_t *mem, void *data, u32 address, size_t size)
{
   const u8 *const pointer = mem_get_copy_pointer(mem, address, size, "copy from");
   if (pointer)
      memcpy(data, pointer, size);
}

void mem_copy_to_emu(memory_manager_t *mem, u32 address, const void *data, size_t size)
{
   u8 *const pointer = mem_get_copy_pointer(mem, address, size, "copy to");
   if (pointer)
      memcpy(pointer, data, size);
}

void mem_memset(memory_manager_t *mem, u32 address, u8 value, size_t size)
{
   u8 *const pointer = mem_get_copy_pointer(mem, address, size, "set");
   if (pointer)
      memset(pointer, value, size);
}

void mem_copy_string_from_emu(const memory_manager_t *mem, char *out, u32 em_address, size_t size)
{
   out[0] = '\0';
   mem_copy_from_emu(mem, out, em_address, size);
   out[size] = '\0';
}

u8 mem_read_u8(const memory_manager_t *mem, u32 address)
{
   u8 value = 0;
   mem_copy_from_emu(mem, &value, address, sizeof(value));
   return value;
}

u16 mem_read_u16(const memory_manager_t *mem, u32 address)
{
   u16 value = 0;
   mem_copy_from_emu(mem, &value, address, sizeof(value));
   return common_swap16(value);
}

u32 mem_read_u32(const memory_manager_t *mem, u32 address)
{
   u32 value = 0;
   mem_copy_from_emu(mem, &value, address, sizeof(value));
   return common_swap32(value);
}

u64 mem_read_u64(const memory_manager_t *mem, u32 address)
{
   u64 value = 0;
   mem_copy_from_emu(mem, &value, address, sizeof(value));
   return common_swap64(value);
}

u32 mem_read_u32_swap(const memory_manager_t *mem, u32 address)
{
   u32 value = 0;
   mem_copy_from_emu(mem, &value, address, sizeof(value));
   return value;
}

void mem_write_u8(memory_manager_t *mem, u8 value, u32 address)
{
   mem_copy_to_emu(mem, address, &value, sizeof(value));
}

void mem_write_u16(memory_manager_t *mem, u16 value, u32 address)
{
   const u16 swapped = common_swap16(value);
   mem_copy_to_emu(mem, address, &swapped, sizeof(swapped));
}

void mem_write_u32(memory_manager_t *mem, u32 value, u32 address)
{
   const u32 swapped = common_swap32(value);
   mem_copy_to_emu(mem, address, &swapped, sizeof(swapped));
}

void mem_write_u64(memory_manager_t *mem, u64 value, u32 address)
{
   const u64 swapped = common_swap64(value);
   mem_copy_to_emu(mem, address, &swapped, sizeof(swapped));
}

void mem_write_u32_swap(memory_manager_t *mem, u32 value, u32 address)
{
   mem_copy_to_emu(mem, address, &value, sizeof(value));
}

void mem_write_u64_swap(memory_manager_t *mem, u64 value, u32 address)
{
   mem_copy_to_emu(mem, address, &value, sizeof(value));
}

static void mem_copy_swapped16(void *to, const void *from, size_t size)
{
   u16 *const dst       = (u16*)to;
   const u16 *const src = (const u16*)from;
   size_t i;
   for (i = 0; i < size / sizeof(u16); i++)
      dst[i] = common_swap16(src[i]);
}

static void mem_copy_swapped32(void *to, const void *from, size_t size)
{
   u32 *const dst       = (u32*)to;
   const u32 *const src = (const u32*)from;
   size_t i;
   for (i = 0; i < size / sizeof(u32); i++)
      dst[i] = common_swap32(src[i]);
}

void mem_copy_from_emu_swapped16(const memory_manager_t *mem, void *data, u32 address, size_t size)
{
   const u8 *const pointer = mem_get_pointer_for_range(mem, address, size);
   if (pointer)
      mem_copy_swapped16(data, pointer, size);
}

void mem_copy_from_emu_swapped32(const memory_manager_t *mem, void *data, u32 address, size_t size)
{
   const u8 *const pointer = mem_get_pointer_for_range(mem, address, size);
   if (pointer)
      mem_copy_swapped32(data, pointer, size);
}

void mem_copy_to_emu_swapped16(memory_manager_t *mem, u32 address, const void *data, size_t size)
{
   u8 *const pointer = mem_get_pointer_for_range(mem, address, size);
   if (pointer)
      mem_copy_swapped16(pointer, data, size);
}

void mem_copy_to_emu_swapped32(memory_manager_t *mem, u32 address, const void *data, size_t size)
{
   u8 *const pointer = mem_get_pointer_for_range(mem, address, size);
   if (pointer)
      mem_copy_swapped32(pointer, data, size);
}
