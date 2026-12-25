// Copyright 2003 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Some of the code in this file was originally based on PearPC, though it has been modified since.
// We have been given permission by the author to re-license the code under GPLv2+.
/*
 * PearPC
 * ppc_mmu.cc
 *
 * Copyright (C) 2003, 2004 Sebastian Biallas (sb@biallas.net)
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 */

#include "Core/PowerPC/MMU.h"

#include <algorithm>
#include <bit>
#include <cinttypes>
#include <concepts>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <memory>
#include <string>
#include <utility>

#ifdef _M_X86_64
#include <emmintrin.h>
#endif

#include "Common/Align.h"
#include "Common/Assert.h"
#include "Common/BitUtils.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/MemoryUtil.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"

#include "Core/Core.h"
#include "Core/HW/CPU.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"

#include "VideoCommon/EFBInterface.h"

using namespace PowerPC;

static constexpr u32 PAGE_MAPPING_CHANGES_START = 16384;

namespace
{
enum class TranslateAddressResultEnum : u8
{
  BAT_TRANSLATED,
  PAGE_TABLE_TRANSLATED,
  DIRECT_STORE_SEGMENT,
  PAGE_FAULT,
};

struct TranslateAddressResult
{
  u32 address;
  TranslateAddressResultEnum result;
  bool wi;  // Set to true if the view of memory is either write-through or cache-inhibited

  TranslateAddressResult(TranslateAddressResultEnum result_, u32 address_, bool wi_ = false)
      : address(address_), result(result_), wi(wi_)
  {
  }
  bool Success() const { return result <= TranslateAddressResultEnum::PAGE_TABLE_TRANSLATED; }
};

union EffectiveAddress
{
  struct
  {
    u32 offset : 12;
    u32 page_index : 16;
    u32 SR : 4;
  };
  struct
  {
    u32 : 22;
    u32 API : 6;
  };

  u32 Hex = 0;

  EffectiveAddress() = default;
  explicit EffectiveAddress(u32 address) : Hex{address} {}
};

union PageMapping
{
  struct
  {
    // A small priority number wins over a larger priority number.
    u32 priority : 11;
    // Whether we're allowed to create a host mapping for this mapping.
    u32 host_mapping : 1;
    // The physical address of the page.
    u32 RPN : 20;
  };

  u32 Hex = 0;

  PageMapping() = default;
  PageMapping(u32 RPN_, bool host_mapping_, u32 priority_)
  {
    RPN = RPN_;
    host_mapping = host_mapping_;
    priority = priority_;
  }
};
}  // namespace

static void mmu_resize_page_table(mmu_page_table_t* table, u32 size);
static void mmu_do_page_table(pointer_wrap_t* p, mmu_page_table_t* table);
template <XCheckTLBFlag flag, std::unsigned_integral T, bool never_translate = false>
static T mmu_read_from_hardware(mmu_t* mmu, u32 em_address);
template <XCheckTLBFlag flag, bool never_translate = false>
static void mmu_write_to_hardware(mmu_t* mmu, u32 em_address, const u32 data, const u32 size);
static bool mmu_is_physical_ram_address(const mmu_t* mmu, const u32 address);
template <XCheckTLBFlag flag>
static bool mmu_is_effective_ram_address(mmu_t* mmu, const u32 address);
static void mmu_generate_dsi_exception(mmu_t* mmu, u32 effective_address, bool write);
static void mmu_generate_isi_exception(mmu_t* mmu, u32 effective_address);
static void mmu_clear_page_table(mmu_t* mmu);
static void mmu_reload_page_table(mmu_t* mmu);
static void mmu_page_table_updated_from(mmu_t* mmu, const u8* page_table, size_t page_table_size);
static void mmu_note_removed_mapping(mmu_t* mmu, u32 logical_address);
static void mmu_apply_mapping_changes(mmu_t* mmu);
template <const XCheckTLBFlag flag>
static TranslateAddressResult mmu_translate_page_address(mmu_t* mmu, const EffectiveAddress address,
                                                         bool* wi);
static void mmu_update_bats(mmu_t* mmu, BatTable& bat_table, u32 base_spr);
static void mmu_update_fake_mmu_bat(mmu_t* mmu, BatTable& bat_table, u32 start_addr);
template <const XCheckTLBFlag flag>
static TranslateAddressResult mmu_translate_address(mmu_t* mmu, u32 address);

void mmu_construct(mmu_t* mmu, Core::System* system, memory_manager_t* memory, power_pc_t* power_pc)
{
  mmu->system = system;
  mmu->memory = memory;
  mmu->power_pc = power_pc;
  mmu->ppc_state = &power_pc->ppc_state;
  mmu->page_table.data = NULL;
  mmu->page_table.size = 0;
  mmu->page_table.capacity = 0;
  address_map_init(&mmu->page_mappings, 16384);
  mmu->temp_page_table.data = NULL;
  mmu->temp_page_table.size = 0;
  mmu->temp_page_table.capacity = 0;
  mmu->num_removed_mappings = 0;
  mmu->removed_mappings_capacity = 0;
  memset(mmu->ibat_table, 0, sizeof(mmu->ibat_table));
  memset(mmu->dbat_table, 0, sizeof(mmu->dbat_table));

  /* room for the mappings a whole page table's update removes at once, made with the MMU */
  mmu->removed_mappings = static_cast<u32*>(std::malloc(PAGE_MAPPING_CHANGES_START * sizeof(u32)));
  if (mmu->removed_mappings)
    mmu->removed_mappings_capacity = PAGE_MAPPING_CHANGES_START;
}

void mmu_destroy(mmu_t* mmu)
{
  address_map_free(&mmu->page_mappings);
  std::free(mmu->removed_mappings);
  common_free_aligned_memory(mmu->page_table.data);
  common_free_aligned_memory(mmu->temp_page_table.data);
}

static void mmu_resize_page_table(mmu_page_table_t* table, u32 size)
{
  if (size > table->capacity)
  {
    u8* const data = static_cast<u8*>(common_allocate_aligned_memory(size, 16));
    common_free_aligned_memory(table->data);
    table->data = data;
    table->capacity = data ? size : 0;
    if (!data)
      size = 0;
  }
  if (size)
    memset(table->data, 0, size);
  table->size = size;
}

static void mmu_do_page_table(pointer_wrap_t* p, mmu_page_table_t* table)
{
  u32 size = table->size;
  POINTER_WRAP_DO(p, size);
  if (pointer_wrap_is_read(p))
    mmu_resize_page_table(table, size);
  if (table->size)
    pointer_wrap_do(p, table->data, table->size);
}

void mmu_reset(mmu_t* mmu)
{
  mmu_clear_page_table(mmu);
}

void mmu_do_state(mmu_t* mmu, pointer_wrap_t* p, bool sr_changed)
{
  // Instead of storing mmu->page_table in savestates, we *could* refetch it from memory
  // here in DoState, but this could lead to us getting a more up-to-date set of page mappings
  // than we had when the savestate was created, which could be a problem for TAS determinism.
  if (pointer_wrap_is_read(p))
  {
    if (!jiti_wants_page_table_mappings(mmu->system->GetJitInterface()))
    {
      // Clear page table mappings if we have any.
      mmu_do_page_table(p, &mmu->page_table);
      mmu_clear_page_table(mmu);
    }
    else if (sr_changed)
    {
      // Non-incremental update of page table mappings.
      mmu_do_page_table(p, &mmu->page_table);
      mmu_sr_updated(mmu);
    }
    else
    {
      // Incremental update of page table mappings.
      mmu_do_page_table(p, &mmu->temp_page_table);
      mmu_page_table_updated_from(mmu, mmu->temp_page_table.data, mmu->temp_page_table.size);
    }
  }
  else
  {
    mmu_do_page_table(p, &mmu->page_table);
  }
}

// Overloaded byteswap functions, for use within the templated functions below.
[[maybe_unused]] static u8 bswap(u8 val)
{
  return val;
}
[[maybe_unused]] static s8 bswap(s8 val)
{
  return val;
}
[[maybe_unused]] static u16 bswap(u16 val)
{
  return common_swap16(val);
}
[[maybe_unused]] static s16 bswap(s16 val)
{
  return common_swap16(val);
}
[[maybe_unused]] static u32 bswap(u32 val)
{
  return common_swap32(val);
}
[[maybe_unused]] static u64 bswap(u64 val)
{
  return common_swap64(val);
}

static constexpr bool IsOpcodeFlag(XCheckTLBFlag flag)
{
  return flag == XCheckTLBFlag::Opcode || flag == XCheckTLBFlag::OpcodeNoException;
}

static constexpr bool IsNoExceptionFlag(XCheckTLBFlag flag)
{
  return flag == XCheckTLBFlag::NoException || flag == XCheckTLBFlag::OpcodeNoException;
}

// Nasty but necessary. Super Mario Galaxy pointer relies on this stuff.
static u32 EFB_Read(const u32 addr)
{
  u32 var = 0;
  // Convert address to coordinates. It's possible that this should be done
  // differently depending on color depth, especially regarding PeekColor.
  const u32 x = (addr & 0xfff) >> 2;
  const u32 y = (addr >> 12) & 0x3ff;

  if (addr & 0x00800000)
  {
    ERROR_LOG(MEMMAP, "Unimplemented Z+Color EFB read @ %#010x", addr);
  }
  else if (addr & 0x00400000)
  {
    var = EFBPeekDepth(x, y);
    DEBUG_LOG(MEMMAP, "EFB Z Read @ %u, %u\t= %#010x", x, y, var);
  }
  else
  {
    var = EFBPeekColor(x, y);
    DEBUG_LOG(MEMMAP, "EFB Color Read @ %u, %u\t= %#010x", x, y, var);
  }

  return var;
}

static void EFB_Write(u32 data, u32 addr)
{
  const u32 x = (addr & 0xfff) >> 2;
  const u32 y = (addr >> 12) & 0x3ff;

  if (addr & 0x00800000)
  {
    // It's possible to do a z-tested write to EFB by writing a 64bit value to this address range.
    // Not much is known, but let's at least get some logging.
    ERROR_LOG(MEMMAP, "Unimplemented Z+Color EFB write. %08x @ %#010x", data, addr);
  }
  else if (addr & 0x00400000)
  {
    EFBPokeDepth(x, y, data);
    DEBUG_LOG(MEMMAP, "EFB Z Write %08x @ %u, %u", data, x, y);
  }
  else
  {
    EFBPokeColor(x, y, data);
    DEBUG_LOG(MEMMAP, "EFB Color Write %08x @ %u, %u", data, x, y);
  }
}

