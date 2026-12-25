/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_JITARM64_JIT_H
#define CORE_POWERPC_JITARM64_JIT_H

#include <stddef.h>

#include <boolean.h>
#include <compat/intrinsics.h>
#include <retro_common_api.h>

#include "Common/Arm64Emitter.h"
#include "Common/BitUtils.h"
#include "Common/CodePtrMap.h"
#include "Common/CommonTypes.h"
#include "Common/FreeRangeSet.h"
#include "Core/PowerPC/Gekko.h"
#include "Core/PowerPC/JitArm64/JitArm64_RegCache.h"
#include "Core/PowerPC/JitArmCommon/BackPatch.h"
#include "Core/PowerPC/JitCommon/ConstantPropagation.h"
#include "Core/PowerPC/JitCommon/JitAsmCommon.h"
#include "Core/PowerPC/JitCommon/JitBase.h"
#include "Core/PowerPC/JitCommon/JitCache.h"
#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

/* The slow path of a memory access that runs its fast one until that faults, by the address the
 * fast one ends at */
typedef struct arm64_fastmem_site
{
   const u8 *slow_access_code;
   u32 length; /* the fast path's, in bytes */
} arm64_fastmem_site_t;
CODE_PTR_MAP_DEFINE(arm64_fastmem_sites, arm64_fastmem_site_t);

/* Code memory, and what of it no block uses */
typedef struct arm64_code_region
{
   arm64_code_block_t near_code;
   arm64_code_block_t far_code;
   free_range_set_t free_near;
   free_range_set_t free_far;
} arm64_code_region_t;

typedef struct jit_arm64
{
   jit_base_t base;

   /* the code it generates, and where the next instruction goes */
   arm64_code_block_t code;
   arm64_code_block_t far_code;
   bool in_far_code;
   /* Backed up when we switch to far code. */
   u8 *near_code;
   u8 *near_code_end;
   bool near_code_write_failed;
   CommonAsmRoutinesBase routines;

   arm64_reg_cache_t gpr;
   arm64_reg_cache_t fpr;
   /* the values of the GPRs that are known, gpr's immediates */
   const_prop_t constants;

   arm64_fastmem_sites_t fastmem_sites;

   /* Because B instructions can't jump farther than +/- 128 MiB, code memory is allocated like
    * this:
    *
    * regions[0].far_code: x MiB of unused space, followed by 64 - x MiB of far code
    * regions[0].near_code: 64 MiB of near code
    * regions[1].near_code: x MiB of asm routines, followed by 64 - x MiB of near code
    * regions[1].far_code: 64 MiB of far code
    *
    * This ensures that:
    *
    * * Any near code can reach any far code of the same region, and vice versa
    * * Any near code can reach any near code
    * * Any code can reach any asm routine
    *
    * The far code of one region can't reach that of the other, but that isn't needed, because all
    * blocks have their entry points in near code. */
   arm64_code_region_t regions[2];
} jit_arm64_t;

