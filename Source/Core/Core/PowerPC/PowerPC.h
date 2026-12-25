/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_POWERPC_H
#define CORE_POWERPC_POWERPC_H

#include <stddef.h>
#include <string.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "Common/SymbolDB.h"
#include "Core/PowerPC/CPUCoreBase.h"
#include "Core/PowerPC/Gekko.h"
#include "Core/PowerPC/PPCCache.h"
#include "Core/SystemC.h"

#if defined(_MSC_VER)
#define PPC_ALIGNED(size) __declspec(align(size))
#else
#define PPC_ALIGNED(size) __attribute__((aligned(size)))
#endif

RETRO_BEGIN_DECLS

struct pointer_wrap;

/* What runs the CPU: every JIT, the cached interpreter among them, or the interpreter */
enum ppc_core_mode
{
   PPC_CORE_MODE_INTERPRETER = 0,
   PPC_CORE_MODE_JIT
};

/* The BATs' translations, a table entry for each 128 KiB of the address space: the physical
 * address and these bits, whether there is one, whether it is RAM that the host can map, and
 * whether W or I of WIMG is set */
#define PPC_BAT_INDEX_SHIFT 17
#define PPC_BAT_PAGE_SIZE (1u << PPC_BAT_INDEX_SHIFT)
#define PPC_BAT_PAGE_COUNT (1u << (32 - PPC_BAT_INDEX_SHIFT))
#define PPC_BAT_MAPPED_BIT 0x1u
#define PPC_BAT_PHYSICAL_BIT 0x2u
#define PPC_BAT_WI_BIT 0x4u
#define PPC_BAT_RESULT_MASK (~0x7u)

/* The page table's pages */
#define PPC_HW_PAGE_SIZE 4096u
#define PPC_HW_PAGE_MASK (PPC_HW_PAGE_SIZE - 1)
#define PPC_HW_PAGE_INDEX_SHIFT 12
#define PPC_HW_PAGE_INDEX_MASK 0x3fu

/* Exceptions */
enum
{
   EXCEPTION_DECREMENTER = 0x00000001,
   EXCEPTION_SYSCALL = 0x00000002,
   EXCEPTION_EXTERNAL_INT = 0x00000004,
   EXCEPTION_DSI = 0x00000008,
   EXCEPTION_ISI = 0x00000010,
   EXCEPTION_ALIGNMENT = 0x00000020,
   EXCEPTION_FPU_UNAVAILABLE = 0x00000040,
   EXCEPTION_PROGRAM = 0x00000080,
   EXCEPTION_PERFORMANCE_MONITOR = 0x00000100,

   EXCEPTION_FAKE_MEMCHECK_HIT = 0x00000200
};

/* TLB cache: one of the data's translations and one of the instructions' */
#define PPC_TLB_SIZE 128
#define PPC_TLB_WAYS 2
#define PPC_TLB_DATA 0
#define PPC_TLB_INSTRUCTION 1
#define PPC_NUM_TLBS 2
#define PPC_TLB_INVALID_TAG 0xffffffffu

typedef struct ppc_tlb_entry
{
   u32 tag[PPC_TLB_WAYS];
   u32 paddr[PPC_TLB_WAYS];
   u32 vsid[PPC_TLB_WAYS];
   u32 pte[PPC_TLB_WAYS];
   u32 recent;
} ppc_tlb_entry_t;

/* An FPR, as the bits of its doubles: what is not paired uses the first */
typedef struct ppc_ps
{
   u64 ps0;
   u64 ps1;
} ppc_ps_t;

/* Optimized CR implementation. Instead of storing CR in its PowerPC format
 * (4 bit value, SO/EQ/LT/GT), we store instead a 64 bit value for each of
 * the 8 CR register parts. This 64 bit value follows this format:
 *   - SO iff. bit 59 is set
 *   - EQ iff. lower 32 bits == 0
 *   - GT iff. (s64)cr_val > 0
 *   - LT iff. bit 62 is set
 *
 * This has the interesting property that sign-extending the result of an
 * operation from 32 to 64 bits results in a 64 bit value that works as a
 * CR value. Checking each part of CR is also fast, as it is equivalent to
 * testing one bit or the low 32 bit part of a register. And CR can still
 * be manipulated bit by bit fairly easily. */
