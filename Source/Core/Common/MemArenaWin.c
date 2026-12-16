/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/MemArena.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>

#include "Common/CommonFuncs.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"

typedef PVOID(WINAPI *PVirtualAlloc2)(HANDLE Process, PVOID BaseAddress, SIZE_T Size,
                                      ULONG AllocationType, ULONG PageProtection,
                                      MEM_EXTENDED_PARAMETER *ExtendedParameters,
                                      ULONG ParameterCount);

typedef PVOID(WINAPI *PMapViewOfFile3)(HANDLE FileMapping, HANDLE Process, PVOID BaseAddress,
                                       ULONG64 Offset, SIZE_T ViewSize, ULONG AllocationType,
                                       ULONG PageProtection,
                                       MEM_EXTENDED_PARAMETER *ExtendedParameters,
                                       ULONG ParameterCount);

typedef BOOL(WINAPI *PUnmapViewOfFileEx)(PVOID BaseAddress, ULONG UnmapFlags);

typedef BOOL(APIENTRY *PIsApiSetImplemented)(PCSTR Contract);

#define SINGLE_PAGE_SIZE 0x1000
#define REGIONS_START 16384

struct common_windows_memory_region
{
   uint8_t *m_start;
   size_t m_size;
   bool m_is_mapped;
};

#define MEM_ARENA_NOTICE0(fmt)                                                                     \
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_MEMMAP, __FILE__, __LINE__, fmt)
#define MEM_ARENA_NOTICE1(fmt, a)                                                                  \
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_MEMMAP, __FILE__, __LINE__, fmt, a)
#define MEM_ARENA_NOTICE3(fmt, a, b, c)                                                            \
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_MEMMAP, __FILE__, __LINE__, fmt, a, b, c)
/* As PanicAlert has it */
#define MEM_ARENA_PANIC0(fmt)                                                                      \
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__, fmt)
#define MEM_ARENA_PANIC1(fmt, a)                                                                   \
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__, fmt, a)

/* The system's message for the last error, into a buffer that outlives the call it is passed
 * to */
#define MEM_ARENA_LAST_ERROR(error) const common_error_string_t error = common_last_error_string()

/* ASSERT's alert: a yes to go on, else a crash */
static void mem_arena_assert_failed(const char *condition, int line, const char *function)
{
   if (!common_msg_alert(true, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, line,
                         "An error occurred.\n\n"
                         "  Condition: %s\n  File: %s\n  Line: %d\n  Function: %s\n\n"
                         "Ignore and continue?",
                         condition, __FILE__, line, function))
      Crash();
}

/* The libraries init_windows_memory_functions opened, closed once nothing calls into them */
static void free_windows_memory_functions(common_windows_memory_functions_t *functions)
{
   common_dynamic_library_close(&functions->m_api_ms_win_core_memory_l1_1_6_handle);
   common_dynamic_library_close(&functions->m_kernel32_handle);
   functions->m_address_UnmapViewOfFileEx = NULL;
   functions->m_address_VirtualAlloc2 = NULL;
   functions->m_address_MapViewOfFile3 = NULL;
}

