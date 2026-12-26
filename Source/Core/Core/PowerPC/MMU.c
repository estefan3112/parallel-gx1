/* Copyright 2003 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Some of the code in this file was originally based on PearPC, though it has been modified since.
 * We have been given permission by the author to re-license the code under GPLv2+.
 *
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

#include <stdlib.h>
#include <string.h>

#include <retro_inline.h>
#include <retro_miscellaneous.h>

#ifdef _M_X86_64
#include <emmintrin.h>
#endif

#include "Common/Align.h"
#include "Common/BitUtils.h"
#include "Common/Inline.h"
#include "Common/Logging/LogC.h"
#include "Common/MemoryUtil.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/HW/CPU.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/PowerPC/JitInterface.h"
#include "VideoCommon/EFBInterface.h"

#define REMOVED_MAPPINGS_START 16384u
#define PAGE_TABLE_MIN_SIZE 0x10000u
/* A group of page table entries (PTEG) and one entry, in bytes */
#define PTEG_SIZE 64u
#define PTE_SIZE 8u

#define ALERT false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__
#define PPC_WARNING COMMON_LOG_LWARNING, COMMON_LOG_POWERPC, __FILE__, __LINE__

/* What an access is checked and refused as. The host's raise no exception, and leave the TLB, the
 * page table and the MMIO registers alone. */
enum access
{
   ACCESS_READ,
   ACCESS_WRITE,
   ACCESS_OPCODE,
   ACCESS_HOST,
   ACCESS_HOST_OPCODE
};

#define IS_OPCODE(access) ((access) == ACCESS_OPCODE || (access) == ACCESS_HOST_OPCODE)
#define IS_HOST(access) ((access) == ACCESS_HOST || (access) == ACCESS_HOST_OPCODE)

enum translation_result
{
   TRANSLATED_BAT,
   TRANSLATED_PAGE,
   DIRECT_STORE_SEGMENT,
   PAGE_FAULT
};

typedef struct translation
{
   u32 address;
   u8 result; /* enum translation_result */
   bool wi;   /* the memory is either write-through or cache-inhibited */
} translation_t;

#define IS_TRANSLATED(translation) ((translation).result <= TRANSLATED_PAGE)

/* The parts of an effective address */
#define SEGMENT_OF(address) ((address) >> 28)
#define PAGE_INDEX_OF(address) ((address) >> 12 & 0xffffu)
#define API_OF(address) ((address) >> 22 & 0x3fu) /* the top of the page index */
#define OFFSET_OF(address) ((address) & PPC_HW_PAGE_MASK)

/* A page's mapping, in page_mappings: where its entry is (a small number wins over a larger one),
 * whether the host may map it, and the physical address of the page */
#define MAPPING_PRIORITY_MASK 0x7ffu
#define MAPPING_HOST 0x800u
#define MAPPING_OF(rpn, host, priority) \
   ((u32)(rpn) << 12 | ((host) ? MAPPING_HOST : 0) | (priority))
#define PRIORITY_OF(offset, h) (((offset) % PTEG_SIZE) / PTE_SIZE | (u32)(h) << 3)

/* Of WIMG, W and I */
#define IS_WI(wimg) (((wimg) & 0xcu) != 0)

static u32 rotate_right(u32 value, u32 bits)
{
   bits &= 31;
   return bits ? value >> bits | value << (32 - bits) : value;
}

/* ---- Itself */

void mmu_construct(mmu_t *mmu, core_system_t *system, memory_manager_t *memory,
      power_pc_t *power_pc)
{
   memset(mmu, 0, sizeof(*mmu));
   mmu->system    = system;
   mmu->memory    = memory;
   mmu->power_pc  = power_pc;
   mmu->ppc_state = &power_pc->ppc_state;
   address_map_init(&mmu->page_mappings, 16384);

   /* room for the mappings a whole page table's update removes at once, made with the MMU */
   mmu->removed_mappings = (u32*)malloc(REMOVED_MAPPINGS_START * sizeof(u32));
   if (mmu->removed_mappings)
      mmu->removed_mappings_capacity = REMOVED_MAPPINGS_START;
}

void mmu_destroy(mmu_t *mmu)
{
   address_map_free(&mmu->page_mappings);
   free(mmu->removed_mappings);
   common_free_aligned_memory(mmu->page_table.data);
   common_free_aligned_memory(mmu->temp_page_table.data);
}

static void resize_page_table(mmu_page_table_t *table, u32 size)
{
   if (size > table->capacity)
   {
      u8 *const data = (u8*)common_allocate_aligned_memory(size, 16);
      common_free_aligned_memory(table->data);
      table->data     = data;
      table->capacity = data ? size : 0;
      if (!data)
         size = 0;
   }
   if (size)
      memset(table->data, 0, size);
   table->size = size;
}

/* ---- The page table's mappings, for fastmem */

static void note_removed_mapping(mmu_t *mmu, u32 address)
{
   if (mmu->num_removed_mappings == mmu->removed_mappings_capacity)
   {
      const u32 capacity = mmu->removed_mappings_capacity ? mmu->removed_mappings_capacity * 2
         : 1024;
      u32 *const grown   = (u32*)realloc(mmu->removed_mappings, capacity * sizeof(u32));
      if (!grown)
         return;
      mmu->removed_mappings          = grown;
      mmu->removed_mappings_capacity = capacity;
   }
   mmu->removed_mappings[mmu->num_removed_mappings++] = address;
}

static int compare_addresses(const void *a, const void *b)
{
   const u32 x = *(const u32*)a;
   const u32 y = *(const u32*)b;
   return x < y ? -1 : x > y;
}

static void apply_removed_mappings(mmu_t *mmu)
{
   u32 *const removed = mmu->removed_mappings;
   u32 i, n;

   if (!mmu->num_removed_mappings)
      return;
   /* in address order, each once */
   qsort(removed, mmu->num_removed_mappings, sizeof(u32), compare_addresses);
   n = 1;
   for (i = 1; i < mmu->num_removed_mappings; i++)
   {
      if (removed[i] != removed[n - 1])
         removed[n++] = removed[i];
   }
   mem_remove_page_table_mappings(mmu->memory, removed, n);
}

static bool is_pteg_same(const u8 *a, const u8 *b)
{
#ifdef _M_X86_64
   /* MSVC (x64) doesn't want to optimize the memcmp call. This has a large performance impact
    * in GameCube games that use page tables. */
   unsigned i;
   __m128i same = _mm_set1_epi8(-1);
   for (i = 0; i < PTEG_SIZE; i += 16)
   {
      same = _mm_and_si128(same, _mm_cmpeq_epi8(_mm_load_si128((const __m128i*)(a + i)),
            _mm_load_si128((const __m128i*)(b + i))));
   }
   return _mm_movemask_epi8(same) == 0xffff;
#else
   return !memcmp(a, b, PTEG_SIZE);
#endif
}

/* The address that an entry in the group of that number maps, but for its segment; false if the
 * entry cannot match */
static bool get_mapped_address(const mmu_t *mmu, UPTE_Lo pte1, u32 group, u32 *address)
{
   /* If the hash mask is large enough that some of the bits in the API can also be obtained from
    * the hash, those must match */
   const u32 api_mask = (mmu->ppc_state->pagetable_mask & ~mmu->ppc_state->pagetable_base) >> 16
      & 0x3f;
   u32 page_index     = group ^ pte1.VSID;
   if (pte1.H)
      page_index = ~page_index;

   /* Due to hash masking, the upper bits of page_index might not match the actual page index. But
    * these bits fully overlap with the API (abbreviated page index), which is used for them. */
   *address = (page_index & 0x3ff) << 12 | (u32)pte1.API << 22;
   return (pte1.API & api_mask) == (page_index >> 10 & api_mask);
}

/* An entry that hid others for the same page is gone: the next one in its place is looked for,
 * and changed in our copy where it compares equal, so that the update comes to it */
