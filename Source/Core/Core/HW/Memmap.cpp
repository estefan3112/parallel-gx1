// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// NOTE:
// These functions are primarily used by the interpreter versions of the LoadStore instructions.
// However, if a JITed instruction (for example lwz) wants to access a bad memory area that call
// may be redirected here (for example to Read_U32()).

#include "Core/HW/Memmap.h"

#include <bit>
#include <cinttypes>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <tuple>

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/MathUtil.h"
#include "Common/MemArena.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/Config/MainSettings.h"
#include "Core/Core.h"
#include "Core/HW/AudioInterface.h"
#include "Core/HW/DSP.h"
#include "Core/HW/DVD/DVDInterface.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/MemoryInterface.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/SI/SI.h"
#include "Core/HW/VideoInterface.h"
#include "Core/HW/WII_IPC.h"
#include "Core/PowerPC/JitCommon/JitBase.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"
#include "VideoCommon/CommandProcessor.h"
#include "VideoCommon/PixelEngine.h"

static mem_host_page_type_t mem_host_page_type_for(u32 page_size)
{
  if (!std::has_single_bit(page_size))
    return MEM_HOST_PAGES_UNSUPPORTED;

  return page_size > PowerPC::HW_PAGE_SIZE ? MEM_HOST_PAGES_LARGE : MEM_HOST_PAGES_SMALL;
}

void mem_construct(memory_manager_t* mem, Core::System* system)
{
  mem->fastmem_arena = NULL;
  mem->fastmem_arena_size = 0;
  mem->physical_base = NULL;
  mem->logical_base = NULL;
  mem->physical_page_mappings_base = NULL;
  mem->logical_page_mappings_base = NULL;
  mem->ram = NULL;
  mem->exram = NULL;
  mem->l1_cache = NULL;
  mem->fake_vmem = NULL;
  mem->ram_size_real = 0;
  mem->ram_size = 0;
  mem->ram_mask = 0;
  mem->fakevmem_size = 0;
  mem->fakevmem_mask = 0;
  mem->l1_cache_size = 0;
  mem->l1_cache_mask = 0;
  mem->exram_size_real = 0;
  mem->exram_size = 0;
  mem->exram_mask = 0;
  mem->is_fastmem_arena_initialized = false;
  mem->is_initialized = false;
  mem->mmio_mapping = NULL;
  mem_arena_construct(&mem->arena);
  mem->page_size = static_cast<u32>(mem_arena_page_size(&mem->arena));
  mem->guest_pages_per_host_page = mem->page_size / PowerPC::HW_PAGE_SIZE;
  mem->host_page_type = mem_host_page_type_for(mem->page_size);
  memset(mem->physical_regions, 0, sizeof(mem->physical_regions));
  memset(mem->dbat_views, 0, sizeof(mem->dbat_views));
  mem->dbat_view_count = 0;
  memset(mem->page_table_views, 0, sizeof(mem->page_table_views));
  mem->page_table_view_pool = NULL;
  memset(mem->page_table_view_counts, 0, sizeof(mem->page_table_view_counts));
  memset(mem->physical_page_mappings, 0, sizeof(mem->physical_page_mappings));
  memset(mem->logical_page_mappings, 0, sizeof(mem->logical_page_mappings));
  memset(mem->large_readable_pages, 0, sizeof(mem->large_readable_pages));
  memset(mem->large_writeable_pages, 0, sizeof(mem->large_writeable_pages));
  mem->system = system;
}

static void mem_free_page_tables(memory_manager_t* mem);
static void mem_try_add_large_page_mapping(memory_manager_t* mem, u32 logical_address,
                                           u32 translated_address, bool writeable);
static void mem_add_host_page_table_mapping(memory_manager_t* mem, u32 logical_address,
                                            u32 translated_address, bool writeable,
                                            u32 logical_size);
static void mem_remove_large_page_mapping(memory_manager_t* mem, u32 logical_address);
static void mem_remove_host_page_table_mapping(memory_manager_t* mem, u32 logical_address);
static bool mem_try_add_large_page_mapping_to(memory_manager_t* mem, u32 logical_address,
                                              u32 translated_address, u32** table);
static bool mem_can_map_guest_pages_as_one(const memory_manager_t* mem, const u32* entries);
static void mem_remove_large_page_mapping_from(memory_manager_t* mem, u32 logical_address,
                                               u32** table);

void mem_destroy(memory_manager_t* mem)
{
  mem_free_page_tables(mem);
  mmio_mapping_free(mem->mmio_mapping);
  mem->mmio_mapping = NULL;
  mem_arena_destroy(&mem->arena);
}

static void mem_free_page_tables(memory_manager_t* mem)
{
  u32 i;
  for (i = 0; i < MEM_PAGE_BLOCKS; i++)
  {
    if (!mem->page_table_view_pool)
      std::free(mem->page_table_views[i]);
    mem->page_table_views[i] = NULL;
    mem->page_table_view_counts[i] = 0;
    std::free(mem->large_readable_pages[i]);
    mem->large_readable_pages[i] = NULL;
    std::free(mem->large_writeable_pages[i]);
    mem->large_writeable_pages[i] = NULL;
  }
  std::free(mem->page_table_view_pool);
  mem->page_table_view_pool = NULL;
}