template <XCheckTLBFlag flag, std::unsigned_integral T, bool never_translate>
static T mmu_read_from_hardware(mmu_t* mmu, u32 em_address)
{
  // ReadFromHardware is currently used with XCheckTLBFlag::OpcodeNoException by host instruction
  // functions. Actual instruction decoding (which can raise exceptions and uses icache) is handled
  // by TryReadInstruction.
  static_assert(flag == XCheckTLBFlag::NoException || flag == XCheckTLBFlag::Read ||
                flag == XCheckTLBFlag::OpcodeNoException);

  const u32 em_address_start_page = em_address & ~HW_PAGE_MASK;
  const u32 em_address_end_page = (em_address + sizeof(T) - 1) & ~HW_PAGE_MASK;
  if (em_address_start_page != em_address_end_page)
  {
    // This could be unaligned down to the byte level... hopefully this is rare, so doing it this
    // way isn't too terrible.
    // TODO: floats on non-word-aligned boundaries should technically cause alignment exceptions.
    // Note that "word" means 32-bit, so paired singles or doubles might still be 32-bit aligned!
    T var = 0;
    for (u32 i = 0; i < sizeof(T); ++i)
    {
      var = (var << 8) | mmu_read_from_hardware<flag, u8, never_translate>(mmu, em_address + i);
    }
    return var;
  }

  bool wi = false;

  if (!never_translate && (IsOpcodeFlag(flag) ? mmu->ppc_state->msr.IR : mmu->ppc_state->msr.DR))
  {
    auto translated_addr = mmu_translate_address<flag>(mmu, em_address);
    if (!translated_addr.Success())
    {
      if (flag == XCheckTLBFlag::Read)
        mmu_generate_dsi_exception(mmu, em_address, false);
      return 0;
    }
    em_address = translated_addr.address;
    wi = translated_addr.wi;
  }

  if (flag == XCheckTLBFlag::Read && (em_address & 0xF8000000) == 0x08000000)
  {
    if (em_address < 0x0c000000)
    {
      return EFB_Read(em_address);
    }
    else
    {
      mmio_mapping_t* const mmio = mmu->memory->mmio_mapping;
      if constexpr (sizeof(T) == 1)
        return static_cast<T>(mmio_read8(mmio, mmu->system, em_address));
      else if constexpr (sizeof(T) == 2)
        return static_cast<T>(mmio_read16(mmio, mmu->system, em_address));
      else if constexpr (sizeof(T) == 4)
        return static_cast<T>(mmio_read32(mmio, mmu->system, em_address));
      /* no 64-bit MMIO access */
      DEBUG_ASSERT(false);
      return 0;
    }
  }

  // Locked L1 technically doesn't have a fixed address, but games all use 0xE0000000.
  if (mmu->memory->l1_cache && (em_address >> 28) == 0xE &&
      (em_address < (0xE0000000 + mmu->memory->l1_cache_size)))
  {
    T value;
    std::memcpy(&value, &mmu->memory->l1_cache[em_address & 0x0FFFFFFF], sizeof(T));
    return bswap(value);
  }

  if (mmu->memory->ram && (em_address & 0xF8000000) == 0x00000000)
  {
    // Handle RAM; the masking intentionally discards bits (essentially creating
    // mirrors of memory).
    T value;
    em_address &= mmu->memory->ram_mask;

    if (!mmu->ppc_state->m_enable_dcache || wi)
    {
      std::memcpy(&value, &mmu->memory->ram[em_address], sizeof(T));
    }
    else
    {
      ppc_cache_read(&mmu->ppc_state->dCache, (*mmu->memory), em_address, &value, sizeof(T),
                     HID0((*mmu->ppc_state)).DLOCK || flag != XCheckTLBFlag::Read);
    }

    return bswap(value);
  }

  if (mmu->memory->exram && (em_address >> 28) == 0x1 &&
      (em_address & 0x0FFFFFFF) < mmu->memory->exram_size_real)
  {
    T value;
    em_address &= 0x0FFFFFFF;

    if (!mmu->ppc_state->m_enable_dcache || wi)
    {
      std::memcpy(&value, &mmu->memory->exram[em_address], sizeof(T));
    }
    else
    {
      ppc_cache_read(&mmu->ppc_state->dCache, (*mmu->memory), em_address + 0x10000000, &value,
                     sizeof(T), HID0((*mmu->ppc_state)).DLOCK || flag != XCheckTLBFlag::Read);
    }

    return bswap(value);
  }

  // In Fake-VMEM mode, we need to map the memory somewhere into
  // physical memory for BAT translation to work; we currently use
  // [0x7E000000, 0x80000000).
  if (mmu->memory->fake_vmem && ((em_address & 0xFE000000) == 0x7E000000))
  {
    T value;
    std::memcpy(&value, &mmu->memory->fake_vmem[em_address & mmu->memory->fakevmem_mask],
                sizeof(T));
    return bswap(value);
  }

  // Memory access error. Game Boy Interface relies on this to confirm that MEM2 isn't present.
  // TODO: This interrupt is supposed to have associated cause and address registers.
  pi_set_interrupt(&mmu->system->GetProcessorInterface(), PI_INT_CAUSE_PI, true);

  // Don't show a panic alert for the specific access Game Boy Interface does.
  if (em_address != 0x10000000 || (mmu->ppc_state->pc >> 28) != 0)
  {
    PanicAlert("Unable to resolve read address %x PC %x", em_address, mmu->ppc_state->pc);
    if (mmu->system->IsPauseOnPanicMode())
    {
      cpu_break(&mmu->system->GetCPU());
      mmu->ppc_state->Exceptions |= EXCEPTION_DSI | EXCEPTION_FAKE_MEMCHECK_HIT;
    }
  }

  return 0;
}

template <XCheckTLBFlag flag, bool never_translate>
static void mmu_write_to_hardware(mmu_t* mmu, u32 em_address, const u32 data, const u32 size)
{
  static_assert(flag == XCheckTLBFlag::NoException || flag == XCheckTLBFlag::Write);

  DEBUG_ASSERT(size <= 4);

  const u32 em_address_start_page = em_address & ~HW_PAGE_MASK;
  const u32 em_address_end_page = (em_address + size - 1) & ~HW_PAGE_MASK;
  if (em_address_start_page != em_address_end_page)
  {
    // The write crosses a page boundary. Break it up into two writes.
    // TODO: floats on non-word-aligned boundaries should technically cause alignment exceptions.
    // Note that "word" means 32-bit, so paired singles or doubles might still be 32-bit aligned!
    const u32 first_half_size = em_address_end_page - em_address;
    const u32 second_half_size = size - first_half_size;
    mmu_write_to_hardware<flag, never_translate>(
        mmu, em_address, std::rotr(data, second_half_size * 8), first_half_size);
    mmu_write_to_hardware<flag, never_translate>(mmu, em_address_end_page, data, second_half_size);
    return;
  }

  bool wi = false;

  if (!never_translate && mmu->ppc_state->msr.DR)
  {
    auto translated_addr = mmu_translate_address<flag>(mmu, em_address);
    if (!translated_addr.Success())
    {
      if (flag == XCheckTLBFlag::Write)
        mmu_generate_dsi_exception(mmu, em_address, true);
      return;
    }
    em_address = translated_addr.address;
    wi = translated_addr.wi;
  }

  // Check for a gather pipe write (which are not implemented through the MMIO system).
  //
  // Note that we must mask the address to correctly emulate certain games; Pac-Man World 3
  // in particular is affected by this. (See https://bugs.dolphin-emu.org/issues/8386)
  //
  // The PowerPC 750CL manual says (in section 9.4.2 Write Gather Pipe Operation on page 327):
  // "A noncacheable store to an address with bits 0-26 matching WPAR[GB_ADDR] but with bits 27-31
  // not all zero will result in incorrect data in the buffer." So, it's possible that in some cases
  // writes which do not exactly match the masking behave differently, but Pac-Man World 3's writes
  // happen to behave correctly.
  if (flag == XCheckTLBFlag::Write &&
      (em_address & 0xFFFFF000) == GATHER_PIPE_PHYSICAL_ADDRESS)
  {
    switch (size)
    {
    case 1:
      gp_fifo_write8(&mmu->system->GetGPFifo(), static_cast<u8>(data));
      return;
    case 2:
      gp_fifo_write16(&mmu->system->GetGPFifo(), static_cast<u16>(data));
      return;
    case 4:
      gp_fifo_write32(&mmu->system->GetGPFifo(), data);
      return;
    default:
      // Some kind of misaligned write. TODO: Does this match how the actual hardware handles it?
      gp_fifo_t* const gpfifo = &mmu->system->GetGPFifo();
      for (size_t i = size * 8; i > 0;)
      {
        i -= 8;
        gp_fifo_write8(gpfifo, static_cast<u8>(data >> i));
      }
      return;
    }
  }

  if (flag == XCheckTLBFlag::Write && (em_address & 0xF8000000) == 0x08000000)
  {
    if (em_address < 0x0c000000)
    {
      EFB_Write(data, em_address);
      return;
    }

    switch (size)
    {
    case 1:
      mmio_write8(mmu->memory->mmio_mapping, mmu->system, em_address, static_cast<u8>(data));
      return;
    case 2:
      mmio_write16(mmu->memory->mmio_mapping, mmu->system, em_address, static_cast<u16>(data));
      return;
    case 4:
      mmio_write32(mmu->memory->mmio_mapping, mmu->system, em_address, data);
      return;
    default:
      // Some kind of misaligned write. TODO: Does this match how the actual hardware handles it?
      for (size_t i = size * 8; i > 0; em_address++)
      {
        i -= 8;
        mmio_write8(mmu->memory->mmio_mapping, mmu->system, em_address, static_cast<u8>(data >> i));
      }
      return;
    }
  }

  const u32 swapped_data = common_swap32(std::rotr(data, size * 8));

  // Locked L1 technically doesn't have a fixed address, but games all use 0xE0000000.
  if (mmu->memory->l1_cache && (em_address >> 28 == 0xE) &&
      (em_address < (0xE0000000 + mmu->memory->l1_cache_size)))
  {
    std::memcpy(&mmu->memory->l1_cache[em_address & 0x0FFFFFFF], &swapped_data, size);
    return;
  }

  if (wi && (size < 4 || (em_address & 0x3)))
  {
    // When a write to memory is performed in hardware, 64 bits of data are sent to the memory
    // controller along with a mask. This mask is encoded using just two bits of data - one for
    // the upper 32 bits and one for the lower 32 bits - which leads to some odd data duplication
    // behavior for write-through/cache-inhibited writes with a start address or end address that
    // isn't 32-bit aligned. See https://bugs.dolphin-emu.org/issues/12565 for details.

    // TODO: This interrupt is supposed to have associated cause and address registers
    // TODO: This should trigger the hwtest's interrupt handling, but it does not seem to
    //       (https://github.com/dolphin-emu/hwtests/pull/42)
    pi_set_interrupt(&mmu->system->GetProcessorInterface(), PI_INT_CAUSE_PI, true);

    const u32 rotated_data = std::rotr(data, ((em_address & 0x3) + size) * 8);

    const u32 start_addr = common_align_down_u32(em_address, 8);
    const u32 end_addr = common_align_up_u32(em_address + size, 8);
    for (u32 addr = start_addr; addr != end_addr; addr += 8)
    {
      mmu_write_to_hardware<flag, true>(mmu, addr, rotated_data, 4);
      mmu_write_to_hardware<flag, true>(mmu, addr + 4, rotated_data, 4);
    }

    return;
  }

  if (mmu->memory->ram && (em_address & 0xF8000000) == 0x00000000)
  {
    // Handle RAM; the masking intentionally discards bits (essentially creating
    // mirrors of memory).
    em_address &= mmu->memory->ram_mask;

    if (mmu->ppc_state->m_enable_dcache && !wi)
      ppc_cache_write(&mmu->ppc_state->dCache, (*mmu->memory), em_address, &swapped_data, size,
                      HID0((*mmu->ppc_state)).DLOCK);

    if (!mmu->ppc_state->m_enable_dcache || wi || flag != XCheckTLBFlag::Write)
      std::memcpy(&mmu->memory->ram[em_address], &swapped_data, size);

    return;
  }

  if (mmu->memory->exram && (em_address >> 28) == 0x1 &&
      (em_address & 0x0FFFFFFF) < mmu->memory->exram_size_real)
  {
    em_address &= 0x0FFFFFFF;

    if (mmu->ppc_state->m_enable_dcache && !wi)
    {
      ppc_cache_write(&mmu->ppc_state->dCache, (*mmu->memory), em_address + 0x10000000,
                      &swapped_data, size, HID0((*mmu->ppc_state)).DLOCK);
    }

    if (!mmu->ppc_state->m_enable_dcache || wi || flag != XCheckTLBFlag::Write)
      std::memcpy(&mmu->memory->exram[em_address], &swapped_data, size);

    return;
  }

  // In Fake-VMEM mode, we need to map the memory somewhere into
  // physical memory for BAT translation to work; we currently use
  // [0x7E000000, 0x80000000).
  if (mmu->memory->fake_vmem && ((em_address & 0xFE000000) == 0x7E000000))
  {
    std::memcpy(&mmu->memory->fake_vmem[em_address & mmu->memory->fakevmem_mask], &swapped_data,
                size);
    return;
  }

  // Memory access error.
  // TODO: This interrupt is supposed to have associated cause and address registers.
  pi_set_interrupt(&mmu->system->GetProcessorInterface(), PI_INT_CAUSE_PI, true);

  PanicAlert("Unable to resolve write address %x PC %x", em_address, mmu->ppc_state->pc);
  if (mmu->system->IsPauseOnPanicMode())
  {
    cpu_break(&mmu->system->GetCPU());
    mmu->ppc_state->Exceptions |= EXCEPTION_DSI | EXCEPTION_FAKE_MEMCHECK_HIT;
  }
}
// =====================