/* The recompiler reached what it should not: says so, once told to go on carries on */
void jit_arm64_report(const char *what, u32 value, const char *file, int line);
#define JIT_ARM64_REPORT(what, value) jit_arm64_report((what), (value), __FILE__, __LINE__)
#define JIT_ARM64_ASSERT(condition) \
   do \
   { \
      if (!(condition)) \
         JIT_ARM64_REPORT(#condition, 0); \
   } while (0)
#ifdef _DEBUG
#define JIT_ARM64_DEBUG_ASSERT(condition) JIT_ARM64_ASSERT(condition)
#else
#define JIT_ARM64_DEBUG_ASSERT(condition) ((void)0)
#endif

/* An instruction, or a form of one, that is left to the interpreter; for use where the function
 * holds no registers */
#define JIT_ARM64_FALLBACK_IF(condition) \
   do \
   { \
      if (condition) \
      { \
         jit_arm64_fallback_to_interpreter(jit, inst); \
         return; \
      } \
   } while (0)
/* The same for a kind of them turned off for debugging: the name of one of jit_base_t's */
#define JIT_ARM64_DISABLE(setting) JIT_ARM64_FALLBACK_IF(jit->base.bJITOff || jit->base.setting)

/* The register a value is accessed through as wide as it is */
typedef ARM64Reg (*arm64_reg_encoder_t)(ARM64Reg reg);

/* Simple functions to switch between near and far code emitting */
static INLINE void jit_arm64_switch_to_far_code(jit_arm64_t *jit)
{
   jit->near_code = jit->code.emit.code;
   jit->near_code_end = jit->code.emit.code_end;
   jit->near_code_write_failed = jit->code.emit.write_failed;
   common_arm64_set_code_ptr_unsafe(&jit->code.emit, jit->far_code.emit.code,
         jit->far_code.emit.code_end, jit->far_code.emit.write_failed);
   common_arm64_align_code16(&jit->code.emit);
   jit->in_far_code = true;
}

static INLINE void jit_arm64_switch_to_near_code(jit_arm64_t *jit)
{
   common_arm64_set_code_ptr_unsafe(&jit->far_code.emit, jit->code.emit.code,
         jit->code.emit.code_end, jit->code.emit.write_failed);
   common_arm64_set_code_ptr_unsafe(
         &jit->code.emit, jit->near_code, jit->near_code_end, jit->near_code_write_failed);
   jit->in_far_code = false;
}

/* How jit_arm64_emit_backpatch_routine implements an access */
enum arm64_access_mode
{
   /* Always calls the slow C code. For performance reasons, should generally only be used if
    * the guest address is known in advance and mmu_is_optimizable_ram_address returns false for
    * it. */
   ARM64_ACCESS_ALWAYS_SLOW,
   /* Only emits fast access code. Must only be used if the guest address is known in advance
    * and mmu_is_optimizable_ram_address returns true for it, otherwise Dolphin will likely
    * crash! */
   ARM64_ACCESS_ALWAYS_FAST,
   /* Best in most cases. If backpatching is possible (!emitting_routine && jo.fastmem):
    * Tries to run fast access code, and if that fails, uses backpatching to replace the code
    * with a call to the slow C code. Otherwise: Checks whether the fast access code will work,
    * then branches to either the fast access code or the slow C code. */
   ARM64_ACCESS_AUTO
};

/* ---- The compiler of blocks: Jit.c */

/* Calls the interpreter's function for the instruction, with every register written back */
void jit_arm64_fallback_to_interpreter(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_do_nothing(jit_arm64_t *jit, UGeckoInstruction inst);
/* Drops every frame the BLR optimization has made. Overwrites X0. */
void jit_arm64_reset_stack(jit_arm64_t *jit);
/* Branches while the guest's unreturned calls are within the budget. Overwrites the flags. */
arm64_fixup_branch_t jit_arm64_check_blr_stack(jit_arm64_t *jit, ARM64Reg scratch);
/* MEM_REG after MSR.DR may have changed */
void jit_arm64_emit_update_membase(jit_arm64_t *jit);
/* After the MSR is written, with a value that is known now, or in a register: what depends on it */
void jit_arm64_msr_updated_imm(jit_arm64_t *jit, u32 msr);
void jit_arm64_msr_updated(jit_arm64_t *jit, ARM64Reg msr);
/* The end of a block, or of a path in one, to an address that is known now, or in a register.
 * LK: the exit is a call, which comes back to exit_address_after_return, which
 * exit_address_after_return_reg has if it is valid. */
void jit_arm64_write_exit(jit_arm64_t *jit, u32 destination, bool LK, u32 exit_address_after_return,
      ARM64Reg exit_address_after_return_reg);
void jit_arm64_write_exit_reg(jit_arm64_t *jit, ARM64Reg dest, bool LK,
      u32 exit_address_after_return, ARM64Reg exit_address_after_return_reg);
/* The BLR optimization's frame for a call that is compiled into the block. W30 won't contain the
 * return address anymore after this function has been called! */
void jit_arm64_fake_lk_exit(
      jit_arm64_t *jit, u32 exit_address_after_return, ARM64Reg exit_address_after_return_reg);
/* The end of a block that is a return */
void jit_arm64_write_blr_exit(jit_arm64_t *jit, ARM64Reg dest);
/* An end that checks for exceptions first, or only external ones; always_exception: there is one */
void jit_arm64_write_exception_exit(
      jit_arm64_t *jit, u32 destination, bool only_external, bool always_exception);
void jit_arm64_write_exception_exit_reg(
      jit_arm64_t *jit, ARM64Reg dest, bool only_external, bool always_exception);
/* An end taken if the exception is pending, with temporary registers for the flush there. temp_fpr
 * can be INVALID_REG. */
void jit_arm64_write_conditional_exception_exit_with(jit_arm64_t *jit, int exception,
      ARM64Reg temp_gpr, ARM64Reg temp_fpr, u64 increment_sp_on_exit);

/* ---- The routines blocks share: JitAsm.c */

/* The dispatcher and the common routines, at the emitter */
void jit_arm64_generate_asm(jit_arm64_t *jit);

/* ---- Memory accesses: JitArm64_BackPatch.c */

/* This is the core routine for accessing emulated memory, with support for
 * many different kinds of loads and stores as well as fastmem/backpatching.
 *
 * Registers used:
 *
 *                 addr     scratch
 * Store:          X2       X1
 * Load:           X1
 * Zero 256:       X1       X30
 * Store float:    X2       Q0
 * Load float:     X1
 *
 * If mode == ARM64_ACCESS_ALWAYS_FAST, the addr argument can be any register.
 * Otherwise it must be the register listed in the table above.
 *
 * Additional scratch registers are used in the following situations:
 *
 * emitting_routine && mode == AUTO:                                            X0
 * emitting_routine && mode == AUTO && !(flags & BACKPATCH_FLAG_STORE):         X3
 * emitting_routine && mode != ALWAYS_SLOW && !jo.fastmem:                      X3
 * mode != ALWAYS_SLOW && !jo.fastmem:                                          X0
 * !emitting_routine && mode != ALWAYS_FAST && jo.memcheck &&
 *         (flags & BACKPATCH_FLAG_LOAD):                                       X0
 * !emitting_routine && mode != ALWAYS_SLOW && !jo.fastmem:                     X30
 * !emitting_routine && mode == AUTO && jo.fastmem:                             X30
 *
 * Furthermore:
 * - Any callee-saved register which isn't marked in gprs_to_push/fprs_to_push may be
 *   clobbered if mode != ARM64_ACCESS_ALWAYS_FAST.
 * - If !emitting_routine && mode != ARM64_ACCESS_ALWAYS_FAST && jo.memcheck, X30 must not
 *   contain a guest register. */
void jit_arm64_emit_backpatch_routine(jit_arm64_t *jit, u32 flags, enum arm64_access_mode mode,
      ARM64Reg RS, ARM64Reg addr, u32 gprs_to_push, u32 fprs_to_push, bool emitting_routine);
/* The PC goes to the PPC state. temp_gpr must be a valid register. */
void jit_arm64_flush_ppc_state_before_slow_access(jit_arm64_t *jit, ARM64Reg temp_gpr);

/* ---- The instructions: JitArm64_Tables.c */

/* Before the first instruction is compiled */
void jit_arm64_tables_init(void);
void jit_arm64_compile_instruction(jit_arm64_t *jit, UGeckoInstruction inst);

/* ---- Branches: JitArm64_Branch.c */

void jit_arm64_sc(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_rfi(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_bx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_bcx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_bcctrx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_bclrx(jit_arm64_t *jit, UGeckoInstruction inst);

/* ---- Integers: JitArm64_Integer.c */

/* CR0 for a result that is known now */
void jit_arm64_compute_rc0_imm(jit_arm64_t *jit, u32 imm);
/* XER.OV and SO for an overflow that is known now */
void jit_arm64_generate_constant_overflow(jit_arm64_t *jit, bool overflow);
/* The carry of an instruction, known now */
void jit_arm64_compute_carry_const(jit_arm64_t *jit, bool carry);
/* The carry goes to XER if a host flag has it, or it is only known here */
void jit_arm64_flush_carry(jit_arm64_t *jit);
void jit_arm64_arith_imm(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_addix(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_boolx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_addx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_extsxx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_cntlzwx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_negx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_cmp(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_cmpl(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_cmpi(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_cmpli(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_rlwinmx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_rlwnmx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_srawix(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_addic(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_mulli(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_mullwx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_mulhwx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_mulhwux(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_addzex(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_subfex(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_subfx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_subfzex(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_subfic(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_addex(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_addcx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_divwux(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_divwx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_slwx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_srwx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_srawx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_rlwimix(jit_arm64_t *jit, UGeckoInstruction inst);

/* ---- Loads and stores: JitArm64_LoadStore.c */

/* Looks the address up in the DBATs, and branches if a fast access might not do for it. Clobbers
 * tmp1 and tmp2. */
arm64_fixup_branch_t jit_arm64_check_if_safe_address(
      jit_arm64_t *jit, ARM64Reg addr, ARM64Reg tmp1, ARM64Reg tmp2);
void jit_arm64_lxx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_stx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_lmw(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_stmw(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_dcbx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_dcbt(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_dcbz(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_eieio(jit_arm64_t *jit, UGeckoInstruction inst);

/* ---- Floating point loads and stores: JitArm64_LoadStoreFloating.c */

void jit_arm64_lfxx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_stfxx(jit_arm64_t *jit, UGeckoInstruction inst);

/* ---- Paired single loads and stores: JitArm64_LoadStorePaired.c */

void jit_arm64_psq_lxx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_psq_stxx(jit_arm64_t *jit, UGeckoInstruction inst);

/* ---- Floating point: JitArm64_FloatingPoint.c */

/* FPRF for a result, where it is wanted */
void jit_arm64_set_fprf_if_needed(jit_arm64_t *jit, bool single, ARM64Reg reg);
/* Emulate the odd truncation/rounding that the PowerPC does on the RHS operand before
 * a single precision multiply. To be precise, it drops the low 28 bits of the mantissa,
 * rounding to nearest as it does. */
void jit_arm64_force_25bit_precision(jit_arm64_t *jit, ARM64Reg output, ARM64Reg input);
void jit_arm64_fp_arith(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_fp_logic(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_fselx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_frspx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_float_compare(jit_arm64_t *jit, UGeckoInstruction inst, bool upper);
void jit_arm64_fcmpx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_fctiwx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_fresx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_frsqrtex(jit_arm64_t *jit, UGeckoInstruction inst);
/* Since the following float conversion functions are used in non-arithmetic PPC float
 * instructions, they must convert floats bitexact and never flush denormals to zero or turn SNaNs
 * into QNaNs. This means we can't just use FCVT/FCVTL/FCVTN.
 *
 * They convert what guest_reg has, in src_reg, into dest_reg. scratch_reg can be INVALID_REG. */
void jit_arm64_convert_double_to_single_lower(
      jit_arm64_t *jit, size_t guest_reg, ARM64Reg dest_reg, ARM64Reg src_reg);
void jit_arm64_convert_single_to_double_lower(jit_arm64_t *jit, size_t guest_reg, ARM64Reg dest_reg,
      ARM64Reg src_reg, ARM64Reg scratch_reg);
void jit_arm64_convert_single_to_double_pair(jit_arm64_t *jit, size_t guest_reg, ARM64Reg dest_reg,
      ARM64Reg src_reg, ARM64Reg scratch_reg);

/* ---- Paired singles: JitArm64_Paired.c */

void jit_arm64_ps_mergexx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_ps_arith(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_ps_sel(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_ps_sumx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_ps_res(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_ps_rsqrte(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_ps_cmpxx(jit_arm64_t *jit, UGeckoInstruction inst);

/* ---- System registers: JitArm64_SystemRegisters.c */

/* Branches if the bit of the CR field is set, or if it is not */
arm64_fixup_branch_t jit_arm64_jump_if_cr_field_bit(
      jit_arm64_t *jit, int field, int bit, bool jump_if_set);
void jit_arm64_mtmsr(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_mfmsr(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_mcrf(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_mcrxr(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_mfsr(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_mfsrin(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_twx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_mfspr(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_mftb(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_mtspr(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_crxxx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_mfcr(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_mtcrf(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_mcrfs(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_mffsx(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_mtfsb0x(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_mtfsb1x(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_mtfsfix(jit_arm64_t *jit, UGeckoInstruction inst);
void jit_arm64_mtfsfx(jit_arm64_t *jit, UGeckoInstruction inst);

RETRO_END_DECLS

#endif