static void uncover_mapping(mmu_t *mmu, const u8 *new_table, UPTE_Lo pte1, u32 offset,
      bool *run_pass_2)
{
   u8 *const old_table = mmu->page_table.data;
   const u32 mask      = mmu->ppc_state->pagetable_mask;
   const u32 base      = mmu->ppc_state->pagetable_base;
   bool is_secondary   = false;

   for (;;)
   {
      const u32 group = offset & ~(PTEG_SIZE - 1);
      for (; offset < group + PTEG_SIZE; offset += PTE_SIZE)
      {
         if (common_read_be32(new_table + offset) != pte1.Hex)
            continue;
         if (!memcmp(old_table + offset, new_table + offset, PTE_SIZE))
         {
            old_table[offset + 7] ^= 4; /* a bit nothing uses */
            if (is_secondary)
               *run_pass_2 = true;
         }
         /* This PTE has priority over any later PTEs we might find */
         return;
      }
      if (pte1.H)
         return;
      /* the primary group is done: now the secondary one */
      pte1.H       = 1;
      offset       = ((~group & mask) | base) - base;
      is_secondary = true;
   }
}

static void add_mapping(mmu_t *mmu, UPTE_Lo pte1, UPTE_Hi pte2, u32 offset)
{
   const u32 priority = PRIORITY_OF(offset, pte1.H);
   u32 page, i;

   if (!get_mapped_address(mmu, pte1, offset / PTEG_SIZE, &page))
      return;

   for (i = 0; i < ARRAY_SIZE(mmu->ppc_state->sr); i++)
   {
      const u32 address = page | i << 28;
      UReg_SR sr;
      u32 *mapping;
      bool added, host;

      sr.Hex = mmu->ppc_state->sr[i];
      if (sr.VSID != pte1.VSID || sr.T)
         continue;

      /* There are quirks related to uncached memory that can't be correctly emulated by fast
       * accesses, so we don't map uncached memory. (However, no software at all is known to
       * trigger these quirks through page address translation, only through block address
       * translation.) And block address translation takes priority over page address
       * translation. */
      host    = !IS_WI(pte2.WIMG)
         && !(mmu->dbat_table[address >> PPC_BAT_INDEX_SHIFT] & PPC_BAT_MAPPED_BIT);
      mapping = address_map_get(&mmu->page_mappings, address, &added);
      if (!mapping)
         continue;
      if (!added)
      {
         if ((*mapping & MAPPING_PRIORITY_MASK) < priority)
            continue;
         /* The new mapping replaces the existing one */
         if (*mapping & MAPPING_HOST)
            note_removed_mapping(mmu, address);
      }
      /* The host mapping is made when a fastmem access first needs it */
      *mapping = MAPPING_OF(pte2.RPN, host, priority);
   }
}

static void remove_mapping(mmu_t *mmu, const u8 *new_table, UPTE_Lo pte1, u32 offset,
      bool *run_pass_2)
{
   const u32 priority = PRIORITY_OF(offset, pte1.H);
   u32 page, i;

   if (!get_mapped_address(mmu, pte1, offset / PTEG_SIZE, &page))
      return;

   for (i = 0; i < ARRAY_SIZE(mmu->ppc_state->sr); i++)
   {
      const u32 address = page | i << 28;
      const u32 *mapping;
      UReg_SR sr;

      sr.Hex = mmu->ppc_state->sr[i];
      if (sr.VSID != pte1.VSID || sr.T)
         continue;
      mapping = address_map_find(&mmu->page_mappings, address);
      if (!mapping || (*mapping & MAPPING_PRIORITY_MASK) != priority)
         continue;
      if (*mapping & MAPPING_HOST)
         note_removed_mapping(mmu, address);
      address_map_erase(&mmu->page_mappings, address);
      uncover_mapping(mmu, new_table, pte1, offset, run_pass_2);
   }
}

/* The entries of a group that changed. The first pass removes the old mappings and adds the new
 * primary (H=0) ones; the second adds what the first left, the secondary ones. */
static void update_group(mmu_t *mmu, const u8 *new_table, u32 group, bool is_pass_2,
      bool *run_pass_2)
{
   u8 *const old_table = mmu->page_table.data;
   u32 offset;

   for (offset = group; offset < group + PTEG_SIZE; offset += PTE_SIZE)
   {
      UPTE_Lo pte1;

      if (!memcmp(old_table + offset, new_table + offset, PTE_SIZE))
         continue;
      if (!is_pass_2)
      {
         pte1.Hex = common_read_be32(old_table + offset);
         if (pte1.V)
            remove_mapping(mmu, new_table, pte1, offset, run_pass_2);
      }

      pte1.Hex = common_read_be32(new_table + offset);
      if (pte1.V)
      {
         UPTE_Hi pte2;
         if (pte1.H && !is_pass_2)
         {
            *run_pass_2 = true;
            continue;
         }
         pte2.Hex = common_read_be32(new_table + offset + 4);
         add_mapping(mmu, pte1, pte2, offset);
      }
      /* Update our copy of the page table */
      memcpy(old_table + offset, new_table + offset, PTE_SIZE);
   }
}

static void update_groups(mmu_t *mmu, const u8 *new_table, u32 size, bool is_pass_2,
      bool *run_pass_2)
{
   const u32 mask = mmu->ppc_state->pagetable_mask;
   const u32 base = mmu->ppc_state->pagetable_base;
   u32 part, group;

   for (part = 0; part < size; part += PAGE_TABLE_MIN_SIZE)
   {
      if ((part & mask) != part || (part & base) != 0)
         continue;
      for (group = part; group < part + PAGE_TABLE_MIN_SIZE; group += PTEG_SIZE)
      {
         if (!is_pteg_same(mmu->page_table.data + group, new_table + group))
            update_group(mmu, new_table, group, is_pass_2, run_pass_2);
      }
   }
}

static void clear_page_table(mmu_t *mmu)
{
   /* If we've skipped processing any update to the page table, we need to remove all host
    * mappings, because we don't know which of them are still valid. */
   mem_remove_all_page_table_mappings(mmu->memory);

   /* Because we removed host mappings, incremental updates won't work correctly.
    * Start over from scratch. */
   address_map_clear(&mmu->page_mappings);
   mmu->page_table.size = 0;
}

/* PowerPC's priority order for PTEs that have the same logical address is as follows:
 *
 * * Primary PTEs (H=0) take priority over secondary PTEs (H=1).
 * * If two PTEs have equal H values, they must be in the same PTEG due to how the hash
 *   incorporates the logical address and H. The PTE located first in the PTEG takes priority.
 *
 * Before a mapping can be added, all PTEs that have equal or higher priority must have been
 * checked to see if their mappings should be removed. For primary mappings, this ordering comes
 * naturally from a linear scan of the page table. But the primary PTEG that has priority over a
 * given secondary PTEG is in the other half of the page table, so secondary mappings take a pass
 * of their own. Most of the time, there are none. */
static void update_page_table(mmu_t *mmu, const u8 *new_table, u32 size)
{
   bool run_pass_2 = false;

   if (size % PAGE_TABLE_MIN_SIZE != 0)
   {
      /* Should only happen if a maliciously crafted savestate was loaded */
      common_msg_alert(ALERT, "Impossible page table size %u", (unsigned)size);
      clear_page_table(mmu);
      return;
   }

   mmu->num_removed_mappings = 0;
   if (mmu->page_table.size != size)
   {
      mem_remove_all_page_table_mappings(mmu->memory);
      address_map_clear(&mmu->page_mappings);
      resize_page_table(&mmu->page_table, size);
      if (mmu->page_table.size != size)
      {
         common_msg_alert(ALERT, "Out of memory for a page table of %u bytes", (unsigned)size);
         return;
      }
   }

   update_groups(mmu, new_table, size, false, &run_pass_2);
   if (run_pass_2)
      update_groups(mmu, new_table, size, true, &run_pass_2);
   apply_removed_mappings(mmu);
}

/* Our copy of the page table, gone through as new */
static void reload_page_table(mmu_t *mmu)
{
   const mmu_page_table_t old_table = mmu->page_table;

   address_map_clear(&mmu->page_mappings);

   /* the old table becomes the one to apply, against an empty one */
   mmu->page_table      = mmu->temp_page_table;
   mmu->page_table.size = 0;
   mmu->temp_page_table = old_table;

   if (jiti_wants_page_table_mappings(core_system_jit_interface(mmu->system)))
      update_page_table(mmu, mmu->temp_page_table.data, mmu->temp_page_table.size);
   else
      mem_remove_all_page_table_mappings(mmu->memory);
}