// =================================
/* These functions are primarily called by the Interpreter functions and are routed to the correct
   location through ReadFromHardware and WriteToHardware */
// ----------------

u32 mmu_read_opcode(mmu_t* mmu, u32 address)
{
  TryReadInstResult result = mmu_try_read_instruction(mmu, address);
  if (!result.valid)
  {
    mmu_generate_isi_exception(mmu, address);
    return 0;
  }
  return result.hex;
}

TryReadInstResult mmu_try_read_instruction(mmu_t* mmu, u32 address)
{
  bool from_bat = true;
  if (mmu->ppc_state->msr.IR)
  {
    auto tlb_addr = mmu_translate_address<XCheckTLBFlag::Opcode>(mmu, address);
    if (!tlb_addr.Success())
    {
      return TryReadInstResult{false, false, 0, 0};
    }
    else
    {
      address = tlb_addr.address;
      from_bat = tlb_addr.result == TranslateAddressResultEnum::BAT_TRANSLATED;
    }
  }

  u32 hex;
  // TODO: Refactor this. This icache implementation is totally wrong if used with the fake vmem.
  if (mmu->memory->fake_vmem && ((address & 0xFE000000) == 0x7E000000))
  {
    hex = common_read_be32(&mmu->memory->fake_vmem[address & mmu->memory->fakevmem_mask]);
  }
  else
  {
    hex = ppc_icache_read_instruction(&mmu->ppc_state->iCache, (*mmu->memory), (*mmu->ppc_state),
                                      address);
  }
  return TryReadInstResult{true, from_bat, hex, address};
}

bool mmu_peek_instruction(mmu_t* mmu, u32 address, u32* hex, u32* in_memory)
{
  if (mmu->ppc_state->msr.IR)
  {
    const auto tlb_addr = mmu_translate_address<XCheckTLBFlag::Opcode>(mmu, address);
    if (!tlb_addr.Success())
      return false;
    address = tlb_addr.address;
  }
  if (mmu->memory->fake_vmem && ((address & 0xFE000000) == 0x7E000000))
  {
    *hex = common_read_be32(&mmu->memory->fake_vmem[address & mmu->memory->fakevmem_mask]);
    if (in_memory)
      *in_memory = *hex;
  }
  else
  {
    *hex = ppc_icache_peek_instruction(&mmu->ppc_state->iCache, (*mmu->memory), (*mmu->ppc_state),
                                       address);
    if (in_memory)
      *in_memory = mem_read_u32(mmu->memory, address);
  }
  return true;
}

u32 mmu_host_read_instruction(const u32 address)
{
  return mmu_read_from_hardware<XCheckTLBFlag::OpcodeNoException, u32>(
      &Core::System::GetInstance().GetMMU(), address);
}

u8 mmu_read_u8(mmu_t* mmu, const u32 address)
{
  return mmu_read_from_hardware<XCheckTLBFlag::Read, u8>(mmu, address);
}

u16 mmu_read_u16(mmu_t* mmu, const u32 address)
{
  return mmu_read_from_hardware<XCheckTLBFlag::Read, u16>(mmu, address);
}

u32 mmu_read_u32(mmu_t* mmu, const u32 address)
{
  return mmu_read_from_hardware<XCheckTLBFlag::Read, u32>(mmu, address);
}

u64 mmu_read_u64(mmu_t* mmu, const u32 address)
{
  return mmu_read_from_hardware<XCheckTLBFlag::Read, u64>(mmu, address);
}

void mmu_write_u8(mmu_t* mmu, const u32 var, const u32 address)
{
  mmu_write_to_hardware<XCheckTLBFlag::Write>(mmu, address, var, 1);
}

void mmu_write_u16(mmu_t* mmu, const u32 var, const u32 address)
{
  mmu_write_to_hardware<XCheckTLBFlag::Write>(mmu, address, var, 2);
}

void mmu_write_u32(mmu_t* mmu, const u32 var, const u32 address)
{
  mmu_write_to_hardware<XCheckTLBFlag::Write>(mmu, address, var, 4);
}

void mmu_write_u64(mmu_t* mmu, const u64 var, const u32 address)
{
  mmu_write_to_hardware<XCheckTLBFlag::Write>(mmu, address, static_cast<u32>(var >> 32), 4);
  mmu_write_to_hardware<XCheckTLBFlag::Write>(mmu, address + sizeof(u32), static_cast<u32>(var), 4);
}

void mmu_write_u16_swap(mmu_t* mmu, const u32 var, const u32 address)
{
  mmu_write_u16(mmu, (var & 0xFFFF0000) | common_swap16(static_cast<u16>(var)), address);
}
void mmu_write_u32_swap(mmu_t* mmu, const u32 var, const u32 address)
{
  mmu_write_u32(mmu, common_swap32(var), address);
}
void mmu_write_u64_swap(mmu_t* mmu, const u64 var, const u32 address)
{
  mmu_write_u64(mmu, common_swap64(var), address);
}

u8 mmu_host_read_u8(const u32 address)
{
  mmu_t* const mmu = &Core::System::GetInstance().GetMMU();
  return mmu_read_from_hardware<XCheckTLBFlag::NoException, u8>(mmu, address);
}

u16 mmu_host_read_u16(const u32 address)
{
  mmu_t* const mmu = &Core::System::GetInstance().GetMMU();
  return mmu_read_from_hardware<XCheckTLBFlag::NoException, u16>(mmu, address);
}

u32 mmu_host_read_u32(const u32 address)
{
  mmu_t* const mmu = &Core::System::GetInstance().GetMMU();
  return mmu_read_from_hardware<XCheckTLBFlag::NoException, u32>(mmu, address);
}

u64 mmu_host_read_u64(const u32 address)
{
  mmu_t* const mmu = &Core::System::GetInstance().GetMMU();
  return mmu_read_from_hardware<XCheckTLBFlag::NoException, u64>(mmu, address);
}

double mmu_host_read_f64(const u32 address)
{
  const u64 bits = mmu_host_read_u64(address);
  double value;
  memcpy(&value, &bits, sizeof(value));
  return value;
}

void mmu_host_write_u8(const u32 var, const u32 address)
{
  mmu_t* const mmu = &Core::System::GetInstance().GetMMU();
  mmu_write_to_hardware<XCheckTLBFlag::NoException>(mmu, address, var, 1);
}

void mmu_host_write_u16(const u32 var, const u32 address)
{
  mmu_t* const mmu = &Core::System::GetInstance().GetMMU();
  mmu_write_to_hardware<XCheckTLBFlag::NoException>(mmu, address, var, 2);
}

void mmu_host_write_u32(const u32 var, const u32 address)
{
  mmu_t* const mmu = &Core::System::GetInstance().GetMMU();
  mmu_write_to_hardware<XCheckTLBFlag::NoException>(mmu, address, var, 4);
}

void mmu_host_write_u64(const u64 var, const u32 address)
{
  mmu_t* const mmu = &Core::System::GetInstance().GetMMU();
  mmu_write_to_hardware<XCheckTLBFlag::NoException>(mmu, address, static_cast<u32>(var >> 32), 4);
  mmu_write_to_hardware<XCheckTLBFlag::NoException>(mmu, address + sizeof(u32),
                                                    static_cast<u32>(var), 4);
}

