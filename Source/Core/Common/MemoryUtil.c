/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/MemoryUtil.h"

#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>

#include "Common/CommonFuncs.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <stdio.h>
#include <sys/mman.h>
#if defined(_M_ARM_64) && defined(__APPLE__)
#include <pthread.h>
#endif
#if defined(__APPLE__) && defined(__aarch64__)
#include <mach/mach.h>
#endif
#if defined __APPLE__ || defined __FreeBSD__ || defined __OpenBSD__ || defined __NetBSD__
#include <sys/sysctl.h>
#elif defined __HAIKU__
#include <OS.h>
#else
#include <sys/sysinfo.h>
#endif
#endif

#if defined(_MSC_VER)
#define THREAD_LOCAL __declspec(thread)
#else
#define THREAD_LOCAL __thread
#endif


#ifdef IPHONEOS
#include "Common/JITMemoryTracker.h"

enum
{
   JIT_TYPE_LEGACY,
   JIT_TYPE_LUCK_NO_TXM,
   JIT_TYPE_LUCK_TXM
};

static retro_environment_t s_environ_cb;
static void *s_last_exec_rw;
static unsigned s_last_exec_mode;
/* Regions the frontend allocated for us. Whether they are dual-mapped says nothing about who
 * owns them, so ownership is recorded rather than inferred. Slots claimed and released with a
 * CAS; a handful of regions at most. */
static retro_atomic_ptr_t s_frontend_regions[64];
static int s_jit_type = JIT_TYPE_LEGACY;
static common_jit_tracker_t s_jit_memory_tracker;

void common_memory_set_environment(retro_environment_t cb)
{
   s_environ_cb = cb;
}
#endif

/* Each message is formatted and logged as PanicAlert has it */
#define MEMORY_PANIC(fmt, arg) \
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__, fmt, \
         arg)
#define MEMORY_PANIC0(fmt) \
   common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__, fmt)

void *common_allocate_executable_memory(size_t size)
{
   void *ptr;
#if !defined(_WIN32)
   int map_flags = MAP_ANON | MAP_PRIVATE;
   int map_prot  = PROT_READ | PROT_WRITE | PROT_EXEC;
#endif
#if defined(IPHONEOS)
   {
      struct retro_exec_mem_alloc alloc;
      memset(&alloc, 0, sizeof(alloc));
      alloc.version = 1;
      alloc.size    = size;
      if (s_environ_cb && s_environ_cb(RETRO_ENVIRONMENT_EXEC_MEM_ALLOC, &alloc) &&
            alloc.mode != RETRO_EXEC_MEM_MODE_UNAVAILABLE && alloc.rx)
      {
         size_t i;
         s_last_exec_rw   = alloc.rw;
         s_last_exec_mode = alloc.mode;
         s_jit_type =
               alloc.mode == RETRO_EXEC_MEM_MODE_DUAL_MAP ? JIT_TYPE_LUCK_TXM : JIT_TYPE_LEGACY;
         for (i = 0; i < sizeof(s_frontend_regions) / sizeof(s_frontend_regions[0]); i++)
         {
            if (!retro_atomic_load_acquire_ptr(&s_frontend_regions[i]) &&
                  retro_atomic_cas_ptr(&s_frontend_regions[i], NULL, alloc.rx))
               break;
         }
         common_jit_tracker_register(&s_jit_memory_tracker, alloc.rx, size);
         return alloc.rx;
      }
   }
#endif
#if defined(_WIN32)
   ptr = VirtualAlloc(NULL, size, MEM_COMMIT, PAGE_EXECUTE_READWRITE);
#else
#if defined(__APPLE__) && !defined(IPHONEOS)
   map_flags |= MAP_JIT;
#endif
   ptr = mmap(NULL, size, map_prot, map_flags, -1, 0);
   if (ptr == MAP_FAILED)
      ptr = NULL;
#endif

   if (!ptr)
   {
      common_error_string_t error = common_last_strerror();
      MEMORY_PANIC("Failed to allocate executable memory: %s", error.str);
   }

#ifdef IPHONEOS
   common_jit_tracker_register(&s_jit_memory_tracker, ptr, size);
#endif

   return ptr;
}

#ifndef IPHONEOS
/* The nesting depth of the W^X switches: the mode is specific to each running thread. */
static THREAD_LOCAL int s_jit_page_write_nest_counter;
#endif

/* Allows a thread to write to executable memory, but not execute the data. */
void common_jit_page_write_enable_execute_disable(void *ptr)
{
#ifdef IPHONEOS
   if (s_jit_type == JIT_TYPE_LEGACY)
      common_jit_tracker_write_enable_execute_disable(&s_jit_memory_tracker, ptr);
#else
   (void)ptr;
#if defined(_M_ARM_64) && defined(__APPLE__)
   if (s_jit_page_write_nest_counter == 0)
      pthread_jit_write_protect_np(0);
#endif
   s_jit_page_write_nest_counter++;
#endif
}

