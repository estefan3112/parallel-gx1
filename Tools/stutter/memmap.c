/* memmap: the emulated machine's memory (Core/HW/Memmap.c) on its own, with
 * random DBATs and page table entries.
 *
 *    memmap <host page size, 0 for the system's> [seed] [rounds]
 *
 * After each change, every page that was touched is looked at: whether the
 * host has it mapped, whether it can be written to, and which physical page
 * is there, against a plain table of what should be. A larger host page than
 * the system's tells the pages that can be mapped as one from those that
 * cannot, as on hosts with 16 KiB pages. Setting fastmem up is made to fail
 * at each of its mappings, after which it has to work.
 *
 * memmap.sh builds and runs it. C89, on Linux, macOS and Windows. */

#ifndef _WIN32
#define _GNU_SOURCE
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "Common/MemArena.h"
#include "Core/Config/MainSettings.h"

/* The settings, none of them set */
#define config_get_bool(setting) false
#define config_get_uint(setting) 0u

/* The arena's calls, counted, and failing where asked to */
static int maps_until_failure = -1;
static int num_mapped;

static void *test_map(mem_arena_t *arena, int64_t offset, size_t size, void *base, bool writeable)
{
   void *view;
   if (maps_until_failure >= 0 && !maps_until_failure--)
      return NULL;
   view = mem_arena_map_in_memory_region(arena, offset, size, base, writeable);
   if (view)
      num_mapped++;
   return view;
}

static void test_unmap(mem_arena_t *arena, void *view, size_t size)
{
   num_mapped--;
   mem_arena_unmap_from_memory_region(arena, view, size);
}

#define mem_arena_map_in_memory_region test_map
#define mem_arena_unmap_from_memory_region test_unmap
#include "Core/HW/Memmap.c"

/* What it uses of the core */

static bool is_wii;
static int alerts;

void common_log(int level, int type, const char *file, int line, const char *format, ...)
{
   (void)level; (void)type; (void)file; (void)line; (void)format;
}
bool common_msg_alert(bool yes_no, int style, int log_type, const char *file, int line,
      const char *format, ...)
{
   (void)yes_no; (void)style; (void)log_type; (void)file; (void)line; (void)format;
   alerts++;
   return true;
}
bool core_system_is_wii(void) { return is_wii; }
bool core_system_is_mmu_enabled(const core_system_t *system) { (void)system; return true; }
u32 core_system_simulated_memory_size(const core_system_t *system) { (void)system; return 0; }
struct power_pc *core_system_ppc(core_system_t *system) { (void)system; return NULL; }
void core_display_message(const char *format, ...) { (void)format; }
uint32_t ppc_get_pc(const power_pc_t *ppc) { (void)ppc; return 0; }
uint32_t ppc_get_lr(const power_pc_t *ppc) { (void)ppc; return 0; }
mmio_mapping_t *mmio_mapping_new(void) { return (mmio_mapping_t *)malloc(1); }
void mmio_mapping_free(mmio_mapping_t *mmio) { free(mmio); }

/* The table of what should be */

/* The logical addresses the page table is used for: 32 MiB of them, not the DBATs' */
#define FIRST_PAGE (0x40000000u >> 12)
#define NUM_PAGES 0x2000u

static memory_manager_t mem;
static u32 bats[PPC_BAT_PAGE_COUNT];
static u32 translations[NUM_PAGES]; /* bit 0: there is one; bit 1: writeable */
static u32 random_state;
static int failures;

static u32 rnd(u32 below)
{
   random_state ^= random_state << 13;
   random_state ^= random_state >> 17;
   random_state ^= random_state << 5;
   return below ? random_state % below : random_state;
}

static void fail(const char *what, u32 address)
{
   if (failures++ < 10)
      printf("memmap: %s at %08x\n", what, (unsigned)address);
}