std::string mmu_host_get_string(u32 address, size_t size)
{
  std::string s;
  do
  {
    if (!mmu_host_is_ram_address(address))
      break;
    u8 res = mmu_host_read_u8(address);
    if (!res)
      break;
    s += static_cast<char>(res);
    ++address;
  } while (size == 0 || s.length() < size);
  return s;
}

std::u16string mmu_host_get_u16string(u32 address, size_t size)
{
  std::u16string s;
  do
  {
    if (!mmu_host_is_ram_address(address) || !mmu_host_is_ram_address(address + 1))
      break;
    const u16 res = mmu_host_read_u16(address);
    if (!res)
      break;
    s += static_cast<char16_t>(res);
    address += 2;
  } while (size == 0 || s.length() < size);
  return s;
}

bool mmu_is_optimizable_ram_address(const mmu_t* mmu, const u32 address, const u32 access_size)
{
  if (!mmu->ppc_state->msr.DR)
    return false;

  if (mmu->ppc_state->m_enable_dcache)
    return false;

  // We store whether an access can be optimized to an unchecked access
  // in dbat_table.
  const u32 last_byte_address = address + (access_size >> 3) - 1;
  const u32 bat_result_1 = mmu->dbat_table[address >> BAT_INDEX_SHIFT];
  const u32 bat_result_2 = mmu->dbat_table[last_byte_address >> BAT_INDEX_SHIFT];
  return (bat_result_1 & bat_result_2 & BAT_PHYSICAL_BIT) != 0;
}

static bool mmu_is_physical_ram_address(const mmu_t* mmu, const u32 address)
{
  const u32 segment = address >> 28;
  if (mmu->memory->ram && segment == 0x0 && (address & 0x0FFFFFFF) < mmu->memory->ram_size_real)
  {
    return true;
  }
  if (mmu->memory->exram && segment == 0x1 && (address & 0x0FFFFFFF) < mmu->memory->exram_size_real)
  {
    return true;
  }
  if (mmu->memory->fake_vmem && (address & 0xFE000000) == 0x7E000000)
  {
    return true;
  }
  if (mmu->memory->l1_cache && segment == 0xE && address < 0xE0000000 + mmu->memory->l1_cache_size)
  {
    return true;
  }
  return false;
}

template <XCheckTLBFlag flag>
static bool mmu_is_effective_ram_address(mmu_t* mmu, const u32 address)
{
  const auto translate_address = mmu_translate_address<flag>(mmu, address);
  return translate_address.Success() && mmu_is_physical_ram_address(mmu, translate_address.address);
}

bool mmu_host_is_ram_address(u32 address)
{
  mmu_t* const mmu = &Core::System::GetInstance().GetMMU();
  return mmu->ppc_state->msr.DR ?
             mmu_is_effective_ram_address<XCheckTLBFlag::NoException>(mmu, address) :
             mmu_is_physical_ram_address(mmu, address);
}

bool mmu_host_is_instruction_ram_address(u32 address)
{
  // Instructions are always 32bit aligned.
  if (address & 3)
    return false;

  mmu_t* const mmu = &Core::System::GetInstance().GetMMU();
  return mmu->ppc_state->msr.IR ?
             mmu_is_effective_ram_address<XCheckTLBFlag::OpcodeNoException>(mmu, address) :
             mmu_is_physical_ram_address(mmu, address);
}

void mmu_dma_lc_to_memory(mmu_t* mmu, const u32 mem_address, const u32 cache_address,
                          const u32 num_blocks)
{
  // TODO: It's not completely clear this is the right spot for this code;
  // what would happen if, for example, the DVD drive tried to write to the EFB?
  // TODO: This is terribly slow.
  // TODO: Refactor.
  // Avatar: The Last Airbender (GC) uses this for videos.
  if ((mem_address & 0x0F000000) == 0x08000000)
  {
    for (u32 i = 0; i < 32 * num_blocks; i += 4)
    {
      const u32 data = common_read_be32(mmu->memory->l1_cache + ((cache_address + i) & 0x3FFFF));
      EFB_Write(data, mem_address + i);
    }
    return;
  }

  // No known game uses this; here for completeness.
  // TODO: Refactor.
  if ((mem_address & 0x0F000000) == 0x0C000000)
  {
    for (u32 i = 0; i < 32 * num_blocks; i += 4)
    {
      const u32 data = common_read_be32(mmu->memory->l1_cache + ((cache_address + i) & 0x3FFFF));
      mmio_write32(mmu->memory->mmio_mapping, mmu->system, mem_address + i, data);
    }
    return;
  }

  const u8* src = mmu->memory->l1_cache + (cache_address & 0x3FFFF);
  mem_copy_to_emu(mmu->memory, mem_address, src, 32 * num_blocks);
}

void mmu_dma_memory_to_lc(mmu_t* mmu, const u32 cache_address, const u32 mem_address,
                          const u32 num_blocks)
{
  // No known game uses this; here for completeness.
  // TODO: Refactor.
  if ((mem_address & 0x0F000000) == 0x08000000)
  {
    for (u32 i = 0; i < 32 * num_blocks; i += 4)
    {
      const u32 data = common_swap32(EFB_Read(mem_address + i));
      std::memcpy(mmu->memory->l1_cache + ((cache_address + i) & 0x3FFFF), &data, sizeof(u32));
    }
    return;
  }

  // No known game uses this.
  // TODO: Refactor.
  if ((mem_address & 0x0F000000) == 0x0C000000)
  {
    for (u32 i = 0; i < 32 * num_blocks; i += 4)
    {
      const u32 data =
          common_swap32(mmio_read32(mmu->memory->mmio_mapping, mmu->system, mem_address + i));
      std::memcpy(mmu->memory->l1_cache + ((cache_address + i) & 0x3FFFF), &data, sizeof(u32));
    }
    return;
  }

  u8* dst = mmu->memory->l1_cache + (cache_address & 0x3FFFF);
  mem_copy_from_emu(mmu->memory, dst, mem_address, 32 * num_blocks);
}

static bool TranslateBatAddress(const BatTable& bat_table, u32* address, bool* wi)
{
  u32 bat_result = bat_table[*address >> BAT_INDEX_SHIFT];
  if ((bat_result & BAT_MAPPED_BIT) == 0)
    return false;
  *address = (bat_result & BAT_RESULT_MASK) | (*address & (BAT_PAGE_SIZE - 1));
  *wi = (bat_result & BAT_WI_BIT) != 0;
  return true;
}

void mmu_clear_dcache_line(mmu_t* mmu, u32 address)
{
  DEBUG_ASSERT((address & 0x1F) == 0);
  if (mmu->ppc_state->msr.DR)
  {
    auto translated_address = mmu_translate_address<XCheckTLBFlag::Write>(mmu, address);
    if (translated_address.result == TranslateAddressResultEnum::DIRECT_STORE_SEGMENT)
    {
      // dcbz to direct store segments is ignored. This is a little
      // unintuitive, but this is consistent with both console and the PEM.
      // Advance Game Port crashes if we don't emulate this correctly.
      return;
    }
    if (translated_address.result == TranslateAddressResultEnum::PAGE_FAULT)
    {
      // If translation fails, generate a DSI.
      mmu_generate_dsi_exception(mmu, address, true);
      return;
    }
    address = translated_address.address;
  }

  // TODO: This isn't precisely correct for non-RAM regions, but the difference
  // is unlikely to matter.
  for (u32 i = 0; i < 32; i += 4)
    mmu_write_to_hardware<XCheckTLBFlag::Write, true>(mmu, address + i, 0, 4);
}

void mmu_store_dcache_line(mmu_t* mmu, u32 address)
{
  address &= ~0x1F;

  if (mmu->ppc_state->msr.DR)
  {
    auto translated_address = mmu_translate_address<XCheckTLBFlag::Write>(mmu, address);
    if (translated_address.result == TranslateAddressResultEnum::DIRECT_STORE_SEGMENT)
    {
      return;
    }
    if (translated_address.result == TranslateAddressResultEnum::PAGE_FAULT)
    {
      // If translation fails, generate a DSI.
      mmu_generate_dsi_exception(mmu, address, true);
      return;
    }
    address = translated_address.address;
  }

  if (mmu->ppc_state->m_enable_dcache)
    ppc_cache_store(&mmu->ppc_state->dCache, (*mmu->memory), address);
}

void mmu_invalidate_dcache_line(mmu_t* mmu, u32 address)
{
  address &= ~0x1F;

  if (mmu->ppc_state->msr.DR)
  {
    auto translated_address = mmu_translate_address<XCheckTLBFlag::Write>(mmu, address);
    if (translated_address.result == TranslateAddressResultEnum::DIRECT_STORE_SEGMENT)
    {
      return;
    }
    if (translated_address.result == TranslateAddressResultEnum::PAGE_FAULT)
    {
      return;
    }
    address = translated_address.address;
  }

  if (mmu->ppc_state->m_enable_dcache)
    ppc_cache_invalidate(&mmu->ppc_state->dCache, (*mmu->memory), address);
}

void mmu_flush_dcache_line(mmu_t* mmu, u32 address)
{
  address &= ~0x1F;

  if (mmu->ppc_state->msr.DR)
  {
    auto translated_address = mmu_translate_address<XCheckTLBFlag::Write>(mmu, address);
    if (translated_address.result == TranslateAddressResultEnum::DIRECT_STORE_SEGMENT)
    {
      return;
    }
    if (translated_address.result == TranslateAddressResultEnum::PAGE_FAULT)
    {
      // If translation fails, generate a DSI.
      mmu_generate_dsi_exception(mmu, address, true);
      return;
    }
    address = translated_address.address;
  }

  if (mmu->ppc_state->m_enable_dcache)
    ppc_cache_flush(&mmu->ppc_state->dCache, (*mmu->memory), address);
}

u32 mmu_is_optimizable_mmio_access(const mmu_t* mmu, u32 address, u32 access_size)
{
  if (!mmu->ppc_state->msr.DR)
    return 0;

  if (mmu->ppc_state->m_enable_dcache)
    return 0;

  // Translate address
  // If we also optimize for TLB mappings, we'd have to clear the
  // JitCache on each TLB invalidation.
  bool wi = false;
  if (!TranslateBatAddress(mmu->dbat_table, &address, &wi))
    return 0;

  // Check whether the address is an aligned address of an MMIO register.
  const bool aligned = (address & ((access_size >> 3) - 1)) == 0;
  if (!aligned || !mmio_is_address(address, mmu->system->IsWii()))
    return 0;

  return address;
}