static void mem_unmap_dbat_views(memory_manager_t* mem)
{
  u32 i;
  for (i = 0; i < mem->dbat_view_count; i++)
    mem_arena_unmap_from_memory_region(&mem->arena, mem->dbat_views[i].mapped_pointer,
                                       mem->dbat_views[i].mapped_size);
  mem->dbat_view_count = 0;
}

// The view of the page at logical_address; with create, its block allocated if need be.
static mem_logical_view_t* mem_get_page_table_view(memory_manager_t* mem, u32 logical_address,
                                                   bool create)
{
  const u32 page = logical_address >> 12;
  mem_logical_view_t* block = mem->page_table_views[page >> MEM_PAGE_BLOCK_SHIFT];
  if (!block)
  {
    if (!create)
      return NULL;
    block = static_cast<mem_logical_view_t*>(
        std::calloc(MEM_PAGE_BLOCK_SIZE, sizeof(mem_logical_view_t)));
    if (!block)
      return NULL;
    mem->page_table_views[page >> MEM_PAGE_BLOCK_SHIFT] = block;
  }
  return &block[page & (MEM_PAGE_BLOCK_SIZE - 1)];
}

void mem_init_mmio(memory_manager_t* mem, Core::System& system)
{
  mmio_mapping_free(mem->mmio_mapping);
  mem->mmio_mapping = mmio_mapping_new();

  cp_register_mmio(&system.GetCommandProcessor(), mem->mmio_mapping, 0x0C000000);
  pe_register_mmio(&system.GetPixelEngine(), mem->mmio_mapping, 0x0C001000);
  vi_register_mmio(&system.GetVideoInterface(), mem->mmio_mapping, 0x0C002000);
  pi_register_mmio(&system.GetProcessorInterface(), mem->mmio_mapping, 0x0C003000);
  mi_register_mmio(&system.GetMemoryInterface(), mem->mmio_mapping, 0x0C004000);
  dspi_register_mmio(&system.GetDSP(), mem->mmio_mapping, 0x0C005000);
  dvdi_register_mmio(&system.GetDVDInterface(), mem->mmio_mapping, 0x0C006000, false);
  si_register_mmio(&system.GetSerialInterface(), mem->mmio_mapping, 0x0C006400);
  exi_register_mmio(&system.GetExpansionInterface(), mem->mmio_mapping, 0x0C006800);
  ai_register_mmio(&system.GetAudioInterface(), mem->mmio_mapping, 0x0C006C00);
  if (system.IsWii())
  {
    wii_ipc_register_mmio(&system.GetWiiIPC(), mem->mmio_mapping, 0x0D000000);
    dvdi_register_mmio(&system.GetDVDInterface(), mem->mmio_mapping, 0x0D006000, true);
    si_register_mmio(&system.GetSerialInterface(), mem->mmio_mapping, 0x0D006400);
    exi_register_mmio(&system.GetExpansionInterface(), mem->mmio_mapping, 0x0D006800);
    ai_register_mmio(&system.GetAudioInterface(), mem->mmio_mapping, 0x0D006C00);
  }
}

static u32 mem_mem1_size(const memory_manager_t* mem)
{
  u32 size;
  if (config_get_bool(&MAIN_RAM_OVERRIDE_ENABLE))
    return config_get_uint(&MAIN_MEM1_SIZE);
  // The simulated memory size in the game's header was originally used to ask the Apploader to
  // simulate a smaller memory size than that in development systems. That is, it could make the
  // 48 MiB devkit act like a 24 MiB retail console during testing, or any other config.
  //
  // Dolphin is reusing this as a signal to automatically adjust the emulated memory size. The
  // upper bound is clamped to 64 MiB (maximum supported by Flipper's memory controller),
  // reflecting Apploader behaviour of clamping the simulated size to physical memory size. It is
  // never desired to emulate less than a retail console, so the lower bound is clapped to 24 MiB.
  size = mem->system->GetSimulatedMemorySize();
  if (size < Memory::MEM1_SIZE_RETAIL)
    return Memory::MEM1_SIZE_RETAIL;
  return size > Memory::MEM1_SIZE_MAX ? Memory::MEM1_SIZE_MAX : size;
}

static u32 mem_mem2_size(void)
{
  if (config_get_bool(&MAIN_RAM_OVERRIDE_ENABLE))
    return config_get_uint(&MAIN_MEM2_SIZE);
  return Memory::MEM2_SIZE_RETAIL;
}

/* The views of the physical memory, and what they are of */
static void mem_release_views(memory_manager_t* mem)
{
  for (const mem_physical_region_t& region : mem->physical_regions)
  {
    if (!region.active || !*region.out_pointer)
      continue;

    mem_arena_release_view(&mem->arena, *region.out_pointer, region.size);
    *region.out_pointer = NULL;
  }
  mem_arena_release_shm_segment(&mem->arena);
}