void mmu_page_table_updated(mmu_t *mmu)
{
   ppc_state_t *const state   = mmu->ppc_state;
   jit_interface_t *const jit = core_system_jit_interface(mmu->system);
   const u32 base             = state->pagetable_base;
   const u32 end              = common_align_up_u32(base | state->pagetable_mask,
         PAGE_TABLE_MIN_SIZE);
   const u8 *table;

   state->pagetable_update_pending = false;
   jiti_restore_fastmem_accesses(jit);

   if (!jiti_wants_page_table_mappings(jit))
   {
      /* If the JIT has no use for page table mappings, setting them up would waste time. */
      clear_page_table(mmu);
      return;
   }

   table = mem_get_pointer_for_range(mmu->memory, base, end - base);
   if (!table)
   {
      common_log(PPC_WARNING, "Failed to read page table at 0x%08x-0x%08x", (unsigned)base,
            (unsigned)end);
      clear_page_table(mmu);
      return;
   }
   update_page_table(mmu, table, end - base);
}

void mmu_sdr_updated(mmu_t *mmu)
{
   UReg_SDR1 sdr;
   u32 htabmask, htaborg;

   sdr.Hex  = mmu->ppc_state->spr[SPR_SDR];
   htabmask = sdr.htabmask;
   htaborg  = sdr.htaborg;

   if (!common_is_low_mask(htabmask))
      common_log(PPC_WARNING, "Invalid HTABMASK: 0x%08x", (unsigned)htabmask);

   /* While 6xx_pem.pdf 7.6.1.1 mentions that the number of trailing zeros in HTABORG
    * must be equal to the number of trailing ones in the mask (i.e. HTABORG must be
    * properly aligned), this is actually not a hard requirement. Real hardware will just OR
    * the base address anyway. Ignoring SDR changes would lead to incorrect emulation. */
   if (htaborg & htabmask)
      common_log(PPC_WARNING, "Invalid HTABORG: htaborg=0x%08x htabmask=0x%08x",
            (unsigned)htaborg, (unsigned)htabmask);

   mmu->ppc_state->pagetable_base = htaborg << 16;
   mmu->ppc_state->pagetable_mask = htabmask << 16 | 0xffc0;

   mmu_page_table_updated(mmu);
}

void mmu_sr_updated(mmu_t *mmu)
{
   /* Our incremental handling of page table updates can't handle SR changing, so throw away all
    * existing mappings and then reparse the whole page table. */
   mem_remove_all_page_table_mappings(mmu->memory);
   reload_page_table(mmu);
}

void mmu_invalidate_tlb_entry(mmu_t *mmu, u32 address)
{
   const u32 entry = address >> PPC_HW_PAGE_INDEX_SHIFT & PPC_HW_PAGE_INDEX_MASK;
   u32 i;

   for (i = 0; i < PPC_NUM_TLBS; i++)
      memset(mmu->ppc_state->tlb[i][entry].tag, 0xff, sizeof(mmu->ppc_state->tlb[i][entry].tag));

   if (mmu->ppc_state->msr.DR)
      mmu_page_table_updated(mmu);
   else
      mmu->ppc_state->pagetable_update_pending = true;
}

void mmu_reset(mmu_t *mmu)
{
   clear_page_table(mmu);
}

static void do_page_table(pointer_wrap_t *p, mmu_page_table_t *table)
{
   u32 size = table->size;
   POINTER_WRAP_DO(p, size);
   if (pointer_wrap_is_read(p))
      resize_page_table(table, size);
   if (table->size)
      pointer_wrap_do(p, table->data, table->size);
}

void mmu_do_state(mmu_t *mmu, pointer_wrap_t *p, bool sr_changed)
{
   /* Instead of storing the page table in savestates, we *could* refetch it from memory
    * here, but this could lead to us getting a more up-to-date set of page mappings
    * than we had when the savestate was created, which could be a problem for TAS determinism. */
   if (!pointer_wrap_is_read(p))
      do_page_table(p, &mmu->page_table);
   else if (!jiti_wants_page_table_mappings(core_system_jit_interface(mmu->system)))
   {
      /* Clear page table mappings if we have any. */
      do_page_table(p, &mmu->page_table);
      clear_page_table(mmu);
   }
   else if (sr_changed)
   {
      /* Non-incremental update of page table mappings. */
      do_page_table(p, &mmu->page_table);
      mmu_sr_updated(mmu);
   }
   else
   {
      /* Incremental update of page table mappings. */
      do_page_table(p, &mmu->temp_page_table);
      update_page_table(mmu, mmu->temp_page_table.data, mmu->temp_page_table.size);
   }
}

/* ---- Physical memory */

/* Nasty but necessary. Super Mario Galaxy pointer relies on this stuff. The coordinates might have
 * to be made differently depending on color depth, especially regarding peeks at colors. */
#define EFB_X(address) ((u16)((address) >> 2 & 0x3ff))
#define EFB_Y(address) ((u16)((address) >> 12 & 0x3ff))

static u32 efb_read(u32 address)
{
   if (address & 0x00800000)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_MEMMAP, __FILE__, __LINE__,
            "Unimplemented Z+Color EFB read @ 0x%08x", (unsigned)address);
      return 0;
   }
   if (address & 0x00400000)
      return efb_peek_depth(EFB_X(address), EFB_Y(address));
   return efb_peek_color(EFB_X(address), EFB_Y(address));
}

static void efb_write(u32 data, u32 address)
{
   if (address & 0x00800000)
   {
      /* It's possible to do a z-tested write to EFB by writing a 64bit value to this address
       * range. Not much is known, but let's at least get some logging. */
      common_log(COMMON_LOG_LERROR, COMMON_LOG_MEMMAP, __FILE__, __LINE__,
            "Unimplemented Z+Color EFB write. %08x @ 0x%08x", (unsigned)data, (unsigned)address);
   }
   else if (address & 0x00400000)
      efb_poke_depth(EFB_X(address), EFB_Y(address), data);
   else
      efb_poke_color(EFB_X(address), EFB_Y(address), data);
}

static void break_on_panic(mmu_t *mmu)
{
   if (!core_system_is_pause_on_panic(mmu->system))
      return;
   cpu_break(core_system_cpu(mmu->system));
   mmu->ppc_state->Exceptions |= EXCEPTION_DSI | EXCEPTION_FAKE_MEMCHECK_HIT;
}

static void memory_access_failed(mmu_t *mmu, u32 address, bool write)
{
   /* TODO: This interrupt is supposed to have associated cause and address registers. */
   pi_set_interrupt(core_system_processor_interface(mmu->system), PI_INT_CAUSE_PI, true);

   /* Game Boy Interface relies on this to confirm that MEM2 isn't present: no alert for the
    * specific access it does. */
   if (!write && address == 0x10000000 && !(mmu->ppc_state->pc >> 28))
      return;
   common_msg_alert(ALERT, "Unable to resolve %s address %x PC %x", write ? "write" : "read",
         (unsigned)address, (unsigned)mmu->ppc_state->pc);
   break_on_panic(mmu);
}

static DOLPHIN_FORCE_INLINE u64 load_be(const u8 *from, u32 size)
{
   switch (size)
   {
      case 1:
         return *from;
      case 2:
         return common_read_be16(from);
      case 4:
         return common_read_be32(from);
      default:
         return common_read_be64(from);
   }
}

static u32 mmio_read(mmu_t *mmu, u32 address, u32 size)
{
   mmio_mapping_t *const mmio = mmu->memory->mmio_mapping;
   switch (size)
   {
      case 1:
         return mmio_read8(mmio, mmu->system, address);
      case 2:
         return mmio_read16(mmio, mmu->system, address);
      case 4:
         return mmio_read32(mmio, mmu->system, address);
      default: /* no 64-bit MMIO access */
         return 0;
   }
}