static bool init_windows_memory_functions(common_windows_memory_functions_t *functions)
{
   common_dynamic_library_t kernel_base;
   void *ptr_IsApiSetImplemented;
   void *address_VirtualAlloc2;
   void *address_MapViewOfFile3;
   void *address_UnmapViewOfFileEx;
   bool implemented;

   functions->m_kernel32_handle.handle = NULL;
   functions->m_api_ms_win_core_memory_l1_1_6_handle.handle = NULL;
   functions->m_address_UnmapViewOfFileEx = NULL;
   functions->m_address_VirtualAlloc2 = NULL;
   functions->m_address_MapViewOfFile3 = NULL;

   kernel_base.handle = NULL;
   if (!common_dynamic_library_open(&kernel_base, "KernelBase.dll"))
      return false;

   ptr_IsApiSetImplemented = common_dynamic_library_symbol(&kernel_base, "IsApiSetImplemented");
   implemented = ptr_IsApiSetImplemented &&
                 ((PIsApiSetImplemented)ptr_IsApiSetImplemented)("api-ms-win-core-memory-l1-1-6");
   common_dynamic_library_close(&kernel_base);
   if (!implemented)
      return false;

   common_dynamic_library_open(&functions->m_api_ms_win_core_memory_l1_1_6_handle,
                               "api-ms-win-core-memory-l1-1-6.dll");
   common_dynamic_library_open(&functions->m_kernel32_handle, "Kernel32.dll");
   if (!functions->m_api_ms_win_core_memory_l1_1_6_handle.handle ||
       !functions->m_kernel32_handle.handle)
   {
      common_dynamic_library_close(&functions->m_api_ms_win_core_memory_l1_1_6_handle);
      common_dynamic_library_close(&functions->m_kernel32_handle);
      return false;
   }

   address_VirtualAlloc2 = common_dynamic_library_symbol(
       &functions->m_api_ms_win_core_memory_l1_1_6_handle, "VirtualAlloc2FromApp");
   address_MapViewOfFile3 = common_dynamic_library_symbol(
       &functions->m_api_ms_win_core_memory_l1_1_6_handle, "MapViewOfFile3FromApp");
   address_UnmapViewOfFileEx =
       common_dynamic_library_symbol(&functions->m_kernel32_handle, "UnmapViewOfFileEx");
   if (address_VirtualAlloc2 && address_MapViewOfFile3 && address_UnmapViewOfFileEx)
   {
      functions->m_address_VirtualAlloc2 = address_VirtualAlloc2;
      functions->m_address_MapViewOfFile3 = address_MapViewOfFile3;
      functions->m_address_UnmapViewOfFileEx = address_UnmapViewOfFileEx;
      return true;
   }

   /* at least one function is not available, use legacy logic */
   common_dynamic_library_close(&functions->m_api_ms_win_core_memory_l1_1_6_handle);
   common_dynamic_library_close(&functions->m_kernel32_handle);
   return false;
}

#define GET_HIGH_DWORD(value) ((DWORD)((uint64_t)(value) >> 32))
#define GET_LOW_DWORD(value) ((DWORD)(uint64_t)(value))

static bool mem_arena_coalesce_free_regions(mem_arena_t *arena, size_t index, const uint8_t *end);
static bool mem_arena_join_regions_after_unmap(mem_arena_t *arena, void *start_address, size_t size,
                                               bool join);

/* A free region at index, those from there on moved up */
static void mem_arena_insert_region(mem_arena_t *arena, size_t index, uint8_t *start, size_t size)
{
   if (arena->num_regions == arena->regions_capacity)
   {
      const size_t capacity = arena->regions_capacity ? arena->regions_capacity * 2 : REGIONS_START;
      struct common_windows_memory_region *const grown =
          (struct common_windows_memory_region *)realloc(
              arena->regions, capacity * sizeof(struct common_windows_memory_region));
      if (!grown)
         abort();
      arena->regions = grown;
      arena->regions_capacity = capacity;
   }
   memmove(&arena->regions[index + 1], &arena->regions[index],
           (arena->num_regions - index) * sizeof(struct common_windows_memory_region));
   arena->regions[index].m_start = start;
   arena->regions[index].m_size = size;
   arena->regions[index].m_is_mapped = false;
   arena->num_regions++;
}

static void mem_arena_erase_regions(mem_arena_t *arena, size_t index, size_t count)
{
   memmove(&arena->regions[index], &arena->regions[index + count],
           (arena->num_regions - index - count) * sizeof(struct common_windows_memory_region));
   arena->num_regions -= count;
}

