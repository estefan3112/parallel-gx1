/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/MemArena.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#ifdef __ANDROID__
#include <dlfcn.h>
#include <linux/ashmem.h>
#include <sys/ioctl.h>
#endif

#include "Common/CommonFuncs.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"

#if !defined MAP_NORESERVE && (defined __FreeBSD__ || defined __OpenBSD__ || defined __NetBSD__)
/* BSD does not implement MAP_NORESERVE, so define the flag to nothing.
 * See https://reviews.freebsd.org/rS273250 */
#define MAP_NORESERVE 0
#endif

#ifdef __ANDROID__
/* Android 4.3 changed how mmap works: what is mapped private and then unmapped leaves the base
 * returned unusable, which may be due to their support of a full SELinux implementation. The
 * reserved region and what is unmapped in it are shared. */
#define MEM_ARENA_REGION_FLAGS MAP_SHARED
/* the lazy regions there commit what they map */
#define LAZY_REGION_FLAGS 0
#else
#define MEM_ARENA_REGION_FLAGS MAP_PRIVATE
#define LAZY_REGION_FLAGS MAP_NORESERVE
#endif

#define MEM_ARENA_NOTICE0(fmt)                                                                     \
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_MEMMAP, __FILE__, __LINE__, fmt)
#define MEM_ARENA_NOTICE1(fmt, arg)                                                                \
   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_MEMMAP, __FILE__, __LINE__, fmt, arg)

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

#ifdef __ANDROID__
#define ASHMEM_DEVICE "/dev/ashmem"

typedef int (*ashmem_shared_memory_create_t)(const char *name, size_t size);

static int AshmemCreateFileMapping(const char *name, size_t size)
{
   /* ASharedMemory path - works on API >= 26 and falls through on API < 26. It is looked up
    * rather than called so that the minimum API stays below 26; the segment is made once, at
    * boot, on one thread. */
   static bool looked_up;
   static ashmem_shared_memory_create_t shared_memory_create;
   int fd, ret;

   if (!looked_up)
   {
      void *libandroid = dlopen("libandroid.so", RTLD_LAZY | RTLD_LOCAL);
      if (libandroid)
         shared_memory_create =
             (ashmem_shared_memory_create_t)dlsym(libandroid, "ASharedMemory_create");
      looked_up = true;
   }
   if (shared_memory_create)
      return shared_memory_create(name, size);

   /* /dev/ashmem path - works on API < 29 */
   fd = open(ASHMEM_DEVICE, O_RDWR);
   if (fd < 0)
      return fd;

   /* We don't really care if we can't set the name, it is optional */
   ioctl(fd, ASHMEM_SET_NAME, name);

   ret = ioctl(fd, ASHMEM_SET_SIZE, size);
   if (ret < 0)
   {
      close(fd);
      MEM_ARENA_NOTICE1("Ashmem returned error: %#010x", (unsigned)ret);
      return ret;
   }
   return fd;
}
#endif

void mem_arena_construct(mem_arena_t *arena)
{
   arena->reserved_region = NULL;
   arena->reserved_region_size = 0;
   arena->shm_fd = 0;
}

void mem_arena_destroy(mem_arena_t *arena)
{
   (void)arena;
}

void mem_arena_grab_shm_segment(mem_arena_t *arena, size_t size, const char *base_name)
{
#ifdef __ANDROID__
   char name[256];
   snprintf(name, sizeof(name), "%s.%d", base_name, (int)getpid());
   arena->shm_fd = AshmemCreateFileMapping(name, size);
   if (arena->shm_fd < 0)
      MEM_ARENA_NOTICE0("Ashmem allocation failed");
#else
   char file_name[256];
   snprintf(file_name, sizeof(file_name), "/%s.%d", base_name, (int)getpid());
   arena->shm_fd = shm_open(file_name, O_RDWR | O_CREAT | O_EXCL, 0600);
   if (arena->shm_fd == -1)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_MEMMAP, __FILE__, __LINE__, "shm_open failed: %s",
                 strerror(errno));
      return;
   }
   shm_unlink(file_name);
   if (ftruncate(arena->shm_fd, size) < 0)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_MEMMAP, __FILE__, __LINE__,
                 "Failed to allocate low memory space");
      /* a view of it would be mapped, and fault when it is touched */
      close(arena->shm_fd);
      arena->shm_fd = -1;
   }