/* 1, 2, 4 or 8 bytes within a page, at a physical address */
static DOLPHIN_FORCE_INLINE u64 read_physical(mmu_t *mmu, u32 address, u32 size,
      enum access access, bool wi)
{
   const memory_manager_t *const memory = mmu->memory;
   const u8 *from;

   if (access == ACCESS_READ && (address & 0xf8000000) == 0x08000000)
   {
      if (address < 0x0c000000)
      {
         const u32 value = efb_read(address);
         return size == 1 ? (u8)value : size == 2 ? (u16)value : value;
      }
      return mmio_read(mmu, address, size);
   }

   /* Locked L1 technically doesn't have a fixed address, but games all use 0xE0000000. */
   if (memory->l1_cache && address >> 28 == 0xe && address < 0xe0000000u + memory->l1_cache_size)
      return load_be(memory->l1_cache + (address & 0x0fffffff), size);

   if (memory->ram && !(address & 0xf8000000))
   {
      /* Handle RAM; the masking intentionally discards bits (essentially creating
       * mirrors of memory). */
      address &= memory->ram_mask;
      from     = memory->ram + address;
   }
   else if (       memory->exram && address >> 28 == 1
                && (address & 0x0fffffff) < memory->exram_size_real)
      from = memory->exram + (address & 0x0fffffff);
   /* In Fake-VMEM mode, we need to map the memory somewhere into
    * physical memory for BAT translation to work; we currently use
    * [0x7E000000, 0x80000000). */
   else if (memory->fake_vmem && (address & 0xfe000000) == 0x7e000000)
      return load_be(memory->fake_vmem + (address & memory->fakevmem_mask), size);
   else
   {
      memory_access_failed(mmu, address, false);
      return 0;
   }

   if (mmu->ppc_state->m_enable_dcache && !wi)
   {
      u8 value[8];
      ppc_cache_read(&mmu->ppc_state->dCache, mmu->memory, address, value, size,
            HID0(*mmu->ppc_state).DLOCK || access != ACCESS_READ);
      return load_be(value, size);
   }
   return load_be(from, size);
}

static void gather_pipe_write(mmu_t *mmu, u32 data, u32 size)
{
   gp_fifo_t *const gp = core_system_gp_fifo(mmu->system);
   switch (size)
   {
      case 1:
         gp_fifo_write8(gp, (u8)data);
         break;
      case 2:
         gp_fifo_write16(gp, (u16)data);
         break;
      case 4:
         gp_fifo_write32(gp, data);
         break;
      default:
         /* Some kind of misaligned write. TODO: Does this match how the actual hardware handles
          * it? */
         while (size--)
            gp_fifo_write8(gp, (u8)(data >> size * 8));
   }
}

static void mmio_write(mmu_t *mmu, u32 address, u32 data, u32 size)
{
   mmio_mapping_t *const mmio = mmu->memory->mmio_mapping;
   switch (size)
   {
      case 1:
         mmio_write8(mmio, mmu->system, address, (u8)data);
         break;
      case 2:
         mmio_write16(mmio, mmu->system, address, (u16)data);
         break;
      case 4:
         mmio_write32(mmio, mmu->system, address, data);
         break;
      default: /* as with the gather pipe */
         while (size--)
            mmio_write8(mmio, mmu->system, address++, (u8)(data >> size * 8));
   }
}

static void write_masked(mmu_t *mmu, u32 address, u32 data, u32 size, enum access access);

/* The low size bytes of data, 1 to 4 of them within a page, at a physical address */
static DOLPHIN_FORCE_INLINE void write_physical(mmu_t *mmu, u32 address, u32 data, u32 size,
      enum access access, bool wi)
{
   const memory_manager_t *const memory = mmu->memory;
   u32 swapped;
   u8 *to;

   if (access == ACCESS_WRITE && (address & 0xf8000000) == 0x08000000)
   {
      /* The gather pipe is not implemented through the MMIO system.
       *
       * Note that we must mask the address to correctly emulate certain games; Pac-Man World 3
       * in particular is affected by this. (See https://bugs.dolphin-emu.org/issues/8386)
       *
       * The PowerPC 750CL manual says (in section 9.4.2 Write Gather Pipe Operation on page 327):
       * "A noncacheable store to an address with bits 0-26 matching WPAR[GB_ADDR] but with bits
       * 27-31 not all zero will result in incorrect data in the buffer." So, it's possible that in
       * some cases writes which do not exactly match the masking behave differently, but Pac-Man
       * World 3's writes happen to behave correctly. */
      if ((address & 0xfffff000) == GATHER_PIPE_PHYSICAL_ADDRESS)
         gather_pipe_write(mmu, data, size);
      else if (address < 0x0c000000)
         efb_write(data, address);
      else
         mmio_write(mmu, address, data, size);
      return;
   }

   swapped = common_swap32(rotate_right(data, size * 8));

   /* Locked L1 technically doesn't have a fixed address, but games all use 0xE0000000. */
   if (memory->l1_cache && address >> 28 == 0xe && address < 0xe0000000u + memory->l1_cache_size)
   {
      memcpy(memory->l1_cache + (address & 0x0fffffff), &swapped, size);
      return;
   }

   if (wi && (size < 4 || (address & 3)))
   {
      write_masked(mmu, address, data, size, access);
      return;
   }

   if (memory->ram && !(address & 0xf8000000))
   {
      /* mirrored, as for reads */
      address &= memory->ram_mask;
      to       = memory->ram + address;
   }
   else if (       memory->exram && address >> 28 == 1
                && (address & 0x0fffffff) < memory->exram_size_real)
      to = memory->exram + (address & 0x0fffffff);
   else if (memory->fake_vmem && (address & 0xfe000000) == 0x7e000000)
   {
      memcpy(memory->fake_vmem + (address & memory->fakevmem_mask), &swapped, size);
      return;
   }
   else
   {
      memory_access_failed(mmu, address, true);
      return;
   }

   if (mmu->ppc_state->m_enable_dcache && !wi)
   {
      ppc_cache_write(&mmu->ppc_state->dCache, mmu->memory, address, &swapped, size,
            HID0(*mmu->ppc_state).DLOCK);
      if (access == ACCESS_WRITE)
         return;
   }
   memcpy(to, &swapped, size);
}

/* When a write to memory is performed in hardware, 64 bits of data are sent to the memory
 * controller along with a mask. This mask is encoded using just two bits of data - one for
 * the upper 32 bits and one for the lower 32 bits - which leads to some odd data duplication
 * behavior for write-through/cache-inhibited writes with a start address or end address that
 * isn't 32-bit aligned. See https://bugs.dolphin-emu.org/issues/12565 for details. */
static void write_masked(mmu_t *mmu, u32 address, u32 data, u32 size, enum access access)
{
   const u32 rotated = rotate_right(data, ((address & 3) + size) * 8);
   const u32 end     = common_align_up_u32(address + size, 8);

   /* TODO: This interrupt is supposed to have associated cause and address registers
    * TODO: This should trigger the hwtest's interrupt handling, but it does not seem to
    *       (https://github.com/dolphin-emu/hwtests/pull/42) */
   pi_set_interrupt(core_system_processor_interface(mmu->system), PI_INT_CAUSE_PI, true);

   for (address = common_align_down_u32(address, 8); address != end; address += 4)
      write_physical(mmu, address, rotated, 4, access, false);
}

/* ---- Translation */

static bool translate_bat(const u32 *bat_table, u32 *address, bool *wi)
{
   const u32 bat = bat_table[*address >> PPC_BAT_INDEX_SHIFT];
   if (!(bat & PPC_BAT_MAPPED_BIT))
      return false;
   *address = (bat & PPC_BAT_RESULT_MASK) | (*address & (PPC_BAT_PAGE_SIZE - 1));
   *wi      = (bat & PPC_BAT_WI_BIT) != 0;
   return true;
}

static INLINE ppc_tlb_entry_t *get_tlb_entry(ppc_state_t *state, enum access access, u32 address)
{
   return &state->tlb[IS_OPCODE(access) ? PPC_TLB_INSTRUCTION : PPC_TLB_DATA]
      [address >> PPC_HW_PAGE_INDEX_SHIFT & PPC_HW_PAGE_INDEX_MASK];
}