void mem_arena_construct(mem_arena_t *arena)
{
   arena->regions = NULL;
   arena->num_regions = 0;
   arena->regions_capacity = 0;
   arena->reserved_region = NULL;
   arena->memory_handle = NULL;
   /* Check if VirtualAlloc2 and MapViewOfFile3 are available, which provide functionality to
    * reserve a memory region no other allocation may occupy while still allowing us to allocate
    * and map stuff within it. If they're not available we'll instead fall back to the 'legacy'
    * logic and just hope that nothing allocates in our address range. */
   init_windows_memory_functions(&arena->memory_functions);
}

void mem_arena_destroy(mem_arena_t *arena)
{
   mem_arena_release_memory_region(arena);
   mem_arena_release_shm_segment(arena);
   free_windows_memory_functions(&arena->memory_functions);
}

void mem_arena_grab_shm_segment(mem_arena_t *arena, size_t size, const char *base_name)
{
   char name[256];
   wchar_t wide_name[256];
   snprintf(name, sizeof(name), "%s.%lu", base_name, (unsigned long)GetCurrentProcessId());
   if (!MultiByteToWideChar(CP_UTF8, 0, name, -1, wide_name, 256))
      wide_name[0] = 0;
   arena->memory_handle = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE,
                                             GET_HIGH_DWORD(size), GET_LOW_DWORD(size), wide_name);
}

void mem_arena_release_shm_segment(mem_arena_t *arena)
{
   if (!arena->memory_handle)
      return;
   CloseHandle(arena->memory_handle);
   arena->memory_handle = NULL;
}

void *mem_arena_create_view(mem_arena_t *arena, int64_t offset, size_t size)
{
   return MapViewOfFileEx(arena->memory_handle, FILE_MAP_ALL_ACCESS, GET_HIGH_DWORD(offset),
                          GET_LOW_DWORD(offset), size, NULL);
}

void mem_arena_release_view(mem_arena_t *arena, void *view, size_t size)
{
   (void)arena;
   (void)size;
   UnmapViewOfFile(view);
}

uint8_t *mem_arena_reserve_memory_region(mem_arena_t *arena, size_t memory_size)
{
   uint8_t *base;

   if (arena->reserved_region)
   {
      MEM_ARENA_PANIC0("Tried to reserve a second memory region from the same MemArena.");
      return NULL;
   }

   if (arena->memory_functions.m_api_ms_win_core_memory_l1_1_6_handle.handle)
   {
      base = (uint8_t *)((PVirtualAlloc2)arena->memory_functions.m_address_VirtualAlloc2)(
          NULL, NULL, memory_size, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, NULL, 0);
      if (base)
      {
         arena->reserved_region = base;
         mem_arena_insert_region(arena, 0, base, memory_size);
      }
      else
      {
         MEM_ARENA_LAST_ERROR(error);
         MEM_ARENA_PANIC1("Failed to map enough memory space: %s", error.str);
      }
   }
   else
   {
      MEM_ARENA_NOTICE0("VirtualAlloc2 and/or MapViewFromFile3 unavailable. "
                        "Falling back to legacy memory mapping.");
      base = (uint8_t *)VirtualAlloc(NULL, memory_size, MEM_RESERVE, PAGE_READWRITE);
      if (base)
         VirtualFree(base, 0, MEM_RELEASE);
      else
      {
         MEM_ARENA_LAST_ERROR(error);
         MEM_ARENA_PANIC1("Failed to find enough memory space: %s", error.str);
      }
   }

   return base;
}

void mem_arena_release_memory_region(mem_arena_t *arena)
{
   if (arena->memory_functions.m_api_ms_win_core_memory_l1_1_6_handle.handle &&
       arena->reserved_region)
   {
      /* user should have unmapped everything by this point, check if that's true and yell if
       * not (it indicates a bug in the emulated memory mapping logic) */
      size_t mapped_region_count = 0;
      size_t i;
      for (i = 0; i < arena->num_regions; i++)
      {
         if (arena->regions[i].m_is_mapped)
            ++mapped_region_count;
      }

      if (mapped_region_count > 0)
         MEM_ARENA_PANIC1("Error while releasing fastmem region: %" PRIu64
                          " regions are still mapped!",
                          (uint64_t)mapped_region_count);

      /* one placeholder again, the single pages left split by UnmapFromMemoryRegion joined */
      if (mapped_region_count == 0 && arena->num_regions)
         mem_arena_coalesce_free_regions(arena, 0,
                                         arena->regions[arena->num_regions - 1].m_start +
                                             arena->regions[arena->num_regions - 1].m_size);

      /* then free memory */
      VirtualFree(arena->reserved_region, 0, MEM_RELEASE);
      arena->reserved_region = NULL;
      free(arena->regions);
      arena->regions = NULL;
      arena->num_regions = 0;
      arena->regions_capacity = 0;
   }
}

