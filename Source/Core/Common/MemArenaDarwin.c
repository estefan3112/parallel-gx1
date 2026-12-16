/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/MemArena.h"

#include <unistd.h>

#include "Common/CommonFuncs.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"

#define MEM_ARENA_ERROR0(fmt)                                                                      \
   common_log(COMMON_LOG_LERROR, COMMON_LOG_MEMMAP, __FILE__, __LINE__, fmt)
#define MEM_ARENA_ERROR1(fmt, arg)                                                                 \
   common_log(COMMON_LOG_LERROR, COMMON_LOG_MEMMAP, __FILE__, __LINE__, fmt, arg)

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

void mem_arena_construct(mem_arena_t *arena)
{
   arena->shm_address = 0;
   arena->shm_size = 0;
   arena->shm_entry = MACH_PORT_NULL;
   arena->region_address = 0;
   arena->region_size = 0;
}

void mem_arena_destroy(mem_arena_t *arena)
{
   (void)arena;
}

void mem_arena_grab_shm_segment(mem_arena_t *arena, size_t size, const char *base_name)
{
   /* Large anonymous mappings are split into 128 MB chunks. Without MAP_MEM_VM_SHARE,
    * mach_make_memory_entry_64 will only return an entry spanning the first chunk. Attempting
    * to map through that entry will fail if it extends beyond the 128 MB boundary, which can
    * happen when the sizes of MEM1/MEM2 are overridden. */
   const vm_prot_t prot = VM_PROT_READ | VM_PROT_WRITE | MAP_MEM_VM_SHARE;
   memory_object_size_t entry_size;
   kern_return_t retval =
       vm_allocate(mach_task_self(), &arena->shm_address, size, VM_FLAGS_ANYWHERE);
   (void)base_name;
   if (retval != KERN_SUCCESS)
   {
      MEM_ARENA_ERROR1("GrabSHMSegment failed: vm_allocate returned %#x", (unsigned)retval);
      arena->shm_address = 0;
      return;
   }

   entry_size = size;
   retval = mach_make_memory_entry_64(mach_task_self(), &entry_size, arena->shm_address, prot,
                                      &arena->shm_entry, MACH_PORT_NULL);
   if (retval != KERN_SUCCESS)
   {
      MEM_ARENA_ERROR1("GrabSHMSegment failed: mach_make_memory_entry_64 returned %#x",
                       (unsigned)retval);
      arena->shm_address = 0;
      arena->shm_entry = MACH_PORT_NULL;
      return;
   }

   arena->shm_size = size;
}

void mem_arena_release_shm_segment(mem_arena_t *arena)
{
   if (arena->shm_entry != MACH_PORT_NULL)
      mach_port_deallocate(mach_task_self(), arena->shm_entry);

   if (arena->shm_address != 0)
      vm_deallocate(mach_task_self(), arena->shm_address, arena->shm_size);

   arena->shm_address = 0;
   arena->shm_size = 0;
   arena->shm_entry = MACH_PORT_NULL;
}

void *mem_arena_create_view(mem_arena_t *arena, int64_t offset, size_t size)
{
   const vm_prot_t prot = VM_PROT_READ | VM_PROT_WRITE;
   vm_address_t address = 0;
   kern_return_t retval;

   if (arena->shm_address == 0)
   {
      MEM_ARENA_ERROR0("CreateView failed: no shared memory segment allocated");
      return NULL;
   }

   retval = vm_map(mach_task_self(), &address, size, 0, VM_FLAGS_ANYWHERE, arena->shm_entry,
                   (vm_offset_t)offset, FALSE, prot, prot, VM_INHERIT_DEFAULT);
   if (retval != KERN_SUCCESS)
   {
      MEM_ARENA_ERROR1("CreateView failed: vm_map returned %#x", (unsigned)retval);
      return NULL;
   }

   return (void *)address;
}

void mem_arena_release_view(mem_arena_t *arena, void *view, size_t size)
{
   (void)arena;
   vm_deallocate(mach_task_self(), (vm_address_t)view, size);
}

uint8_t *mem_arena_reserve_memory_region(mem_arena_t *arena, size_t memory_size)
{
   vm_address_t address = 0;
   kern_return_t retval = vm_allocate(mach_task_self(), &address, memory_size, VM_FLAGS_ANYWHERE);
   if (retval != KERN_SUCCESS)
   {
      MEM_ARENA_ERROR1("ReserveMemoryRegion: vm_allocate returned %#x", (unsigned)retval);
      return NULL;
   }

   retval = vm_protect(mach_task_self(), address, memory_size, TRUE, VM_PROT_NONE);
   if (retval != KERN_SUCCESS)
   {
      MEM_ARENA_ERROR1("ReserveMemoryRegion failed: vm_prot returned %#x", (unsigned)retval);
      return NULL;
   }

   arena->region_address = address;
   arena->region_size = memory_size;

   return (uint8_t *)arena->region_address;
}