/* Allows a thread to execute memory allocated for execution, but not write to it. */
void common_jit_page_write_disable_execute_enable(void *ptr)
{
#ifdef IPHONEOS
   if (s_jit_type == JIT_TYPE_LEGACY)
      common_jit_tracker_write_disable_execute_enable(&s_jit_memory_tracker, ptr);
#else
   (void)ptr;
   s_jit_page_write_nest_counter--;

   /* Sanity check the nest counter to identify underflow. This can indicate the calls to
    * common_jit_page_write_disable_execute_enable() are not matched with previous calls to
    * common_jit_page_write_enable_execute_disable() */
   if (s_jit_page_write_nest_counter < 0)
      MEMORY_PANIC0("JITPageWriteNestCounter() underflowed");

#if defined(_M_ARM_64) && defined(__APPLE__)
   if (s_jit_page_write_nest_counter == 0)
      pthread_jit_write_protect_np(1);
#endif
#endif
}

void *common_allocate_memory_pages(size_t size)
{
#ifdef _WIN32
   void *ptr = VirtualAlloc(NULL, size, MEM_COMMIT, PAGE_READWRITE);
#else
   void *ptr = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);

   if (ptr == MAP_FAILED)
      ptr = NULL;
#endif

   if (!ptr)
      MEMORY_PANIC0("Failed to allocate raw memory");

   return ptr;
}

void *common_allocate_aligned_memory(size_t size, size_t alignment)
{
#ifdef _WIN32
   void *ptr = _aligned_malloc(size, alignment);
#else
   void *ptr = NULL;
   if (posix_memalign(&ptr, alignment, size) != 0)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_MEMMAP, __FILE__, __LINE__,
            "Failed to allocate aligned memory");
#endif

   if (!ptr)
      MEMORY_PANIC0("Failed to allocate aligned memory");

   return ptr;
}

bool common_free_memory_pages(void *ptr, size_t size)
{
   if (ptr)
   {
#ifdef _WIN32
      (void)size;
      if (!VirtualFree(ptr, 0, MEM_RELEASE))
      {
         common_error_string_t error = common_last_error_string();
         MEMORY_PANIC("FreeMemoryPages failed!\nVirtualFree: %s", error.str);
         return false;
      }
#else
      if (munmap(ptr, size) != 0)
      {
         common_error_string_t error = common_last_strerror();
         MEMORY_PANIC("FreeMemoryPages failed!\nmunmap: %s", error.str);
         return false;
      }
#endif

#ifdef IPHONEOS
      common_jit_tracker_unregister(&s_jit_memory_tracker, ptr);
#endif
   }
   return true;
}

void common_free_aligned_memory(void *ptr)
{
   if (ptr)
   {
#ifdef _WIN32
      _aligned_free(ptr);
#else
      free(ptr);
#endif
   }
}

bool common_write_protect_memory(void *ptr, size_t size, bool allow_execute)
{
#ifdef _WIN32
   DWORD old_value;
   if (!VirtualProtect(ptr, size, allow_execute ? PAGE_EXECUTE_READ : PAGE_READONLY, &old_value))
   {
      common_error_string_t error = common_last_error_string();
      MEMORY_PANIC("WriteProtectMemory failed!\nVirtualProtect: %s", error.str);
      return false;
   }
#elif !(defined(_M_ARM_64) && defined(__APPLE__) && !defined(IPHONEOS))
   /* MacOS 11.2 on ARM does not allow for changing the access permissions of pages that were
    * marked executable, instead it uses the protections offered by MAP_JIT for write
    * protection. */
   if (mprotect(ptr, size, allow_execute ? (PROT_READ | PROT_EXEC) : PROT_READ) != 0)
   {
      common_error_string_t error = common_last_strerror();
      MEMORY_PANIC("WriteProtectMemory failed!\nmprotect: %s", error.str);
      return false;
   }
#else
   (void)ptr;
   (void)size;
   (void)allow_execute;
#endif
   return true;
}

bool common_unwrite_protect_memory(void *ptr, size_t size, bool allow_execute)
{
#ifdef _WIN32
   DWORD old_value;
   if (!VirtualProtect(ptr, size, allow_execute ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE,
            &old_value))
   {
      common_error_string_t error = common_last_error_string();
      MEMORY_PANIC("UnWriteProtectMemory failed!\nVirtualProtect: %s", error.str);
      return false;
   }
#elif !(defined(_M_ARM_64) && defined(__APPLE__) && !defined(IPHONEOS))
   /* MacOS 11.2 on ARM does not allow for changing the access permissions of pages that were
    * marked executable, instead it uses the protections offered by MAP_JIT for write
    * protection. */
   if (mprotect(ptr, size,
             allow_execute ? (PROT_READ | PROT_WRITE | PROT_EXEC) : PROT_WRITE | PROT_READ) != 0)
   {
      common_error_string_t error = common_last_strerror();
      MEMORY_PANIC("UnWriteProtectMemory failed!\nmprotect: %s", error.str);
      return false;
   }
#else
   (void)ptr;
   (void)size;
   (void)allow_execute;
#endif
   return true;
}