/* The free region at index and the free ones after it, up to end, joined into one placeholder;
 * false when the system would not */
static bool mem_arena_coalesce_free_regions(mem_arena_t *arena, size_t index, const uint8_t *end)
{
   struct common_windows_memory_region *const regions = arena->regions;
   size_t last = index;
   size_t total = regions[index].m_size;

   while (regions[index].m_start + total < end && last + 1 < arena->num_regions &&
          !regions[last + 1].m_is_mapped)
   {
      last++;
      total += regions[last].m_size;
   }
   if (last == index)
      return true;
   if (!VirtualFree(regions[index].m_start, total, MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS))
   {
      MEM_ARENA_LAST_ERROR(error);
      MEM_ARENA_NOTICE1("Region coalescing failed: %s", error.str);
      return false;
   }
   regions[index].m_size = total;
   mem_arena_erase_regions(arena, index + 1, last - index);
   return true;
}

static struct common_windows_memory_region *
mem_arena_ensure_split_region(mem_arena_t *arena, void *start_address, size_t size)
{
   uint8_t *const address = (uint8_t *)start_address;
   size_t index, lo, hi;
   uint8_t *mapping_address;
   size_t mapping_size, size_before, minimum_size;

   if (!arena->num_regions)
   {
      MEM_ARENA_NOTICE0("Tried to map a memory region without reserving a memory block first.");
      return NULL;
   }

   /* the last region that starts at or before the given address */
   lo = 0;
   hi = arena->num_regions;
   while (lo < hi)
   {
      const size_t mid = lo + (hi - lo) / 2;
      if (address < arena->regions[mid].m_start)
         hi = mid;
      else
         lo = mid + 1;
   }
   if (lo == 0)
   {
      /* this should never happen, implies that the given address is before the start of the
       * reserved memory block */
      MEM_ARENA_NOTICE1("Invalid address %p given to map.", (const void *)address);
      return NULL;
   }
   index = lo - 1;

   if (arena->regions[index].m_is_mapped)
   {
      MEM_ARENA_NOTICE3(
          "Address to map %p with a size of 0x%" PRIx64 " overlaps with existing mapping at %p.",
          (const void *)address, (uint64_t)size, (const void *)arena->regions[index].m_start);
      return NULL;
   }

   /* single pages unmapped are left split: joined here when what is mapped needs more than one */
   if (arena->regions[index].m_start + arena->regions[index].m_size < address + size)
   {
      if (!mem_arena_coalesce_free_regions(arena, index, address + size))
         return NULL;
   }

   mapping_address = arena->regions[index].m_start;
   mapping_size = arena->regions[index].m_size;
   if (mapping_address == address)
   {
      /* if this region is already split up correctly we don't have to do anything */
      if (mapping_size == size)
         return &arena->regions[index];

      /* if this region is smaller than the requested size we can't map */
      if (mapping_size < size)
      {
         MEM_ARENA_NOTICE3("Not enough free space at address %p to map 0x%" PRIx64
                           " bytes (0x%" PRIx64 " available).",
                           (const void *)mapping_address, (uint64_t)size, (uint64_t)mapping_size);
         return NULL;
      }

      /* split region */
      if (!VirtualFree(address, size, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER))
      {
         MEM_ARENA_LAST_ERROR(error);
         MEM_ARENA_NOTICE1("Region splitting failed: %s", error.str);
         return NULL;
      }

      /* update tracked mappings and return the first of the two */
      arena->regions[index].m_size = size;
      mem_arena_insert_region(arena, index + 1, address + size, mapping_size - size);
      return &arena->regions[index];
   }

   if (!(mapping_address < address))
      mem_arena_assert_failed("mapping_address < address", __LINE__,
                              "mem_arena_ensure_split_region");

   /* is there enough space to map this? */
   size_before = (size_t)(address - mapping_address);
   minimum_size = size + size_before;
   if (mapping_size < minimum_size)
   {
      MEM_ARENA_NOTICE3("Not enough free space at address %p to map memory region (need 0x%" PRIx64
                        " bytes, but only 0x%" PRIx64 " available).",
                        (const void *)address, (uint64_t)minimum_size, (uint64_t)mapping_size);
      return NULL;
   }

   /* split region */
   if (!VirtualFree(address, size, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER))
   {
      MEM_ARENA_LAST_ERROR(error);
      MEM_ARENA_NOTICE1("Region splitting failed: %s", error.str);
      return NULL;
   }

   /* two regions now, or three with what is left after: the one mapped is the second */
   arena->regions[index].m_size = size_before;
   if (mapping_size != minimum_size)
      mem_arena_insert_region(arena, index + 1, address + size, mapping_size - minimum_size);
   mem_arena_insert_region(arena, index + 1, address, size);
   return &arena->regions[index + 1];
}

