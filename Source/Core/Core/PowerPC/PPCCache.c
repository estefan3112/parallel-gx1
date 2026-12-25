/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/PPCCache.h"

#include <string.h>

#include <retro_inline.h>

#include "Common/Config/Config.h"
#include "Common/MemoryUtil.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/Config/MainSettings.h"
#include "Core/HW/Memmap.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/PowerPC.h"

/* Of an address, which memory it is in: that behind the fake VMEM, MEM2, or else MEM1 */
#define EXRAM_BIT 0x10000000u
#define VMEM_BIT 0x20000000u

#define SET_OF(addr) ((addr) >> 5 & (PPC_CACHE_SETS - 1))
#define NO_WAY 0xffu

/* The PLRU bits a way's use sets, and to what */
static const u8 s_plru_mask[8]  = { 11, 11, 19, 19, 37, 37, 69, 69 };
static const u8 s_plru_value[8] = { 11, 3, 17, 1, 36, 4, 64, 0 };

/* The first way not valid, for each valid mask but the full one */
static const u8 s_way_from_valid[255] = {
   0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 4, 0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 5,
   0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 4, 0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 6,
   0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 4, 0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 5,
   0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 4, 0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 7,
   0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 4, 0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 5,
   0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 4, 0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 6,
   0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 4, 0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 5,
   0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 4, 0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0
};

/* The way the tree of PLRU bits points at, for each PLRU state */
static const u8 s_way_from_plru[128] = {
   0, 4, 2, 4, 0, 6, 2, 6, 1, 4, 2, 4, 1, 6, 2, 6, 0, 4, 3, 4, 0, 6, 3, 6, 1, 4, 3, 4, 1, 6, 3, 6,
   0, 5, 2, 5, 0, 6, 2, 6, 1, 5, 2, 5, 1, 6, 2, 6, 0, 5, 3, 5, 0, 6, 3, 6, 1, 5, 3, 5, 1, 6, 3, 6,
   0, 4, 2, 4, 0, 7, 2, 7, 1, 4, 2, 4, 1, 7, 2, 7, 0, 4, 3, 4, 0, 7, 3, 7, 1, 4, 3, 4, 1, 7, 3, 7,
   0, 5, 2, 5, 0, 7, 2, 7, 1, 5, 2, 5, 1, 7, 2, 7, 0, 5, 3, 5, 0, 7, 3, 7, 1, 5, 3, 5, 1, 7, 3, 7
};

/* Where the way of an address's block is kept, plus one, or 0 when it is not in the cache */
static INLINE u8 *lookup_entry(const ppc_cache_t *cache, const memory_manager_t *memory, u32 addr)
{
   if (addr & VMEM_BIT)
      return &cache->lookup_table_vmem[(addr & memory->fakevmem_mask) >> 5];
   if (addr & EXRAM_BIT)
      return &cache->lookup_table_ex[(addr & memory->exram_mask) >> 5];
   return &cache->lookup_table[(addr & memory->ram_mask) >> 5];
}

/* The valid ways are in the tables, or not. No others are, so the tables (megabytes) are not
 * swept. */
static void set_lookups(const ppc_cache_t *cache, const memory_manager_t *memory, bool present)
{
   u32 set, way;
   for (set = 0; set < PPC_CACHE_SETS; set++)
   {
      if (!cache->valid[set])
         continue;
      for (way = 0; way < PPC_CACHE_WAYS; way++)
      {
         if (cache->valid[set] & (1u << way))
            *lookup_entry(cache, memory, cache->addrs[set][way]) = (u8)(present ? way + 1 : 0);
      }
   }
}

/* A modified block goes to memory */
static void write_back(const ppc_cache_t *cache, memory_manager_t *memory, u32 set, u32 way)
{
   if (cache->valid[set] & cache->modified[set] & (1u << way))
      mem_copy_to_emu(memory, cache->addrs[set][way], cache->data[set][way], 32);
}

/* A valid block is one no longer */
static void drop(ppc_cache_t *cache, const memory_manager_t *memory, u32 set, u32 way)
{
   if (!(cache->valid[set] & (1u << way)))
      return;
   *lookup_entry(cache, memory, cache->addrs[set][way]) = 0;
   cache->valid[set]    &= (u8)~(1u << way);
   cache->modified[set] &= (u8)~(1u << way);
}

/* The block of addr goes into the way that is to be used next */
static u32 load(ppc_cache_t *cache, memory_manager_t *memory, u32 addr)
{
   const u32 set = SET_OF(addr);
   u32 way;

   addr &= ~31u;
   if (cache->valid[set] != 0xff)
      way = s_way_from_valid[cache->valid[set]];
   else
   {
      way = s_way_from_plru[cache->plru[set]];
      write_back(cache, memory, set, way);
      drop(cache, memory, set, way);
   }

   mem_copy_from_emu(memory, cache->data[set][way], addr, 32);
   *lookup_entry(cache, memory, addr) = (u8)(way + 1);
   cache->addrs[set][way]             = addr;
   cache->valid[set]                 |= (u8)(1u << way);
   cache->modified[set]              &= (u8)~(1u << way);
   return way;
}

