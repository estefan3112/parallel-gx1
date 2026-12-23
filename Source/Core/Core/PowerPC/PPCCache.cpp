// Copyright 2009 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/PPCCache.h"

#include <cstring>

#include "Common/MemoryUtil.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/Config/MainSettings.h"
#include "Core/HW/Memmap.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"

using namespace PowerPC;

namespace
{
constexpr u32 s_plru_mask[8] = {
    11, 11, 19, 19, 37, 37, 69, 69,
};
constexpr u32 s_plru_value[8] = {
    11, 3, 17, 1, 36, 4, 64, 0,
};

// The first way not valid, for each valid mask but the full one
constexpr u8 s_way_from_valid[255] = {
    0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 4, 0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 5,
    0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 4, 0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 6,
    0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 4, 0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 5,
    0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 4, 0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 7,
    0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 4, 0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 5,
    0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 4, 0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 6,
    0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 4, 0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 5,
    0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0, 4, 0, 1, 0, 2, 0, 1, 0, 3, 0, 1, 0, 2, 0, 1, 0,
};

// The way the tree of PLRU bits points at, for each PLRU state
constexpr u8 s_way_from_plru[128] = {
    0, 4, 2, 4, 0, 6, 2, 6, 1, 4, 2, 4, 1, 6, 2, 6, 0, 4, 3, 4, 0, 6, 3, 6, 1, 4, 3, 4, 1, 6, 3, 6,
    0, 5, 2, 5, 0, 6, 2, 6, 1, 5, 2, 5, 1, 6, 2, 6, 0, 5, 3, 5, 0, 6, 3, 6, 1, 5, 3, 5, 1, 6, 3, 6,
    0, 4, 2, 4, 0, 7, 2, 7, 1, 4, 2, 4, 1, 7, 2, 7, 0, 4, 3, 4, 0, 7, 3, 7, 1, 4, 3, 4, 1, 7, 3, 7,
    0, 5, 2, 5, 0, 7, 2, 7, 1, 5, 2, 5, 1, 7, 2, 7, 0, 5, 3, 5, 0, 7, 3, 7, 1, 5, 3, 5, 1, 7, 3, 7,
};
}  // Anonymous namespace

static u32 ppc_cache_get_way(ppc_cache_t* cache, memory_manager_t& memory, u32 addr, bool locked);
static void ppc_icache_refresh_config(ppc_icache_t* icache);

void ppc_cache_construct(ppc_cache_t* cache)
{
  memset(cache, 0, sizeof(*cache));
}

void ppc_cache_destroy(ppc_cache_t* cache)
{
  if (cache->lookup_table)
    common_free_memory_pages(cache->lookup_table, cache->lookup_size);
  cache->lookup_table = nullptr;
  cache->lookup_table_ex = nullptr;
  cache->lookup_table_vmem = nullptr;
  cache->lookup_size = 0;
}

void ppc_icache_construct(ppc_icache_t* icache)
{
  ppc_cache_construct(&icache->cache);
  icache->config_callback_id = COMMON_CONFIG_NO_CALLBACK;
  icache->has_config_callback = false;
  icache->disable_icache = false;
}

void ppc_icache_destroy(ppc_icache_t* icache)
{
  if (icache->has_config_callback)
    common_config_remove_callback(icache->config_callback_id);
  icache->has_config_callback = false;
  ppc_cache_destroy(&icache->cache);
}

/* The entries of the valid ways, the only ones set: the tables (megabytes) are not swept. */
static void ppc_cache_clear_lookups(ppc_cache_t* cache, memory_manager_t& memory)
{
  for (u32 set = 0; set < CACHE_SETS; set++)
  {
    for (u32 way = 0; way < CACHE_WAYS; way++)
    {
      if ((cache->valid[set] & (1 << way)) == 0)
        continue;
      if (cache->addrs[set][way] & CACHE_VMEM_BIT)
        cache->lookup_table_vmem[(cache->addrs[set][way] & memory.fakevmem_mask) >> 5] = 0;
      else if (cache->addrs[set][way] & CACHE_EXRAM_BIT)
        cache->lookup_table_ex[(cache->addrs[set][way] & memory.exram_mask) >> 5] = 0;
      else
        cache->lookup_table[(cache->addrs[set][way] & memory.ram_mask) >> 5] = 0;
    }
  }
}

void ppc_cache_reset(ppc_cache_t* cache)
{
  if (cache->lookup_table)
    ppc_cache_clear_lookups(cache, Core::System::GetInstance().GetMemory());
  memset(cache->valid, 0, sizeof(cache->valid));
  memset(cache->plru, 0, sizeof(cache->plru));
  memset(cache->modified, 0, sizeof(cache->modified));
}