bool mmu_is_optimizable_gather_pipe_write(const mmu_t* mmu, u32 address)
{
  if (!mmu->ppc_state->msr.DR)
    return false;

  // Translate address, only check BAT mapping.
  // If we also optimize for TLB mappings, we'd have to clear the
  // JitCache on each TLB invalidation.
  bool wi = false;
  if (!TranslateBatAddress(mmu->dbat_table, &address, &wi))
    return false;

  // Check whether the translated address equals the address in WPAR.
  return address == GATHER_PIPE_PHYSICAL_ADDRESS;
}

TranslateResult mmu_jit_cache_translate_address(mmu_t* mmu, u32 address)
{
  if (!mmu->ppc_state->msr.IR)
    return TranslateResult{address};

  // TODO: We shouldn't use FLAG_OPCODE if the caller is the debugger.
  const auto tlb_addr = mmu_translate_address<XCheckTLBFlag::Opcode>(mmu, address);
  if (!tlb_addr.Success())
    return TranslateResult{};

  const bool from_bat = tlb_addr.result == TranslateAddressResultEnum::BAT_TRANSLATED;
  return TranslateResult{from_bat, tlb_addr.address};
}

static void mmu_generate_dsi_exception(mmu_t* mmu, u32 effective_address, bool write)
{
  // DSI exceptions are only supported in MMU mode.
  if (!mmu->system->IsMMUMode())
  {
    if (write)
    {
      PanicAlert(
          "Invalid write to %#010x, PC = %#010x.\n\nThe game probably would have crashed on "
          "real hardware. Enable MMU in advanced settings to accurately emulate game crashes.",
          effective_address, mmu->ppc_state->pc);
    }
    else
    {
      PanicAlert(
          "Invalid read from %#010x, PC = %#010x.\n\nThe game probably would have crashed on "
          "real hardware. Enable MMU in advanced settings to accurately emulate game crashes.",
          effective_address, mmu->ppc_state->pc);
    }
    if (mmu->system->IsPauseOnPanicMode())
    {
      cpu_break(&mmu->system->GetCPU());
      mmu->ppc_state->Exceptions |= EXCEPTION_DSI | EXCEPTION_FAKE_MEMCHECK_HIT;
    }
    return;
  }

  constexpr u32 dsisr_page = 1U << 30;
  constexpr u32 dsisr_store = 1U << 25;

  if (write)
    mmu->ppc_state->spr[SPR_DSISR] = dsisr_page | dsisr_store;
  else
    mmu->ppc_state->spr[SPR_DSISR] = dsisr_page;

  mmu->ppc_state->spr[SPR_DAR] = effective_address;

  mmu->ppc_state->Exceptions |= EXCEPTION_DSI;
}

static void mmu_generate_isi_exception(mmu_t* mmu, u32 effective_address)
{
  // Address of instruction could not be translated
  mmu->ppc_state->npc = effective_address;

  mmu->ppc_state->Exceptions |= EXCEPTION_ISI;
  WARN_LOG(POWERPC, "ISI exception at %#010x", mmu->ppc_state->pc);
}

void mmu_sdr_updated(mmu_t* mmu)
{
  const auto sdr = UReg_SDR1{mmu->ppc_state->spr[SPR_SDR]};
  const u32 htabmask = sdr.htabmask;

  if (!common_is_low_mask(htabmask))
    WARN_LOG(POWERPC, "Invalid HTABMASK: %#010x", htabmask);

  // While 6xx_pem.pdf §7.6.1.1 mentions that the number of trailing zeros in HTABORG
  // must be equal to the number of trailing ones in the mask (i.e. HTABORG must be
  // properly aligned), this is actually not a hard requirement. Real hardware will just OR
  // the base address anyway. Ignoring SDR changes would lead to incorrect emulation.
  const u32 htaborg = sdr.htaborg;
  if ((htaborg & htabmask) != 0)
    WARN_LOG(POWERPC, "Invalid HTABORG: htaborg=0x%08x htabmask=0x%08x", htaborg, htabmask);

  mmu->ppc_state->pagetable_base = htaborg << 16;
  mmu->ppc_state->pagetable_mask = (htabmask << 16) | 0xffc0;

  mmu_page_table_updated(mmu);
}

void mmu_sr_updated(mmu_t* mmu)
{
  // Our incremental handling of page table updates can't handle SR changing, so throw away all
  // existing mappings and then reparse the whole page table.
  mem_remove_all_page_table_mappings(mmu->memory);
  mmu_reload_page_table(mmu);
}

enum class TLBLookupResult
{
  Found,
  NotFound,
  UpdateC
};

static TLBLookupResult LookupTLBPageAddress(PowerPC::PowerPCState& ppc_state,
                                            const XCheckTLBFlag flag, const u32 vpa, const u32 vsid,
                                            u32* paddr, bool* wi)
{
  const u32 tag = vpa >> HW_PAGE_INDEX_SHIFT;
  const size_t tlb_index = IsOpcodeFlag(flag) ? PowerPC::INST_TLB_INDEX : PowerPC::DATA_TLB_INDEX;
  TLBEntry& tlbe = ppc_state.tlb[tlb_index][tag & HW_PAGE_INDEX_MASK];

  if (tlbe.tag[0] == tag && tlbe.vsid[0] == vsid)
  {
    UPTE_Hi pte2(tlbe.pte[0]);

    // Check if C bit requires updating
    if (flag == XCheckTLBFlag::Write)
    {
      if (pte2.C == 0)
      {
        pte2.C = 1;
        tlbe.pte[0] = pte2.Hex;
        return TLBLookupResult::UpdateC;
      }
    }

    if (!IsNoExceptionFlag(flag))
      tlbe.recent = 0;

    *paddr = tlbe.paddr[0] | (vpa & 0xfff);
    *wi = (pte2.WIMG & 0b1100) != 0;

    return TLBLookupResult::Found;
  }
  if (tlbe.tag[1] == tag && tlbe.vsid[1] == vsid)
  {
    UPTE_Hi pte2(tlbe.pte[1]);

    // Check if C bit requires updating
    if (flag == XCheckTLBFlag::Write)
    {
      if (pte2.C == 0)
      {
        pte2.C = 1;
        tlbe.pte[1] = pte2.Hex;
        return TLBLookupResult::UpdateC;
      }
    }

    if (!IsNoExceptionFlag(flag))
      tlbe.recent = 1;

    *paddr = tlbe.paddr[1] | (vpa & 0xfff);
    *wi = (pte2.WIMG & 0b1100) != 0;

    return TLBLookupResult::Found;
  }
  return TLBLookupResult::NotFound;
}

static void UpdateTLBEntry(PowerPC::PowerPCState& ppc_state, const XCheckTLBFlag flag, UPTE_Hi pte2,
                           const u32 address, const u32 vsid)
{
  if (IsNoExceptionFlag(flag))
    return;

  const u32 tag = address >> HW_PAGE_INDEX_SHIFT;
  const size_t tlb_index = IsOpcodeFlag(flag) ? PowerPC::INST_TLB_INDEX : PowerPC::DATA_TLB_INDEX;
  TLBEntry& tlbe = ppc_state.tlb[tlb_index][tag & HW_PAGE_INDEX_MASK];
  const u32 index = tlbe.recent == 0 && tlbe.tag[0] != TLBEntry::INVALID_TAG;
  tlbe.recent = index;
  tlbe.paddr[index] = pte2.RPN << HW_PAGE_INDEX_SHIFT;
  tlbe.pte[index] = pte2.Hex;
  tlbe.tag[index] = tag;
  tlbe.vsid[index] = vsid;
}

void mmu_invalidate_tlb_entry(mmu_t* mmu, u32 address)
{
  const u32 entry_index = (address >> HW_PAGE_INDEX_SHIFT) & HW_PAGE_INDEX_MASK;

  mmu->ppc_state->tlb[PowerPC::DATA_TLB_INDEX][entry_index].Invalidate();
  mmu->ppc_state->tlb[PowerPC::INST_TLB_INDEX][entry_index].Invalidate();

  if (mmu->ppc_state->msr.DR)
    mmu_page_table_updated(mmu);
  else
    mmu->ppc_state->pagetable_update_pending = true;
}

static void mmu_clear_page_table(mmu_t* mmu)
{
  // If we've skipped processing any update to the page table, we need to remove all host mappings,
  // because we don't know which of them are still valid.
  mem_remove_all_page_table_mappings(mmu->memory);

  // Because we removed host mappings, incremental updates won't work correctly.
  // Start over from scratch.
  address_map_clear(&mmu->page_mappings);
  mmu->page_table.size = 0;
}

static void mmu_reload_page_table(mmu_t* mmu)
{
  address_map_clear(&mmu->page_mappings);

  // the old table becomes the one to apply, against an empty one
  const mmu_page_table_t old_table = mmu->page_table;
  mmu->page_table = mmu->temp_page_table;
  mmu->page_table.size = 0;
  mmu->temp_page_table = old_table;

  if (jiti_wants_page_table_mappings(mmu->system->GetJitInterface()))
    mmu_page_table_updated_from(mmu, mmu->temp_page_table.data, mmu->temp_page_table.size);
  else
    mem_remove_all_page_table_mappings(mmu->memory);
}

void mmu_page_table_updated(mmu_t* mmu)
{
  mmu->ppc_state->pagetable_update_pending = false;
  jiti_restore_fastmem_accesses(mmu->system->GetJitInterface());

  if (!jiti_wants_page_table_mappings(mmu->system->GetJitInterface()))
  {
    // If the JIT has no use for page table mappings, setting them up would be a waste of time.
    mmu_clear_page_table(mmu);
    return;
  }

  const u32 page_table_base = mmu->ppc_state->pagetable_base;
  const u32 page_table_end =
      common_align_up_u32(page_table_base | mmu->ppc_state->pagetable_mask, PAGE_TABLE_MIN_SIZE);
  const u32 page_table_size = page_table_end - page_table_base;

  u8* page_table_view =
      mem_get_pointer_for_range(&mmu->system->GetMemory(), page_table_base, page_table_size);
  if (!page_table_view)
  {
    WARN_LOG(POWERPC, "Failed to read page table at %#010x-%#010x", page_table_base,
             page_table_end);
    mmu_clear_page_table(mmu);
    return;
  }

  mmu_page_table_updated_from(mmu, page_table_view, page_table_size);
}