bool mem_init(memory_manager_t* mem)
{
  mem->ram_size_real = mem_mem1_size(mem);
  mem->ram_size = common_next_pow2(mem->ram_size_real);
  mem->ram_mask = mem->ram_size - 1;
  mem->fakevmem_size = 0x02000000;
  mem->fakevmem_mask = mem->fakevmem_size - 1;
  mem->l1_cache_size = 0x00040000;
  mem->l1_cache_mask = mem->l1_cache_size - 1;
  mem->exram_size_real = mem_mem2_size();
  mem->exram_size = common_next_pow2(mem->exram_size_real);
  mem->exram_mask = mem->exram_size - 1;

  mem->physical_regions[0] =
      mem_physical_region_t{&mem->ram, 0x00000000, mem->ram_size, MEM_REGION_ALWAYS, 0, false};
  mem->physical_regions[1] = mem_physical_region_t{
      &mem->l1_cache, 0xE0000000, mem->l1_cache_size, MEM_REGION_ALWAYS, 0, false};
  mem->physical_regions[2] = mem_physical_region_t{
      &mem->fake_vmem, 0x7E000000, mem->fakevmem_size, MEM_REGION_FAKE_VMEM, 0, false};
  mem->physical_regions[3] = mem_physical_region_t{&mem->exram,         0x10000000, mem->exram_size,
                                                   MEM_REGION_WII_ONLY, 0,          false};

  const bool wii = mem->system->IsWii();
  const bool mmu = mem->system->IsMMUMode();

  // If MMU is turned off in GameCube mode, turn on fake VMEM hack.
  const bool fake_vmem = !wii && !mmu;

  u32 mem_size = 0;
  for (mem_physical_region_t& region : mem->physical_regions)
  {
    if (!wii && (region.flags & MEM_REGION_WII_ONLY))
      continue;
    if (!fake_vmem && (region.flags & MEM_REGION_FAKE_VMEM))
      continue;

    region.shm_position = mem_size;
    region.active = true;
    mem_size += region.size;
  }
  mem_arena_grab_shm_segment(&mem->arena, mem_size, "dolphin-emu");

  memset(mem->physical_page_mappings, 0, sizeof(mem->physical_page_mappings));

  // Create an anonymous view of the physical memory
  for (const mem_physical_region_t& region : mem->physical_regions)
  {
    if (!region.active)
      continue;

    *region.out_pointer = (u8*)mem_arena_create_view(&mem->arena, region.shm_position, region.size);

    if (!*region.out_pointer)
    {
      PanicAlert(
          "Memory::Init(): Failed to create view for physical region at 0x%08X (size 0x%08X).",
          region.physical_address, region.size);
      mem_release_views(mem);
      return false;
    }

    for (u32 i = 0; i < region.size; i += PowerPC::BAT_PAGE_SIZE)
    {
      const size_t index = (i + region.physical_address) >> PowerPC::BAT_INDEX_SHIFT;
      mem->physical_page_mappings[index] = *region.out_pointer + i;
    }
  }

  mem->physical_page_mappings_base = reinterpret_cast<u8*>(mem->physical_page_mappings);
  mem->logical_page_mappings_base = reinterpret_cast<u8*>(mem->logical_page_mappings);
  /* every view is of a segment the system just made, which it fills with zeroes: the memory is
   * not written here, so no page is touched before the game touches it */

  INFO_LOG(MEMMAP, "Memory system initialized. RAM at %p", static_cast<const void*>(mem->ram));
  mem->is_initialized = true;
  return true;
}

bool mem_is_address_in_fastmem_area(const memory_manager_t* mem, const u8* address)
{
  return address >= mem->fastmem_arena && address < mem->fastmem_arena + mem->fastmem_arena_size;
}

