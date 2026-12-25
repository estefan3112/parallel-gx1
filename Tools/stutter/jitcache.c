/* jitcache: the recompilers' block cache on its own, with made-up blocks.
 *
 *    jitcache [seed]
 *
 * It compiles, runs, invalidates, suspends and gives up blocks at random, in a
 * small RAM whose code it changes and changes back, with exits from block to
 * block. After each step it checks, against what it knows of its own:
 *  - that a lookup gives a block made from the code that is in RAM now, and
 *    never one whose compile was given up;
 *  - that every exit goes to the block that runs at its address, or to the
 *    dispatcher where there is none;
 *  - that the code space of a destroyed block is given back once.
 * Both lookups are tried: with the entry points' map, and with the small table.
 *
 * Exits 0 and prints PASS when every check holds. Builds on Linux and
 * Windows. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/Config/Config.h"
#include "Common/JitRegister.h"
#include "Common/MemArena.h"
#include "Common/MemoryUtil.h"
#include "Core/Config/MainSettings.h"
#include "Core/HW/Memmap.h"
#include "Core/PowerPC/JitCommon/JitBase.h"

#define RAM_SIZE 0x4000u
#define WORDS (RAM_SIZE / 4)
/* A block's code: a mark, and the exits' targets as they were last written */
#define EXITS 3
#define MAX_CODE 40000

typedef struct code
{
   u8 bytes[16];      /* the entry is the first */
   u32 address;       /* the PC it is for */
   u32 count;         /* of instructions */
   u32 made_of[16];   /* and what they were */
   u8 exits[EXITS];   /* a place for each exit to be known by */
   u32 num_exits;
   u32 exit_to[EXITS];
   const u8 *target[EXITS]; /* where each goes; NULL: the dispatcher */
   bool destroyed;
   bool closed;
   bool given_up;
} code_t;

static jit_base_t s_jit;
static ppc_state_t s_state;
static memory_manager_t s_memory;
static u32 s_ram[WORDS];
static code_t s_code[MAX_CODE];
static u32 s_num_code;
static u32 s_random;
static bool s_large_map;
static int s_failures;

static u32 rnd(u32 n)
{
   s_random ^= s_random << 13;
   s_random ^= s_random >> 17;
   s_random ^= s_random << 5;
   return s_random % n;
}

static void fail(const char *what, u32 address)
{
   if (s_failures++ < 20)
      printf("jitcache: %s at %08x\n", what, (unsigned)address);
}

static code_t *get_code(const u8 *entry)
{
   return &s_code[((const u8*)entry - (const u8*)s_code) / sizeof(code_t)];
}

/* ---- What the cache calls */

void jit64_write_link(const jit_base_t *jit, const jit_exit_t *exit, const jit_block_t *dest)
{
   code_t *code = get_code(exit->code);
   (void)jit;
   code->target[exit->code - code->exits] = dest ? dest->normal_entry : NULL;
}

void jit64_write_destroyed(const jit_block_t *block)
{
   code_t *code = get_code(block->normal_entry);
   if (code->destroyed)
      fail("a block destroyed twice", code->address);
   code->destroyed = true;
}

void jit64_write_close_entry(const jit_base_t *jit, jit_block_t *block)
{
   (void)jit;
   get_code(block->normal_entry)->closed = true;
}

void jit64_write_open_entry(const jit_block_t *block)
{
   get_code(block->normal_entry)->closed = false;
}

void cached_interp_write_destroyed(const jit_block_t *block)
{
   (void)block;
}

mmu_translation_t mmu_jit_cache_translate_address(mmu_t *mmu, u32 address)
{
   mmu_translation_t result;
   (void)mmu;
   result.valid      = true;
   result.translated = false;
   result.from_bat   = false;
   result.address    = address;
   return result;
}

bool mmu_peek_instruction(mmu_t *mmu, u32 address, u32 *hex, u32 *in_memory)
{
   (void)mmu;
   *hex = s_ram[address / 4];
   if (in_memory)
      *in_memory = *hex;
   return true;
}

mmu_read_instruction_t mmu_try_read_instruction(mmu_t *mmu, u32 address)
{
   mmu_read_instruction_t result;
   (void)mmu;
   memset(&result, 0, sizeof(result));
   result.hex = s_ram[address / 4];
   return result;
}

struct memory_manager *core_system_memory(core_system_t *system)
{
   (void)system;
   return &s_memory;
}

void *common_allocate_memory_pages(size_t size)
{
   return calloc(1, size);
}

bool common_free_memory_pages(void *ptr, size_t size)
{
   (void)size;
   free(ptr);
   return true;
}