void ppc_icache_reset(ppc_icache_t* icache, jit_interface_t* jit_interface)
{
  ppc_cache_reset(&icache->cache);
  jiti_suspend_all(jit_interface);
}

void ppc_cache_init(ppc_cache_t* cache, memory_manager_t& memory)
{
  const size_t ram = memory.ram_size >> 5;
  const size_t ex = memory.exram_size >> 5;
  const size_t size = ram + ex + (memory.fakevmem_size >> 5);

  /* the tables' set entries go before what they map is forgotten */
  if (cache->lookup_table && size == cache->lookup_size)
  {
    ppc_cache_clear_lookups(cache, memory);
  }
  else
  {
    if (cache->lookup_table)
      common_free_memory_pages(cache->lookup_table, cache->lookup_size);
    cache->lookup_table = static_cast<u8*>(common_allocate_memory_pages(size));
    cache->lookup_size = cache->lookup_table ? size : 0;
  }
  cache->lookup_table_ex = cache->lookup_table ? cache->lookup_table + ram : nullptr;
  cache->lookup_table_vmem = cache->lookup_table ? cache->lookup_table + ram + ex : nullptr;
  memset(cache->data, 0, sizeof(cache->data));
  memset(cache->addrs, 0, sizeof(cache->addrs));
  memset(cache->valid, 0, sizeof(cache->valid));
  memset(cache->plru, 0, sizeof(cache->plru));
  memset(cache->modified, 0, sizeof(cache->modified));
}

void ppc_icache_init(ppc_icache_t* icache, memory_manager_t& memory)
{
  if (!icache->has_config_callback)
  {
    icache->config_callback_id = common_config_add_callback(
        [](void* user) { ppc_icache_refresh_config(static_cast<ppc_icache_t*>(user)); }, icache);
    icache->has_config_callback = true;
  }
  ppc_icache_refresh_config(icache);

  ppc_cache_init(&icache->cache, memory);
}

void ppc_cache_store(ppc_cache_t* cache, memory_manager_t& memory, u32 addr)
{
  const u32 set = (addr >> 5) & 0x7f;
  const u32 way = ppc_cache_get_way(cache, memory, addr, true);

  if (way == 0xff)
    return;

  if (cache->valid[set] & (1U << way) && cache->modified[set] & (1U << way))
    mem_copy_to_emu(&memory, (addr & ~0x1f), cache->data[set][way], 32);
  cache->modified[set] &= ~(1U << way);
}

void ppc_cache_flush_all(ppc_cache_t* cache, memory_manager_t& memory)
{
  for (size_t set = 0; set < CACHE_SETS; set++)
  {
    for (size_t way = 0; way < CACHE_WAYS; way++)
    {
      if (cache->valid[set] & (1U << way) && cache->modified[set] & (1U << way))
        mem_copy_to_emu(&memory, cache->addrs[set][way], cache->data[set][way], 32);
    }
  }

  ppc_cache_reset(cache);
}

void ppc_cache_invalidate(ppc_cache_t* cache, memory_manager_t& memory, u32 addr)
{
  const u32 set = (addr >> 5) & 0x7f;
  const u32 way = ppc_cache_get_way(cache, memory, addr, true);

  if (way == 0xff)
    return;

  if (cache->valid[set] & (1U << way))
  {
    if (cache->addrs[set][way] & CACHE_VMEM_BIT)
      cache->lookup_table_vmem[(cache->addrs[set][way] & memory.fakevmem_mask) >> 5] = 0;
    else if (cache->addrs[set][way] & CACHE_EXRAM_BIT)
      cache->lookup_table_ex[(cache->addrs[set][way] & memory.exram_mask) >> 5] = 0;
    else
      cache->lookup_table[(cache->addrs[set][way] & memory.ram_mask) >> 5] = 0;

    cache->valid[set] &= ~(1U << way);
    cache->modified[set] &= ~(1U << way);
  }
}

void ppc_cache_flush(ppc_cache_t* cache, memory_manager_t& memory, u32 addr)
{
  const u32 set = (addr >> 5) & 0x7f;
  const u32 way = ppc_cache_get_way(cache, memory, addr, true);

  if (way == 0xff)
    return;

  if (cache->valid[set] & (1U << way))
  {
    if (cache->modified[set] & (1U << way))
      mem_copy_to_emu(&memory, (addr & ~0x1f), cache->data[set][way], 32);

    if (cache->addrs[set][way] & CACHE_VMEM_BIT)
      cache->lookup_table_vmem[(cache->addrs[set][way] & memory.fakevmem_mask) >> 5] = 0;
    else if (cache->addrs[set][way] & CACHE_EXRAM_BIT)
      cache->lookup_table_ex[(cache->addrs[set][way] & memory.exram_mask) >> 5] = 0;
    else
      cache->lookup_table[(cache->addrs[set][way] & memory.ram_mask) >> 5] = 0;

    cache->valid[set] &= ~(1U << way);
    cache->modified[set] &= ~(1U << way);
  }
}

