/* mmu: the CPU's view of memory (Core/PowerPC/MMU.c) on its own, with random BATs, segments and
 * page tables.
 *
 *    mmu [seed] [rounds] [trace]
 *
 * Each access is checked against a translation made here from the registers and the page table
 * alone: the value, the exception, the bits that go into the page table's entry, and that the
 * host's own reads change nothing. After each step, every page that has a host mapping must be one
 * that the page table maps there, and one to write through must have been written to. With trace,
 * the data cache is emulated in half the rounds and a digest of what happens is printed, to compare
 * with another build of the file.
 *
 * mmu.sh builds and runs it. C89, on Linux, macOS and Windows. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/MemoryUtil.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/Config/MainSettings.h"
#include "Core/HW/CPU.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "VideoCommon/EFBInterface.h"

#define RAM_SIZE 0x200000u
#define EXRAM_SIZE 0x100000u
#define L1_SIZE 0x40000u
#define TABLE_BASE 0x100000u /* the page table, in RAM: 64 or 128 KiB */

static mmu_t mmu;
static power_pc_t ppc;
static memory_manager_t memory;
static gp_fifo_t gp_fifo;
static bool is_mmu_enabled;
static bool wants_mappings = true;
static bool trace;
static int failures;
static u32 digest = 2166136261u;
static unsigned alerts;

/* The host's mappings: the physical page, whether there is one and whether it is writeable */
#define NUM_PAGES 0x100000u
#define HOST_MAPPED 1u
#define HOST_WRITEABLE 2u
static u32 host[NUM_PAGES];
static u32 host_pages[4096];
static u32 num_host_pages;

static void note(u32 value)
{
   int i;
   for (i = 0; i < 32; i += 8)
      digest = (digest ^ (value >> i & 0xff)) * 16777619u;
}

static void fail(const char *what, u32 address)
{
   /* the page table is changed past the data cache */
   if (ppc.ppc_state.m_enable_dcache)
      return;
   if (failures++ < 10)
      printf("mmu: %s at %08x\n", what, (unsigned)address);
}

/* ---- What it uses of the core */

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
void *common_allocate_aligned_memory(size_t size, size_t alignment)
{
   u8 *const block = (u8*)malloc(size + alignment + sizeof(void*));
   u8 *aligned;
   if (!block)
      return NULL;
   aligned  = block + sizeof(void*);
   aligned += (alignment - (size_t)aligned % alignment) % alignment;
   ((void**)aligned)[-1] = block;
   return aligned;
}
void common_free_aligned_memory(void *aligned)
{
   if (aligned)
      free(((void**)aligned)[-1]);
}
void *common_allocate_memory_pages(size_t size) { return calloc(1, size); }
bool common_free_memory_pages(void *pages, size_t size) { (void)size; free(pages); return true; }

retro_atomic_64_t common_config_version;
config_bool_t MAIN_DISABLE_ICACHE;
bool config_reread_bool(config_bool_t *setting) { (void)setting; return false; }
size_t common_config_add_callback(void (*func)(void *user), void *user)
{
   (void)func; (void)user;
   return 0;
}
void common_config_remove_callback(size_t id) { (void)id; }

core_system_t *core_system_instance(void) { return NULL; }
struct mmu *core_system_mmu(core_system_t *system) { (void)system; return &mmu; }
struct cpu_manager *core_system_cpu(core_system_t *system) { (void)system; return NULL; }
struct gp_fifo *core_system_gp_fifo(core_system_t *system) { (void)system; return &gp_fifo; }
struct jit_interface *core_system_jit_interface(core_system_t *system)
{
   (void)system;
   return NULL;
}
struct processor_interface *core_system_processor_interface(core_system_t *system)
{
   (void)system;
   return NULL;
}
bool core_system_is_wii(void) { return true; }
bool core_system_is_mmu_enabled(const core_system_t *system)
{
   (void)system;
   return is_mmu_enabled;
}
bool core_system_is_pause_on_panic(const core_system_t *system) { (void)system; return false; }