/* Whether the host has the page, without touching it: 0, 1 for reads, 2 for writes too */
static int host_access(u8 *page)
{
#ifdef _WIN32
   MEMORY_BASIC_INFORMATION info;
   if (!VirtualQuery(page, &info, sizeof(info)) || info.State != MEM_COMMIT)
      return 0;
   if (info.Protect == PAGE_READWRITE)
      return 2;
   return info.Protect == PAGE_READONLY ? 1 : 0;
#else
   static int pipes[2];
   static int has_pipes;
   if (!has_pipes)
      has_pipes = !pipe(pipes);
   if (write(pipes[1], page, 1) != 1)
      return 0;
   if (read(pipes[0], page, 1) == 1)
      return 2;
   {
      char byte;
      if (read(pipes[0], &byte, 1) != 1)
         return 0;
   }
   return 1;
#endif
}

/* Each physical page starts with its address */
static bool is_backed(u32 physical)
{
   return physical < mem.ram_size
      || (is_wii && physical >= 0x10000000u && physical < 0x10000000u + mem.exram_size);
}

static void check_page(u32 logical, bool is_mapped, bool is_writeable, u32 physical)
{
   u8 *const page   = mem.logical_base + logical;
   const int access = host_access(page);
   u32 found;
   if (!is_mapped || !access)
   {
      if (is_mapped)
         fail("not mapped", logical);
      else if (access)
         fail("mapped", logical);
      return;
   }
   if ((access == 2) != is_writeable)
      fail(is_writeable ? "not writeable" : "writeable", logical);
   memcpy(&found, page, sizeof(found));
   if (found != physical)
      fail("another page", logical);
}

/* What the guest pages of a page's host page come to */
static void check_logical(u32 index)
{
   const u32 count = mem.guest_pages_per_host_page;
   const u32 first = index & ~(count - 1);
   const u32 start = translations[first] & ~0xfffu;
   const u32 logical = (FIRST_PAGE + index) << 12;
   bool is_mapped    = !(start & (mem.page_size - 1)) && is_backed(start);
   bool is_writeable = true;
   bool reported     = false;
   u32 i;
   for (i = 0; i < count; i++)
   {
      const u32 entry = translations[first + i];
      if (!(entry & 1) || (entry & ~0xfffu) != start + i * 0x1000u)
         is_mapped = false;
      if (!(entry & 2))
         is_writeable = false;
   }
   check_page(logical, is_mapped, is_writeable, start + (index - first) * 0x1000u);
   if (mem_is_page_table_mapped(&mem, logical, &reported) != is_mapped
         || (is_mapped && reported != is_writeable))
      fail("told otherwise", logical);
}

static void remove_page(u32 index)
{
   const u32 address = (FIRST_PAGE + index) << 12;
   mem_remove_page_table_mappings(&mem, &address, 1);
   translations[index] = 0;
}

static void change_pages(void)
{
   /* a run, for host pages to come together, somewhere they do or not */
   const u32 first = rnd(NUM_PAGES - 64u);
   const u32 count = rnd(48) + 1u;
   u32 physical    = rnd(8) ? rnd(mem.ram_size >> 12) << 12
      : is_wii ? 0x10000000u + (rnd(mem.exram_size >> 12) << 12) : 0x08000000u;
   const bool is_writeable = rnd(3) != 0;
   u32 i;
   if (rnd(2)) /* as the last time there, which only changes what can be done with it */
      physical = first << 12;
   else if (rnd(3))
      physical = (physical & ~0xffffu) | (first & 0xfu) << 12;
   for (i = 0; i < count; i++)
   {
      const u32 index      = first + i;
      const u32 translated = physical + i * 0x1000u;
      if (rnd(12) == 0)
      {
         remove_page(index);
         continue;
      }
      /* the same page for writes as well is added over it, another after it is removed */
      if ((translations[index] & 1) && ((translations[index] & ~0xfffu) != translated
               || (translations[index] & 2)))
         remove_page(index);
      mem_add_page_table_mapping(&mem, (FIRST_PAGE + index) << 12, translated, is_writeable);
      translations[index] = translated | 1u | (is_writeable ? 2u : 0u);
   }
   for (i = first & ~15u; i < first + count + 16u && i < NUM_PAGES; i++)
      check_logical(i);
}