/* The access goes into the entry, and into our copy of the page table where that is what the
 * page is mapped by */
static void update_pte(mmu_t *mmu, u32 address, UPTE_Lo pte1, UPTE_Hi pte2, u32 pte_address)
{
   const u32 page   = address & ~PPC_HW_PAGE_MASK;
   const u32 offset = pte_address - mmu->ppc_state->pagetable_base;
   const u32 *mapping;
   bool writeable   = false;

   mem_write_u32(mmu->memory, pte2.Hex, pte_address + 4);

   mapping = address_map_find(&mmu->page_mappings, page);
   if (!mapping || *mapping != MAPPING_OF(pte2.RPN, true, PRIORITY_OF(pte_address, pte1.H)))
      return;
   common_write_be32(mmu->page_table.data + offset, pte1.Hex);
   common_write_be32(mmu->page_table.data + offset + 4, pte2.Hex);

   /* a host mapping the page has is one to write through from now on; it gets one when a fastmem
    * access first needs it */
   if (pte2.C && mem_is_page_table_mapped(mmu->memory, page, &writeable) && !writeable)
      mem_add_page_table_mapping(mmu->memory, page, (u32)pte2.RPN << 12, true);
}

/* What the TLB does not have. In is_in_tlb's case it is there already, but for C, which a write
 * sets. */
static translation_t search_page_table(mmu_t *mmu, enum access access, u32 address, UReg_SR sr,
      bool is_in_tlb)
{
   ppc_state_t *const state = mmu->ppc_state;
   translation_t translation;
   UPTE_Lo pte1;
   u32 hash;

   translation.address = 0;
   translation.wi      = false;
   if (sr.T)
   {
      translation.result = DIRECT_STORE_SEGMENT;
      return translation;
   }
   translation.result = PAGE_FAULT;

   /* TODO: Handle KS/KP segment register flags. */

   /* No-execute segment register flag. */
   if (IS_OPCODE(access) && sr.N)
      return translation;

   pte1.Hex  = 0;
   pte1.VSID = sr.VSID;
   pte1.API  = API_OF(address);
   pte1.V    = 1;

   /* hash function no 1 "xor" .360, and then no 2 "not" */
   hash = sr.VSID ^ PAGE_INDEX_OF(address);
   for (;;)
   {
      const enum access pte_access = IS_HOST(access) ? ACCESS_HOST : ACCESS_READ;
      const u32 group              = (hash << 6 & state->pagetable_mask) | state->pagetable_base;
      u32 pte_address;

      for (pte_address = group; pte_address < group + PTEG_SIZE; pte_address += PTE_SIZE)
      {
         UPTE_Hi pte2;
         u32 old_pte2;

         if ((u32)read_physical(mmu, pte_address, 4, pte_access, false) != pte1.Hex)
            continue;
         pte2.Hex = (u32)read_physical(mmu, pte_address + 4, 4, pte_access, false);
         if (!IS_HOST(access))
         {
            old_pte2 = pte2.Hex;
            pte2.R   = 1;
            if (access == ACCESS_WRITE)
               pte2.C = 1;
            if (pte2.Hex != old_pte2)
               update_pte(mmu, address, pte1, pte2, pte_address);

            /* We already updated the TLB entry if this was caused by a C bit. */
            if (!is_in_tlb)
            {
               ppc_tlb_entry_t *const entry = get_tlb_entry(state, access, address);
               const u32 way = !entry->recent && entry->tag[0] != PPC_TLB_INVALID_TAG;
               entry->recent     = way;
               entry->paddr[way] = (u32)pte2.RPN << PPC_HW_PAGE_INDEX_SHIFT;
               entry->pte[way]   = pte2.Hex;
               entry->tag[way]   = address >> PPC_HW_PAGE_INDEX_SHIFT;
               entry->vsid[way]  = sr.VSID;
            }
         }
         translation.address = (u32)pte2.RPN << 12 | OFFSET_OF(address);
         translation.result  = TRANSLATED_PAGE;
         translation.wi      = IS_WI(pte2.WIMG);
         return translation;
      }

      if (pte1.H)
         return translation;
      hash   = ~hash;
      pte1.H = 1;
   }
}

/* By the page table. The TLB has 99% and more of what is looked up in practice. */
static DOLPHIN_FORCE_INLINE translation_t translate_page(mmu_t *mmu, enum access access,
      u32 address)
{
   ppc_tlb_entry_t *const entry = get_tlb_entry(mmu->ppc_state, access, address);
   const u32 tag                = address >> PPC_HW_PAGE_INDEX_SHIFT;
   bool is_in_tlb               = false;
   UReg_SR sr;
   u32 way;

   sr.Hex = mmu->ppc_state->sr[SEGMENT_OF(address)];
   for (way = 0; way < PPC_TLB_WAYS; way++)
   {
      translation_t translation;
      UPTE_Hi pte2;

      if (entry->tag[way] != tag || entry->vsid[way] != sr.VSID)
         continue;
      pte2.Hex = entry->pte[way];
      if (access == ACCESS_WRITE && !pte2.C)
      {
         /* the page table's entry gets the C bit too */
         pte2.C          = 1;
         entry->pte[way] = pte2.Hex;
         is_in_tlb       = true;
         break;
      }
      if (!IS_HOST(access))
         entry->recent = way;
      translation.address = entry->paddr[way] | OFFSET_OF(address);
      translation.result  = TRANSLATED_PAGE;
      translation.wi      = IS_WI(pte2.WIMG);
      return translation;
   }
   return search_page_table(mmu, access, address, sr, is_in_tlb);
}

/* Through the hardware looks up BAT and TLB in parallel, BAT is used first if available. */
static DOLPHIN_FORCE_INLINE translation_t translate(mmu_t *mmu, enum access access, u32 address)
{
   translation_t translation;
   translation.address = address;
   translation.result  = TRANSLATED_BAT;
   if (translate_bat(IS_OPCODE(access) ? mmu->ibat_table : mmu->dbat_table, &translation.address,
         &translation.wi))
      return translation;
   return translate_page(mmu, access, address);
}

static void generate_dsi_exception(mmu_t *mmu, u32 address, bool write)
{
   const u32 dsisr_page  = 1u << 30;
   const u32 dsisr_store = 1u << 25;

   /* DSI exceptions are only supported in MMU mode. */
   if (!core_system_is_mmu_enabled(mmu->system))
   {
      common_msg_alert(ALERT, "Invalid %s 0x%08x, PC = 0x%08x.\n\nThe game probably would have "
            "crashed on real hardware. Enable MMU in advanced settings to accurately emulate game "
            "crashes.", write ? "write to" : "read from", (unsigned)address,
            (unsigned)mmu->ppc_state->pc);
      break_on_panic(mmu);
      return;
   }
   mmu->ppc_state->spr[SPR_DSISR] = dsisr_page | (write ? dsisr_store : 0);
   mmu->ppc_state->spr[SPR_DAR]   = address;
   mmu->ppc_state->Exceptions    |= EXCEPTION_DSI;
}

static void generate_isi_exception(mmu_t *mmu, u32 address)
{
   /* Address of instruction could not be translated */
   mmu->ppc_state->npc         = address;
   mmu->ppc_state->Exceptions |= EXCEPTION_ISI;
   common_log(PPC_WARNING, "ISI exception at 0x%08x", (unsigned)mmu->ppc_state->pc);
}

/* ---- Accesses */

static DOLPHIN_FORCE_INLINE u64 read_in_page(mmu_t *mmu, u32 address, u32 size, enum access access)
{
   bool wi = false;
   if (IS_OPCODE(access) ? mmu->ppc_state->msr.IR : mmu->ppc_state->msr.DR)
   {
      const translation_t translation = translate(mmu, access, address);
      if (!IS_TRANSLATED(translation))
      {
         if (access == ACCESS_READ)
            generate_dsi_exception(mmu, address, false);
         return 0;
      }
      address = translation.address;
      wi      = translation.wi;
   }
   return read_physical(mmu, address, size, access, wi);
}

