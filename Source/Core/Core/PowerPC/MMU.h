// Copyright 2018 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "Common/AddressMap.h"
#include "Common/CommonTypes.h"
#include "Core/PowerPC/PowerPCC.h"

struct pointer_wrap;

namespace Core
{
class System;
}  // namespace Core
typedef struct memory_manager memory_manager_t;

typedef struct power_pc power_pc_t;

namespace PowerPC
{
struct PowerPCState;

constexpr int BAT_INDEX_SHIFT = PPC_BAT_INDEX_SHIFT;
constexpr u32 BAT_PAGE_SIZE = PPC_BAT_PAGE_SIZE;
constexpr u32 BAT_PAGE_COUNT = PPC_BAT_PAGE_COUNT;
constexpr u32 BAT_MAPPED_BIT = PPC_BAT_MAPPED_BIT;
constexpr u32 BAT_PHYSICAL_BIT = PPC_BAT_PHYSICAL_BIT;
constexpr u32 BAT_WI_BIT = PPC_BAT_WI_BIT;
constexpr u32 BAT_RESULT_MASK = PPC_BAT_RESULT_MASK;
typedef u32 BatTable[BAT_PAGE_COUNT];  // 128 KB

constexpr size_t HW_PAGE_SIZE = PPC_HW_PAGE_SIZE;
constexpr size_t HW_PAGE_MASK = HW_PAGE_SIZE - 1;
constexpr u32 HW_PAGE_INDEX_SHIFT = PPC_HW_PAGE_INDEX_SHIFT;
constexpr u32 HW_PAGE_INDEX_MASK = 0x3f;

constexpr u32 PAGE_TABLE_MIN_SIZE = 0x10000;

// Return value of MMU::TryReadInstruction().
struct TryReadInstResult
{
  bool valid;
  bool from_bat;
  u32 hex;
  u32 physical_address;
};

// Return value of MMU::JitCache_TranslateAddress().
struct TranslateResult
{
  bool valid = false;
  bool translated = false;
  bool from_bat = false;
  u32 address = 0;

  TranslateResult() = default;
  explicit TranslateResult(u32 address_) : valid(true), address(address_) {}
  TranslateResult(bool from_bat_, u32 address_)
      : valid(true), translated(true), from_bat(from_bat_), address(address_)
  {
  }
};

enum class XCheckTLBFlag
{
  NoException,
  Read,
  Write,
  Opcode,
  OpcodeNoException
};

}  // namespace PowerPC

/* A copy of the guest's page table, 16-byte aligned for the comparisons; its block is kept when
 * it empties, so a table of the same size or smaller allocates nothing. */
typedef struct mmu_page_table
{
  u8* data;
  u32 size;
  u32 capacity;
} mmu_page_table_t;

/* The CPU's view of memory: the BATs, the page table and the routines that go through them. A
 * plain struct and functions on it, as everything here is to be. */
typedef struct mmu
{
  Core::System* system;
  memory_manager_t* memory;
  power_pc_t* power_pc;
  PowerPC::PowerPCState* ppc_state;

  /* STATE_TO_SAVE */
  mmu_page_table_t page_table;
  /* END STATE_TO_SAVE */

  /* This keeps track of all valid page table mappings in page_table. The key is the logical
   * address, the value a page mapping's Hex. */
  address_map_t page_mappings;

  /* The host mappings one page table update removes, removed at its end in address order; kept
   * with their block, cleared before use, so an update allocates nothing. None is added there:
   * a page gets its host mapping when a fastmem access first faults on it
   * (mmu_map_page_for_fastmem_fault), so the pages a game only runs code from, or swaps in and
   * out untouched, cost the host nothing. */
  mmu_page_table_t temp_page_table;
  u32* removed_mappings;
  u32 num_removed_mappings;
  u32 removed_mappings_capacity;

  PowerPC::BatTable ibat_table;
  PowerPC::BatTable dbat_table;
} mmu_t;

void mmu_construct(mmu_t* mmu, Core::System* system, memory_manager_t* memory,
                   power_pc_t* power_pc);
void mmu_destroy(mmu_t* mmu);

void mmu_reset(mmu_t* mmu);
void mmu_do_state(mmu_t* mmu, struct pointer_wrap* p, bool sr_changed);

/* Routines for debugger UI, cheats, etc. to access emulated memory from the perspective of the
 * CPU. Not for use by core emulation routines. Use "host" prefix.
 *
 * Reads a value from emulated memory using the currently active MMU settings. If the read fails
 * (eg. address does not correspond to a mapped address in the current address space), a
 * PanicAlert will be shown to the user and zero (or an empty string for the string case) will
 * be returned. */
u8 mmu_host_read_u8(u32 address);
u16 mmu_host_read_u16(u32 address);
u32 mmu_host_read_u32(u32 address);
u64 mmu_host_read_u64(u32 address);
double mmu_host_read_f64(u32 address);

u32 mmu_host_read_instruction(u32 address);
std::string mmu_host_get_string(u32 address, size_t size);
std::u16string mmu_host_get_u16string(u32 address, size_t size);