bool mem_init_fastmem_arena(memory_manager_t* mem)
{
  // Here we set up memory mappings for fastmem. The basic idea of fastmem is that we reserve 4 GiB
  // of virtual memory and lay out the addresses within that 4 GiB range just like the memory map of
  // the emulated system. This lets the JIT emulate PPC load/store instructions by translating a PPC
  // address to a host address as follows and then using a regular load/store instruction:
  //
  // RMEM = ppcState.msr.DR ? mem->logical_base : mem->physical_base
  // host_address = RMEM + u32(ppc_address_base + ppc_address_offset)
  //
  // If the resulting host address is backed by real memory, the memory access will simply work.
  // If not, a segfault handler will backpatch the JIT code to instead call functions in MMU.cpp.
  // This way, most memory accesses will be super fast. We do pay a performance penalty for memory
  // accesses that need special handling, but they're rare enough that it's very beneficial overall.
  //
  // Note: Jit64 (but not JitArm64) sometimes takes a shortcut when computing addresses and skips
  // the cast to u32 that you see in the pseudocode above. When this happens, ppc_address_base
  // is a 32-bit value stored in a 64-bit register (which effectively makes it behave like an
  // unsigned 32-bit value), and ppc_address_offset is a signed 32-bit integer encoded directly
  // into the load/store instruction. This can cause us to undershoot or overshoot the intended
  // 4 GiB range by at most 2 GiB in either direction. So, make sure we have 2 GiB of guard pages
  // on each side of each 4 GiB range.
  //
  // We need two 4 GiB ranges, one for PPC addresses with address translation disabled
  // (mem->physical_base) and one for PPC addresses with address translation enabled
  // (mem->logical_base), so our memory map ends up looking like this:
  //
  // 2 GiB guard
  // 4 GiB view for disabled address translation
  // 2 GiB guard
  // 4 GiB view for enabled address translation
  // 2 GiB guard

  constexpr size_t ppc_view_size = 0x1'0000'0000;
  constexpr size_t guard_size = 0x8000'0000;
  constexpr size_t memory_size = ppc_view_size * 2 + guard_size * 3;

  mem->fastmem_arena = mem_arena_reserve_memory_region(&mem->arena, memory_size);
  if (!mem->fastmem_arena)
  {
    PanicAlert("Memory::InitFastmemArena(): Failed finding a memory base.");
    return false;
  }

  mem->physical_base = mem->fastmem_arena + guard_size;
  mem->logical_base = mem->fastmem_arena + ppc_view_size + guard_size * 2;

  for (const mem_physical_region_t& region : mem->physical_regions)
  {
    if (!region.active)
      continue;

    void* base = mem->physical_base + region.physical_address;
    void* view =
        mem_arena_map_in_memory_region(&mem->arena, region.shm_position, region.size, base, true);

    if (base != view)
    {
      PanicAlert("Memory::InitFastmemArena(): Failed to map memory region at 0x%08X "
                 "(size 0x%08X) into physical fastmem region.",
                 region.physical_address, region.size);
      return false;
    }
  }

  /* every logical page's view, before the game maps any: blocks allocated in play otherwise */
  mem->page_table_view_pool = static_cast<mem_logical_view_t*>(std::calloc(
      static_cast<size_t>(MEM_PAGE_BLOCKS) * MEM_PAGE_BLOCK_SIZE, sizeof(mem_logical_view_t)));
  if (mem->page_table_view_pool)
  {
    u32 i;
    for (i = 0; i < MEM_PAGE_BLOCKS; i++)
      mem->page_table_views[i] =
          mem->page_table_view_pool + static_cast<size_t>(i) * MEM_PAGE_BLOCK_SIZE;
  }

  mem->is_fastmem_arena_initialized = true;
  mem->fastmem_arena_size = memory_size;
  return true;
}

void mem_update_dbat_mappings(memory_manager_t* mem, const PowerPC::BatTable& dbat_table)
{
  mem_unmap_dbat_views(mem);

  mem_remove_all_page_table_mappings(mem);

  memset(mem->logical_page_mappings, 0, sizeof(mem->logical_page_mappings));

  for (u32 i = 0; i < PowerPC::BAT_PAGE_COUNT; ++i)
  {
    if (dbat_table[i] & PowerPC::BAT_PHYSICAL_BIT)
    {
      u32 logical_address = i << PowerPC::BAT_INDEX_SHIFT;
      u32 logical_size = PowerPC::BAT_PAGE_SIZE;
      u32 translated_address = dbat_table[i] & PowerPC::BAT_RESULT_MASK;

#ifndef IPHONEOS
      while (i + 1 < PowerPC::BAT_PAGE_COUNT)
      {
        if (!(dbat_table[i + 1] & PowerPC::BAT_PHYSICAL_BIT))
        {
          ++i;
          break;
        }

        if ((dbat_table[i + 1] & PowerPC::BAT_RESULT_MASK) != translated_address + logical_size)
          break;

        ++i;
        logical_size += PowerPC::BAT_PAGE_SIZE;
      }
#endif

      for (const auto& physical_region : mem->physical_regions)
      {
        if (!physical_region.active)
          continue;

        u32 mapping_address = physical_region.physical_address;
        u32 mapping_end = mapping_address + physical_region.size;
        u32 intersection_start =
            mapping_address > translated_address ? mapping_address : translated_address;
        u32 intersection_end = mapping_end < translated_address + logical_size ?
                                   mapping_end :
                                   translated_address + logical_size;
        if (intersection_start < intersection_end)
        {
          // Found an overlapping region; map it.
          u32 mapped_logical_address = logical_address + intersection_start - translated_address;
          u32 mapped_size = intersection_end - intersection_start;

          if (mem->is_fastmem_arena_initialized)
          {
            u32 position = physical_region.shm_position + intersection_start - mapping_address;
            u8* base = mem->logical_base + mapped_logical_address;

            void* mapped_pointer =
                mem_arena_map_in_memory_region(&mem->arena, position, mapped_size, base, true);
            if (!mapped_pointer)
            {
              PanicAlert("Memory::UpdateDBATMappings(): Failed to map memory region at 0x%08X "
                         "(size 0x%08X) into logical fastmem region at 0x%08X.",
                         intersection_start, mapped_size, logical_address);
              continue;
            }
            if (mem->dbat_view_count == MEM_MAX_DBAT_VIEWS)
            {
              // the view stays unmapped: accesses through it take the slow path
              ERROR_LOG(MEMMAP, "Too many DBAT views; 0x%08X not mapped.", logical_address);
              mem_arena_unmap_from_memory_region(&mem->arena, mapped_pointer, mapped_size);
              continue;
            }
            mem->dbat_views[mem->dbat_view_count++] =
                mem_logical_view_t{mapped_pointer, mapped_size};
          }

          u32 bat_index = mapped_logical_address / PowerPC::BAT_PAGE_SIZE;
          u8* target_address = *physical_region.out_pointer + intersection_start - mapping_address;
          for (u32 j = 0; j < mapped_size / PowerPC::BAT_PAGE_SIZE; ++j)
            mem->logical_page_mappings[bat_index + j] = target_address + j * PowerPC::BAT_PAGE_SIZE;
        }
      }
    }
  }
}