enum
{
   PPC_CR_SO = 1,
   PPC_CR_EQ = 2,
   PPC_CR_GT = 4,
   PPC_CR_LT = 8,

   PPC_CR_SO_BIT = 0,
   PPC_CR_EQ_BIT = 1,
   PPC_CR_GT_BIT = 2,
   PPC_CR_LT_BIT = 3,

   PPC_CR_EMU_SO_BIT = 59,
   PPC_CR_EMU_LT_BIT = 62
};

/* The 64 bit value for each value in PowerPC format */
extern const u64 ppc_cr_table[16];

/* This contains the entire state of the emulated PowerPC "Gekko" CPU.
 *
 * To minimize code size on x86, we want as much useful stuff in the first 256 bytes as possible.
 * ps needs to be relatively late in the struct due to it being larger than 256 bytes in itself.
 *
 * On AArch64, most load/store instructions support fairly large immediate offsets,
 * but not LDP/STP, which we want to use for accessing certain things.
 * These must be in the first 260 bytes: pc, npc
 * These must be in the first 520 bytes: gather_pipe_ptr, gather_pipe_base_ptr
 * Better code is generated if these are in the first 260 bytes: gpr
 * Better code is generated if these are in the first 520 bytes: ps
 * Unfortunately not all of those fit in 520 bytes, but we can fit most of ps and all of the rest.
 */
typedef struct ppc_state
{
   u32 pc; /* program counter */
   u32 npc;

   /* Storage for the stack pointer of the BLR optimization. */
   u8 *stored_stack_pointer;

   /* gather pipe pointer for JIT access */
   u8 *gather_pipe_ptr;
   u8 *gather_pipe_base_ptr;

   u32 gpr[32]; /* General purpose registers. r1 = stack pointer. */

#ifndef _M_X86_64
   /* The paired singles are strange : PS0 is stored in the full 64 bits of each FPR
    * but ps calculations are only done in 32-bit precision, and PS1 is only 32 bits.
    * Since we want to use SIMD, SSE2 is the only viable alternative - 2x double. */
   PPC_ALIGNED(16) ppc_ps_t ps[32];
#endif

   u64 cr[8];

   UReg_MSR msr;     /* machine state register */
   UReg_FPSCR fpscr; /* floating point flags/status bits */

   u32 feature_flags; /* FEATURE_FLAG_* */

   /* Exception management. */
   u32 Exceptions;

   /* Downcount for determining when we need to do timing
    * This isn't quite the right location for it, but it is here to accelerate the ARM JIT
    * This variable should be inside of the CoreTiming namespace if we wanted to be correct. */
   int downcount;

   /* XER, reformatted into byte fields for easier access. */
   u8 xer_ca;
   u8 xer_so_ov; /* format: (SO << 1) | OV */
   /* The Broadway CPU implements bits 16-23 of the XER register... even though it doesn't support
    * lscbx */
   u16 xer_stringctrl;

   /* Reservation monitor for lwarx and its friend stwcxd. These two don't really need to be
    * this early in the struct, but due to how the padding works out, they fit nicely here. */
   u32 reserve_address;
   bool reserve;

   bool pagetable_update_pending;
   bool m_enable_dcache;

#ifdef _M_X86_64
   /* What is before this is what is wanted in the first 256 bytes */
   u8 above_fits_in_first_0x100;

   PPC_ALIGNED(16) ppc_ps_t ps[32];
#endif

   u32 sr[16]; /* Segment registers. */

   /* special purpose registers - controls quantizers, DMA, and lots of other misc extensions.
    * also for power management, but we don't care about that.
    * JitArm64 needs 64-bit alignment for SPR_TL. */
   PPC_ALIGNED(8) u32 spr[1024];

   u8 *mem_ptr;

   /* The lowest the stack pointer may go for the BLR optimization's frames. */
   u8 *blr_stack_limit;

   u32 pagetable_base;
   u32 pagetable_mask;

   ppc_tlb_entry_t tlb[PPC_NUM_TLBS][PPC_TLB_SIZE / PPC_TLB_WAYS];

   ppc_icache_t iCache;
   ppc_cache_t dCache;
} ppc_state_t;