void cpu_break(cpu_manager_t *cpu) { (void)cpu; }
void pi_set_interrupt(processor_interface_t *pi, u32 cause, bool set)
{
   (void)pi;
   note(cause + set);
}
void gp_fifo_write8(gp_fifo_t *gp, u8 value) { (void)gp; note(value); }
void gp_fifo_write16(gp_fifo_t *gp, u16 value) { (void)gp; note(value + 0x100000u); }
void gp_fifo_write32(gp_fifo_t *gp, u32 value) { (void)gp; note(value ^ 0x55555555u); }
u32 efb_peek_color(u16 x, u16 y) { return x * 0x10001u + y * 0x1234567u; }
u32 efb_peek_depth(u16 x, u16 y) { return x * 0x101u + y * 0x54321u; }
void efb_poke_color(u16 x, u16 y, u32 color) { note(x); note(y); note(color); }
void efb_poke_depth(u16 x, u16 y, u32 depth) { note(x); note(y); note(~depth); }

uint8_t mmio_handler_read8_invalid(mmio_read8_t *handler, mmio_system_t *system,
      uint32_t address)
{
   (void)handler; (void)system; (void)address;
   return 0;
}
void mmio_handler_write8_invalid(mmio_write8_t *handler, mmio_system_t *system,
      uint32_t address, uint8_t value)
{
   (void)handler; (void)system; (void)address; (void)value;
}
uint16_t mmio_handler_read16_invalid(mmio_read16_t *handler, mmio_system_t *system,
      uint32_t address)
{
   (void)handler; (void)system; (void)address;
   return 0;
}
void mmio_handler_write16_invalid(mmio_write16_t *handler, mmio_system_t *system,
      uint32_t address, uint16_t value)
{
   (void)handler; (void)system; (void)address; (void)value;
}
uint32_t mmio_handler_read32_invalid(mmio_read32_t *handler, mmio_system_t *system,
      uint32_t address)
{
   (void)handler; (void)system; (void)address;
   return 0;
}
void mmio_handler_write32_invalid(mmio_write32_t *handler, mmio_system_t *system,
      uint32_t address, uint32_t value)
{
   (void)handler; (void)system; (void)address; (void)value;
}

bool jiti_wants_page_table_mappings(const jit_interface_t *jiti)
{
   (void)jiti;
   return wants_mappings;
}
void jiti_restore_fastmem_accesses(jit_interface_t *jiti) { (void)jiti; }
void jiti_clear_safe(jit_interface_t *jiti) { (void)jiti; }
void jiti_suspend_all(jit_interface_t *jiti) { (void)jiti; }
void jiti_invalidate_icache_line(jit_interface_t *jiti, u32 address)
{
   (void)jiti; (void)address;
}

static u8 *physical_memory(u32 address)
{
   if (address < RAM_SIZE)
      return memory.ram + address;
   if (address >> 28 == 1 && (address & 0x0fffffff) < EXRAM_SIZE)
      return memory.exram + (address & 0x0fffffff);
   if (address >> 28 == 0xe && (address & 0x0fffffff) < L1_SIZE)
      return memory.l1_cache + (address & 0x0fffffff);
   if (memory.fake_vmem && (address & 0xfe000000) == 0x7e000000)
      return memory.fake_vmem + (address & memory.fakevmem_mask);
   return NULL;
}