void *mem_arena_map_in_memory_region(mem_arena_t *arena, int64_t offset, size_t size, void *base,
                                     bool writeable)
{
   void *result;

   if (arena->memory_functions.m_api_ms_win_core_memory_l1_1_6_handle.handle)
   {
      struct common_windows_memory_region *const region =
          mem_arena_ensure_split_region(arena, base, size);
      if (!region)
      {
         MEM_ARENA_PANIC0("Splitting memory region failed.");
         return NULL;
      }

      result = ((PMapViewOfFile3)arena->memory_functions.m_address_MapViewOfFile3)(
          arena->memory_handle, NULL, base, (ULONG64)offset, size, MEM_REPLACE_PLACEHOLDER,
          PAGE_READWRITE, NULL, 0);
      if (result)
         region->m_is_mapped = true;
      else
      {
         MEM_ARENA_LAST_ERROR(error);
         MEM_ARENA_PANIC1("Mapping memory region failed: %s", error.str);

         /* revert the split, if any */
         mem_arena_join_regions_after_unmap(arena, base, size, true);

         return NULL;
      }
   }
   else
   {
      result = MapViewOfFileEx(arena->memory_handle, FILE_MAP_ALL_ACCESS, 0,
                               (DWORD)((uint64_t)offset), size, base);

      if (!result)
         return NULL;
   }

   /* If we want to use PAGE_READONLY for now while still being able to switch to PAGE_READWRITE
    * later, we have to call MapViewOfFile with PAGE_READWRITE and then switch to PAGE_READONLY. */
   if (!writeable)
      mem_arena_change_mapping_protection(arena, base, size, writeable);

   return result;
}

bool mem_arena_change_mapping_protection(mem_arena_t *arena, void *view, size_t size,
                                         bool writeable)
{
   DWORD old_protect;
   const int retval =
       VirtualProtect(view, size, writeable ? PAGE_READWRITE : PAGE_READONLY, &old_protect);
   (void)arena;
   if (retval == 0)
   {
      MEM_ARENA_LAST_ERROR(error);
      MEM_ARENA_PANIC1("VirtualProtect failed: %s", error.str);
   }
   return retval != 0;
}