static void change_bats(void)
{
   u32 i, k;
   memset(bats, 0, sizeof(bats));
   for (k = rnd(6); k; k--)
   {
      const u32 size     = 1u << rnd(9);
      const u32 logical  = (rnd(2) ? 0x80000000u >> 17 : 0xc0000000u >> 17) + rnd(0x200);
      const u32 physical = (rnd(4) ? rnd(0x400) : (0x10000000u >> 17) + rnd(0x200));
      for (i = 0; i < size; i++)
         bats[logical + i] = (physical + i) << 17 | 1u | (rnd(200) ? 2u : 0u);
   }
   mem_update_dbat_mappings(&mem, bats);
   memset(translations, 0, sizeof(translations)); /* all of them go */
   for (i = 0; i < PPC_BAT_PAGE_COUNT; i++)
   {
      const u32 physical   = bats[i] & PPC_BAT_RESULT_MASK;
      const bool is_mapped = (bats[i] & PPC_BAT_PHYSICAL_BIT) && is_backed(physical);
      const u8 *const soft = (const u8 *)mem.logical_page_mappings[i];
      u32 found            = 0;
      if (i >= FIRST_PAGE >> 5 && i < (FIRST_PAGE + NUM_PAGES) >> 5)
         continue;
      if (bats[i] || rnd(64) == 0)
         check_page(i << 17, is_mapped, true, physical);
      if (soft)
         memcpy(&found, soft, sizeof(found));
      if ((soft != NULL) != is_mapped || (soft && found != physical))
         fail("another page in the table", i << 17);
   }
   for (i = 0; i < NUM_PAGES; i += 1u + rnd(8))
      check_logical(i);
}

static bool start(u32 page_size)
{
   int k, before;
   u32 i;
   mem_construct(&mem, NULL);
   if (page_size)
   {
      mem.page_size                 = page_size;
      mem.guest_pages_per_host_page = page_size >> 12;
      mem.host_page_type            = page_size > 0x1000u ? MEM_HOST_PAGES_LARGE
         : MEM_HOST_PAGES_SMALL;
   }
   if (!mem_init(&mem))
   {
      fail("no memory", 0);
      return false;
   }
   for (i = 0; i < mem.ram_size; i += 0x1000u)
      memcpy(mem.ram + i, &i, sizeof(i));
   for (i = 0; is_wii && i < mem.exram_size; i += 0x1000u)
   {
      const u32 address = 0x10000000u + i;
      memcpy(mem.exram + i, &address, sizeof(address));
   }

   /* each mapping fails once: nothing is left of the others, or of the arena */
   before = alerts;
   for (k = 0; k < (is_wii ? 3 : 2); k++)
   {
      maps_until_failure = k;
      if (mem_init_fastmem_arena(&mem))
         fail("fastmem without its memory", (u32)k);
      if (num_mapped || mem.fastmem_arena || mem.logical_base || mem.physical_base)
         fail("something left of fastmem", (u32)k);
   }
   maps_until_failure = -1;
   if (alerts != before + k)
      fail("not as many alerts as failures", (u32)k);
   alerts = before;
   if (!mem_init_fastmem_arena(&mem))
   {
      fail("no fastmem", 0);
      return false;
   }
   return true;
}

int main(int argc, char **argv)
{
   const u32 page_size = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 0u;
   const u32 seed      = argc > 2 ? (u32)strtoul(argv[2], NULL, 0) : 1u;
   const u32 rounds    = argc > 3 ? (u32)strtoul(argv[3], NULL, 0) : 2000u;
   u32 round;
   int console;
   random_state = seed * 2654435761u | 1u;
   for (console = 0; console < 2; console++)
   {
      is_wii = console != 0;
      if (!start(page_size))
         break;
      for (round = 0; round < rounds && failures < 10; round++)
      {
         if (rnd(40) == 0)
            change_bats();
         else if (rnd(60) == 0)
         {
            u32 i;
            mem_remove_all_page_table_mappings(&mem);
            memset(translations, 0, sizeof(translations));
            for (i = 0; i < NUM_PAGES; i++)
               check_logical(i);
         }
         else
            change_pages();
      }
      memset(translations, 0, sizeof(translations));
      mem_shutdown(&mem);
      mem_destroy(&mem);
      if (num_mapped)
         fail("views left", (u32)num_mapped);
      if (alerts)
         fail("alerts", (u32)alerts);
   }
   if (!failures)
      printf("memmap: %u pages of %#x bytes as they should be\n", (unsigned)rounds,
            (unsigned)mem.page_size);
   return failures != 0;
}