void mem_copy_from_emu(const memory_manager_t *mem, void *data, u32 address, size_t size)
{
   (void)mem;
   memcpy(data, physical_memory(address), size);
}
void mem_copy_to_emu(memory_manager_t *mem, u32 address, const void *data, size_t size)
{
   (void)mem;
   memcpy(physical_memory(address), data, size);
}
u32 mem_read_u32(const memory_manager_t *mem, u32 address)
{
   (void)mem;
   return physical_memory(address) ? common_read_be32(physical_memory(address)) : 0;
}
void mem_write_u32(memory_manager_t *mem, u32 value, u32 address)
{
   (void)mem;
   value = common_swap32(value);
   memcpy(physical_memory(address), &value, sizeof(value));
}
u8 *mem_get_pointer_for_range(const memory_manager_t *mem, u32 address, size_t size)
{
   (void)mem; (void)size;
   return physical_memory(address);
}
void mem_remove_all_page_table_mappings(memory_manager_t *mem)
{
   u32 i;
   (void)mem;
   for (i = 0; i < num_host_pages; i++)
      host[host_pages[i]] = 0;
   num_host_pages = 0;
}
void mem_update_dbat_mappings(memory_manager_t *mem, const u32 *dbat_table)
{
   (void)dbat_table;
   mem_remove_all_page_table_mappings(mem);
}
void mem_add_page_table_mapping(memory_manager_t *mem, u32 logical, u32 physical, bool writeable)
{
   (void)mem;
   if (!host[logical >> 12])
      host_pages[num_host_pages++] = logical >> 12;
   host[logical >> 12] = physical | HOST_MAPPED | (writeable ? HOST_WRITEABLE : 0);
}
void mem_remove_page_table_mappings(memory_manager_t *mem, const u32 *addresses, size_t count)
{
   u32 i;
   (void)mem;
   while (count--)
      host[addresses[count] >> 12] = 0;
   for (i = 0; i < num_host_pages;)
   {
      if (host[host_pages[i]])
         i++;
      else
         host_pages[i] = host_pages[--num_host_pages];
   }
}
bool mem_is_page_table_mapped(memory_manager_t *mem, u32 logical, bool *writeable)
{
   (void)mem;
   *writeable = (host[logical >> 12] & HOST_WRITEABLE) != 0;
   return host[logical >> 12] != 0;
}

/* ---- What should be */

static u32 random_state;

static u32 rnd(u32 below)
{
   random_state ^= random_state << 13;
   random_state ^= random_state >> 17;
   random_state ^= random_state << 5;
   return below ? random_state % below : random_state;
}

typedef struct expected
{
   bool found;
   bool from_bat;
   bool wi;
   u32 physical;
   u32 pte; /* where its entry is, for one from the page table */
} expected_t;

static void expect_page(u32 address, expected_t *expected)
{
   const u32 sr   = ppc.ppc_state.sr[address >> 28];
   const u32 vsid = sr & 0xffffff;
   const u32 page = address >> 12 & 0xffff;
   const u32 mask = ppc.ppc_state.pagetable_mask;
   u32 h, i;

   memset(expected, 0, sizeof(*expected));
   if (sr >> 31)
      return;
   for (h = 0; h < 2; h++)
   {
      const u32 hash  = h ? ~(vsid ^ page) : vsid ^ page;
      const u32 group = ppc.ppc_state.pagetable_base | (hash << 6 & mask);
      const u32 want  = 1u << 31 | vsid << 7 | h << 6 | page >> 10;
      for (i = 0; i < 8; i++)
      {
         const u8 *const entry = memory.ram + group + i * 8;
         u32 low;
         if (common_read_be32(entry) != want)
            continue;
         low                = common_read_be32(entry + 4);
         expected->found    = true;
         expected->wi       = (low & 0x60) != 0;
         expected->physical = (low & 0xfffff000) | (address & 0xfff);
         expected->pte      = group + i * 8;
         return;
      }
   }
}

static bool expect_bat(u32 address, u32 spr, expected_t *expected)
{
   int i;
   /* a later pair goes over an earlier one */
   for (i = 3; i >= 0; i--)
   {
      const u32 up   = ppc.ppc_state.spr[spr + i * 2];
      const u32 lo   = ppc.ppc_state.spr[spr + i * 2 + 1];
      const u32 size = ((up >> 2 & 0x7ff) + 1) << 17;
      if (!(up & 3) || (address & ~(size - 1)) != (up & 0xfffe0000))
         continue;
      memset(expected, 0, sizeof(*expected));
      expected->found    = true;
      expected->from_bat = true;
      expected->wi       = (lo & 0x60) != 0;
      expected->physical = (lo & 0xfffe0000) | (address & (size - 1));
      return true;
   }
   return false;
}

static void expect(u32 address, bool is_opcode, expected_t *expected)
{
   if (!expect_bat(address, is_opcode ? SPR_IBAT0U : SPR_DBAT0U, expected))
      expect_page(address, expected);
}

/* ---- Changes */

/* The pages in use: a few for each segment, so that they meet in the page table */
static u32 random_page(void)
{
   static const u32 pages[8] = { 0x000, 0x001, 0x041, 0x400, 0x3fe, 0x801, 0xfc0, 0x7ff };
   return rnd(16) << 28 | pages[rnd(8)] << 12 | (rnd(4) ? 0 : 0x0400000u);
}