size_t common_mem_physical(void)
{
#ifdef _WIN32
   MEMORYSTATUSEX mem_info;
   mem_info.dwLength = sizeof(MEMORYSTATUSEX);
   GlobalMemoryStatusEx(&mem_info);
   return (size_t)mem_info.ullTotalPhys;
#elif defined __APPLE__ || defined __FreeBSD__ || defined __OpenBSD__ || defined __NetBSD__
   int mib[2];
   size_t physical_memory;
   size_t length = sizeof(size_t);
   mib[0]        = CTL_HW;
#ifdef __APPLE__
   mib[1] = HW_MEMSIZE;
#elif defined __FreeBSD__
   mib[1] = HW_REALMEM;
#elif defined __OpenBSD__ || defined __NetBSD__
   mib[1] = HW_PHYSMEM64;
#endif
   sysctl(mib, 2, &physical_memory, &length, NULL, 0);
   return physical_memory;
#elif defined __HAIKU__
   system_info sysinfo;
   get_system_info(&sysinfo);
   return (size_t)(sysinfo.max_pages * B_PAGE_SIZE);
#else
   struct sysinfo mem_info;
   sysinfo(&mem_info);
   return (size_t)mem_info.totalram * mem_info.mem_unit;
#endif
}

#if defined(__APPLE__) && defined(__aarch64__)
ptrdiff_t common_allocate_writable_region_and_get_diff(void *rx_ptr, size_t size)
{
#if defined(IPHONEOS)
   (void)size;
   if (s_last_exec_rw && s_last_exec_mode == RETRO_EXEC_MEM_MODE_DUAL_MAP)
   {
      ptrdiff_t diff = (char*)s_last_exec_rw - (char*)rx_ptr;
      s_last_exec_rw = NULL;
      return diff;
   }
   return 0;
#else
   vm_address_t rw_region   = 0;
   vm_prot_t cur_protection = 0;
   vm_prot_t max_protection = 0;
   char *rw_ptr;
   kern_return_t retval = vm_remap(mach_task_self(), &rw_region, size, 0, true, mach_task_self(),
         (vm_address_t)rx_ptr, false, &cur_protection, &max_protection, VM_INHERIT_DEFAULT);
   if (retval != KERN_SUCCESS)
   {
      MEMORY_PANIC("AllocateWritableRegionAndGetDiff failed! vm_remap returned %#x",
            (unsigned)retval);
      return 0;
   }

   rw_ptr = (char*)rw_region;
   if (mprotect(rw_ptr, size, PROT_READ | PROT_WRITE) != 0)
   {
      common_error_string_t error = common_last_strerror();
      MEMORY_PANIC("AllocateWritableRegionAndGetDiff failed! mprotect returned %s", error.str);
      return 0;
   }

   return rw_ptr - (char*)rx_ptr;
#endif
}

void common_free_writable_region(void *rx_ptr, size_t size, ptrdiff_t diff)
{
#if defined(IPHONEOS)
   /* Frontend owns the writable region; nothing to do here.
    * common_free_executable_memory will tell the frontend to free everything. */
   (void)rx_ptr;
   (void)size;
   (void)diff;
#else
   char *rw_ptr;
   if (diff == 0)
      return;
   rw_ptr = (char*)rx_ptr + diff;
   vm_deallocate(mach_task_self(), (vm_address_t)rw_ptr, size);
#endif
}

void common_free_executable_memory(void *ptr, size_t size)
{
#ifdef IPHONEOS
   size_t i;
#endif
   if (!ptr)
      return;
#ifdef IPHONEOS
   common_jit_tracker_unregister(&s_jit_memory_tracker, ptr);
   for (i = 0; i < sizeof(s_frontend_regions) / sizeof(s_frontend_regions[0]); i++)
   {
      if (retro_atomic_cas_ptr(&s_frontend_regions[i], ptr, NULL))
      {
         struct retro_exec_mem_free f;
         memset(&f, 0, sizeof(f));
         f.rx = ptr;
         if (s_environ_cb)
            s_environ_cb(RETRO_ENVIRONMENT_EXEC_MEM_FREE, &f);
         return;
      }
   }
#endif
   munmap(ptr, size);
}
#endif