void mem_add_page_table_mapping(memory_manager_t* mem, u32 logical_address, u32 translated_address,
                                bool writeable)
{
  if (!mem->is_fastmem_arena_initialized)
    return;

  switch (mem->host_page_type)
  {
  case MEM_HOST_PAGES_SMALL:
    return mem_add_host_page_table_mapping(mem, logical_address, translated_address, writeable,
                                           PowerPC::HW_PAGE_SIZE);
  case MEM_HOST_PAGES_LARGE:
    return mem_try_add_large_page_mapping(mem, logical_address, translated_address, writeable);
  default:
    return;
  }
}

static void mem_try_add_large_page_mapping(memory_manager_t* mem, u32 logical_address,
                                           u32 translated_address, bool writeable)
{
  const bool add_readable = mem_try_add_large_page_mapping_to(
      mem, logical_address, translated_address, mem->large_readable_pages);

  const bool add_writeable =
      writeable && mem_try_add_large_page_mapping_to(mem, logical_address, translated_address,
                                                     mem->large_writeable_pages);

  if (add_readable || add_writeable)
  {
    mem_add_host_page_table_mapping(mem, logical_address & ~(mem->page_size - 1),
                                    translated_address & ~(mem->page_size - 1), add_writeable,
                                    mem->page_size);
  }
}

static bool mem_try_add_large_page_mapping_to(memory_manager_t* mem, u32 logical_address,
                                              u32 translated_address, u32** table)
{
  // the host page's guest pages are consecutive in one block, as a host page is a power of two
  // guest pages, no more than a block
  const u32 host_page_guest_index = (logical_address & ~(mem->page_size - 1)) >> 12;
  u32* block = table[host_page_guest_index >> MEM_PAGE_BLOCK_SHIFT];
  if (!block)
  {
    u32 i;
    block = static_cast<u32*>(std::malloc(MEM_PAGE_BLOCK_SIZE * sizeof(u32)));
    if (!block)
      return false;
    for (i = 0; i < MEM_PAGE_BLOCK_SIZE; i++)
      block[i] = MEM_INVALID_MAPPING;
    table[host_page_guest_index >> MEM_PAGE_BLOCK_SHIFT] = block;
  }

  u32* const entries = block + (host_page_guest_index & (MEM_PAGE_BLOCK_SIZE - 1));
  entries[(logical_address & (mem->page_size - 1)) / PowerPC::HW_PAGE_SIZE] = translated_address;

  return mem_can_map_guest_pages_as_one(mem, entries);
}

static bool mem_can_map_guest_pages_as_one(const memory_manager_t* mem, const u32* entries)
{
  const u32 translated_address = entries[0];
  if ((translated_address & (mem->page_size - 1)) != 0)
    return false;

  for (size_t i = 1; i < mem->guest_pages_per_host_page; ++i)
  {
    if (entries[i] != translated_address + i * PowerPC::HW_PAGE_SIZE)
      return false;
  }

  return true;
}

static void mem_add_host_page_table_mapping(memory_manager_t* mem, u32 logical_address,
                                            u32 translated_address, bool writeable,
                                            u32 logical_size)
{
  for (const auto& physical_region : mem->physical_regions)
  {
    if (!physical_region.active)
      continue;

    const u32 mapping_address = physical_region.physical_address;
    const u32 mapping_end = mapping_address + physical_region.size;
    const u32 intersection_start =
        mapping_address > translated_address ? mapping_address : translated_address;
    const u32 intersection_end = mapping_end < translated_address + logical_size ?
                                     mapping_end :
                                     translated_address + logical_size;
    if (intersection_start >= intersection_end)
      continue;

    // Found an overlapping region; map it.
    const u32 position = physical_region.shm_position + intersection_start - mapping_address;
    u8* const base = mem->logical_base + logical_address + intersection_start - translated_address;
    const u32 mapped_size = intersection_end - intersection_start;

    mem_logical_view_t* const view = mem_get_page_table_view(mem, logical_address, true);
    if (!view)
      continue;
    if (view->mapped_pointer)
    {
      // Update the protection of an existing mapping.
      if (view->mapped_pointer == base && view->mapped_size == mapped_size)
      {
        if (!mem_arena_change_mapping_protection(&mem->arena, base, mapped_size, writeable))
        {
          PanicAlert("Memory::AddPageTableMapping(): Failed to change protection for memory "
                     "region at 0x%08X (size 0x%08X, logical fastmem region at 0x%08X).",
                     intersection_start, mapped_size, logical_address);
        }
        else
        {
          view->writeable = writeable;
        }
      }
    }
    else
    {
      // Create a new mapping.
      void* const mapped_pointer =
          mem_arena_map_in_memory_region(&mem->arena, position, mapped_size, base, writeable);
      if (!mapped_pointer)
      {
        PanicAlert("Memory::AddPageTableMapping(): Failed to map memory region at 0x%08X "
                   "(size 0x%08X) into logical fastmem region at 0x%08X.",
                   intersection_start, mapped_size, logical_address);
        continue;
      }
      *view = mem_logical_view_t{mapped_pointer, mapped_size, writeable};
      mem->page_table_view_counts[(logical_address >> 12) >> MEM_PAGE_BLOCK_SHIFT]++;
    }
  }
}