/* The way addr's block is in, which is used now, or NO_WAY: with locked, none is loaded */
static INLINE u32 use_way(ppc_cache_t *cache, memory_manager_t *memory, u32 addr, bool locked)
{
   const u32 set = SET_OF(addr);
   u32 way       = *lookup_entry(cache, memory, addr);
   if (way)
      way--;
   else if (locked)
      return NO_WAY;
   else
      way = load(cache, memory, addr);
   cache->plru[set] = (u8)((cache->plru[set] & ~s_plru_mask[way]) | s_plru_value[way]);
   return way;
}

void ppc_cache_construct(ppc_cache_t *cache)
{
   memset(cache, 0, sizeof(*cache));
}

void ppc_cache_destroy(ppc_cache_t *cache)
{
   if (cache->lookup_table)
      common_free_memory_pages(cache->lookup_table, cache->lookup_size);
   cache->lookup_table      = NULL;
   cache->lookup_table_ex   = NULL;
   cache->lookup_table_vmem = NULL;
   cache->lookup_size       = 0;
}

void ppc_cache_reset(ppc_cache_t *cache, memory_manager_t *memory)
{
   if (cache->lookup_table)
      set_lookups(cache, memory, false);
   memset(cache->valid, 0, sizeof(cache->valid));
   memset(cache->plru, 0, sizeof(cache->plru));
   memset(cache->modified, 0, sizeof(cache->modified));
}

void ppc_cache_init(ppc_cache_t *cache, memory_manager_t *memory)
{
   const size_t ram  = memory->ram_size >> 5;
   const size_t ex   = memory->exram_size >> 5;
   const size_t size = ram + ex + (memory->fakevmem_size >> 5);

   /* the tables' set entries go before what they map is forgotten */
   if (cache->lookup_table && size == cache->lookup_size)
      set_lookups(cache, memory, false);
   else
   {
      if (cache->lookup_table)
         common_free_memory_pages(cache->lookup_table, cache->lookup_size);
      cache->lookup_table = (u8*)common_allocate_memory_pages(size);
      cache->lookup_size  = cache->lookup_table ? size : 0;
   }
   cache->lookup_table_ex   = cache->lookup_table ? cache->lookup_table + ram : NULL;
   cache->lookup_table_vmem = cache->lookup_table ? cache->lookup_table + ram + ex : NULL;
   memset(cache->data, 0, sizeof(cache->data));
   memset(cache->addrs, 0, sizeof(cache->addrs));
   memset(cache->valid, 0, sizeof(cache->valid));
   memset(cache->plru, 0, sizeof(cache->plru));
   memset(cache->modified, 0, sizeof(cache->modified));
}

void ppc_cache_store(ppc_cache_t *cache, memory_manager_t *memory, u32 addr)
{
   const u32 set = SET_OF(addr);
   const u32 way = use_way(cache, memory, addr, true);
   if (way == NO_WAY)
      return;
   write_back(cache, memory, set, way);
   cache->modified[set] &= (u8)~(1u << way);
}

void ppc_cache_invalidate(ppc_cache_t *cache, memory_manager_t *memory, u32 addr)
{
   const u32 way = use_way(cache, memory, addr, true);
   if (way != NO_WAY)
      drop(cache, memory, SET_OF(addr), way);
}

void ppc_cache_flush(ppc_cache_t *cache, memory_manager_t *memory, u32 addr)
{
   const u32 way = use_way(cache, memory, addr, true);
   if (way == NO_WAY)
      return;
   write_back(cache, memory, SET_OF(addr), way);
   drop(cache, memory, SET_OF(addr), way);
}

void ppc_cache_flush_all(ppc_cache_t *cache, memory_manager_t *memory)
{
   u32 set, way;
   for (set = 0; set < PPC_CACHE_SETS; set++)
   {
      for (way = 0; way < PPC_CACHE_WAYS; way++)
         write_back(cache, memory, set, way);
   }
   ppc_cache_reset(cache, memory);
}

void ppc_cache_read(ppc_cache_t *cache, memory_manager_t *memory, u32 addr, void *buffer, u32 len,
      bool locked)
{
   u8 *to = (u8*)buffer;
   while (len > 0)
   {
      const u32 way    = use_way(cache, memory, addr, locked);
      const u32 offset = addr & 31;
      const u32 size   = len < 32 - offset ? len : 32 - offset;

      if (way != NO_WAY)
         memcpy(to, (const u8*)cache->data[SET_OF(addr)][way] + offset, size);
      else
         mem_copy_from_emu(memory, to, addr, size);
      addr += size;
      len  -= size;
      to   += size;
   }
}