/* Easy register access macros. */
#define HID0(ppc_state) (*(UReg_HID0*)&(ppc_state).spr[SPR_HID0])
#define HID2(ppc_state) (*(UReg_HID2*)&(ppc_state).spr[SPR_HID2])
#define HID4(ppc_state) (*(UReg_HID4*)&(ppc_state).spr[SPR_HID4])
#define DMAU(ppc_state) (*(UReg_DMAU*)&(ppc_state).spr[SPR_DMAU])
#define DMAL(ppc_state) (*(UReg_DMAL*)&(ppc_state).spr[SPR_DMAL])
#define MMCR0(ppc_state) (*(UReg_MMCR0*)&(ppc_state).spr[SPR_MMCR0])
#define MMCR1(ppc_state) (*(UReg_MMCR1*)&(ppc_state).spr[SPR_MMCR1])
#define THRM1(ppc_state) (*(UReg_THRM12*)&(ppc_state).spr[SPR_THRM1])
#define THRM2(ppc_state) (*(UReg_THRM12*)&(ppc_state).spr[SPR_THRM2])
#define THRM3(ppc_state) (*(UReg_THRM3*)&(ppc_state).spr[SPR_THRM3])

#define LR(ppc_state) (ppc_state).spr[SPR_LR]
#define CTR(ppc_state) (ppc_state).spr[SPR_CTR]
#define SRR0(ppc_state) (ppc_state).spr[SPR_SRR0]
#define SRR1(ppc_state) (ppc_state).spr[SPR_SRR1]
#define GQR(ppc_state, x) (ppc_state).spr[SPR_GQR0 + (x)]
#define TL(ppc_state) (ppc_state).spr[SPR_TL]
#define TU(ppc_state) (ppc_state).spr[SPR_TU]

/* A double's bits, and the double of them */
static INLINE u64 ppc_double_bits(double value)
{
   u64 bits;
   memcpy(&bits, &value, sizeof(bits));
   return bits;
}

static INLINE double ppc_bits_double(u64 bits)
{
   double value;
   memcpy(&value, &bits, sizeof(value));
   return value;
}

static INLINE void ppc_set_ps(ppc_ps_t *ps, double ps0, double ps1)
{
   ps->ps0 = ppc_double_bits(ps0);
   ps->ps1 = ppc_double_bits(ps1);
}

static INLINE void ppc_set_ps_bits(ppc_ps_t *ps, u64 ps0, u64 ps1)
{
   ps->ps0 = ps0;
   ps->ps1 = ps1;
}

/* A field of the CR in PowerPC format */
static INLINE u32 ppc_cr_field(const ppc_state_t *ppc_state, u32 field)
{
   const u64 value = ppc_state->cr[field];
   return    ((u32)(value >> PPC_CR_EMU_SO_BIT) & (PPC_CR_LT | PPC_CR_SO))
           | (u32)((u32)value == 0) << PPC_CR_EQ_BIT | (u32)((s64)value > 0) << PPC_CR_GT_BIT;
}

static INLINE void ppc_set_cr_field(ppc_state_t *ppc_state, u32 field, u32 value)
{
   ppc_state->cr[field] = ppc_cr_table[value];
}

static INLINE u32 ppc_cr_bit(const ppc_state_t *ppc_state, u32 bit)
{
   return ppc_cr_field(ppc_state, bit >> 2) >> (3 - (bit & 3)) & 1;
}

static INLINE void ppc_set_cr_bit(ppc_state_t *ppc_state, u32 bit, u32 value)
{
   const u32 mask  = 8u >> (bit & 3);
   const u32 field = ppc_cr_field(ppc_state, bit >> 2);
   ppc_set_cr_field(ppc_state, bit >> 2, value & 1 ? field | mask : field & ~mask);
}

/* The whole CR in PowerPC format. These two are fairly slow. */
u32 ppc_cr(const ppc_state_t *ppc_state);
void ppc_set_cr(ppc_state_t *ppc_state, u32 cr);

static INLINE void ppc_update_cr1(ppc_state_t *ppc_state)
{
   ppc_set_cr_field(ppc_state, 1, ppc_state->fpscr.Hex >> 28);
}