void mem_remove_page_table_mappings(memory_manager_t* mem, const u32* logical_addresses,
                                    size_t count)
{
  size_t i;
  switch (mem->host_page_type)
  {
  case MEM_HOST_PAGES_SMALL:
    for (i = 0; i < count; i++)
      mem_remove_host_page_table_mapping(mem, logical_addresses[i]);
    return;
  case MEM_HOST_PAGES_LARGE:
    for (i = 0; i < count; i++)
      mem_remove_large_page_mapping(mem, logical_addresses[i]);
    return;
  default:
    return;
  }
}

static void mem_remove_large_page_mapping(memory_manager_t* mem, u32 logical_address)
{
  mem_remove_large_page_mapping_from(mem, logical_address, mem->large_readable_pages);
  mem_remove_large_page_mapping_from(mem, logical_address, mem->large_writeable_pages);

  mem_remove_host_page_table_mapping(mem, logical_address & ~(mem->page_size - 1));
}

static void mem_remove_large_page_mapping_from(memory_manager_t* mem, u32 logical_address,
                                               u32** table)
{
  const u32 page = logical_address >> 12;
  u32* const block = table[page >> MEM_PAGE_BLOCK_SHIFT];
  if (block)
    block[page & (MEM_PAGE_BLOCK_SIZE - 1)] = MEM_INVALID_MAPPING;
}

static void mem_remove_host_page_table_mapping(memory_manager_t* mem, u32 logical_address)
{
  mem_logical_view_t* const view = mem_get_page_table_view(mem, logical_address, false);
  if (!view || !view->mapped_pointer)
    return;
  mem_arena_unmap_from_memory_region(&mem->arena, view->mapped_pointer, view->mapped_size);
  view->mapped_pointer = NULL;
  view->mapped_size = 0;
  view->writeable = false;
  mem->page_table_view_counts[(logical_address >> 12) >> MEM_PAGE_BLOCK_SHIFT]--;
}

/* Whether the host page with the logical address has a mapping from the page table, and if it
 * can be written to */
bool mem_is_page_table_mapped(memory_manager_t* mem, u32 logical_address, bool* writeable)
{
  const mem_logical_view_t* const view =
      mem->is_fastmem_arena_initialized ?
          mem_get_page_table_view(mem, logical_address & ~(mem->page_size - 1), false) :
          NULL;
  if (!view || !view->mapped_pointer)
    return false;
  *writeable = view->writeable;
  return true;
}

void mem_remove_all_page_table_mappings(memory_manager_t* mem)
{
  u32 i, j;
  for (i = 0; i < MEM_PAGE_BLOCKS; i++)
  {
    mem_logical_view_t* const block = mem->page_table_views[i];
    if (block && mem->page_table_view_counts[i])
    {
      for (j = 0; j < MEM_PAGE_BLOCK_SIZE; j++)
      {
        if (!block[j].mapped_pointer)
          continue;
        mem_arena_unmap_from_memory_region(&mem->arena, block[j].mapped_pointer,
                                           block[j].mapped_size);
        block[j].mapped_pointer = NULL;
        block[j].mapped_size = 0;
        block[j].writeable = false;
      }
      mem->page_table_view_counts[i] = 0;
    }
    // the blocks are kept, emptied
    if (mem->large_readable_pages[i])
    {
      for (j = 0; j < MEM_PAGE_BLOCK_SIZE; j++)
        mem->large_readable_pages[i][j] = MEM_INVALID_MAPPING;
    }
    if (mem->large_writeable_pages[i])
    {
      for (j = 0; j < MEM_PAGE_BLOCK_SIZE; j++)
        mem->large_writeable_pages[i][j] = MEM_INVALID_MAPPING;
    }
  }
}

