/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Common/MemoryUtil.h on the Switch, by libnx.
 *
 * Code is made in memory that is mapped twice, once to write and once to
 * run: the kernel has no memory that is both. A system without the calls
 * for it has no code memory at all, and its allocations give NULL.
 *
 * On the Switch 2 the loader may own the mapping that is run. What is
 * written then lies in memory of its own, until common_publish_code hands
 * the changed bytes over. */

#include "Common/MemoryUtil.h"

#include <malloc.h>
#include <stdlib.h>
#include <string.h>

#include <switch.h>
#ifdef __SWITCH2__
#include <kaihen.h>
#endif

#include <retro_atomic.h>

#include "Common/Logging/LogC.h"

#define SWITCH_PAGE 0x1000u
/* Regions of their own, and the one small allocations of a page (a vertex
 * loader's code) are cut from: the system gives a process few */
#define CODE_REGIONS 8
#define CODE_PAGES   1024u

static Jit s_regions[CODE_REGIONS];
/* 0 free, 1 being made or freed, 2 in use */
static retro_atomic_int_t s_region_state[CODE_REGIONS];
static Jit s_pages;
static retro_atomic_int_t s_pages_used[CODE_PAGES / 32];
static int s_available = -1;

static bool code_region_make(Jit *jit, size_t size)
{
   memset(jit, 0, sizeof(*jit));
   if (R_FAILED(jitCreate(jit, size)))
      return false;
   /* the other kind is only ever writable or executable */
   if (jit->type == JitType_CodeMemory)
      return true;
#ifdef __SWITCH2__
   /* but for the loader's, which stays executable */
   if (jit->rw_addr != jit->src_addr)
      return true;
#endif
   jitClose(jit);
   return false;
}

bool common_executable_memory_available(void)
{
   if (s_available < 0)
      s_available = code_region_make(&s_pages, CODE_PAGES * SWITCH_PAGE);
   return s_available != 0;
}

void common_executable_memory_release(void)
{
   unsigned i;
   if (s_available <= 0)
   {
      s_available = -1;
      return;
   }
   for (i = 0; i < CODE_PAGES / 32; i++)
      if (retro_atomic_load_acquire_int(&s_pages_used[i]))
         return;
   if (R_SUCCEEDED(jitClose(&s_pages)))
      s_available = -1;
}

static void *code_page_take(void)
{
   unsigned i;
   for (i = 0; i < CODE_PAGES / 32; i++)
   {
      for (;;)
      {
         const int used       = retro_atomic_load_acquire_int(&s_pages_used[i]);
         const uint32_t spare = ~(uint32_t)used;
         uint32_t bit;
         if (!spare)
            break;
         bit = spare & (0u - spare);
         if (!retro_atomic_cas_int(&s_pages_used[i], used, (int)((uint32_t)used | bit)))
            continue;
         return (char*)jitGetRxAddr(&s_pages)
            + (i * 32u + (unsigned)__builtin_ctz(bit)) * SWITCH_PAGE;
      }
   }
   return NULL;
}

void *common_allocate_executable_memory(size_t size)
{
   unsigned i;
   if (!common_executable_memory_available())
      return NULL;
   if (size <= SWITCH_PAGE)
      return code_page_take();
   for (i = 0; i < CODE_REGIONS; i++)
   {
      if (!retro_atomic_cas_int(&s_region_state[i], 0, 1))
         continue;
      if (code_region_make(&s_regions[i], size))
      {
         retro_atomic_store_release_int(&s_region_state[i], 2);
         return jitGetRxAddr(&s_regions[i]);
      }
      retro_atomic_store_release_int(&s_region_state[i], 0);
      break;
   }
   common_log(COMMON_LOG_LERROR, COMMON_LOG_MEMMAP, __FILE__, __LINE__,
         "Failed to allocate %u bytes of executable memory", (unsigned)size);
   return NULL;
}

static bool code_page_is(const void *ptr)
{
   const char *pages = (const char*)jitGetRxAddr(&s_pages);
   return s_available > 0 && (const char*)ptr >= pages
      && (const char*)ptr < pages + CODE_PAGES * SWITCH_PAGE;
}

/* The region that begins at ptr, or none */
static int code_region_of(const void *ptr)
{
   int i;
   for (i = 0; i < CODE_REGIONS; i++)
      if (retro_atomic_load_acquire_int(&s_region_state[i]) == 2
            && jitGetRxAddr(&s_regions[i]) == ptr)
         return i;
   return -1;
}