static INLINE u32 ppc_xer(const ppc_state_t *ppc_state)
{
   return    ppc_state->xer_stringctrl | (u32)ppc_state->xer_ca << XER_CA_SHIFT
           | (u32)ppc_state->xer_so_ov << XER_OV_SHIFT;
}

static INLINE void ppc_set_xer(ppc_state_t *ppc_state, u32 xer)
{
   ppc_state->xer_stringctrl = (u16)(xer & 0xff7f);
   ppc_state->xer_ca         = (u8)(xer >> XER_CA_SHIFT & 1);
   ppc_state->xer_so_ov      = (u8)(xer >> XER_OV_SHIFT);
}

/* The overflow of an instruction, which SO keeps */
static INLINE void ppc_set_xer_ov(ppc_state_t *ppc_state, bool overflow)
{
   ppc_state->xer_so_ov = (u8)((ppc_state->xer_so_ov & XER_SO_MASK)
         | (overflow ? XER_SO_MASK | XER_OV_MASK : 0));
}

/* The class of a result, in the FPSCR */
void ppc_update_fprf_double(ppc_state_t *ppc_state, double value);
void ppc_update_fprf_single(ppc_state_t *ppc_state, float value);

/* After changes of the FPSCR's rounding mode and of MMCR0 or MMCR1. The JITs call these too. */
void ppc_rounding_mode_updated(const ppc_state_t *ppc_state);
void ppc_mmcr_updated(ppc_state_t *ppc_state);
void ppc_update_performance_monitor(u32 cycles, u32 num_load_stores, u32 num_fp_inst,
      ppc_state_t *ppc_state);

/* The CPU: its state, the core that runs it, and its symbols */
typedef struct power_pc
{
   ppc_state_t ppc_state;

   cpu_core_t *cpu_core_base;
   bool cpu_core_base_is_injected;
   enum ppc_core_mode mode;

   symbol_db_t symbol_db;

   size_t registered_config_callback_id;

   core_system_t *system;
} power_pc_t;

void ppc_construct(power_pc_t *ppc, core_system_t *system);
/* the caches' tables and the symbols freed */
void ppc_destroy(power_pc_t *ppc);

void ppc_init(power_pc_t *ppc, enum cpu_core_kind cpu_core);
void ppc_shutdown(power_pc_t *ppc);
void ppc_do_state(power_pc_t *ppc, struct pointer_wrap *p);
void ppc_reset(power_pc_t *ppc);

/* Has the instruction at address, or every one, read and compiled again */
void ppc_invalidate_instruction(power_pc_t *ppc, u32 address);
void ppc_invalidate_instructions(power_pc_t *ppc);

enum ppc_core_mode ppc_mode(const power_pc_t *ppc);
/* [NOT THREADSAFE] CPU Thread or Core::State::Uninitialized */
void ppc_set_mode(power_pc_t *ppc, enum ppc_core_mode new_mode);

/* Set the current CPU Core to the given implementation until removed. Remove the current
 * injected CPU Core by passing NULL. While an external cpu_core_t is injected, ppc_mode will
 * return PPC_CORE_MODE_INTERPRETER. Init() will be called when added and Shutdown() when removed.
 * [Threadsafety: Same as ppc_set_mode, except it cannot be called from inside the CPU run loop
 * on the CPU Thread - it doesn't make sense for a CPU to remove itself while it is in
 * State::Running] */
void ppc_inject_external_cpu_core(power_pc_t *ppc, cpu_core_t *core);

/* CPU Thread only, all of them. It's not threadsafe otherwise. */
void ppc_single_step(power_pc_t *ppc);
/* Until the state is not CPU_STATE_RUNNING */
void ppc_run_loop(power_pc_t *ppc);

/* The JITs call these too */
void ppc_check_exceptions(power_pc_t *ppc);
void ppc_check_external_exceptions(power_pc_t *ppc);
/* After a change of the MSR */
void ppc_msr_updated(power_pc_t *ppc);

u64 ppc_read_full_time_base_value(const power_pc_t *ppc);
void ppc_write_full_time_base_value(power_pc_t *ppc, u64 value);

RETRO_END_DECLS

#endif