static u32 random_physical_page(void)
{
   /* not the page table */
   return rnd(3) ? rnd(TABLE_BASE >> 12) << 12 : 0x10000000u | rnd(EXRAM_SIZE >> 12) << 12;
}

static void set_table_word(u32 address, u32 value)
{
   value = common_swap32(value);
   memcpy(memory.ram + address, &value, sizeof(value));
}

/* What a game does after it changed the page table */
static void invalidate_tlb(void)
{
   u32 i;
   ppc.ppc_state.msr.DR = 0;
   for (i = 0; i < 63; i++)
      mmu_invalidate_tlb_entry(&mmu, i << 12);
   ppc.ppc_state.msr.DR = 1;
   mmu_invalidate_tlb_entry(&mmu, 63u << 12);
}

static u32 change_entry(bool garbage)
{
   const u32 address = random_page();
   const u32 vsid    = ppc.ppc_state.sr[address >> 28] & 0xffffff;
   const u32 page    = address >> 12 & 0xffff;
   const u32 h       = rnd(4) == 0;
   const u32 hash    = h ? ~(vsid ^ page) : vsid ^ page;
   const u32 entry   = (ppc.ppc_state.pagetable_base
         | (hash << 6 & ppc.ppc_state.pagetable_mask)) + rnd(3) * 8;

   if (garbage)
      /* valid, and for a page that is not looked for there */
      set_table_word(entry, 1u << 31 | vsid << 7 | h << 6 | ((page >> 10) ^ 1));
   else
      set_table_word(entry, (rnd(5) ? 1u << 31 : 0) | vsid << 7 | h << 6 | page >> 10);
   set_table_word(entry + 4, random_physical_page() | (rnd(8) ? 0x10 : rnd(16) << 3)
         | (rnd(4) ? 0 : 0x100) | (rnd(4) ? 0 : 0x80) | 2);
   return address;
}

static void change_bat(u32 spr)
{
   const u32 i     = rnd(4) * 2;
   const u32 size  = 1u << rnd(4); /* of 128 KiB */
   const u32 where = rnd(16) << 28 | rnd(4) * (size << 17);
   const u32 to    = rnd(2) ? 0 : 0x10000000u;
   ppc.ppc_state.spr[spr + i]     = rnd(3) ? 0 : where | (size - 1) << 2 | 3;
   ppc.ppc_state.spr[spr + i + 1] = to | (rnd(6) ? 0 : 0x20) | 2;
}

static void change_segment(void)
{
   const u32 i = rnd(16);
   ppc.ppc_state.sr[i] = rnd(16) ? rnd(6) * 0x111u : 1u << 31 | 0x777;
   mmu_sr_updated(&mmu);
}

/* ---- Checks */

/* The big endian value at an effective address, by what each of its bytes should be; the first
 * byte without a translation in *fault, which is address + size without one. False when a byte is
 * not in memory. */
static bool expect_value(u32 address, u32 size, u64 *value, u32 *fault, bool *wi)
{
   u32 i;
   *value = 0;
   *wi    = false;
   *fault = address + size;
   for (i = 0; i < size; i++)
   {
      expected_t expected;
      expect(address + i, false, &expected);
      if (!expected.found)
      {
         if (*fault == address + size)
            *fault = address + i;
         *value <<= 8;
         continue;
      }
      if (expected.wi)
         *wi = true;
      if (!physical_memory(expected.physical))
         return false;
      *value = *value << 8 | *physical_memory(expected.physical);
   }
   return true;
}

/* Writes to uncached memory that are not a whole word come out in both words of the 8 bytes, or
 * 16, around them */
static void check_uncached_write(u32 physical, u32 data, u32 size)
{
   const u32 end    = (physical + size + 7) & ~7u;
   const u32 rotate = ((physical & 3) + size) * 8 & 31;
   const u32 word   = rotate ? data >> rotate | data << (32 - rotate) : data;
   if (size == 4 && !(physical & 3))
      return;
   for (physical &= ~7u; physical < end; physical += 4)
   {
      if (common_read_be32(physical_memory(physical)) != word)
         fail("uncached write", physical);
   }
}