/* The region at the address is free again; joined with the free ones beside it if join */
static bool mem_arena_join_regions_after_unmap(mem_arena_t *arena, void *start_address, size_t size,
                                               bool join)
{
   uint8_t *const address = (uint8_t *)start_address;
   size_t index, lo, hi, first, count, total_size;

   if (!arena->num_regions)
   {
      MEM_ARENA_NOTICE0("Tried to unmap a memory region without reserving a memory block first.");
      return false;
   }

   /* there should be a mapping that matches the request exactly, find it */
   lo = 0;
   hi = arena->num_regions;
   while (lo < hi)
   {
      const size_t mid = lo + (hi - lo) / 2;
      if (arena->regions[mid].m_start < address)
         lo = mid + 1;
      else
         hi = mid;
   }
   index = lo;
   if (index == arena->num_regions || arena->regions[index].m_start != address ||
       arena->regions[index].m_size != size)
   {
      /* didn't find it, we were given bogus input */
      MEM_ARENA_NOTICE0("Invalid address/size given to unmap.");
      return false;
   }
   arena->regions[index].m_is_mapped = false;
   if (!join)
      return true;

   /* with the free one before it and the free one after it, whichever there are */
   first = index;
   count = 1;
   total_size = size;
   if (index > 0 && !arena->regions[index - 1].m_is_mapped)
   {
      first = index - 1;
      count++;
      total_size += arena->regions[index - 1].m_size;
   }
   if (index + 1 < arena->num_regions && !arena->regions[index + 1].m_is_mapped)
   {
      count++;
      total_size += arena->regions[index + 1].m_size;
   }
   if (count == 1)
      return true;
   if (!VirtualFree(arena->regions[first].m_start, total_size,
                    MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS))
   {
      MEM_ARENA_LAST_ERROR(error);
      MEM_ARENA_NOTICE1("Region coalescing failed: %s", error.str);
      return false;
   }
   arena->regions[first].m_size = total_size;
   mem_arena_erase_regions(arena, first + 1, count - 1);
   return true;
}

void mem_arena_unmap_from_memory_region(mem_arena_t *arena, void *view, size_t size)
{
   if (arena->memory_functions.m_api_ms_win_core_memory_l1_1_6_handle.handle)
   {
      if (((PUnmapViewOfFileEx)arena->memory_functions.m_address_UnmapViewOfFileEx)(
              view, MEM_PRESERVE_PLACEHOLDER))
      {
         /* A single page, as the game's page table maps them, stays split: the next mapping
          * there replaces its placeholder as it is, with no call to split it and none here to
          * join it. mem_arena_ensure_split_region joins them when something larger is mapped
          * over them. */
         if (!mem_arena_join_regions_after_unmap(arena, view, size, size > SINGLE_PAGE_SIZE))
            MEM_ARENA_PANIC0("Joining memory region failed.");
      }
      else
      {
         MEM_ARENA_LAST_ERROR(error);
         MEM_ARENA_PANIC1("Unmapping memory region failed: %s", error.str);
      }
      return;
   }

   UnmapViewOfFile(view);
}

size_t mem_arena_page_size(const mem_arena_t *arena)
{
   SYSTEM_INFO si;
   GetSystemInfo(&si);

   /* Without the placeholder functions we can only map pages that are 64K aligned.
    * See https://devblogs.microsoft.com/oldnewthing/20031008-00/?p=42223 */
   if (!arena->memory_functions.m_address_MapViewOfFile3)
      return si.dwPageSize > 64 * 1024 ? (size_t)si.dwPageSize : (size_t)(64 * 1024);

   return si.dwPageSize;
}

void lazy_region_construct(lazy_region_t *region)
{
   region->memory = NULL;
   region->size = 0;
   region->zero_block = NULL;
   region->writable_block_handles = NULL;
   region->num_writable_blocks = 0;
   init_windows_memory_functions(&region->memory_functions);
}

void lazy_region_destroy(lazy_region_t *region)
{
   lazy_region_release(region);
   free_windows_memory_functions(&region->memory_functions);
}