/* This could be unaligned down to the byte level... hopefully this is rare, so doing it this
 * way isn't too terrible.
 * TODO: floats on non-word-aligned boundaries should technically cause alignment exceptions.
 * Note that "word" means 32-bit, so paired singles or doubles might still be 32-bit aligned! */
static u64 read_across_pages(mmu_t *mmu, u32 address, u32 size, enum access access)
{
   u64 value = 0;
   while (size--)
      value = value << 8 | read_in_page(mmu, address++, 1, access);
   return value;
}

/* 1, 2, 4 or 8 bytes at an effective address, zero-extended */
static DOLPHIN_FORCE_INLINE u64 read_memory(mmu_t *mmu, u32 address, u32 size, enum access access)
{
   if (OFFSET_OF(address) + size > PPC_HW_PAGE_SIZE)
      return read_across_pages(mmu, address, size, access);
   return read_in_page(mmu, address, size, access);
}

static DOLPHIN_FORCE_INLINE void write_in_page(mmu_t *mmu, u32 address, u32 data, u32 size,
      enum access access)
{
   bool wi = false;
   if (mmu->ppc_state->msr.DR)
   {
      const translation_t translation = translate(mmu, access, address);
      if (!IS_TRANSLATED(translation))
      {
         if (access == ACCESS_WRITE)
            generate_dsi_exception(mmu, address, true);
         return;
      }
      address = translation.address;
      wi      = translation.wi;
   }
   write_physical(mmu, address, data, size, access, wi);
}

static void write_across_pages(mmu_t *mmu, u32 address, u32 data, u32 size, enum access access)
{
   const u32 first_size  = PPC_HW_PAGE_SIZE - OFFSET_OF(address);
   const u32 second_size = size - first_size;
   write_in_page(mmu, address, rotate_right(data, second_size * 8), first_size, access);
   write_in_page(mmu, address + first_size, data, second_size, access);
}

/* The low size bytes of data, 1, 2 or 4 of them, at an effective address */
static DOLPHIN_FORCE_INLINE void write_memory(mmu_t *mmu, u32 address, u32 data, u32 size,
      enum access access)
{
   if (OFFSET_OF(address) + size > PPC_HW_PAGE_SIZE)
      write_across_pages(mmu, address, data, size, access);
   else
      write_in_page(mmu, address, data, size, access);
}

u32 mmu_read_u8(mmu_t *mmu, u32 address)
{
   return (u32)read_memory(mmu, address, 1, ACCESS_READ);
}

u32 mmu_read_u16(mmu_t *mmu, u32 address)
{
   return (u32)read_memory(mmu, address, 2, ACCESS_READ);
}

u32 mmu_read_u32(mmu_t *mmu, u32 address)
{
   return (u32)read_memory(mmu, address, 4, ACCESS_READ);
}

u64 mmu_read_u64(mmu_t *mmu, u32 address)
{
   return read_memory(mmu, address, 8, ACCESS_READ);
}

void mmu_write_u8(mmu_t *mmu, u32 var, u32 address)
{
   write_memory(mmu, address, var, 1, ACCESS_WRITE);
}

void mmu_write_u16(mmu_t *mmu, u32 var, u32 address)
{
   write_memory(mmu, address, var, 2, ACCESS_WRITE);
}

void mmu_write_u32(mmu_t *mmu, u32 var, u32 address)
{
   write_memory(mmu, address, var, 4, ACCESS_WRITE);
}

void mmu_write_u64(mmu_t *mmu, u64 var, u32 address)
{
   mmu_write_u32(mmu, (u32)(var >> 32), address);
   mmu_write_u32(mmu, (u32)var, address + 4);
}

void mmu_write_u16_swap(mmu_t *mmu, u32 var, u32 address)
{
   mmu_write_u16(mmu, (var & 0xffff0000) | common_swap16((u16)var), address);
}

void mmu_write_u32_swap(mmu_t *mmu, u32 var, u32 address)
{
   mmu_write_u32(mmu, common_swap32(var), address);
}

void mmu_write_u64_swap(mmu_t *mmu, u64 var, u32 address)
{
   mmu_write_u64(mmu, common_swap64(var), address);
}

/* ---- Instructions */

/* Whether an instruction is not to go through the instruction cache.
 * TODO: Refactor this. This icache implementation is totally wrong if used with the fake vmem. */
static INLINE bool is_in_fake_vmem(const mmu_t *mmu, u32 address)
{
   return mmu->memory->fake_vmem && (address & 0xfe000000) == 0x7e000000;
}

mmu_read_instruction_t mmu_try_read_instruction(mmu_t *mmu, u32 address)
{
   mmu_read_instruction_t read;

   read.valid            = false;
   read.from_bat         = true;
   read.hex              = 0;
   read.physical_address = 0;
   if (mmu->ppc_state->msr.IR)
   {
      const translation_t translation = translate(mmu, ACCESS_OPCODE, address);
      read.from_bat = translation.result == TRANSLATED_BAT;
      if (!IS_TRANSLATED(translation))
         return read;
      address = translation.address;
   }

   read.valid            = true;
   read.physical_address = address;
   if (is_in_fake_vmem(mmu, address))
      read.hex = common_read_be32(mmu->memory->fake_vmem + (address & mmu->memory->fakevmem_mask));
   else
      read.hex = ppc_icache_read_instruction(&mmu->ppc_state->iCache, mmu->memory, mmu->ppc_state,
            address);
   return read;
}

u32 mmu_read_opcode(mmu_t *mmu, u32 address)
{
   const mmu_read_instruction_t read = mmu_try_read_instruction(mmu, address);
   if (!read.valid)
      generate_isi_exception(mmu, address);
   return read.hex;
}

bool mmu_peek_instruction(mmu_t *mmu, u32 address, u32 *hex, u32 *in_memory)
{
   if (mmu->ppc_state->msr.IR)
   {
      const translation_t translation = translate(mmu, ACCESS_OPCODE, address);
      if (!IS_TRANSLATED(translation))
         return false;
      address = translation.address;
   }
   if (is_in_fake_vmem(mmu, address))
   {
      *hex = common_read_be32(mmu->memory->fake_vmem + (address & mmu->memory->fakevmem_mask));
      if (in_memory)
         *in_memory = *hex;
   }
   else
   {
      *hex = ppc_icache_peek_instruction(&mmu->ppc_state->iCache, mmu->memory, mmu->ppc_state,
            address);
      if (in_memory)
         *in_memory = mem_read_u32(mmu->memory, address);
   }
   return true;
}

mmu_translation_t mmu_jit_cache_translate_address(mmu_t *mmu, u32 address)
{
   mmu_translation_t result;

   result.valid      = true;
   result.translated = false;
   result.from_bat   = false;
   result.address    = address;
   if (mmu->ppc_state->msr.IR)
   {
      /* TODO: We shouldn't use ACCESS_OPCODE if the caller is the debugger. */
      const translation_t translation = translate(mmu, ACCESS_OPCODE, address);
      result.valid      = IS_TRANSLATED(translation);
      result.translated = result.valid;
      result.from_bat   = translation.result == TRANSLATED_BAT;
      result.address    = result.valid ? translation.address : 0;
   }
   return result;
}

/* ---- The host's */

static mmu_t *get_mmu(void)
{
   return core_system_mmu(core_system_instance());
}

u32 mmu_host_read_instruction(u32 address)
{
   return (u32)read_memory(get_mmu(), address, 4, ACCESS_HOST_OPCODE);
}

u8 mmu_host_read_u8(u32 address)
{
   return (u8)read_memory(get_mmu(), address, 1, ACCESS_HOST);
}

u16 mmu_host_read_u16(u32 address)
{
   return (u16)read_memory(get_mmu(), address, 2, ACCESS_HOST);
}

u32 mmu_host_read_u32(u32 address)
{
   return (u32)read_memory(get_mmu(), address, 4, ACCESS_HOST);
}

u64 mmu_host_read_u64(u32 address)
{
   return read_memory(get_mmu(), address, 8, ACCESS_HOST);
}

double mmu_host_read_f64(u32 address)
{
   return ppc_bits_double(mmu_host_read_u64(address));
}