static u32 random_address(void)
{
   const u32 page = random_page();
   switch (rnd(4))
   {
      case 0:
         return page + 0xff8 + rnd(16);
      case 1:
         return page + rnd(0x1000);
      default:
         return page + rnd(0x400) * 4;
   }
}

static void check_access(void)
{
   static const u32 sizes[4] = { 1, 2, 4, 8 };
   const u32 address         = random_address();
   const u32 size            = sizes[rnd(4)];
   const bool is_write       = rnd(2) != 0;
   const bool is_host        = rnd(3) == 0;
   const u64 written         = (u64)rnd(0) << 32 | rnd(0);
   u64 expected, value       = 0;
   u32 fault;
   bool wi, known;

   known = expect_value(address, size, &expected, &fault, &wi);
   if (!known && !trace)
      return;
   ppc.ppc_state.Exceptions = 0;
   if (is_write)
   {
      switch (size)
      {
         case 1:
            if (is_host)
               mmu_host_write_u8((u32)written, address);
            else
               mmu_write_u8(&mmu, (u32)written, address);
            break;
         case 2:
            if (is_host)
               mmu_host_write_u16((u32)written, address);
            else
               mmu_write_u16(&mmu, (u32)written, address);
            break;
         case 4:
            if (is_host)
               mmu_host_write_u32((u32)written, address);
            else
               mmu_write_u32(&mmu, (u32)written, address);
            break;
         default:
            if (is_host)
               mmu_host_write_u64(written, address);
            else
               mmu_write_u64(&mmu, written, address);
      }
   }
   else
   {
      switch (size)
      {
         case 1:
            value = is_host ? mmu_host_read_u8(address) : (u8)mmu_read_u8(&mmu, address);
            break;
         case 2:
            value = is_host ? mmu_host_read_u16(address) : (u16)mmu_read_u16(&mmu, address);
            break;
         case 4:
            value = is_host ? mmu_host_read_u32(address) : mmu_read_u32(&mmu, address);
            break;
         default:
            value = is_host ? mmu_host_read_u64(address) : mmu_read_u64(&mmu, address);
      }
   }
   note((u32)value);
   note((u32)(value >> 32));
   note(ppc.ppc_state.Exceptions);
   note(ppc.ppc_state.spr[SPR_DAR]);
   note(ppc.ppc_state.spr[SPR_DSISR]);

   if (!known)
      return;
   if ((ppc.ppc_state.Exceptions != 0) != (!is_host && fault != address + size))
      fail("exception", address);
   if (!is_write && value != expected)
      fail(is_host ? "host read" : "read", address);
   if (is_write && fault == address + size && !wi)
   {
      const u64 mask = size == 8 ? ~(u64)0 : ((u64)1 << size * 8) - 1;
      expect_value(address, size, &expected, &fault, &wi);
      if (expected != (written & mask))
         fail(is_host ? "host write" : "write", address);
   }
   if (!is_host && fault == address + size)
   {
      expected_t page;
      expect(address, false, &page);
      if (is_write && size <= 4 && page.wi && (address & 0xfff) + size <= 0x1000)
         check_uncached_write(page.physical, (u32)written, size);
      if (page.pte)
      {
         const u32 bits = common_read_be32(memory.ram + page.pte + 4);
         if (!(bits & 0x100) || (is_write && !(bits & 0x80)))
            fail("the entry's R and C", address);
      }
   }
}

static void check_opcode(void)
{
   const u32 address = random_address() & ~3u;
   expected_t expected;
   mmu_read_instruction_t read;
   u32 hex = 0, in_memory = 0;
   bool peeked;

   expect(address, true, &expected);
   if (expected.found && !physical_memory(expected.physical))
      return;
   peeked = mmu_peek_instruction(&mmu, address, &hex, &in_memory);
   read   = mmu_try_read_instruction(&mmu, address);
   if (read.valid != expected.found || peeked != expected.found)
      fail("instruction's translation", address);
   else if (read.valid && (       read.physical_address != expected.physical
         || read.from_bat != expected.from_bat || read.hex != hex || hex != in_memory
         || hex != common_read_be32(physical_memory(expected.physical))))
      fail("instruction", address);
}