void *lazy_region_create(lazy_region_t *region, size_t size)
{
   size_t memory_size, block_count, i, j;
   uint8_t *memory;
   HANDLE zero_block;

   if (region->memory)
      mem_arena_assert_failed("!region->memory", __LINE__, "lazy_region_create");

   if (size == 0)
      return NULL;

   if (!region->memory_functions.m_api_ms_win_core_memory_l1_1_6_handle.handle)
      return NULL;

   /* reserve block of memory */
   memory_size =
       (size + LAZY_REGION_BLOCK_SIZE - 1) / LAZY_REGION_BLOCK_SIZE * LAZY_REGION_BLOCK_SIZE;
   block_count = memory_size / LAZY_REGION_BLOCK_SIZE;
   memory = (uint8_t *)((PVirtualAlloc2)region->memory_functions.m_address_VirtualAlloc2)(
       NULL, NULL, memory_size, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, NULL, 0);
   if (!memory)
   {
      MEM_ARENA_NOTICE1("Memory reservation of %" PRIu64 " bytes failed.", (uint64_t)size);
      return NULL;
   }

   /* split into individual block-sized regions */
   for (i = 0; i < block_count - 1; ++i)
   {
      if (!VirtualFree(memory + i * LAZY_REGION_BLOCK_SIZE, LAZY_REGION_BLOCK_SIZE,
                       MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER))
      {
         MEM_ARENA_LAST_ERROR(error);
         MEM_ARENA_NOTICE1("Region splitting failed: %s", error.str);

         /* release every split block as well as the remaining unsplit one */
         for (j = 0; j < i + 1; ++j)
            VirtualFree(memory + j * LAZY_REGION_BLOCK_SIZE, 0, MEM_RELEASE);

         return NULL;
      }
   }

   region->memory = memory;
   region->size = memory_size;

   /* allocate a single block of real memory in the page file */
   zero_block = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READONLY,
                                   GET_HIGH_DWORD(LAZY_REGION_BLOCK_SIZE),
                                   GET_LOW_DWORD(LAZY_REGION_BLOCK_SIZE), NULL);
   if (zero_block == NULL)
   {
      MEM_ARENA_LAST_ERROR(error);
      MEM_ARENA_NOTICE1("CreateFileMapping() failed for zero block: %s", error.str);
      lazy_region_release(region);
      return NULL;
   }

   region->zero_block = zero_block;

   /* map the zero page into every block */
   for (i = 0; i < block_count; ++i)
   {
      void *result = ((PMapViewOfFile3)region->memory_functions.m_address_MapViewOfFile3)(
          zero_block, NULL, memory + i * LAZY_REGION_BLOCK_SIZE, 0, LAZY_REGION_BLOCK_SIZE,
          MEM_REPLACE_PLACEHOLDER, PAGE_READONLY, NULL, 0);
      if (!result)
      {
         MEM_ARENA_LAST_ERROR(error);
         MEM_ARENA_NOTICE1("Mapping the zero block failed: %s", error.str);
         lazy_region_release(region);
         return NULL;
      }
   }

   region->writable_block_handles = (void **)calloc(block_count, sizeof(void *));
   if (!region->writable_block_handles)
   {
      lazy_region_release(region);
      return NULL;
   }
   region->num_writable_blocks = block_count;

   return memory;
}