void mem_do_state(memory_manager_t* mem, pointer_wrap_t* p)
{
  const u32 current_ram_size = mem->ram_size;
  const u32 current_l1_cache_size = mem->l1_cache_size;
  const bool current_have_fake_vmem = !!mem->fake_vmem;
  const u32 current_fake_vmem_size = current_have_fake_vmem ? mem->fakevmem_size : 0;
  const bool current_have_exram = !!mem->exram;
  const u32 current_exram_size = current_have_exram ? mem->exram_size : 0;

  u32 state_ram_size = current_ram_size;
  u32 state_l1_cache_size = current_l1_cache_size;
  bool state_have_fake_vmem = current_have_fake_vmem;
  u32 state_fake_vmem_size = current_fake_vmem_size;
  bool state_have_exram = current_have_exram;
  u32 state_exram_size = current_exram_size;

  POINTER_WRAP_DO(p, state_ram_size);
  POINTER_WRAP_DO(p, state_l1_cache_size);
  pointer_wrap_do_bool(p, &state_have_fake_vmem);
  POINTER_WRAP_DO(p, state_fake_vmem_size);
  pointer_wrap_do_bool(p, &state_have_exram);
  POINTER_WRAP_DO(p, state_exram_size);

  // If we're loading a savestate and any of the above differs between the savestate and the current
  // state, cancel the load. This is technically possible to support but would require a bunch of
  // reinitialization of things that depend on these.
  if (state_ram_size != current_ram_size || state_l1_cache_size != current_l1_cache_size ||
      state_have_fake_vmem != current_have_fake_vmem ||
      state_fake_vmem_size != current_fake_vmem_size || state_have_exram != current_have_exram ||
      state_exram_size != current_exram_size)
  {
    Core::DisplayMessage("State is incompatible with current memory settings (MMU and/or memory "
                         "overrides). Aborting load state.");
    p->mode = POINTER_WRAP_VERIFY;
    return;
  }

  pointer_wrap_do(p, mem->ram, current_ram_size);
  pointer_wrap_do(p, mem->l1_cache, current_l1_cache_size);
  pointer_wrap_do_marker(p, "Memory RAM");
  if (current_have_fake_vmem)
    pointer_wrap_do(p, mem->fake_vmem, current_fake_vmem_size);
  pointer_wrap_do_marker(p, "Memory FakeVMEM");
  if (current_have_exram)
    pointer_wrap_do(p, mem->exram, current_exram_size);
  pointer_wrap_do_marker(p, "Memory EXRAM");
}

void mem_shutdown(memory_manager_t* mem)
{
  mem_shutdown_fastmem_arena(mem);

  mem->is_initialized = false;
  mem_release_views(mem);
  mmio_mapping_free(mem->mmio_mapping);
  mem->mmio_mapping = NULL;
  INFO_LOG(MEMMAP, "Memory system shut down.");
}

void mem_shutdown_fastmem_arena(memory_manager_t* mem)
{
  if (!mem->is_fastmem_arena_initialized)
    return;

  for (const mem_physical_region_t& region : mem->physical_regions)
  {
    if (!region.active)
      continue;

    u8* base = mem->physical_base + region.physical_address;
    mem_arena_unmap_from_memory_region(&mem->arena, base, region.size);
  }

  mem_unmap_dbat_views(mem);
  mem_remove_all_page_table_mappings(mem);

  mem_arena_release_memory_region(&mem->arena);

  mem_free_page_tables(mem);

  mem->fastmem_arena = NULL;
  mem->fastmem_arena_size = 0;
  mem->physical_base = NULL;
  mem->logical_base = NULL;

  mem->is_fastmem_arena_initialized = false;
}

u8* mem_get_pointer_for_range(const memory_manager_t* mem, u32 address, size_t size)
{
  size_t available;
  u8* const pointer = mem_get_pointer_and_size(mem, address, &available);

  if (pointer == NULL)
  {
    // The address isn't in a valid memory region.
    // A panic alert has already been raised by GetPointer, so let's not raise another one.
    return NULL;
  }

  if (available < size)
  {
    // The start address is in a valid region, but the end address is beyond the end of that region.
    PanicAlert("Oversized range in GetPointerForRange. %" PRIx64 " bytes at %#010x", (u64)size,
               address);
    return NULL;
  }

  return pointer;
}

u32 mem_mem1_size_real(const memory_manager_t* mem)
{
  return mem->ram_size_real;
}

mmio_mapping_t* mem_mmio(const memory_manager_t* mem)
{
  return mem->mmio_mapping;
}

u32 mem_mem2_size_real(const memory_manager_t* mem)
{
  return mem->exram_size_real;
}

void mem_copy_from_emu(const memory_manager_t* mem, void* data, u32 address, size_t size)
{
  if (size == 0)
    return;

  void* pointer = mem_get_pointer_for_range(mem, address, size);
  if (!pointer)
  {
    PanicAlert("Invalid range in CopyFromEmu. %" PRIx64 " bytes from %#010x", (u64)size, address);
    return;
  }
  memcpy(data, pointer, size);
}

void mem_copy_to_emu(memory_manager_t* mem, u32 address, const void* data, size_t size)
{
  if (size == 0)
    return;

  void* pointer = mem_get_pointer_for_range(mem, address, size);
  if (!pointer)
  {
    PanicAlert("Invalid range in CopyToEmu. %" PRIx64 " bytes to %#010x", (u64)size, address);
    return;
  }
  memcpy(pointer, data, size);
}

void mem_memset(memory_manager_t* mem, u32 address, u8 value, size_t size)
{
  if (size == 0)
    return;

  void* pointer = mem_get_pointer_for_range(mem, address, size);
  if (!pointer)
  {
    PanicAlert("Invalid range in Memset. %" PRIx64 " bytes at %#010x", (u64)size, address);
    return;
  }
  memset(pointer, value, size);
}

std::string mem_get_string(const memory_manager_t* mem, u32 em_address, size_t size)
{
  std::string result;

  if (size == 0)  // Null terminated string.
  {
    while (true)
    {
      const u8 value = mem_read_u8(mem, em_address);
      if (value == 0)
        break;

      result.push_back(value);
      ++em_address;
    }
    return result;
  }
  else  // Fixed size string, potentially null terminated or null padded.
  {
    result.resize(size);
    mem_copy_from_emu(mem, result.data(), em_address, size);
    size_t length = strnlen(result.data(), size);
    result.resize(length);
    return result;
  }
}