/* The map is 64 GiB of address space elsewhere: here it is what the addresses reach */
void lazy_region_construct(lazy_region_t *region) { memset(region, 0, sizeof(*region)); }
void lazy_region_destroy(lazy_region_t *region) { lazy_region_release(region); }
void *lazy_region_create(lazy_region_t *region, size_t size)
{
   (void)size;
   region->memory = calloc(WORDS, sizeof(u8*));
   return region->memory;
}
void lazy_region_clear(lazy_region_t *region) { memset(region->memory, 0, WORDS * sizeof(u8*)); }
void lazy_region_release(lazy_region_t *region)
{
   free(region->memory);
   region->memory = NULL;
}
#ifdef _WIN32
void lazy_region_make_block_writable(lazy_region_t *region, size_t block_index)
{
   (void)region;
   (void)block_index;
}
#endif

retro_atomic_64_t common_config_version;
config_bool_t MAIN_LARGE_ENTRY_POINTS_MAP;
config_string_t MAIN_PERF_MAP_DIR;

bool config_reread_bool(config_bool_t *setting)
{
   (void)setting;
   return s_large_map;
}

char *config_get_string(const config_string_t *setting)
{
   (void)setting;
   return NULL;
}

void common_jit_register_init(const char *perf_dir) { (void)perf_dir; }
void common_jit_register_shutdown(void) {}
bool common_jit_register_is_enabled(void) { return false; }
void common_jit_register(const void *start, const void *end, const char *format, ...)
{
   (void)start;
   (void)end;
   (void)format;
}

const symbol_t *ppc_symbols_from_addr(const symbol_db_t *symbols, u32 address)
{
   (void)symbols;
   (void)address;
   return NULL;
}

/* ---- The checks */

static bool is_current(const code_t *code)
{
   return !memcmp(code->made_of, &s_ram[code->address / 4], code->count * sizeof(u32));
}

static const u8 *look_up(u32 address)
{
   s_state.pc = address;
   return jit_blocks_dispatch(&s_jit.blocks);
}

/* What would run at the address now, checked */
static const code_t *check_lookup(u32 address)
{
   const u8 *entry = look_up(address);
   const code_t *code;
   if (!entry)
      return NULL;
   code = get_code(entry);
   if (entry != code->bytes || code->address != address)
      fail("another address's block", address);
   if (code->given_up)
      fail("a block that was given up", address);
   if (code->destroyed || code->closed)
      fail("a block that cannot run", address);
   if (!is_current(code))
      fail("a block of code that is gone", address);
   return code;
}

/* Every block that runs goes to one that does, the one a lookup gives */
static void check_exits(void)
{
   u32 i, e;
   for (i = 0; i < s_num_code; i++)
   {
      const code_t *code = &s_code[i];
      if (code->destroyed || code->given_up || code->closed)
         continue;
      for (e = 0; e < code->num_exits; e++)
      {
         const code_t *to;
         if (!code->target[e])
         {
            /* where there is one, it is linked by now */
            if (look_up(code->exit_to[e]) && !code->target[e] && !code->closed)
               fail("an exit left to the dispatcher", code->address);
            continue;
         }
         to = get_code(code->target[e]);
         if (to->address != code->exit_to[e])
            fail("an exit to another address", code->address);
         if (to->destroyed)
            fail("an exit to a destroyed block", code->address);
         else if (!to->closed && look_up(to->address) != to->bytes)
            fail("an exit past the block that runs there", code->address);
      }
   }
}

static void compile(u32 address, bool give_up)
{
   static ppc_code_block_t code_block;
   static ppc_code_op_t ops[16];
   code_t *code;
   jit_block_t *block;
   u32 i;

   if (s_num_code == MAX_CODE || jit_blocks_resume(&s_jit.blocks, address, 0))
      return;
   code          = &s_code[s_num_code++];
   code->address = address;
   code->count   = 1 + rnd(16);
   if (code->count > WORDS - address / 4)
      code->count = WORDS - address / 4;
   memcpy(code->made_of, &s_ram[address / 4], code->count * sizeof(u32));

   memset(&code_block, 0, sizeof(code_block));
   memset(ops, 0, sizeof(ops));
   code_block.num_instructions = code->count;
   small_range_set_insert(&code_block.physical_addresses, address, address + 4 * code->count);
   code_block.fetch_from[0]    = address;
   code_block.fetch_count[0]   = code->count;
   code_block.num_fetch_runs   = 1;
   code_block.fetch_runs_fit   = true;
   for (i = 0; i < code->count; i++)
   {
      ops[i].address  = address + 4 * i;
      ops[i].inst.hex = code->made_of[i];
   }

   block               = jit_blocks_allocate(&s_jit.blocks, address);
   block->normal_entry = code->bytes;
   code->num_exits     = rnd(EXITS + 1);
   for (i = 0; i < code->num_exits; i++)
   {
      jit_exit_t exit;
      memset(&exit, 0, sizeof(exit));
      code->exit_to[i] = 4 * rnd(WORDS / 8);
      exit.code        = &code->exits[i];
      exit.address     = code->exit_to[i];
      jit_blocks_add_exit(&s_jit.blocks, block, &exit);
   }
   if (give_up)
   {
      code->given_up = true;
      jit_blocks_abandon(&s_jit.blocks, block);
      return;
   }
   block->near_begin = code->bytes;
   block->near_end   = code->bytes + sizeof(code->bytes);
   jit_blocks_finalize(&s_jit.blocks, block, true, &code_block, ops);
   if (check_lookup(address) != code)
      fail("not the block just made", address);
}