static void mmu_page_table_updated_from(mmu_t* mmu, const u8* page_table, size_t page_table_size)
{
  // PowerPC's priority order for PTEs that have the same logical adress is as follows:
  //
  // * Primary PTEs (H=0) take priority over secondary PTEs (H=1).
  // * If two PTEs have equal H values, they must be in the same PTEG due to how the hash
  //   incorporates the logical address and H. The PTE located first in the PTEG takes priority.

  if (page_table_size % PAGE_TABLE_MIN_SIZE != 0)
  {
    // Should only happen if a maliciously crafted savestate was loaded
    PanicAlert("Impossible page table size %" PRIu64, (u64)page_table_size);
    mmu_clear_page_table(mmu);
    return;
  }

  mmu->num_removed_mappings = 0;

  if (mmu->page_table.size != page_table_size)
  {
    mem_remove_all_page_table_mappings(mmu->memory);
    address_map_clear(&mmu->page_mappings);
    mmu_resize_page_table(&mmu->page_table, static_cast<u32>(page_table_size));
    if (mmu->page_table.size != page_table_size)
    {
      PanicAlert("Out of memory for a page table of %" PRIu64 " bytes", (u64)page_table_size);
      return;
    }
  }

  u8* old_page_table = mmu->page_table.data;
  const u8* new_page_table = page_table;

  constexpr auto compare_64_bytes = [](const u8* a, const u8* b) -> bool {
#ifdef _M_X86_64
    // MSVC (x64) doesn't want to optimize the memcmp call. This has a large performance impact
    // in GameCube games that use page tables, so let's use our own vectorized version instead.
    const __m128i a1 = _mm_load_si128(reinterpret_cast<const __m128i*>(a));
    const __m128i b1 = _mm_load_si128(reinterpret_cast<const __m128i*>(b));
    const __m128i cmp1 = _mm_cmpeq_epi8(a1, b1);
    const __m128i a2 = _mm_load_si128(reinterpret_cast<const __m128i*>(a + 0x10));
    const __m128i b2 = _mm_load_si128(reinterpret_cast<const __m128i*>(b + 0x10));
    const __m128i cmp2 = _mm_cmpeq_epi8(a2, b2);
    const __m128i cmp12 = _mm_and_si128(cmp1, cmp2);
    const __m128i a3 = _mm_load_si128(reinterpret_cast<const __m128i*>(a + 0x20));
    const __m128i b3 = _mm_load_si128(reinterpret_cast<const __m128i*>(b + 0x20));
    const __m128i cmp3 = _mm_cmpeq_epi8(a3, b3);
    const __m128i a4 = _mm_load_si128(reinterpret_cast<const __m128i*>(a + 0x30));
    const __m128i b4 = _mm_load_si128(reinterpret_cast<const __m128i*>(b + 0x30));
    const __m128i cmp4 = _mm_cmpeq_epi8(a4, b4);
    const __m128i cmp34 = _mm_and_si128(cmp3, cmp4);
    const __m128i cmp1234 = _mm_and_si128(cmp12, cmp34);
    return _mm_movemask_epi8(cmp1234) == 0xFFFF;
#else
    return std::memcmp(std::assume_aligned<64>(a), std::assume_aligned<64>(b), 64) == 0;
#endif
  };

  // Writes the logical address a page table entry maps; false if the entry cannot match.
  const auto get_page_index = [mmu](UPTE_Lo pte1, u32 hash, EffectiveAddress* out) -> bool {
    u32 page_index_from_hash = hash ^ pte1.VSID;
    if (pte1.H)
      page_index_from_hash = ~page_index_from_hash;

    // Due to hash masking, the upper bits of page_index_from_hash might not match the actual
    // page index. But these bits fully overlap with the API (abbreviated page index), so we can
    // overwrite these bits with the API from pte1 and thereby get the correct page index.
    //
    // In other words: logical_address.API must be written to after logical_address.page_index!
    EffectiveAddress& logical_address = *out;
    logical_address.offset = 0;
    logical_address.page_index = page_index_from_hash;
    logical_address.API = pte1.API;

    // If the hash mask is large enough that one or more bits specified in pte1.API can also be
    // obtained from page_index_from_hash, check that those bits match.
    const u32 api_mask =
        ((mmu->ppc_state->pagetable_mask & ~mmu->ppc_state->pagetable_base) >> 16) & 0x3f;
    return (pte1.API & api_mask) == ((page_index_from_hash >> 10) & api_mask);
  };

  const auto fixup_shadowed_mappings =
      [mmu, old_page_table, new_page_table](UPTE_Lo pte1, u32 page_table_offset, bool* run_pass_2) {
        DEBUG_ASSERT(pte1.V == 1);

        bool switched_to_secondary = false;

        while (true)
        {
          const u32 big_endian_pte1 = common_swap32(pte1.Hex);
          const u32 pteg_start = common_align_down_u32(page_table_offset, 64);
          const u32 pteg_end = pteg_start + 64;
          for (u32 i = page_table_offset; i < pteg_end; i += 8)
          {
            if (std::memcmp(new_page_table + i, &big_endian_pte1, sizeof(big_endian_pte1)) == 0)
            {
              // We've found a PTE that has V set and has the same logical address as the passed-in
              // PTE. The found PTE was previously skipped over because the passed-in PTE had
              // priority, but the passed-in PTE is being changed, so now we need to re-check the
              // found PTE. This will happen naturally later in the loop that's calling this
              // function, but only if the 8-byte memcmp reports that the PTE has changed.
              // Therefore, if the PTE currently compares equal, change an unused bit in the PTE.
              if (std::memcmp(old_page_table + i, new_page_table + i, 8) == 0)
              {
                UPTE_Hi pte2(common_read_be32(old_page_table + i + 4));
                pte2.reserved_1 = pte2.reserved_1 ^ 1;
                const u32 big_endian_pte2 = common_swap32(pte2.Hex);
                std::memcpy(old_page_table + i + 4, &big_endian_pte2, sizeof(big_endian_pte2));

                if (switched_to_secondary)
                  *run_pass_2 = true;
              }
              // This PTE has priority over any later PTEs we might find, so no need to keep
              // scanning.
              return;
            }
          }

          if (pte1.H == 1)
          {
            // We've scanned the secondary PTEG. Nothing left to do.
            return;
          }
          else
          {
            // We've scanned the primary PTEG. Now let's scan the secondary PTEG.
            pte1.H = 1;
            page_table_offset =
                ((~pteg_start & mmu->ppc_state->pagetable_mask) | mmu->ppc_state->pagetable_base) -
                mmu->ppc_state->pagetable_base;
            switched_to_secondary = true;
          }
        }
      };

  const auto try_add_mapping = [mmu, &get_page_index](UPTE_Lo pte1, UPTE_Hi pte2,
                                                      u32 page_table_offset) {
    EffectiveAddress logical_address;
    if (!get_page_index(pte1, page_table_offset / 64, &logical_address))
      return;

    for (u32 i = 0; i < std::size(mmu->ppc_state->sr); ++i)
    {
      const auto sr = UReg_SR{mmu->ppc_state->sr[i]};
      if (sr.VSID != pte1.VSID || sr.T != 0)
        continue;

      logical_address.SR = i;

      bool host_mapping = true;

      const bool wi = (pte2.WIMG & 0b1100) != 0;
      if (wi)
      {
        // There are quirks related to uncached memory that can't be correctly emulated by fast
        // accesses, so we don't map uncached memory. (However, no software at all is known to
        // trigger these quirks through page address translation, only through block address
        // translation.)
        host_mapping = false;
      }
      else if (mmu->dbat_table[logical_address.Hex >> PowerPC::BAT_INDEX_SHIFT] &
               PowerPC::BAT_MAPPED_BIT)
      {
        // Block address translation takes priority over page address translation.
        host_mapping = false;
      }

      const u32 priority = (page_table_offset % 64 / 8) | (pte1.H << 3);
      const PageMapping page_mapping(pte2.RPN, host_mapping, priority);

      bool added;
      u32* const existing = address_map_get(&mmu->page_mappings, logical_address.Hex, &added);
      if (!existing)
        continue;
      if (added) [[likely]]
      {
        // There's no existing mapping for this logical address. Add a new mapping.
        *existing = page_mapping.Hex;
      }
      else
      {
        PageMapping existing_mapping;
        existing_mapping.Hex = *existing;
        if (existing_mapping.priority < priority)
        {
          // An existing mapping has priority.
          continue;
        }

        // The new mapping has priority over an existing mapping. Replace the existing mapping.
        if (existing_mapping.host_mapping)
          mmu_note_removed_mapping(mmu, logical_address.Hex);
        *existing = page_mapping.Hex;
      }

      // The host mapping is made when a fastmem access first needs it
    }
  };

  bool run_pass_2 = false;

  // Pass 1: Remove old mappings and add new primary (H=0) mappings.
  for (u32 i = 0; i < page_table_size; i += PAGE_TABLE_MIN_SIZE)
  {
    if ((i & mmu->ppc_state->pagetable_mask) != i || (i & mmu->ppc_state->pagetable_base) != 0)
      continue;

    for (u32 j = 0; j < PAGE_TABLE_MIN_SIZE; j += 64)
    {
      if (compare_64_bytes(old_page_table + i + j, new_page_table + i + j)) [[likely]]
        continue;

      for (u32 k = 0; k < 64; k += 8)
      {
        if (std::memcmp(old_page_table + i + j + k, new_page_table + i + j + k, 8) == 0) [[likely]]
          continue;

        // Remove old mappings.
        UPTE_Lo old_pte1(common_read_be32(old_page_table + i + j + k));
        if (old_pte1.V)
        {
          const u32 priority = (k / 8) | (old_pte1.H << 3);
          EffectiveAddress logical_address;
          if (!get_page_index(old_pte1, (i + j) / 64, &logical_address))
            continue;

          for (u32 l = 0; l < std::size(mmu->ppc_state->sr); ++l)
          {
            const auto sr = UReg_SR{mmu->ppc_state->sr[l]};
            if (sr.VSID != old_pte1.VSID || sr.T != 0)
              continue;

            logical_address.SR = l;

            const u32* const existing = address_map_find(&mmu->page_mappings, logical_address.Hex);
            PageMapping existing_mapping;
            if (existing)
              existing_mapping.Hex = *existing;
            if (existing && priority == existing_mapping.priority)
            {
              if (existing_mapping.host_mapping)
                mmu_note_removed_mapping(mmu, logical_address.Hex);
              address_map_erase(&mmu->page_mappings, logical_address.Hex);

              // It's unlikely but possible that this was shadowing another PTE that's using the
              // same logical address but has a lower priority. If this happens, we must make sure
              // that we don't skip over that other PTE because of the 8-byte memcmp.
              fixup_shadowed_mappings(old_pte1, i + j + k, &run_pass_2);
            }
          }
        }

        // Add new primary (H=0) mappings.
        UPTE_Lo new_pte1(common_read_be32(new_page_table + i + j + k));
        UPTE_Hi new_pte2(common_read_be32(new_page_table + i + j + k + 4));
        if (new_pte1.V)
        {
          if (new_pte1.H)
          {
            run_pass_2 = true;
            continue;
          }

          try_add_mapping(new_pte1, new_pte2, i + j + k);
        }

        // Update our copy of the page table.
        std::memcpy(old_page_table + i + j + k, new_page_table + i + j + k, 8);
      }
    }
  }

  // Pass 2: Add new secondary (H=1) mappings. This is a separate pass because before we can process
  // whether a mapping should be added, we first need to check all PTEs that have equal or higher
  // priority to see if their mappings should be removed. For adding primary mappings, this ordering
  // comes naturally from doing a linear scan of the page table from start to finish. But for adding
  // secondary mappings, the primary PTEG that has priority over a given secondary PTEG is in the
  // other half of the page table, so we need more than one pass through the page table. But most of
  // the time, there are no secondary mappings, letting us skip the second pass.
  if (run_pass_2) [[unlikely]]
  {
    for (u32 i = 0; i < page_table_size; i += PAGE_TABLE_MIN_SIZE)
    {
      if ((i & mmu->ppc_state->pagetable_mask) != i || (i & mmu->ppc_state->pagetable_base) != 0)
        continue;

      for (u32 j = 0; j < PAGE_TABLE_MIN_SIZE; j += 64)
      {
        if (compare_64_bytes(old_page_table + i + j, new_page_table + i + j)) [[likely]]
          continue;

        for (u32 k = 0; k < 64; k += 8)
        {
          if (std::memcmp(old_page_table + i + j + k, new_page_table + i + j + k, 8) == 0)
              [[likely]]
          {
            continue;
          }

          UPTE_Lo new_pte1(common_read_be32(new_page_table + i + j + k));
          UPTE_Hi new_pte2(common_read_be32(new_page_table + i + j + k + 4));

          // We don't need to check new_pte1.V and new_pte1.H. If the memcmp above returned nonzero,
          // pass 1 must have skipped running memcpy, which only happens if V and H are both set.
          DEBUG_ASSERT(new_pte1.V == 1);
          DEBUG_ASSERT(new_pte1.H == 1);
          try_add_mapping(new_pte1, new_pte2, i + j + k);

          std::memcpy(old_page_table + i + j + k, new_page_table + i + j + k, 8);
        }
      }
    }
  }

  mmu_apply_mapping_changes(mmu);
}