void mem_arena_release_memory_region(mem_arena_t *arena)
{
   if (arena->region_address != 0)
      vm_deallocate(mach_task_self(), arena->region_address, arena->region_size);

   arena->region_address = 0;
   arena->region_size = 0;
}

void *mem_arena_map_in_memory_region(mem_arena_t *arena, int64_t offset, size_t size, void *base,
                                     bool writeable)
{
   vm_address_t address = (vm_address_t)base;
   vm_prot_t prot = VM_PROT_READ;
   kern_return_t retval;

   if (arena->shm_address == 0)
   {
      MEM_ARENA_ERROR0("MapInMemoryRegion failed: no shared memory segment allocated");
      return NULL;
   }

   if (writeable)
      prot |= VM_PROT_WRITE;

   retval = vm_map(mach_task_self(), &address, size, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
                   arena->shm_entry, (vm_offset_t)offset, FALSE, prot, VM_PROT_READ | VM_PROT_WRITE,
                   VM_INHERIT_DEFAULT);
   if (retval != KERN_SUCCESS)
   {
      MEM_ARENA_ERROR1("MapInMemoryRegion failed: vm_map returned %#x", (unsigned)retval);
      return NULL;
   }

   return (void *)address;
}

bool mem_arena_change_mapping_protection(mem_arena_t *arena, void *view, size_t size,
                                         bool writeable)
{
   vm_address_t address = (vm_address_t)view;
   vm_prot_t prot = VM_PROT_READ;
   kern_return_t retval;

   (void)arena;
   if (writeable)
      prot |= VM_PROT_WRITE;

   retval = vm_protect(mach_task_self(), address, size, FALSE, prot);
   if (retval != KERN_SUCCESS)
      MEM_ARENA_ERROR1("ChangeMappingProtection failed: vm_protect returned %#x", (unsigned)retval);

   return retval == KERN_SUCCESS;
}

void mem_arena_unmap_from_memory_region(mem_arena_t *arena, void *view, size_t size)
{
   vm_address_t address = (vm_address_t)view;
   kern_return_t retval =
       vm_allocate(mach_task_self(), &address, size, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE);
   (void)arena;
   if (retval != KERN_SUCCESS)
   {
      MEM_ARENA_ERROR1("UnmapFromMemoryRegion failed: vm_allocate returned %#x", (unsigned)retval);
      return;
   }

   retval = vm_protect(mach_task_self(), address, size, TRUE, VM_PROT_NONE);
   if (retval != KERN_SUCCESS)
      MEM_ARENA_ERROR1("UnmapFromMemoryRegion failed: vm_prot returned %#x", (unsigned)retval);
}

size_t mem_arena_page_size(const mem_arena_t *arena)
{
   (void)arena;
   return (size_t)getpagesize();
}

void lazy_region_construct(lazy_region_t *region)
{
   region->memory = NULL;
   region->size = 0;
}

void lazy_region_destroy(lazy_region_t *region)
{
   lazy_region_release(region);
}

void *lazy_region_create(lazy_region_t *region, size_t size)
{
   vm_address_t memory = 0;
   kern_return_t retval;

   if (region->memory)
      mem_arena_assert_failed("!region->memory", __LINE__, "lazy_region_create");

   if (size == 0)
      return NULL;

   retval = vm_allocate(mach_task_self(), &memory, size, VM_FLAGS_ANYWHERE);
   if (retval != KERN_SUCCESS)
   {
      MEM_ARENA_ERROR1("Failed to allocate memory space: %#x", (unsigned)retval);
      return NULL;
   }

   region->memory = (void *)memory;
   region->size = size;

   return region->memory;
}

void lazy_region_clear(lazy_region_t *region)
{
   vm_address_t new_memory;
   kern_return_t retval;

   if (!region->memory)
      mem_arena_assert_failed("region->memory", __LINE__, "lazy_region_clear");

   new_memory = (vm_address_t)region->memory;
   retval = vm_allocate(mach_task_self(), &new_memory, region->size,
                        VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE);
   if (retval != KERN_SUCCESS)
   {
      MEM_ARENA_ERROR1("Failed to reallocate memory space: %#x", (unsigned)retval);
      region->memory = NULL;
      return;
   }

   region->memory = (void *)new_memory;
}

void lazy_region_release(lazy_region_t *region)
{
   if (region->memory)
      vm_deallocate(mach_task_self(), (vm_address_t)region->memory, region->size);

   region->memory = NULL;
   region->size = 0;
}
