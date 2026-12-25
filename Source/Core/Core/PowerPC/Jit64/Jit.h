/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* ========================
 * See comments in Jit.c.
 * ======================== */

/* CR flags approach:
 *   * Store that "N+Z flag contains CR0" or "S+Z flag contains CR3".
 *   * All flag altering instructions flush this
 *   * A flush simply does a conditional write to the appropriate CRx.
 *   * If flag available, branch code can become absolutely trivial. */

#ifndef CORE_POWERPC_JIT64_JIT_H
#define CORE_POWERPC_JIT64_JIT_H

#include <stddef.h>

#include <boolean.h>
#include <compat/intrinsics.h>
#include <retro_common_api.h>

#include "Common/BitUtils.h"
#include "Common/CommonTypes.h"
#include "Common/FreeRangeSet.h"
#include "Common/x64Emitter.h"
#include "Core/PowerPC/Gekko.h"
#include "Core/PowerPC/Jit64/RegCache/JitRegCache.h"
#include "Core/PowerPC/Jit64Common/EmuCodeBlock.h"
#include "Core/PowerPC/Jit64Common/Jit64PowerPCState.h"
#include "Core/PowerPC/JitCommon/ConstantPropagation.h"
#include "Core/PowerPC/JitCommon/JitAsmCommon.h"
#include "Core/PowerPC/JitCommon/JitBase.h"
#include "Core/PowerPC/JitCommon/JitCache.h"
#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

#define JIT64_FREE_RANGES_RESERVED 4096
#define JIT64_MAX_FASTMEM_SITES 256

/* A fastmem access backpatched for a page the game had yet to map, with the code it had */
typedef struct jit64_fastmem_site
{
   u8 *start;
   u8 len;
   u8 code[31];
} jit64_fastmem_site_t;

typedef struct jit64
{
   jit_base_t base;

   /* The code of the blocks; the slow paths of the fastmem accesses that faulted; the dispatcher
    * and the common routines, and where each is */
   emu_code_block_t block;
   emu_code_block_t trampolines;
   emu_code_block_t asm_block;
   CommonAsmRoutinesBase routines;

   reg_cache_t gpr;
   reg_cache_t fpr;
   /* the values of the GPRs that are known, gpr's constants */
   const_prop_t constants;

   free_range_set_t free_ranges_near;
   free_range_set_t free_ranges_far;

   /* Fastmem accesses backpatched for a page the game had yet to map: a game that swaps its pages
    * in and out faults once on each, and would run the rest of its accesses there through the slow
    * path. Dropped with the code they are in. */
   jit64_fastmem_site_t fastmem_sites[JIT64_MAX_FASTMEM_SITES];
   u32 num_fastmem_sites;
} jit64_t;