static void mmu_note_removed_mapping(mmu_t* mmu, u32 logical_address)
{
  if (mmu->num_removed_mappings == mmu->removed_mappings_capacity)
  {
    const u32 capacity = mmu->removed_mappings_capacity ? mmu->removed_mappings_capacity * 2 : 1024;
    u32* const grown =
        static_cast<u32*>(std::realloc(mmu->removed_mappings, capacity * sizeof(u32)));
    if (!grown)
      return;
    mmu->removed_mappings = grown;
    mmu->removed_mappings_capacity = capacity;
  }
  mmu->removed_mappings[mmu->num_removed_mappings++] = logical_address;
}

static int CompareAddresses(const void* a, const void* b)
{
  const u32 x = *static_cast<const u32*>(a);
  const u32 y = *static_cast<const u32*>(b);
  return x < y ? -1 : x > y ? 1 : 0;
}

static void mmu_apply_mapping_changes(mmu_t* mmu)
{
  u32 i, n;

  if (mmu->num_removed_mappings)
  {
    // in address order, each once
    std::qsort(mmu->removed_mappings, mmu->num_removed_mappings, sizeof(u32), CompareAddresses);
    n = 1;
    for (i = 1; i < mmu->num_removed_mappings; i++)
    {
      if (mmu->removed_mappings[i] != mmu->removed_mappings[n - 1])
        mmu->removed_mappings[n++] = mmu->removed_mappings[i];
    }
    mem_remove_page_table_mappings(mmu->memory, mmu->removed_mappings, n);
  }
}

void mmu_page_table_updated_from_jit(mmu_t* mmu)
{
  mmu_page_table_updated(mmu);
}

/* Whether the data TLB's entry for the address, just translated, has C set */
static bool DataTLBChanged(const PowerPC::PowerPCState& ppc_state, u32 vpa, u32 vsid)
{
  const u32 tag = vpa >> HW_PAGE_INDEX_SHIFT;
  const TLBEntry& tlbe = ppc_state.tlb[PowerPC::DATA_TLB_INDEX][tag & HW_PAGE_INDEX_MASK];
  int way;
  for (way = 0; way < 2; way++)
  {
    if (tlbe.tag[way] == tag && tlbe.vsid[way] == vsid)
      return UPTE_Hi(tlbe.pte[way]).C != 0;
  }
  return false;
}

/* A fastmem access faulted at the effective address. A page the page table maps, and may have a
 * host mapping, gets it here, the first time fastmem needs it: as a read there leaves it, R set,
 * to write through if C is set too; one read only, as a write does, C set. True, the access can
 * run again as it is; false for anything else, which the access's slow path is for, missing set
 * when the page table maps nothing there: the game is yet to map the page, after which the same
 * access can be fast. */
bool mmu_map_page_for_fastmem_fault(mmu_t* mmu, u32 address, bool* missing)
{
  const u32 page = address & ~static_cast<u32>(HW_PAGE_MASK);
  const u32* mapping;
  PageMapping page_mapping;
  bool mapped, writeable = false, wi = false;

  *missing = false;
  if (!mmu->ppc_state->msr.DR || mmu->ppc_state->pagetable_update_pending ||
      (mmu->dbat_table[address >> PowerPC::BAT_INDEX_SHIFT] & PowerPC::BAT_MAPPED_BIT))
    return false;
  mapping = address_map_find(&mmu->page_mappings, page);
  if (!mapping)
  {
    *missing = true;
    return false;
  }
  page_mapping.Hex = *mapping;
  if (!page_mapping.host_mapping)
    return false;

  mapped = mem_is_page_table_mapped(mmu->memory, page, &writeable);
  if (mapped && writeable)
    return false;
  const TranslateAddressResult result =
      mapped ?
          mmu_translate_page_address<XCheckTLBFlag::Write>(mmu, EffectiveAddress{address}, &wi) :
          mmu_translate_page_address<XCheckTLBFlag::Read>(mmu, EffectiveAddress{address}, &wi);
  if (result.result != TranslateAddressResultEnum::PAGE_TABLE_TRANSLATED || wi ||
      (result.address >> 12) != page_mapping.RPN)
    return false;
  /* each time, a mapping or a writeable one more: never the same fault again */
  mem_add_page_table_mapping(
      mmu->memory, page, result.address & ~static_cast<u32>(HW_PAGE_MASK),
      mapped || DataTLBChanged((*mmu->ppc_state), address,
                               UReg_SR{mmu->ppc_state->sr[EffectiveAddress{address}.SR]}.VSID));
  return mem_is_page_table_mapped(mmu->memory, page, &writeable) && (!mapped || writeable);
}

// Page Address Translation
template <const XCheckTLBFlag flag>
static TranslateAddressResult mmu_translate_page_address(mmu_t* mmu, const EffectiveAddress address,
                                                         bool* wi)
{
  const auto sr = UReg_SR{mmu->ppc_state->sr[address.SR]};
  const u32 VSID = sr.VSID;  // 24 bit

  // TLB cache
  // This catches 99%+ of lookups in practice, so the actual page table entry code below doesn't
  // benefit much from optimization.
  u32 translated_address = 0;
  const TLBLookupResult res =
      LookupTLBPageAddress((*mmu->ppc_state), flag, address.Hex, VSID, &translated_address, wi);
  if (res == TLBLookupResult::Found)
  {
    return TranslateAddressResult{TranslateAddressResultEnum::PAGE_TABLE_TRANSLATED,
                                  translated_address};
  }

  if (sr.T != 0)
    return TranslateAddressResult{TranslateAddressResultEnum::DIRECT_STORE_SEGMENT, 0};

  // TODO: Handle KS/KP segment register flags.

  // No-execute segment register flag.
  if ((flag == XCheckTLBFlag::Opcode || flag == XCheckTLBFlag::OpcodeNoException) && sr.N != 0)
  {
    return TranslateAddressResult{TranslateAddressResultEnum::PAGE_FAULT, 0};
  }

  const u32 offset = address.offset;          // 12 bit
  const u32 page_index = address.page_index;  // 16 bit
  const u32 api = address.API;                //  6 bit (part of page_index)

  // hash function no 1 "xor" .360
  u32 hash = (VSID ^ page_index);

  UPTE_Lo pte1;
  pte1.VSID = VSID;
  pte1.API = api;
  pte1.V = 1;

  for (int hash_func = 0; hash_func < 2; hash_func++)
  {
    // hash function no 2 "not" .360
    if (hash_func == 1)
    {
      hash = ~hash;
      pte1.H = 1;
    }

    u32 pteg_addr = ((hash << 6) & mmu->ppc_state->pagetable_mask) | mmu->ppc_state->pagetable_base;

    for (int i = 0; i < 8; i++, pteg_addr += 8)
    {
      constexpr XCheckTLBFlag pte_read_flag =
          IsNoExceptionFlag(flag) ? XCheckTLBFlag::NoException : XCheckTLBFlag::Read;
      const u32 pteg = mmu_read_from_hardware<pte_read_flag, u32, true>(mmu, pteg_addr);

      if (pte1.Hex == pteg)
      {
        UPTE_Hi pte2(mmu_read_from_hardware<pte_read_flag, u32, true>(mmu, pteg_addr + 4));
        const UPTE_Hi old_pte2 = pte2;

        // set the access bits
        switch (flag)
        {
        case XCheckTLBFlag::NoException:
        case XCheckTLBFlag::OpcodeNoException:
          break;
        case XCheckTLBFlag::Read:
          pte2.R = 1;
          break;
        case XCheckTLBFlag::Write:
          pte2.R = 1;
          pte2.C = 1;
          break;
        case XCheckTLBFlag::Opcode:
          pte2.R = 1;
          break;
        }

        if (!IsNoExceptionFlag(flag) && pte2.Hex != old_pte2.Hex)
        {
          mem_write_u32(mmu->memory, pte2.Hex, pteg_addr + 4);

          const u32 page_logical_address = address.Hex & ~HW_PAGE_MASK;
          const u32* const mapping = address_map_find(&mmu->page_mappings, page_logical_address);
          if (mapping)
          {
            const u32 priority = (pteg_addr % 64 / 8) | (pte1.H << 3);
            if (*mapping == PageMapping(pte2.RPN, true, priority).Hex)
            {
              const u32 swapped_pte1 = common_read_be32(reinterpret_cast<u8*>(&pte1));
              std::memcpy(mmu->page_table.data + pteg_addr - mmu->ppc_state->pagetable_base,
                          &swapped_pte1, sizeof(swapped_pte1));

              const u32 swapped_pte2 = common_read_be32(reinterpret_cast<u8*>(&pte2));
              std::memcpy(mmu->page_table.data + pteg_addr + 4 - mmu->ppc_state->pagetable_base,
                          &swapped_pte2, sizeof(swapped_pte2));

              /* a host mapping the page has is one to write through from now on; it gets one
               * when a fastmem access first needs it */
              bool writeable = false;
              if (pte2.C &&
                  mem_is_page_table_mapped(mmu->memory, page_logical_address, &writeable) &&
                  !writeable)
              {
                mem_add_page_table_mapping(mmu->memory, page_logical_address, pte2.RPN << 12, true);
              }
            }
          }
        }

        // We already updated the TLB entry if this was caused by a C bit.
        if (res != TLBLookupResult::UpdateC)
          UpdateTLBEntry((*mmu->ppc_state), flag, pte2, address.Hex, VSID);

        *wi = (pte2.WIMG & 0b1100) != 0;

        return TranslateAddressResult{TranslateAddressResultEnum::PAGE_TABLE_TRANSLATED,
                                      (pte2.RPN << 12) | offset};
      }
    }
  }
  return TranslateAddressResult{TranslateAddressResultEnum::PAGE_FAULT, 0};
}