/* Writes a value to emulated memory using the currently active MMU settings. If the write fails
 * (eg. address does not correspond to a mapped address in the current address space), a
 * PanicAlert will be shown to the user. */
void mmu_host_write_u8(u32 var, u32 address);
void mmu_host_write_u16(u32 var, u32 address);
void mmu_host_write_u32(u32 var, u32 address);
void mmu_host_write_u64(u64 var, u32 address);

/* Whether a read or write to the given address will resolve to a RAM access with the current
 * MMU settings. */
bool mmu_host_is_ram_address(u32 address);

/* Same as mmu_host_is_ram_address, but uses IBAT instead of DBAT. */
bool mmu_host_is_instruction_ram_address(u32 address);

/* Routines for the CPU core to access memory. */

/* Used by interpreter to read instructions, uses iCache */
u32 mmu_read_opcode(mmu_t* mmu, u32 address);
PowerPC::TryReadInstResult mmu_try_read_instruction(mmu_t* mmu, u32 address);
/* What mmu_try_read_instruction would read, with the instruction cache left as it is; false
 * where the address has no translation. in_memory, where given: the word in memory there, which
 * is what is read once the instruction cache no longer holds its line. */
bool mmu_peek_instruction(mmu_t* mmu, u32 address, u32* hex, u32* in_memory);

u8 mmu_read_u8(mmu_t* mmu, u32 address);
u16 mmu_read_u16(mmu_t* mmu, u32 address);
u32 mmu_read_u32(mmu_t* mmu, u32 address);
u64 mmu_read_u64(mmu_t* mmu, u32 address);

void mmu_write_u8(mmu_t* mmu, u32 var, u32 address);
void mmu_write_u16(mmu_t* mmu, u32 var, u32 address);
void mmu_write_u32(mmu_t* mmu, u32 var, u32 address);
void mmu_write_u64(mmu_t* mmu, u64 var, u32 address);

void mmu_write_u16_swap(mmu_t* mmu, u32 var, u32 address);
void mmu_write_u32_swap(mmu_t* mmu, u32 var, u32 address);
void mmu_write_u64_swap(mmu_t* mmu, u64 var, u32 address);

void mmu_dma_lc_to_memory(mmu_t* mmu, u32 mem_address, u32 cache_address, u32 num_blocks);
void mmu_dma_memory_to_lc(mmu_t* mmu, u32 cache_address, u32 mem_address, u32 num_blocks);

void mmu_clear_dcache_line(mmu_t* mmu, u32 address); /* Zeroes 32 bytes; 32-byte-aligned */
void mmu_store_dcache_line(mmu_t* mmu, u32 address);
void mmu_invalidate_dcache_line(mmu_t* mmu, u32 address);
void mmu_flush_dcache_line(mmu_t* mmu, u32 address);

/* TLB functions */
void mmu_sdr_updated(mmu_t* mmu);
void mmu_sr_updated(mmu_t* mmu);
void mmu_invalidate_tlb_entry(mmu_t* mmu, u32 address);
void mmu_page_table_updated(mmu_t* mmu);
void mmu_page_table_updated_from_jit(mmu_t* mmu);
bool mmu_map_page_for_fastmem_fault(mmu_t* mmu, u32 address, bool* missing);
/* flush: the blocks compiled with the mapping before go; without, the caller knows the BAT
 * registers are what they were */
void mmu_dbat_updated(mmu_t* mmu, bool flush);
void mmu_ibat_updated(mmu_t* mmu, bool flush);

/* Result changes based on the BAT registers and MSR.DR. Returns whether it's safe to optimize a
 * read or write to this address to an unguarded memory access. Does not consider page
 * tables. */
bool mmu_is_optimizable_ram_address(const mmu_t* mmu, u32 address, u32 access_size);
u32 mmu_is_optimizable_mmio_access(const mmu_t* mmu, u32 address, u32 access_size);
bool mmu_is_optimizable_gather_pipe_write(const mmu_t* mmu, u32 address);

PowerPC::TranslateResult mmu_jit_cache_translate_address(mmu_t* mmu, u32 address);

/* Called by the JITs' code: the reads give back the value zero-extended */
void mmu_clear_dcache_line_from_jit(mmu_t* mmu, u32 address);
u32 mmu_read_u8_from_jit(mmu_t* mmu, u32 address);
u32 mmu_read_u16_from_jit(mmu_t* mmu, u32 address);
u32 mmu_read_u32_from_jit(mmu_t* mmu, u32 address);
u64 mmu_read_u64_from_jit(mmu_t* mmu, u32 address);
void mmu_write_u8_from_jit(mmu_t* mmu, u32 var, u32 address);
void mmu_write_u16_from_jit(mmu_t* mmu, u32 var, u32 address);
void mmu_write_u32_from_jit(mmu_t* mmu, u32 var, u32 address);
void mmu_write_u64_from_jit(mmu_t* mmu, u64 var, u32 address);
void mmu_write_u16_swap_from_jit(mmu_t* mmu, u32 var, u32 address);
void mmu_write_u32_swap_from_jit(mmu_t* mmu, u32 var, u32 address);
void mmu_write_u64_swap_from_jit(mmu_t* mmu, u64 var, u32 address);