static u32 ppc_cache_get_way(ppc_cache_t* cache, memory_manager_t& memory, u32 addr, bool locked)
{
  addr &= ~31;
  u32 set = (addr >> 5) & 0x7f;
  u32 way;

  /* way + 1, 0 for none */
  if (addr & CACHE_VMEM_BIT)
  {
    way = cache->lookup_table_vmem[(addr & memory.fakevmem_mask) >> 5];
  }
  else if (addr & CACHE_EXRAM_BIT)
  {
    way = cache->lookup_table_ex[(addr & memory.exram_mask) >> 5];
  }
  else
  {
    way = cache->lookup_table[(addr & memory.ram_mask) >> 5];
  }
  way = way ? way - 1 : 0xff;

  // load to the cache
  if (!locked && way == 0xff)
  {
    // select a way
    if (cache->valid[set] != 0xff)
      way = s_way_from_valid[cache->valid[set]];
    else
      way = s_way_from_plru[cache->plru[set]];

    if (cache->valid[set] & (1 << way))
    {
      // store the cache back to main memory
      if (cache->modified[set] & (1 << way))
        mem_copy_to_emu(&memory, cache->addrs[set][way], cache->data[set][way], 32);

      if (cache->addrs[set][way] & CACHE_VMEM_BIT)
        cache->lookup_table_vmem[(cache->addrs[set][way] & memory.fakevmem_mask) >> 5] = 0;
      else if (cache->addrs[set][way] & CACHE_EXRAM_BIT)
        cache->lookup_table_ex[(cache->addrs[set][way] & memory.exram_mask) >> 5] = 0;
      else
        cache->lookup_table[(cache->addrs[set][way] & memory.ram_mask) >> 5] = 0;
    }

    // load
    mem_copy_from_emu(&memory, cache->data[set][way], (addr & ~0x1f), 32);

    if (addr & CACHE_VMEM_BIT)
      cache->lookup_table_vmem[(addr & memory.fakevmem_mask) >> 5] = way + 1;
    else if (addr & CACHE_EXRAM_BIT)
      cache->lookup_table_ex[(addr & memory.exram_mask) >> 5] = way + 1;
    else
      cache->lookup_table[(addr & memory.ram_mask) >> 5] = way + 1;

    cache->addrs[set][way] = addr;
    cache->valid[set] |= (1 << way);
    cache->modified[set] &= ~(1 << way);
  }

  // update cache->plru
  if (way != 0xff)
    cache->plru[set] = (cache->plru[set] & ~s_plru_mask[way]) | s_plru_value[way];

  return way;
}

void ppc_cache_read(ppc_cache_t* cache, memory_manager_t& memory, u32 addr, void* buffer, u32 len,
                    bool locked)
{
  auto* value = static_cast<u8*>(buffer);

  while (len > 0)
  {
    const u32 set = (addr >> 5) & 0x7f;
    const u32 way = ppc_cache_get_way(cache, memory, addr, locked);

    u32 offset_in_block = addr - (addr & ~31);
    u32 len_in_block = len < ((addr + 32) & ~31) - addr ? len : ((addr + 32) & ~31) - addr;

    if (way != 0xff)
    {
      memcpy(value, reinterpret_cast<u8*>(cache->data[set][way]) + offset_in_block, len_in_block);
    }
    else
    {
      mem_copy_from_emu(&memory, value, addr, len_in_block);
    }

    addr += len_in_block;
    len -= len_in_block;
    value += len_in_block;
  }
}

void ppc_cache_write(ppc_cache_t* cache, memory_manager_t& memory, u32 addr, const void* buffer,
                     u32 len, bool locked)
{
  auto* value = static_cast<const u8*>(buffer);

  while (len > 0)
  {
    const u32 set = (addr >> 5) & 0x7f;
    const u32 way = ppc_cache_get_way(cache, memory, addr, locked);

    u32 offset_in_block = addr - (addr & ~31);
    u32 len_in_block = len < ((addr + 32) & ~31) - addr ? len : ((addr + 32) & ~31) - addr;

    if (way != 0xff)
    {
      memcpy(reinterpret_cast<u8*>(cache->data[set][way]) + offset_in_block, value, len_in_block);
      cache->modified[set] |= (1 << way);
    }
    else
    {
      mem_copy_to_emu(&memory, addr, value, len_in_block);
    }

    addr += len_in_block;
    len -= len_in_block;
    value += len_in_block;
  }
}