void ppc_cache_write(ppc_cache_t *cache, memory_manager_t *memory, u32 addr, const void *buffer,
      u32 len, bool locked)
{
   const u8 *from = (const u8*)buffer;
   while (len > 0)
   {
      const u32 set    = SET_OF(addr);
      const u32 way    = use_way(cache, memory, addr, locked);
      const u32 offset = addr & 31;
      const u32 size   = len < 32 - offset ? len : 32 - offset;

      if (way != NO_WAY)
      {
         memcpy((u8*)cache->data[set][way] + offset, from, size);
         cache->modified[set] |= (u8)(1u << way);
      }
      else
         mem_copy_to_emu(memory, addr, from, size);
      addr += size;
      len  -= size;
      from += size;
   }
}

void ppc_cache_do_state(ppc_cache_t *cache, memory_manager_t *memory, pointer_wrap_t *p)
{
   if (pointer_wrap_is_read(p))
      set_lookups(cache, memory, false);

   pointer_wrap_do(p, cache->data, sizeof(cache->data));
   pointer_wrap_do(p, cache->plru, sizeof(cache->plru));
   pointer_wrap_do(p, cache->valid, sizeof(cache->valid));
   pointer_wrap_do(p, cache->addrs, sizeof(cache->addrs));
   pointer_wrap_do(p, cache->modified, sizeof(cache->modified));

   if (pointer_wrap_is_read(p))
      set_lookups(cache, memory, true);
}

/* ---- The instruction cache */

static void refresh_config(void *icache)
{
   ((ppc_icache_t*)icache)->disable_icache = config_get_bool(&MAIN_DISABLE_ICACHE);
}

void ppc_icache_construct(ppc_icache_t *icache)
{
   ppc_cache_construct(&icache->cache);
   icache->config_callback_id  = COMMON_CONFIG_NO_CALLBACK;
   icache->has_config_callback = false;
   icache->disable_icache      = false;
}

void ppc_icache_destroy(ppc_icache_t *icache)
{
   if (icache->has_config_callback)
      common_config_remove_callback(icache->config_callback_id);
   icache->has_config_callback = false;
   ppc_cache_destroy(&icache->cache);
}

void ppc_icache_init(ppc_icache_t *icache, memory_manager_t *memory)
{
   if (!icache->has_config_callback)
   {
      icache->config_callback_id  = common_config_add_callback(refresh_config, icache);
      icache->has_config_callback = true;
   }
   refresh_config(icache);
   ppc_cache_init(&icache->cache, memory);
}

static INLINE u32 read_word(const ppc_cache_t *cache, u32 addr, u32 way)
{
   return common_swap32(cache->data[SET_OF(addr)][way][addr >> 2 & 7]);
}

u32 ppc_icache_read_instruction(ppc_icache_t *icache, memory_manager_t *memory,
      const ppc_state_t *ppc_state, u32 addr)
{
   if (HID0(*ppc_state).ICE && !icache->disable_icache)
   {
      const u32 way = use_way(&icache->cache, memory, addr, HID0(*ppc_state).ILOCK);
      if (way != NO_WAY)
         return read_word(&icache->cache, addr, way);
   }
   return mem_read_u32(memory, addr);
}

u32 ppc_icache_peek_instruction(const ppc_icache_t *icache, memory_manager_t *memory,
      const ppc_state_t *ppc_state, u32 addr)
{
   if (HID0(*ppc_state).ICE && !icache->disable_icache)
   {
      const u32 way = *lookup_entry(&icache->cache, memory, addr);
      if (way)
         return read_word(&icache->cache, addr, way - 1);
   }
   /* a line not in the cache is read from memory, into the cache or past a locked one */
   return mem_read_u32(memory, addr);
}

void ppc_icache_invalidate(ppc_icache_t *icache, memory_manager_t *memory,
      jit_interface_t *jit_interface, u32 addr)
{
   /* Per the 750cl manual, section 3.4.1.5 Instruction Cache Enabling/Disabling (page 137)
    * and section 3.4.2.6 Instruction Cache Block Invalidate (icbi) (page 140), the icbi
    * instruction always invalidates, even if the instruction cache is disabled or locked,
    * and it also invalidates all ways of the corresponding cache set, not just the way
    * corresponding to the given address.
    * (However, the icbi instruction's info on page 432 does not include this information) */
   const u32 set = SET_OF(addr);
   u32 way;
   for (way = 0; way < PPC_CACHE_WAYS; way++)
      drop(&icache->cache, memory, set, way);
   icache->cache.modified[set] = 0;

   /* Also tell the JIT that the corresponding address has been invalidated */
   jiti_invalidate_icache_line(jit_interface, addr);
}

void ppc_icache_reset(ppc_icache_t *icache, memory_manager_t *memory,
      jit_interface_t *jit_interface)
{
   ppc_cache_reset(&icache->cache, memory);
   jiti_suspend_all(jit_interface);
}