void mem_copy_string_from_emu(const memory_manager_t* mem, char* out, u32 em_address, size_t size)
{
  mem_copy_from_emu(mem, out, em_address, size);
  out[strnlen(out, size)] = '\0';
}

u8* mem_get_pointer_and_size(const memory_manager_t* mem, u32 address, size_t* size)
{
  // TODO: Should we be masking off more bits here?  Can all devices access
  // EXRAM?
  address &= 0x3FFFFFFF;
  if (address < mem->ram_size_real)
  {
    *size = mem->ram_size_real - address;
    return mem->ram + address;
  }

  if (mem->exram)
  {
    if ((address >> 28) == 0x1 && (address & 0x0fffffff) < mem->exram_size_real)
    {
      *size = mem->exram_size_real - (address & mem->exram_mask);
      return mem->exram + (address & mem->exram_mask);
    }
  }

  auto& ppc_state = mem->system->GetPPCState();
  PanicAlert("Unknown Pointer %#010x PC %#010x LR %#010x", address, ppc_state.pc, LR(ppc_state));
  *size = 0;
  return NULL;
}

u8 mem_read_u8(const memory_manager_t* mem, u32 address)
{
  u8 value = 0;
  mem_copy_from_emu(mem, &value, address, sizeof(value));
  return value;
}

u16 mem_read_u16(const memory_manager_t* mem, u32 address)
{
  u16 value = 0;
  mem_copy_from_emu(mem, &value, address, sizeof(value));
  return common_swap16(value);
}

u32 mem_read_u32(const memory_manager_t* mem, u32 address)
{
  u32 value = 0;
  mem_copy_from_emu(mem, &value, address, sizeof(value));
  return common_swap32(value);
}

u64 mem_read_u64(const memory_manager_t* mem, u32 address)
{
  u64 value = 0;
  mem_copy_from_emu(mem, &value, address, sizeof(value));
  return common_swap64(value);
}

u32 mem_read_u32_swap(const memory_manager_t* mem, u32 address)
{
  u32 value = 0;
  mem_copy_from_emu(mem, &value, address, sizeof(value));
  return value;
}

void mem_write_u8(memory_manager_t* mem, u8 value, u32 address)
{
  mem_copy_to_emu(mem, address, &value, sizeof(value));
}

void mem_write_u16(memory_manager_t* mem, u16 value, u32 address)
{
  u16 swapped_value = common_swap16(value);
  mem_copy_to_emu(mem, address, &swapped_value, sizeof(swapped_value));
}

void mem_write_u32(memory_manager_t* mem, u32 value, u32 address)
{
  u32 swapped_value = common_swap32(value);
  mem_copy_to_emu(mem, address, &swapped_value, sizeof(swapped_value));
}

void mem_write_u64(memory_manager_t* mem, u64 value, u32 address)
{
  u64 swapped_value = common_swap64(value);
  mem_copy_to_emu(mem, address, &swapped_value, sizeof(swapped_value));
}

void mem_write_u32_swap(memory_manager_t* mem, u32 value, u32 address)
{
  mem_copy_to_emu(mem, address, &value, sizeof(value));
}

void mem_write_u64_swap(memory_manager_t* mem, u64 value, u32 address)
{
  mem_copy_to_emu(mem, address, &value, sizeof(value));
}

void mem_copy_from_emu_swapped16(const memory_manager_t* mem, void* data, u32 address, size_t size)
{
  const u16* const src = (const u16*)mem_get_pointer_for_range(mem, address, size);
  u16* const dst = (u16*)data;
  size_t i;
  if (!src)
    return;
  for (i = 0; i < size / sizeof(u16); i++)
    dst[i] = common_swap16(src[i]);
}

void mem_copy_from_emu_swapped32(const memory_manager_t* mem, void* data, u32 address, size_t size)
{
  const u32* const src = (const u32*)mem_get_pointer_for_range(mem, address, size);
  u32* const dst = (u32*)data;
  size_t i;
  if (!src)
    return;
  for (i = 0; i < size / sizeof(u32); i++)
    dst[i] = common_swap32(src[i]);
}

void mem_copy_to_emu_swapped16(memory_manager_t* mem, u32 address, const void* data, size_t size)
{
  u16* const dst = (u16*)mem_get_pointer_for_range(mem, address, size);
  const u16* const src = (const u16*)data;
  size_t i;
  if (!dst)
    return;
  for (i = 0; i < size / sizeof(u16); i++)
    dst[i] = common_swap16(src[i]);
}

void mem_copy_to_emu_swapped32(memory_manager_t* mem, u32 address, const void* data, size_t size)
{
  u32* const dst = (u32*)mem_get_pointer_for_range(mem, address, size);
  const u32* const src = (const u32*)data;
  size_t i;
  if (!dst)
    return;
  for (i = 0; i < size / sizeof(u32); i++)
    dst[i] = common_swap32(src[i]);
}