static void mmu_update_bats(mmu_t* mmu, BatTable& bat_table, u32 base_spr)
{
  // TODO: Separate BATs for MSR.PR==0 and MSR.PR==1
  // TODO: Handle PP settings.
  // TODO: Check how hardware reacts to overlapping BATs (including
  // BATs which should cause a DSI).
  // TODO: Check how hardware reacts to invalid BATs (bad mask etc).
  for (int i = 0; i < 4; ++i)
  {
    const u32 spr = base_spr + i * 2;
    const UReg_BAT_Up batu{mmu->ppc_state->spr[spr]};
    const UReg_BAT_Lo batl{mmu->ppc_state->spr[spr + 1]};
    if (batu.VS == 0 && batu.VP == 0)
      continue;

    if ((batu.BEPI & batu.BL) != 0)
    {
      // With a valid BAT, the simplest way to match is
      // (input & ~BL_mask) == BEPI. For now, assume it's
      // implemented this way for invalid BATs as well.
      WARN_LOG(POWERPC, "Bad BAT setup: BEPI overlaps BL");
    }
    if ((batl.BRPN & batu.BL) != 0)
    {
      // With a valid BAT, the simplest way to translate is
      // (input & BL_mask) | BRPN_address. For now, assume it's
      // implemented this way for invalid BATs as well.
      WARN_LOG(POWERPC, "Bad BAT setup: BPRN overlaps BL");
    }
    if (!common_is_low_mask(batu.BL))
    {
      // With a valid BAT, the simplest way of masking is
      // (input & ~BL_mask) for matching and (input & BL_mask) for
      // translation. For now, assume it's implemented this way for
      // invalid BATs as well.
      WARN_LOG(POWERPC, "Bad BAT setup: invalid mask in BL");
    }
    for (u32 j = 0; j <= batu.BL; ++j)
    {
      // Enumerate all bit-patterns which fit within the given mask.
      if ((j & batu.BL) == j)
      {
        // This bit is a little weird: if BRPN & j != 0, we end up with
        // a strange mapping. Need to check on hardware.
        u32 physical_address = (batl.BRPN | j) << BAT_INDEX_SHIFT;
        u32 virtual_address = (batu.BEPI | j) << BAT_INDEX_SHIFT;

        // BAT_MAPPED_BIT is whether the translation is valid
        // BAT_PHYSICAL_BIT is whether we can use the fastmem arena
        // BAT_WI_BIT is whether either W or I (of WIMG) is set
        u32 valid_bit = BAT_MAPPED_BIT;

        const bool wi = (batl.WIMG & 0b1100) != 0;
        if (wi)
          valid_bit |= BAT_WI_BIT;

        // Enable fastmem mappings for cached memory. There are quirks related to uncached memory
        // that can't be correctly emulated by fast accesses, so we don't map uncached memory.
        // (No normal games are known to rely on the quirks, though.)
        if (!wi)
        {
          if (mmu->memory->fake_vmem && (physical_address & 0xFE000000) == 0x7E000000)
          {
            valid_bit |= BAT_PHYSICAL_BIT;
          }
          else if (physical_address < mmu->memory->ram_size_real)
          {
            valid_bit |= BAT_PHYSICAL_BIT;
          }
          else if (mmu->memory->exram && physical_address >> 28 == 0x1 &&
                   (physical_address & 0x0FFFFFFF) < mmu->memory->exram_size_real)
          {
            valid_bit |= BAT_PHYSICAL_BIT;
          }
          else if (physical_address >> 28 == 0xE &&
                   physical_address < 0xE0000000 + mmu->memory->l1_cache_size)
          {
            valid_bit |= BAT_PHYSICAL_BIT;
          }
        }

        // (BEPI | j) == (BEPI & ~BL) | (j & BL).
        bat_table[virtual_address >> BAT_INDEX_SHIFT] = physical_address | valid_bit;
      }
    }
  }
}

static void mmu_update_fake_mmu_bat(mmu_t* mmu, BatTable& bat_table, u32 start_addr)
{
  for (u32 i = 0; i < (0x10000000 >> BAT_INDEX_SHIFT); ++i)
  {
    // Map from 0x4XXXXXXX or 0x7XXXXXXX to the range
    // [0x7E000000,0x80000000).
    u32 e_address = i + (start_addr >> BAT_INDEX_SHIFT);
    u32 p_address = 0x7E000000 | (i << BAT_INDEX_SHIFT & mmu->memory->fakevmem_mask);
    bat_table[e_address] = p_address | BAT_MAPPED_BIT | BAT_PHYSICAL_BIT;
  }
}

void mmu_dbat_updated(mmu_t* mmu, bool flush)
{
  memset(mmu->dbat_table, 0, sizeof(mmu->dbat_table));
  mmu_update_bats(mmu, mmu->dbat_table, SPR_DBAT0U);
  bool extended_bats = mmu->system->IsWii() && HID4((*mmu->ppc_state)).SBE;
  if (extended_bats)
    mmu_update_bats(mmu, mmu->dbat_table, SPR_DBAT4U);
  if (mmu->memory->fake_vmem)
  {
    // In Fake-MMU mode, insert some extra entries into the BAT tables.
    mmu_update_fake_mmu_bat(mmu, mmu->dbat_table, 0x40000000);
    mmu_update_fake_mmu_bat(mmu, mmu->dbat_table, 0x70000000);
  }

#ifndef _ARCH_32
  mem_update_dbat_mappings(mmu->memory, mmu->dbat_table);

  // Calling UpdateDBATMappings removes all fastmem page table mappings, so we have to recreate
  // them. We need to go through them anyway because there may have been a change in which DBATs
  // are shadowing which page table mappings.
  if (mmu->page_table.size)
    mmu_reload_page_table(mmu);
#endif

  // IsOptimizable*Address and dcbz depends on the BAT mapping, so we need a flush here.
  if (flush)
    jiti_clear_safe(mmu->system->GetJitInterface());
}

void mmu_ibat_updated(mmu_t* mmu, bool flush)
{
  memset(mmu->ibat_table, 0, sizeof(mmu->ibat_table));
  mmu_update_bats(mmu, mmu->ibat_table, SPR_IBAT0U);
  bool extended_bats = mmu->system->IsWii() && HID4((*mmu->ppc_state)).SBE;
  if (extended_bats)
    mmu_update_bats(mmu, mmu->ibat_table, SPR_IBAT4U);
  if (mmu->memory->fake_vmem)
  {
    // In Fake-MMU mode, insert some extra entries into the BAT tables.
    mmu_update_fake_mmu_bat(mmu, mmu->ibat_table, 0x40000000);
    mmu_update_fake_mmu_bat(mmu, mmu->ibat_table, 0x70000000);
  }
  if (flush)
    jiti_clear_safe(mmu->system->GetJitInterface());
}

// Translate effective address using BAT or PAT.  Returns 0 if the address cannot be translated.
// Through the hardware looks up BAT and TLB in parallel, BAT is used first if available.
// So we first check if there is a matching BAT entry, else we look for the TLB in
// mmu_translate_page_address(mmu).
template <const XCheckTLBFlag flag>
static TranslateAddressResult mmu_translate_address(mmu_t* mmu, u32 address)
{
  bool wi = false;

  if (TranslateBatAddress(IsOpcodeFlag(flag) ? mmu->ibat_table : mmu->dbat_table, &address, &wi))
    return TranslateAddressResult{TranslateAddressResultEnum::BAT_TRANSLATED, address, wi};

  return mmu_translate_page_address<flag>(mmu, EffectiveAddress{address}, &wi);
}

void mmu_clear_dcache_line_from_jit(mmu_t* mmu, u32 address)
{
  mmu_clear_dcache_line(mmu, address);
}

u32 mmu_read_u8_from_jit(mmu_t* mmu, u32 address)
{
  return mmu_read_u8(mmu, address);
}

u32 mmu_read_u16_from_jit(mmu_t* mmu, u32 address)
{
  return mmu_read_u16(mmu, address);
}

u32 mmu_read_u32_from_jit(mmu_t* mmu, u32 address)
{
  return mmu_read_u32(mmu, address);
}

u64 mmu_read_u64_from_jit(mmu_t* mmu, u32 address)
{
  return mmu_read_u64(mmu, address);
}

void mmu_write_u8_from_jit(mmu_t* mmu, u32 var, u32 address)
{
  mmu_write_u8(mmu, var, address);
}

void mmu_write_u16_from_jit(mmu_t* mmu, u32 var, u32 address)
{
  mmu_write_u16(mmu, var, address);
}

void mmu_write_u32_from_jit(mmu_t* mmu, u32 var, u32 address)
{
  mmu_write_u32(mmu, var, address);
}

void mmu_write_u64_from_jit(mmu_t* mmu, u64 var, u32 address)
{
  mmu_write_u64(mmu, var, address);
}

void mmu_write_u16_swap_from_jit(mmu_t* mmu, u32 var, u32 address)
{
  mmu_write_u16_swap(mmu, var, address);
}

void mmu_write_u32_swap_from_jit(mmu_t* mmu, u32 var, u32 address)
{
  mmu_write_u32_swap(mmu, var, address);
}

void mmu_write_u64_swap_from_jit(mmu_t* mmu, u64 var, u32 address)
{
  mmu_write_u64_swap(mmu, var, address);
}