/* The ranges given back are those of the destroyed blocks, once each */
static void check_ranges(u32 *freed)
{
   const jit_code_ranges_t *ranges = &s_jit.blocks.free_near;
   u32 destroyed                   = 0;
   size_t i;
   for (i = 0; i < ranges->count; i++)
   {
      if (ranges->data[i].to - ranges->data[i].from != sizeof(s_code[0].bytes))
         fail("a range that is not a block's", 0);
      *freed += 1;
   }
   jit_blocks_clear_ranges_to_free(&s_jit.blocks);
   for (i = 0; i < s_num_code; i++)
      destroyed += s_code[i].destroyed;
   if (*freed != destroyed)
      fail("code space not given back", *freed);
}

static void run(u32 seed, bool large_map)
{
   static const u32 versions[2] = {0x60000000, 0x38000000};
   u32 freed = 0;
   u32 step, i;

   s_random    = seed * 2654435761u | 1;
   s_large_map = large_map;
   s_num_code  = 0;
   memset(s_code, 0, sizeof(s_code));
   memset(&s_state, 0, sizeof(s_state));
   memset(&s_jit, 0, sizeof(s_jit));
   s_memory.ram           = (u8*)s_ram;
   s_memory.ram_size_real = RAM_SIZE;
   for (i = 0; i < WORDS; i++)
      s_ram[i] = versions[0] + i;

   s_jit.core.kind          = CPU_CORE_JIT64;
   s_jit.jo.enableBlocklink = true;
   s_jit.m_ppc_state        = &s_state;
   address_set_init(&s_jit.js.fifoWriteAddresses, 64);
   address_set_init(&s_jit.js.pairedQuantizeAddresses, 64);
   address_set_init(&s_jit.js.noSpeculativeConstantsAddresses, 64);
   /* so that the setting is asked for: config_reread_bool */
   retro_atomic_store_release_64(&common_config_version, 1);
   jit_blocks_construct(&s_jit.blocks, &s_jit);
   jit_blocks_init(&s_jit.blocks);
   if ((s_jit.blocks.entry_points != NULL) != large_map)
      fail("not the lookup asked for", 0);

   for (step = 0; step < 6000; step++)
   {
      const u32 address = 4 * rnd(WORDS / 8);
      const u32 what    = rnd(100);
      if (what < 70)
      {
         if (!check_lookup(address))
            compile(address, rnd(20) == 0);
         check_lookup(address);
      }
      else if (what < 90)
      {
         /* a stretch of code of one of two versions, and its lines invalidated */
         const u32 line    = address & ~31u;
         const u32 lines   = 1 + rnd(4);
         const u32 version = versions[rnd(2)];
         for (i = line / 4; i < line / 4 + 8 * lines && i < WORDS; i++)
            s_ram[i] = version + i;
         for (i = 0; i < lines; i++)
            jit_blocks_invalidate_icache_line(&s_jit.blocks, line + 32 * i);
      }
      else if (what < 95)
         jit_blocks_invalidate_icache(&s_jit.blocks, address, 4 + 4 * rnd(64), true);
      else if (what < 98)
         jit_blocks_suspend_all(&s_jit.blocks, rnd(2) != 0);
      else if (rnd(8) == 0)
         jit_blocks_clear(&s_jit.blocks);

      if (step % 16 == 0)
      {
         check_exits();
         check_ranges(&freed);
      }
   }
   jit_blocks_clear(&s_jit.blocks);
   check_ranges(&freed);
   for (i = 0; i < s_num_code; i++)
   {
      if (s_code[i].destroyed == s_code[i].given_up)
         fail("a block left over", s_code[i].address);
   }
   jit_blocks_shutdown(&s_jit.blocks);
   jit_blocks_destroy(&s_jit.blocks);
   address_set_free(&s_jit.js.fifoWriteAddresses);
   address_set_free(&s_jit.js.pairedQuantizeAddresses);
   address_set_free(&s_jit.js.noSpeculativeConstantsAddresses);
}

int main(int argc, char **argv)
{
   const u32 seed = argc > 1 ? (u32)strtoul(argv[1], NULL, 0) : 1;
   run(seed, false);
   run(seed, true);
   if (s_failures)
   {
      printf("jitcache: FAIL (%d)\n", s_failures);
      return 1;
   }
   printf("jitcache: PASS (%u blocks)\n", (unsigned)s_num_code);
   return 0;
}