void lazy_region_clear(lazy_region_t *region)
{
   uint8_t *memory;
   size_t i;

   if (!region->memory)
      mem_arena_assert_failed("region->memory", __LINE__, "lazy_region_clear");
   memory = (uint8_t *)region->memory;

   /* reset every writable block back to the zero block */
   for (i = 0; i < region->num_writable_blocks; ++i)
   {
      void *map_result;

      if (region->writable_block_handles[i] == NULL)
         continue;

      /* unmap the writable block */
      if (!((PUnmapViewOfFileEx)region->memory_functions.m_address_UnmapViewOfFileEx)(
              memory + i * LAZY_REGION_BLOCK_SIZE, MEM_PRESERVE_PLACEHOLDER))
      {
         MEM_ARENA_LAST_ERROR(error);
         MEM_ARENA_PANIC1("Failed to unmap the writable block: %s", error.str);
      }

      /* free the writable block */
      if (!CloseHandle(region->writable_block_handles[i]))
      {
         MEM_ARENA_LAST_ERROR(error);
         MEM_ARENA_PANIC1("Failed to free the writable block: %s", error.str);
      }
      region->writable_block_handles[i] = NULL;

      /* map the zero block */
      map_result = ((PMapViewOfFile3)region->memory_functions.m_address_MapViewOfFile3)(
          region->zero_block, NULL, memory + i * LAZY_REGION_BLOCK_SIZE, 0, LAZY_REGION_BLOCK_SIZE,
          MEM_REPLACE_PLACEHOLDER, PAGE_READONLY, NULL, 0);
      if (!map_result)
      {
         MEM_ARENA_LAST_ERROR(error);
         MEM_ARENA_PANIC1("Failed to re-map the zero block: %s", error.str);
      }
   }
}

void lazy_region_release(lazy_region_t *region)
{
   size_t i;

   if (region->memory)
   {
      /* unmap all pages and release the not-zero block handles */
      uint8_t *const memory = (uint8_t *)region->memory;
      for (i = 0; i < region->num_writable_blocks; ++i)
      {
         ((PUnmapViewOfFileEx)region->memory_functions.m_address_UnmapViewOfFileEx)(
             memory + i * LAZY_REGION_BLOCK_SIZE, MEM_PRESERVE_PLACEHOLDER);
         if (region->writable_block_handles[i])
         {
            CloseHandle(region->writable_block_handles[i]);
            region->writable_block_handles[i] = NULL;
         }
      }
   }
   if (region->zero_block)
   {
      CloseHandle(region->zero_block);
      region->zero_block = NULL;
   }
   if (region->memory)
   {
      uint8_t *const memory = (uint8_t *)region->memory;
      const size_t block_count = region->size / LAZY_REGION_BLOCK_SIZE;
      for (i = 0; i < block_count; ++i)
         VirtualFree(memory + i * LAZY_REGION_BLOCK_SIZE, 0, MEM_RELEASE);
      region->memory = NULL;
      region->size = 0;
   }
   free(region->writable_block_handles);
   region->writable_block_handles = NULL;
   region->num_writable_blocks = 0;
}

void lazy_region_make_block_writable(lazy_region_t *region, size_t block_index)
{
   uint8_t *const memory = (uint8_t *)region->memory;
   HANDLE block;
   void *map_result;

   /* unmap the zero block */
   if (!((PUnmapViewOfFileEx)region->memory_functions.m_address_UnmapViewOfFileEx)(
           memory + block_index * LAZY_REGION_BLOCK_SIZE, MEM_PRESERVE_PLACEHOLDER))
   {
      MEM_ARENA_LAST_ERROR(error);
      MEM_ARENA_PANIC1("Failed to unmap the zero block: %s", error.str);
      return;
   }

   /* allocate a fresh block to map */
   block = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE,
                              GET_HIGH_DWORD(LAZY_REGION_BLOCK_SIZE),
                              GET_LOW_DWORD(LAZY_REGION_BLOCK_SIZE), NULL);
   if (block == NULL)
   {
      MEM_ARENA_LAST_ERROR(error);
      MEM_ARENA_PANIC1("CreateFileMapping() failed for writable block: %s", error.str);
      return;
   }

   /* map the new block */
   map_result = ((PMapViewOfFile3)region->memory_functions.m_address_MapViewOfFile3)(
       block, NULL, memory + block_index * LAZY_REGION_BLOCK_SIZE, 0, LAZY_REGION_BLOCK_SIZE,
       MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, NULL, 0);
   if (!map_result)
   {
      MEM_ARENA_LAST_ERROR(error);
      MEM_ARENA_PANIC1("Failed to map the writable block: %s", error.str);
      CloseHandle(block);
      return;
   }

   region->writable_block_handles[block_index] = block;
}