ptrdiff_t common_allocate_writable_region_and_get_diff(void *rx_ptr, size_t size)
{
   int i;
   (void)size;
   if (!rx_ptr)
      return 0;
   if (code_page_is(rx_ptr))
      return (char*)jitGetRwAddr(&s_pages) - (char*)jitGetRxAddr(&s_pages);
   i = code_region_of(rx_ptr);
   return i < 0 ? 0 : (char*)jitGetRwAddr(&s_regions[i]) - (char*)jitGetRxAddr(&s_regions[i]);
}

void common_free_writable_region(void *rx_ptr, size_t size, ptrdiff_t diff)
{
   /* both mappings go at once */
   (void)rx_ptr;
   (void)size;
   (void)diff;
}

void common_free_executable_memory(void *ptr, size_t size)
{
   int i;
   (void)size;
   if (!ptr)
      return;
   if (code_page_is(ptr))
   {
      const size_t page = (size_t)((char*)ptr - (char*)jitGetRxAddr(&s_pages)) / SWITCH_PAGE;
      const int bit     = (int)(1u << (page % 32));
      for (;;)
      {
         const int used = retro_atomic_load_acquire_int(&s_pages_used[page / 32]);
         if (retro_atomic_cas_int(&s_pages_used[page / 32], used, used & ~bit))
            return;
      }
   }
   i = code_region_of(ptr);
   if (i < 0)
      return;
   retro_atomic_store_release_int(&s_region_state[i], 1);
   /* one that stays mapped is not made again */
   if (R_SUCCEEDED(jitClose(&s_regions[i])))
      retro_atomic_store_release_int(&s_region_state[i], 0);
}

#ifdef __SWITCH2__
void common_publish_code(const void *start, const void *end)
{
   const uintptr_t first = (uintptr_t)start;
   const size_t size     = (size_t)((uintptr_t)end - first);
   Jit *jit              = code_page_is(start) ? &s_pages : NULL;
   size_t offset;
   int i;
   for (i = 0; i < CODE_REGIONS && !jit; i++)
   {
      if (retro_atomic_load_acquire_int(&s_region_state[i]) == 2
            && first - (uintptr_t)jitGetRxAddr(&s_regions[i]) < s_regions[i].size)
         jit = &s_regions[i];
   }
   /* running what was there before would do worse than stop */
   if (!jit)
      abort();
   offset = first - (uintptr_t)jitGetRxAddr(jit);
   if (size > jit->size - offset)
      abort();
   if (jit->type == JitType_CodeMemory)
      armDCacheFlush((char*)jitGetRwAddr(jit) + offset, size);
   else if (R_FAILED(kaihenPublishJitAlias(jit, offset, (char*)jitGetRwAddr(jit) + offset, size)))
      abort();
   armICacheInvalidate((void*)start, size);
}
#endif

/* Both mappings stay as they are */
void common_jit_page_write_enable_execute_disable(void *ptr)
{
   (void)ptr;
}

void common_jit_page_write_disable_execute_enable(void *ptr)
{
   (void)ptr;
}

void *common_allocate_aligned_memory(size_t size, size_t alignment)
{
   void *ptr = memalign(alignment, size);
   if (!ptr)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_MEMMAP, __FILE__, __LINE__,
            "Failed to allocate %u bytes", (unsigned)size);
   return ptr;
}

void common_free_aligned_memory(void *ptr)
{
   free(ptr);
}

void *common_allocate_memory_pages(size_t size)
{
   void *ptr = common_allocate_aligned_memory(size, SWITCH_PAGE);
   if (ptr)
      memset(ptr, 0, size);
   return ptr;
}

bool common_free_memory_pages(void *ptr, size_t size)
{
   (void)size;
   free(ptr);
   return true;
}

/* The heap's pages stay as they are */
bool common_write_protect_memory(void *ptr, size_t size, bool allow_execute)
{
   (void)ptr;
   (void)size;
   (void)allow_execute;
   return true;
}

bool common_unwrite_protect_memory(void *ptr, size_t size, bool allow_execute)
{
   (void)ptr;
   (void)size;
   (void)allow_execute;
   return true;
}

/* mGBA's memory (mgba-util/memory.h), whose platforms the Switch is not one of */
void *anonymousMemoryMap(size_t size);
void mappedMemoryFree(void *memory, size_t size);

void *anonymousMemoryMap(size_t size)
{
   return common_allocate_memory_pages(size);
}

void mappedMemoryFree(void *memory, size_t size)
{
   common_free_memory_pages(memory, size);
}

size_t common_mem_physical(void)
{
   u64 size = 0;
   svcGetInfo(&size, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
   return (size_t)size;
}