/* The recompiler reached what it should not: says so, once told to go on carries on */
void jit64_report(const char *what, u32 value, const char *file, int line);
#define JIT64_REPORT(what, value) jit64_report((what), (value), __FILE__, __LINE__)
#define JIT64_ASSERT(condition) \
   do \
   { \
      if (!(condition)) \
         JIT64_REPORT(#condition, 0); \
   } while (0)
#ifdef _DEBUG
#define JIT64_DEBUG_ASSERT(condition) JIT64_ASSERT(condition)
#else
#define JIT64_DEBUG_ASSERT(condition) ((void)0)
#endif

/* An instruction, or a form of one, that is left to the interpreter; for use where the function
 * holds no register handles */
#define JIT64_FALLBACK_IF(condition) \
   do \
   { \
      if (condition) \
      { \
         jit64_fallback_to_interpreter(jit, inst); \
         return; \
      } \
   } while (0)
/* The same for a kind of them turned off for debugging: the name of one of jit_base_t's */
#define JIT64_DISABLE(setting) JIT64_FALLBACK_IF(jit->base.bJITOff || jit->base.setting)

/* ---- The compiler of blocks: Jit.c */

/* Calls the interpreter's function for the instruction, with every register written back */
void jit64_fallback_to_interpreter(jit64_t *jit, UGeckoInstruction inst);
void jit64_do_nothing(jit64_t *jit, UGeckoInstruction inst);
/* The BLR optimization's frame for a call that is compiled into the block */
void jit64_fake_bl_call(jit64_t *jit, u32 after);
/* After the MSR is written: what depends on it. scratch_reg is not msr's own. */
void jit64_msr_updated(jit64_t *jit, x64_oparg_t msr, X64Reg scratch_reg);
/* The end of a block, or of a path in one. bl: the exit is a call, which comes back to after. */
void jit64_write_exit(jit64_t *jit, u32 destination, bool bl, u32 after);
void jit64_write_exit_dest_in_rscratch(jit64_t *jit, bool bl, u32 after);
/* The return address is in RSCRATCH */
void jit64_write_blr_exit(jit64_t *jit);
void jit64_write_rfi_exit_dest_in_rscratch(jit64_t *jit);
void jit64_write_idle_exit(jit64_t *jit, u32 destination);
void jit64_write_exception_exit(jit64_t *jit);
void jit64_write_external_exception_exit(jit64_t *jit);
/* What a call to C has to save, and the additional ones */
u32 jit64_caller_saved_registers_in_use(const jit64_t *jit, u32 additional_registers);

/* ---- The instructions: Jit64_Tables.c */

/* Before the first instruction is compiled */
void jit64_tables_init(void);
void jit64_compile_instruction(jit64_t *jit, UGeckoInstruction inst);

/* ---- Branches: Jit_Branch.c */

void jit64_sc(jit64_t *jit, UGeckoInstruction inst);
void jit64_rfi(jit64_t *jit, UGeckoInstruction inst);
void jit64_bx(jit64_t *jit, UGeckoInstruction inst);
void jit64_bcx(jit64_t *jit, UGeckoInstruction inst);
void jit64_bcctrx(jit64_t *jit, UGeckoInstruction inst);
void jit64_bclrx(jit64_t *jit, UGeckoInstruction inst);

/* ---- Integers: Jit_Integer.c */

/* XER.OV and SO for an overflow that is known now */
void jit64_generate_constant_overflow(jit64_t *jit, bool overflow);
/* The carry of an instruction, known now, where the next one or XER wants it */
void jit64_finalize_carry(jit64_t *jit, bool ca);
/* The carry goes to XER if a host flag has it */
void jit64_flush_carry(jit64_t *jit);
/* CR0 for a result that is known now; may compile the branch after it too */
void jit64_finalize_immediate_rc(jit64_t *jit, s32 value);
void jit64_reg_imm(jit64_t *jit, UGeckoInstruction inst);
void jit64_cmpxx(jit64_t *jit, UGeckoInstruction inst);
void jit64_boolx(jit64_t *jit, UGeckoInstruction inst);
void jit64_extsxx(jit64_t *jit, UGeckoInstruction inst);
void jit64_subfic(jit64_t *jit, UGeckoInstruction inst);
void jit64_subfx(jit64_t *jit, UGeckoInstruction inst);
void jit64_mulli(jit64_t *jit, UGeckoInstruction inst);
void jit64_mullwx(jit64_t *jit, UGeckoInstruction inst);
void jit64_mulhwxx(jit64_t *jit, UGeckoInstruction inst);
void jit64_divwux(jit64_t *jit, UGeckoInstruction inst);
void jit64_divwx(jit64_t *jit, UGeckoInstruction inst);
void jit64_addx(jit64_t *jit, UGeckoInstruction inst);
void jit64_arithxex(jit64_t *jit, UGeckoInstruction inst);
void jit64_rlwinmx(jit64_t *jit, UGeckoInstruction inst);
void jit64_rlwimix(jit64_t *jit, UGeckoInstruction inst);
void jit64_rlwnmx(jit64_t *jit, UGeckoInstruction inst);
void jit64_negx(jit64_t *jit, UGeckoInstruction inst);
void jit64_srwx(jit64_t *jit, UGeckoInstruction inst);
void jit64_slwx(jit64_t *jit, UGeckoInstruction inst);
void jit64_srawx(jit64_t *jit, UGeckoInstruction inst);
void jit64_srawix(jit64_t *jit, UGeckoInstruction inst);
void jit64_cntlzwx(jit64_t *jit, UGeckoInstruction inst);
void jit64_twx(jit64_t *jit, UGeckoInstruction inst);

/* ---- Loads and stores: Jit_LoadStore.c */

void jit64_lxxx(jit64_t *jit, UGeckoInstruction inst);
void jit64_dcbx(jit64_t *jit, UGeckoInstruction inst);
void jit64_dcbt(jit64_t *jit, UGeckoInstruction inst);
void jit64_dcbz(jit64_t *jit, UGeckoInstruction inst);
void jit64_stx(jit64_t *jit, UGeckoInstruction inst);
void jit64_stxx(jit64_t *jit, UGeckoInstruction inst);
void jit64_lmw(jit64_t *jit, UGeckoInstruction inst);
void jit64_stmw(jit64_t *jit, UGeckoInstruction inst);
void jit64_eieio(jit64_t *jit, UGeckoInstruction inst);

/* ---- Floating point loads and stores: Jit_LoadStoreFloating.c */

void jit64_lfxxx(jit64_t *jit, UGeckoInstruction inst);
void jit64_stfxxx(jit64_t *jit, UGeckoInstruction inst);
void jit64_stfiwx(jit64_t *jit, UGeckoInstruction inst);

/* ---- Paired single loads and stores: Jit_LoadStorePaired.c */

void jit64_psq_stxx(jit64_t *jit, UGeckoInstruction inst);
void jit64_psq_lxx(jit64_t *jit, UGeckoInstruction inst);

/* ---- Floating point: Jit_FloatingPoint.c */

/* Rounds input to single precision into output, and sets FPRF where it is wanted */
void jit64_finalize_single_result(
      jit64_t *jit, X64Reg output, x64_oparg_t input, bool packed, bool duplicate);
/* Has a result that is a NaN be the one the PowerPC gives, in the far code; the caller sets the
 * branch's target. Ra, Rb and Rc may each be NULL for an input the instruction does not have. */
x64_fixup_branch_t jit64_handle_nans(jit64_t *jit, UGeckoInstruction inst, X64Reg xmm,
      X64Reg clobber, const x64_oparg_t *Ra, const x64_oparg_t *Rb, const x64_oparg_t *Rc);
void jit64_fp_arith(jit64_t *jit, UGeckoInstruction inst);
void jit64_fmaddxx(jit64_t *jit, UGeckoInstruction inst);
void jit64_fsign(jit64_t *jit, UGeckoInstruction inst);
void jit64_fselx(jit64_t *jit, UGeckoInstruction inst);
void jit64_fmrx(jit64_t *jit, UGeckoInstruction inst);
void jit64_float_compare(jit64_t *jit, UGeckoInstruction inst, bool upper);
void jit64_fcmpx(jit64_t *jit, UGeckoInstruction inst);
void jit64_fctiwx(jit64_t *jit, UGeckoInstruction inst);
void jit64_frspx(jit64_t *jit, UGeckoInstruction inst);
void jit64_frsqrtex(jit64_t *jit, UGeckoInstruction inst);
void jit64_fresx(jit64_t *jit, UGeckoInstruction inst);

/* ---- Paired singles: Jit_Paired.c */

void jit64_ps_mr(jit64_t *jit, UGeckoInstruction inst);
void jit64_ps_sum(jit64_t *jit, UGeckoInstruction inst);
void jit64_ps_muls(jit64_t *jit, UGeckoInstruction inst);
void jit64_ps_mergexx(jit64_t *jit, UGeckoInstruction inst);
void jit64_ps_rsqrte(jit64_t *jit, UGeckoInstruction inst);
void jit64_ps_res(jit64_t *jit, UGeckoInstruction inst);
void jit64_ps_cmpxx(jit64_t *jit, UGeckoInstruction inst);

/* ---- System registers: Jit_SystemRegisters.c */

/* Generates a branch that will check if a given bit of a CR register part is set or not */
x64_fixup_branch_t jit64_jump_if_cr_field_bit(jit64_t *jit, int field, int bit, bool jump_if_set);
void jit64_mtspr(jit64_t *jit, UGeckoInstruction inst);
void jit64_mfspr(jit64_t *jit, UGeckoInstruction inst);
void jit64_mtmsr(jit64_t *jit, UGeckoInstruction inst);
void jit64_mfmsr(jit64_t *jit, UGeckoInstruction inst);
void jit64_mftb(jit64_t *jit, UGeckoInstruction inst);
void jit64_mfcr(jit64_t *jit, UGeckoInstruction inst);
void jit64_mtcrf(jit64_t *jit, UGeckoInstruction inst);
void jit64_mcrf(jit64_t *jit, UGeckoInstruction inst);
void jit64_mcrxr(jit64_t *jit, UGeckoInstruction inst);
void jit64_crxxx(jit64_t *jit, UGeckoInstruction inst);
void jit64_mcrfs(jit64_t *jit, UGeckoInstruction inst);
void jit64_mffsx(jit64_t *jit, UGeckoInstruction inst);
void jit64_mtfsb0x(jit64_t *jit, UGeckoInstruction inst);
void jit64_mtfsb1x(jit64_t *jit, UGeckoInstruction inst);
void jit64_mtfsfix(jit64_t *jit, UGeckoInstruction inst);
void jit64_mtfsfx(jit64_t *jit, UGeckoInstruction inst);

RETRO_END_DECLS

#endif