void mmu_host_write_u8(u32 var, u32 address)
{
   write_memory(get_mmu(), address, var, 1, ACCESS_HOST);
}

void mmu_host_write_u16(u32 var, u32 address)
{
   write_memory(get_mmu(), address, var, 2, ACCESS_HOST);
}

void mmu_host_write_u32(u32 var, u32 address)
{
   write_memory(get_mmu(), address, var, 4, ACCESS_HOST);
}

void mmu_host_write_u64(u64 var, u32 address)
{
   mmu_host_write_u32((u32)(var >> 32), address);
   mmu_host_write_u32((u32)var, address + 4);
}

static bool is_ram_address(mmu_t *mmu, u32 address, bool translated, enum access access)
{
   const memory_manager_t *const memory = mmu->memory;

   if (translated)
   {
      const translation_t translation = translate(mmu, access, address);
      if (!IS_TRANSLATED(translation))
         return false;
      address = translation.address;
   }
   switch (address >> 28)
   {
      case 0x0:
         return memory->ram && address < memory->ram_size_real;
      case 0x1:
         return memory->exram && (address & 0x0fffffff) < memory->exram_size_real;
      case 0x7:
         return is_in_fake_vmem(mmu, address);
      case 0xe:
         return memory->l1_cache && address < 0xe0000000u + memory->l1_cache_size;
      default:
         return false;
   }
}

bool mmu_host_is_ram_address(u32 address)
{
   mmu_t *const mmu = get_mmu();
   return is_ram_address(mmu, address, mmu->ppc_state->msr.DR, ACCESS_HOST);
}

bool mmu_host_is_instruction_ram_address(u32 address)
{
   mmu_t *const mmu = get_mmu();
   /* Instructions are always 32bit aligned. */
   return !(address & 3)
      && is_ram_address(mmu, address, mmu->ppc_state->msr.IR, ACCESS_HOST_OPCODE);
}

/* ---- The data cache's instructions, and the locked cache's DMA */

/* The physical address for one of them; false where it is not to do anything */
static bool translate_cache_line(mmu_t *mmu, u32 *address, bool has_dsi)
{
   translation_t translation;

   if (!mmu->ppc_state->msr.DR)
      return true;
   translation = translate(mmu, ACCESS_WRITE, *address);
   /* dcbz to direct store segments is ignored. This is a little
    * unintuitive, but this is consistent with both console and the PEM.
    * Advance Game Port crashes if we don't emulate this correctly. */
   if (translation.result == PAGE_FAULT && has_dsi)
      generate_dsi_exception(mmu, *address, true);
   *address = translation.address;
   return IS_TRANSLATED(translation);
}

void mmu_clear_dcache_line(mmu_t *mmu, u32 address)
{
   u32 i;
   if (!translate_cache_line(mmu, &address, true))
      return;
   /* TODO: This isn't precisely correct for non-RAM regions, but the difference
    * is unlikely to matter. */
   for (i = 0; i < 32; i += 4)
      write_physical(mmu, address + i, 0, 4, ACCESS_WRITE, false);
}

void mmu_store_dcache_line(mmu_t *mmu, u32 address)
{
   address &= ~0x1fu;
   if (translate_cache_line(mmu, &address, true) && mmu->ppc_state->m_enable_dcache)
      ppc_cache_store(&mmu->ppc_state->dCache, mmu->memory, address);
}

void mmu_invalidate_dcache_line(mmu_t *mmu, u32 address)
{
   address &= ~0x1fu;
   if (translate_cache_line(mmu, &address, false) && mmu->ppc_state->m_enable_dcache)
      ppc_cache_invalidate(&mmu->ppc_state->dCache, mmu->memory, address);
}

void mmu_flush_dcache_line(mmu_t *mmu, u32 address)
{
   address &= ~0x1fu;
   if (translate_cache_line(mmu, &address, true) && mmu->ppc_state->m_enable_dcache)
      ppc_cache_flush(&mmu->ppc_state->dCache, mmu->memory, address);
}

/* The locked cache, which goes on at its start after its end */
#define LC_MASK 0x3ffffu

void mmu_dma_lc_to_memory(mmu_t *mmu, u32 mem_address, u32 cache_address, u32 num_blocks)
{
   const u8 *const l1_cache = mmu->memory->l1_cache;
   const u32 size           = 32 * num_blocks;
   const u32 offset         = cache_address & LC_MASK;
   const u32 first          = MIN(size, LC_MASK + 1 - offset);
   const u32 region         = mem_address & 0x0f000000;
   u32 i;

   /* TODO: It's not completely clear this is the right spot for this code;
    * what would happen if, for example, the DVD drive tried to write to the EFB?
    * TODO: This is terribly slow.
    * Avatar: The Last Airbender (GC) uses this for videos. No known game uses the registers; they
    * are here for completeness. */
   if (region == 0x08000000 || region == 0x0c000000)
   {
      for (i = 0; i < size; i += 4)
      {
         const u32 data = common_read_be32(l1_cache + ((cache_address + i) & LC_MASK));
         if (region == 0x08000000)
            efb_write(data, mem_address + i);
         else
            mmio_write32(mmu->memory->mmio_mapping, mmu->system, mem_address + i, data);
      }
      return;
   }
   mem_copy_to_emu(mmu->memory, mem_address, l1_cache + offset, first);
   if (first < size)
      mem_copy_to_emu(mmu->memory, mem_address + first, l1_cache, size - first);
}

void mmu_dma_memory_to_lc(mmu_t *mmu, u32 cache_address, u32 mem_address, u32 num_blocks)
{
   u8 *const l1_cache = mmu->memory->l1_cache;
   const u32 size     = 32 * num_blocks;
   const u32 offset   = cache_address & LC_MASK;
   const u32 first    = MIN(size, LC_MASK + 1 - offset);
   const u32 region   = mem_address & 0x0f000000;
   u32 i;

   /* No known game uses either of these; here for completeness. */
   if (region == 0x08000000 || region == 0x0c000000)
   {
      for (i = 0; i < size; i += 4)
      {
         const u32 data = region == 0x08000000 ? efb_read(mem_address + i)
            : mmio_read32(mmu->memory->mmio_mapping, mmu->system, mem_address + i);
         common_write_be32(l1_cache + ((cache_address + i) & LC_MASK), data);
      }
      return;
   }
   mem_copy_from_emu(mmu->memory, l1_cache + offset, mem_address, first);
   if (first < size)
      mem_copy_from_emu(mmu->memory, l1_cache, mem_address + first, size - first);
}

/* ---- What the JITs can do without the calls above. All of it goes by the BATs alone: with TLB
 * mappings, the JIT's cache would have to be cleared on each TLB invalidation. */

bool mmu_is_optimizable_ram_address(const mmu_t *mmu, u32 address, u32 access_size)
{
   /* Whether an access can be optimized to an unchecked access is stored in dbat_table. */
   const u32 last = address + (access_size >> 3) - 1;
   return mmu->ppc_state->msr.DR && !mmu->ppc_state->m_enable_dcache
      && (mmu->dbat_table[address >> PPC_BAT_INDEX_SHIFT]
            & mmu->dbat_table[last >> PPC_BAT_INDEX_SHIFT] & PPC_BAT_PHYSICAL_BIT);
}

u32 mmu_is_optimizable_mmio_access(const mmu_t *mmu, u32 address, u32 access_size)
{
   bool wi;
   if (!mmu->ppc_state->msr.DR || mmu->ppc_state->m_enable_dcache)
      return 0;
   if (!translate_bat(mmu->dbat_table, &address, &wi))
      return 0;
   /* Check whether the address is an aligned address of an MMIO register. */
   if ((address & ((access_size >> 3) - 1)) || !mmio_is_address(address, core_system_is_wii()))
      return 0;
   return address;
}

bool mmu_is_optimizable_gather_pipe_write(const mmu_t *mmu, u32 address)
{
   bool wi;
   /* Check whether the translated address equals the address in WPAR. */
   return mmu->ppc_state->msr.DR && translate_bat(mmu->dbat_table, &address, &wi)
      && address == GATHER_PIPE_PHYSICAL_ADDRESS;
}

