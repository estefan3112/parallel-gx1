/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Switch 2's code memory (Common/MemoryUtilSwitch.c) on a system of the
 * test's own, by each of the three ways that system may have it: a memory
 * object mapped twice; the loader's mapping, which shows what was handed to
 * it alone; and one mapping that is only ever one of the two. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <switch.h>

#include "Common/MemoryUtil.h"

enum { WAY_OBJECT, WAY_LOADER, WAY_ONE };

static int way, failures, lives, refuse_close;
static size_t flushed, invalidated;

#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL %d: %s (way %d)\n", __LINE__, #c, way); } } while (0)

void common_log(int level, int type, const char *file, int line, const char *format, ...)
{
   (void)level;
   (void)type;
   (void)file;
   (void)line;
   (void)format;
}

Result jitCreate(Jit *jit, size_t size)
{
   jit->type     = way == WAY_OBJECT ? JitType_CodeMemory : JitType_SetProcessMemoryPermission;
   jit->size     = (size + 0xfff) & ~(size_t)0xfff;
   jit->rx_addr  = calloc(1, jit->size);
   jit->src_addr = jit->rw_addr = way == WAY_OBJECT ? jit->rx_addr : malloc(jit->size);
   if (way == WAY_LOADER)
      jit->rw_addr = malloc(jit->size);
   lives++;
   return 0;
}

Result jitClose(Jit *jit)
{
   if (refuse_close)
      return 1;
   if (jit->rw_addr != jit->src_addr)
      free(jit->rw_addr);
   if (jit->src_addr != jit->rx_addr)
      free(jit->src_addr);
   free(jit->rx_addr);
   lives--;
   return 0;
}

Result kaihenPublishJitAlias(Jit *jit, size_t offset, const void *bytes, size_t size)
{
   CHECK(way == WAY_LOADER && offset + size <= jit->size);
   memcpy((char*)jit->rx_addr + offset, bytes, size);
   return 0;
}

Result svcGetInfo(u64 *out, int type, int handle, u64 sub)
{
   (void)type;
   (void)handle;
   (void)sub;
   *out = 0;
   return 0;
}

void armDCacheFlush(void *at, size_t size)
{
   (void)at;
   flushed += size;
}

void armICacheInvalidate(void *at, size_t size)
{
   (void)at;
   invalidated += size;
}

/* Writes a run of a region the way the emitter does, and reads it where it
 * would be run */
static void write_and_run(char *code, ptrdiff_t diff, size_t at, size_t size, char value)
{
   size_t i;
   const char before = code[at + size];
   memset(code + diff + at, value, size);
   invalidated = 0;
   common_publish_code(code + at, code + at + size);
   CHECK(invalidated == size);
   for (i = 0; i < size && code[at + i] == value; i++)
      ;
   CHECK(i == size);
   CHECK(code[at + size] == before);
}

static void run(void)
{
   char *big[10], *page[4];
   unsigned i, made = 0;
   if (way == WAY_ONE)
   {
      CHECK(!common_executable_memory_available());
      CHECK(!common_allocate_executable_memory(4096));
      common_executable_memory_release();
      CHECK(!lives);
      return;
   }
   CHECK(common_executable_memory_available());
   for (i = 0; i < 10; i++)
      made += (big[i] = (char*)common_allocate_executable_memory(0x20000)) != NULL;
   CHECK(made == 8);
   for (i = 0; i < 4; i++)
      CHECK((page[i] = (char*)common_allocate_executable_memory(4096)) != NULL);
   for (i = 0; i < 8; i++)
   {
      const ptrdiff_t diff = common_allocate_writable_region_and_get_diff(big[i], 0x20000);
      write_and_run(big[i], diff, 0, 4, (char)(i + 1));
      write_and_run(big[i], diff, 0x1ff00 + 12, 200, (char)(i + 2));
   }
   for (i = 0; i < 4; i++)
      write_and_run(page[i], common_allocate_writable_region_and_get_diff(page[i], 4096), 64, 100, (char)i);
   /* not while something is out */
   common_executable_memory_release();
   CHECK(lives == 9);
   for (i = 0; i < 4; i++)
      common_free_executable_memory(page[i], 4096);
   /* a region the system keeps is not had again */
   refuse_close = 1;
   common_free_executable_memory(big[0], 0x20000);
   refuse_close = 0;
   CHECK(!common_allocate_executable_memory(0x20000));
   for (i = 1; i < 8; i++)
      common_free_executable_memory(big[i], 0x20000);
   common_executable_memory_release();
   CHECK(lives == 1);
}

int main(int argc, char **argv)
{
   way = argc > 1 ? atoi(argv[1]) : WAY_OBJECT;
   run();
   if (way != WAY_ONE)
      CHECK((flushed != 0) == (way == WAY_OBJECT));
   printf("switch2jit_test, way %d: %s\n", way, failures ? "FAILED" : "ok");
   return failures != 0;
}