/* The host's mappings are the page table's */
static void check_host(void)
{
   u32 i;
   for (i = 0; i < num_host_pages; i++)
   {
      const u32 address = host_pages[i] << 12;
      expected_t expected;
      expect(address, false, &expected);
      if (       !expected.found || expected.from_bat || expected.wi
            || expected.physical != (host[address >> 12] & 0xfffff000))
         fail("host mapping", address);
      else if (       (host[address >> 12] & HOST_WRITEABLE)
                   && !(common_read_be32(memory.ram + expected.pte + 4) & 0x80))
         fail("writeable host mapping", address);
      if (trace)
         note(address ^ host[address >> 12]);
   }
}

static void check_fault(u32 address, bool must_know)
{
   expected_t expected;
   bool missing, mapped;

   expect(address, false, &expected);
   mapped = mmu_map_page_for_fastmem_fault(&mmu, address, &missing);
   note(mapped + missing * 2u);
   if (expected.from_bat)
      return;
   if (mapped && (!expected.found || !host[address >> 12]))
      fail("mapping made", address);
   if (must_know && expected.found && missing)
      fail("mapping not known", address);
}

/* The locked cache's DMA goes on at its start after its end */
static void check_dma(void)
{
   const u32 blocks  = 1 + rnd(128);
   const u32 address = rnd(0x1000) * 32;
   const u32 cache   = 0xe0000000u | (rnd(2) ? L1_SIZE - rnd(160) * 32 : rnd(0x1000) * 32);
   const bool to     = rnd(2) != 0;
   u32 i;

   for (i = 0; i < blocks * 32; i++)
      *(to ? memory.ram + address + i : memory.l1_cache + ((cache + i) & (L1_SIZE - 1)))
         = (u8)rnd(0);
   if (to)
      mmu_dma_memory_to_lc(&mmu, cache, address, blocks);
   else
      mmu_dma_lc_to_memory(&mmu, address, cache, blocks);
   for (i = 0; i < blocks * 32; i++)
   {
      if (memory.ram[address + i] != memory.l1_cache[(cache + i) & (L1_SIZE - 1)])
      {
         fail("locked cache DMA", cache + i);
         return;
      }
   }
}

static void check_cache_line(void)
{
   const u32 address = random_address() & ~31u;
   expected_t expected;
   u32 i;

   expect(address, false, &expected);
   if (expected.found && !physical_memory(expected.physical))
      return;
   ppc.ppc_state.Exceptions = 0;
   switch (rnd(4))
   {
      case 0:
         mmu_clear_dcache_line(&mmu, address);
         for (i = 0; expected.found && !ppc.ppc_state.m_enable_dcache && i < 32; i++)
         {
            if (physical_memory(expected.physical)[i])
               fail("dcbz", address + i);
         }
         break;
      case 1:
         mmu_store_dcache_line(&mmu, address);
         break;
      case 2:
         mmu_flush_dcache_line(&mmu, address);
         break;
      default:
         mmu_invalidate_dcache_line(&mmu, address);
         note(ppc.ppc_state.Exceptions);
         return;
   }
   note(ppc.ppc_state.Exceptions);
   /* a direct store segment is ignored */
   if ((ppc.ppc_state.Exceptions != 0)
         != (!expected.found && !(ppc.ppc_state.sr[address >> 28] >> 31)))
      fail("cache line's exception", address);
}

static void check_state(void)
{
   static u8 state[0x20000 + 64];
   u8 *at = state;
   pointer_wrap_t p;

   pointer_wrap_init(&p, &at, sizeof(state), POINTER_WRAP_WRITE);
   mmu_do_state(&mmu, &p, false);
   at = state;
   pointer_wrap_init(&p, &at, sizeof(state), POINTER_WRAP_READ);
   mmu_do_state(&mmu, &p, rnd(2) != 0);
}

/* A valid entry in the place of one that matches nothing */
static void check_garbage(void)
{
   u32 address;
   change_entry(true);
   invalidate_tlb();
   address = change_entry(false);
   invalidate_tlb();
   check_fault(address, true);
}