/* Whether the data TLB's entry for the address, just translated, has C set */
static bool is_changed_in_tlb(const mmu_t *mmu, u32 address)
{
   const ppc_tlb_entry_t *const entry = get_tlb_entry(mmu->ppc_state, ACCESS_READ, address);
   UReg_SR sr;
   UPTE_Hi pte2;
   u32 way;

   sr.Hex = mmu->ppc_state->sr[SEGMENT_OF(address)];
   for (way = 0; way < PPC_TLB_WAYS; way++)
   {
      if (entry->tag[way] != address >> PPC_HW_PAGE_INDEX_SHIFT || entry->vsid[way] != sr.VSID)
         continue;
      pte2.Hex = entry->pte[way];
      return pte2.C;
   }
   return false;
}

/* A fastmem access faulted at the effective address. A page the page table maps, and may have a
 * host mapping, gets it here, the first time fastmem needs it: as a read there leaves it, R set,
 * to write through if C is set too; one read only, as a write does, C set. True, the access can
 * run again as it is; false for anything else, which the access's slow path is for, missing set
 * when the page table maps nothing there: the game is yet to map the page, after which the same
 * access can be fast. */
bool mmu_map_page_for_fastmem_fault(mmu_t *mmu, u32 address, bool *missing)
{
   const u32 page = address & ~PPC_HW_PAGE_MASK;
   const u32 *mapping;
   translation_t translation;
   u32 physical_page;
   bool mapped, writeable = false;

   *missing = false;
   if (       !mmu->ppc_state->msr.DR || mmu->ppc_state->pagetable_update_pending
         || (mmu->dbat_table[address >> PPC_BAT_INDEX_SHIFT] & PPC_BAT_MAPPED_BIT))
      return false;
   mapping = address_map_find(&mmu->page_mappings, page);
   if (!mapping)
   {
      *missing = true;
      return false;
   }
   if (!(*mapping & MAPPING_HOST))
      return false;
   physical_page = *mapping & ~PPC_HW_PAGE_MASK;

   mapped = mem_is_page_table_mapped(mmu->memory, page, &writeable);
   if (mapped && writeable)
      return false;
   translation = mapped ? translate_page(mmu, ACCESS_WRITE, address)
      : translate_page(mmu, ACCESS_READ, address);
   if (       translation.result != TRANSLATED_PAGE || translation.wi
         || (translation.address & ~PPC_HW_PAGE_MASK) != physical_page)
      return false;
   /* each time, a mapping or a writeable one more: never the same fault again */
   mem_add_page_table_mapping(mmu->memory, page, physical_page,
         mapped || is_changed_in_tlb(mmu, address));
   return mem_is_page_table_mapped(mmu->memory, page, &writeable) && (!mapped || writeable);
}

/* ---- BATs */

/* The bits for a translation to physical_address: fastmem mappings are for cached memory. There
 * are quirks related to uncached memory that can't be correctly emulated by fast accesses, so we
 * don't map uncached memory. (No normal games are known to rely on the quirks, though.) */
static u32 get_bat_bits(const memory_manager_t *memory, u32 physical_address, bool wi)
{
   if (wi)
      return PPC_BAT_MAPPED_BIT | PPC_BAT_WI_BIT;
   if (       (memory->fake_vmem && (physical_address & 0xfe000000) == 0x7e000000)
         || physical_address < memory->ram_size_real
         || (memory->exram && physical_address >> 28 == 1
               && (physical_address & 0x0fffffff) < memory->exram_size_real)
         || (physical_address >> 28 == 0xe
               && physical_address < 0xe0000000u + memory->l1_cache_size))
      return PPC_BAT_MAPPED_BIT | PPC_BAT_PHYSICAL_BIT;
   return PPC_BAT_MAPPED_BIT;
}

/* TODO: Separate BATs for MSR.PR==0 and MSR.PR==1
 * TODO: Handle PP settings.
 * TODO: Check how hardware reacts to overlapping BATs (including
 * BATs which should cause a DSI).
 * TODO: Check how hardware reacts to invalid BATs (bad mask etc). */
static void add_bats(const mmu_t *mmu, u32 *bat_table, const u32 *spr)
{
   u32 i;
   for (i = 0; i < 4; i++, spr += 2)
   {
      UReg_BAT_Up up;
      UReg_BAT_Lo lo;
      u32 bits;

      up.Hex = spr[0];
      lo.Hex = spr[1];
      if (!up.VS && !up.VP)
         continue;

      /* With a valid BAT, the simplest way to match is (input & ~BL_mask) == BEPI, and to
       * translate, (input & BL_mask) | BRPN_address. For now, assume it's implemented this way
       * for invalid BATs as well. */
      if (up.BEPI & up.BL)
         common_log(PPC_WARNING, "Bad BAT setup: BEPI overlaps BL");
      if (lo.BRPN & up.BL)
         common_log(PPC_WARNING, "Bad BAT setup: BPRN overlaps BL");
      if (!common_is_low_mask(up.BL))
         common_log(PPC_WARNING, "Bad BAT setup: invalid mask in BL");

      /* All bit patterns which fit within the mask, in order.
       * This bit is a little weird: if BRPN & bits != 0, we end up with
       * a strange mapping. Need to check on hardware. */
      bits = 0;
      do
      {
         const u32 physical_address = (lo.BRPN | bits) << PPC_BAT_INDEX_SHIFT;
         bat_table[up.BEPI | bits]  = physical_address
            | get_bat_bits(mmu->memory, physical_address, IS_WI(lo.WIMG));
         bits                       = (bits - up.BL) & up.BL;
      } while (bits);
   }
}

/* In Fake-MMU mode, some extra entries: 0x4XXXXXXX or 0x7XXXXXXX to the range
 * [0x7E000000,0x80000000) */
static void add_fake_mmu_bats(const mmu_t *mmu, u32 *bat_table, u32 start_address)
{
   u32 *const entries = bat_table + (start_address >> PPC_BAT_INDEX_SHIFT);
   u32 i;
   for (i = 0; i < 0x10000000u >> PPC_BAT_INDEX_SHIFT; i++)
      entries[i] = 0x7e000000 | (i << PPC_BAT_INDEX_SHIFT & mmu->memory->fakevmem_mask)
         | PPC_BAT_MAPPED_BIT | PPC_BAT_PHYSICAL_BIT;
}

/* The table made from the first four pairs of BATs and, where the Wii has them on, the others */
static void update_bat_table(const mmu_t *mmu, u32 *bat_table, u32 spr, u32 extended_spr)
{
   memset(bat_table, 0, PPC_BAT_PAGE_COUNT * sizeof(u32));
   add_bats(mmu, bat_table, &mmu->ppc_state->spr[spr]);
   if (core_system_is_wii() && HID4(*mmu->ppc_state).SBE)
      add_bats(mmu, bat_table, &mmu->ppc_state->spr[extended_spr]);
   if (mmu->memory->fake_vmem)
   {
      add_fake_mmu_bats(mmu, bat_table, 0x40000000);
      add_fake_mmu_bats(mmu, bat_table, 0x70000000);
   }
}

void mmu_dbat_updated(mmu_t *mmu, bool flush)
{
   update_bat_table(mmu, mmu->dbat_table, SPR_DBAT0U, SPR_DBAT4U);

#ifndef _ARCH_32
   mem_update_dbat_mappings(mmu->memory, mmu->dbat_table);

   /* That removes all fastmem page table mappings, so we have to recreate them. We need to go
    * through them anyway because there may have been a change in which DBATs are shadowing which
    * page table mappings. */
   if (mmu->page_table.size)
      reload_page_table(mmu);
#endif

   /* What can be optimized and dcbz depend on the BAT mapping, so we need a flush here. */
   if (flush)
      jiti_clear_safe(core_system_jit_interface(mmu->system));
}

void mmu_ibat_updated(mmu_t *mmu, bool flush)
{
   update_bat_table(mmu, mmu->ibat_table, SPR_IBAT0U, SPR_IBAT4U);
   if (flush)
      jiti_clear_safe(core_system_jit_interface(mmu->system));
}