#endif
}

void mem_arena_release_shm_segment(mem_arena_t *arena)
{
   close(arena->shm_fd);
}

void *mem_arena_create_view(mem_arena_t *arena, int64_t offset, size_t size)
{
   void *retval =
       mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, arena->shm_fd, (off_t)offset);
   if (retval == MAP_FAILED)
   {
      MEM_ARENA_NOTICE0("mmap failed");
      return NULL;
   }
   return retval;
}

void mem_arena_release_view(mem_arena_t *arena, void *view, size_t size)
{
   (void)arena;
   munmap(view, size);
}

uint8_t *mem_arena_reserve_memory_region(mem_arena_t *arena, size_t memory_size)
{
   void *base = mmap(NULL, memory_size, PROT_NONE, MAP_ANON | MEM_ARENA_REGION_FLAGS, -1, 0);
   if (base == MAP_FAILED)
   {
      const common_error_string_t error = common_last_strerror();
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
                       "Failed to map enough memory space: %s", error.str);
      return NULL;
   }
   arena->reserved_region = base;
   arena->reserved_region_size = memory_size;
   return (uint8_t *)base;
}

void mem_arena_release_memory_region(mem_arena_t *arena)
{
   if (arena->reserved_region)
   {
      munmap(arena->reserved_region, arena->reserved_region_size);
      arena->reserved_region = NULL;
   }
}

void *mem_arena_map_in_memory_region(mem_arena_t *arena, int64_t offset, size_t size, void *base,
                                     bool writeable)
{
   const int prot = writeable ? PROT_READ | PROT_WRITE : PROT_READ;
   void *retval = mmap(base, size, prot, MAP_SHARED | MAP_FIXED, arena->shm_fd, (off_t)offset);
   if (retval == MAP_FAILED)
   {
      MEM_ARENA_NOTICE0("mmap failed");
      return NULL;
   }
   return retval;
}

bool mem_arena_change_mapping_protection(mem_arena_t *arena, void *view, size_t size,
                                         bool writeable)
{
   const int prot = writeable ? PROT_READ | PROT_WRITE : PROT_READ;
   const int retval = mprotect(view, size, prot);
   (void)arena;
   if (retval != 0)
      MEM_ARENA_NOTICE0("mprotect failed");
   return retval == 0;
}

void mem_arena_unmap_from_memory_region(mem_arena_t *arena, void *view, size_t size)
{
   void *retval =
       mmap(view, size, PROT_NONE, MEM_ARENA_REGION_FLAGS | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
   (void)arena;
   if (retval == MAP_FAILED)
      MEM_ARENA_NOTICE0("mmap failed");
}

size_t mem_arena_page_size(const mem_arena_t *arena)
{
   (void)arena;
   return (size_t)sysconf(_SC_PAGESIZE);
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
   void *memory;

   if (region->memory)
      mem_arena_assert_failed("!region->memory", __LINE__, "lazy_region_create");

   if (size == 0)
      return NULL;

   memory = mmap(NULL, size, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS | LAZY_REGION_FLAGS, -1, 0);
   if (memory == MAP_FAILED)
   {
      MEM_ARENA_NOTICE1("Memory allocation of %" PRIu64 " bytes failed.", (uint64_t)size);
      return NULL;
   }

   region->memory = memory;
   region->size = size;

   return memory;
}

void lazy_region_clear(lazy_region_t *region)
{
   void *new_memory;

   if (!region->memory)
      mem_arena_assert_failed("region->memory", __LINE__, "lazy_region_clear");

   new_memory = mmap(region->memory, region->size, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | LAZY_REGION_FLAGS | MAP_FIXED, -1, 0);
   if (new_memory != region->memory)
      mem_arena_assert_failed("new_memory == region->memory", __LINE__, "lazy_region_clear");
}

void lazy_region_release(lazy_region_t *region)
{
   if (region->memory)
   {
      munmap(region->memory, region->size);
      region->memory = NULL;
      region->size = 0;
   }
}