static void start(unsigned round)
{
   u32 i;

   /* no cache left with anything */
   ppc_cache_flush_all(&ppc.ppc_state.dCache, &memory);
   ppc.ppc_state.m_enable_dcache = trace && (round & 1);
   for (i = 0; i < 16; i++)
      ppc.ppc_state.sr[i] = rnd(6) * 0x111u;
   memset(&ppc.ppc_state.spr[SPR_IBAT0U], 0, 16 * sizeof(u32));
   memset(memory.ram + TABLE_BASE, 0, 0x20000);
   ppc.ppc_state.msr.DR       = 1;
   ppc.ppc_state.msr.IR       = 1;
   ppc.ppc_state.spr[SPR_SDR] = TABLE_BASE | (rnd(2) ? 1 : 0);
   mmu_reset(&mmu);
   mmu_ibat_updated(&mmu, true);
   mmu_dbat_updated(&mmu, true);
   mmu_sdr_updated(&mmu);
   invalidate_tlb();
}

static void fill(u8 *to, u32 size)
{
   u32 i;
   for (i = 0; i < size; i++)
      to[i] = (u8)rnd(0);
}

int main(int argc, char **argv)
{
   const u32 seed        = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 1;
   const unsigned rounds = argc > 2 ? (unsigned)strtoul(argv[2], NULL, 0) : 40;
   unsigned round, step;

   trace        = argc > 3;
   random_state = seed * 2654435761u + 1;

   /* the locked cache ends at the end of its block, for a checking malloc */
   memory.ram             = (u8*)common_allocate_aligned_memory(RAM_SIZE, 64);
   memory.exram           = (u8*)common_allocate_aligned_memory(EXRAM_SIZE, 64);
   memory.l1_cache        = (u8*)malloc(L1_SIZE);
   memory.ram_size        = RAM_SIZE;
   memory.ram_size_real   = RAM_SIZE;
   memory.ram_mask        = RAM_SIZE - 1;
   memory.exram_size      = EXRAM_SIZE;
   memory.exram_size_real = EXRAM_SIZE;
   memory.exram_mask      = EXRAM_SIZE - 1;
   memory.l1_cache_size   = L1_SIZE;
   memory.l1_cache_mask   = L1_SIZE - 1;
   is_mmu_enabled         = true;
   fill(memory.ram, RAM_SIZE);
   fill(memory.exram, EXRAM_SIZE);
   fill(memory.l1_cache, L1_SIZE);

   ppc_icache_construct(&ppc.ppc_state.iCache);
   ppc_cache_construct(&ppc.ppc_state.dCache);
   ppc_icache_init(&ppc.ppc_state.iCache, &memory);
   ppc_cache_init(&ppc.ppc_state.dCache, &memory);
   mmu_construct(&mmu, NULL, &memory, &ppc);

   for (round = 0; round < rounds; round++)
   {
      start(round);
      for (step = 0; step < 600; step++)
      {
         u32 i;
         switch (rnd(12))
         {
            case 0:
               change_segment();
               break;
            case 1:
               change_bat(SPR_DBAT0U);
               mmu_dbat_updated(&mmu, true);
               break;
            case 2:
               change_bat(SPR_IBAT0U);
               mmu_ibat_updated(&mmu, true);
               break;
            case 3:
               check_state();
               break;
            case 4:
               if (!trace)
                  check_dma();
               break;
            case 5:
               if (!trace)
                  check_garbage();
               break;
            default:
               for (i = 0; i < 6; i++)
                  change_entry(false);
               invalidate_tlb();
         }
         for (i = 0; i < 10; i++)
            check_access();
         for (i = 0; i < 6; i++)
            check_fault(random_address(), false);
         check_opcode();
         check_cache_line();
         check_host();
      }
      if (trace)
         printf("%u: %08x\n", round, (unsigned)digest);
   }

   mmu_destroy(&mmu);
   ppc_icache_destroy(&ppc.ppc_state.iCache);
   ppc_cache_destroy(&ppc.ppc_state.dCache);
   common_free_aligned_memory(memory.ram);
   common_free_aligned_memory(memory.exram);
   free(memory.l1_cache);
   if (failures)
      printf("mmu: seed %u: %d failures\n", (unsigned)seed, failures);
   return failures ? 1 : 0;
}