void ppc_cache_do_state(ppc_cache_t* cache, memory_manager_t& memory, pointer_wrap_t* p)
{
  // the entries of the cached blocks go, rather than sweeping the tables
  if (pointer_wrap_is_read(p))
    ppc_cache_clear_lookups(cache, memory);

  pointer_wrap_do(p, cache->data, sizeof(cache->data));
  pointer_wrap_do(p, cache->plru, sizeof(cache->plru));
  pointer_wrap_do(p, cache->valid, sizeof(cache->valid));
  pointer_wrap_do(p, cache->addrs, sizeof(cache->addrs));
  pointer_wrap_do(p, cache->modified, sizeof(cache->modified));

  if (pointer_wrap_is_read(p))
  {
    // Recompute lookup tables
    for (u32 set = 0; set < CACHE_SETS; set++)
    {
      for (u32 way = 0; way < CACHE_WAYS; way++)
      {
        if ((cache->valid[set] & (1 << way)) != 0)
        {
          if (cache->addrs[set][way] & CACHE_VMEM_BIT)
            cache->lookup_table_vmem[(cache->addrs[set][way] & memory.fakevmem_mask) >> 5] =
                way + 1;
          else if (cache->addrs[set][way] & CACHE_EXRAM_BIT)
            cache->lookup_table_ex[(cache->addrs[set][way] & memory.exram_mask) >> 5] = way + 1;
          else
            cache->lookup_table[(cache->addrs[set][way] & memory.ram_mask) >> 5] = way + 1;
        }
      }
    }
  }
}

u32 ppc_icache_read_instruction(ppc_icache_t* icache, memory_manager_t& memory,
                                PowerPC::PowerPCState& ppc_state, u32 addr)
{
  if (!HID0(ppc_state).ICE || icache->disable_icache)  // instruction cache is disabled
    return mem_read_u32(&memory, addr);

  u32 value;
  ppc_cache_read(&icache->cache, memory, addr, &value, sizeof(value), HID0(ppc_state).ILOCK);
  return common_swap32(value);
}

u32 ppc_icache_peek_instruction(const ppc_icache_t* icache, memory_manager_t& memory,
                                const PowerPC::PowerPCState& ppc_state, u32 addr)
{
  const u32 line = addr & ~31u;
  const u32 set = (line >> 5) & 0x7f;
  u32 way, value;

  if (!HID0(ppc_state).ICE || icache->disable_icache)
    return mem_read_u32(&memory, addr);

  /* way + 1, 0 for none */
  if (line & CACHE_VMEM_BIT)
    way = icache->cache.lookup_table_vmem[(line & memory.fakevmem_mask) >> 5];
  else if (line & CACHE_EXRAM_BIT)
    way = icache->cache.lookup_table_ex[(line & memory.exram_mask) >> 5];
  else
    way = icache->cache.lookup_table[(line & memory.ram_mask) >> 5];
  /* a line not in the cache is read from memory, into the cache or past a locked one */
  if (!way)
    return mem_read_u32(&memory, addr);
  memcpy(&value, reinterpret_cast<const u8*>(icache->cache.data[set][way - 1]) + (addr - line),
         sizeof(value));
  return common_swap32(value);
}

void ppc_icache_invalidate(ppc_icache_t* icache, memory_manager_t& memory,
                           jit_interface_t* jit_interface, u32 addr)
{
  // Per the 750cl manual, section 3.4.1.5 Instruction Cache Enabling/Disabling (page 137)
  // and section 3.4.2.6 Instruction Cache Block Invalidate (icbi) (page 140), the icbi
  // instruction always invalidates, even if the instruction cache is disabled or locked,
  // and it also invalidates all ways of the corresponding cache set, not just the way corresponding
  // to the given address.
  // (However, the icbi instruction's info on page 432 does not include this information)
  const u32 set = (addr >> 5) & 0x7f;
  for (size_t way = 0; way < 8; way++)
  {
    if (icache->cache.valid[set] & (1U << way))
    {
      if (icache->cache.addrs[set][way] & CACHE_VMEM_BIT)
        icache->cache
            .lookup_table_vmem[(icache->cache.addrs[set][way] & memory.fakevmem_mask) >> 5] = 0;
      else if (icache->cache.addrs[set][way] & CACHE_EXRAM_BIT)
        icache->cache.lookup_table_ex[(icache->cache.addrs[set][way] & memory.exram_mask) >> 5] = 0;
      else
        icache->cache.lookup_table[(icache->cache.addrs[set][way] & memory.ram_mask) >> 5] = 0;
    }
  }
  icache->cache.valid[set] = 0;
  icache->cache.modified[set] = 0;

  // Also tell the JIT that the corresponding address has been invalidated
  jiti_invalidate_icache_line(jit_interface, addr);
}

static void ppc_icache_refresh_config(ppc_icache_t* icache)
{
  icache->disable_icache = config_get_bool(&Config::MAIN_DISABLE_ICACHE);
}
