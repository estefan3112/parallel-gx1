/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/Jit64Common/Jit64AsmCommon.h"

#include <stddef.h>

#include "Common/CPUDetect.h"
#include "Common/FloatUtils.h"
#include "Common/JitRegister.h"
#include "Common/x64Emitter.h"
#include "Core/PowerPC/Jit64Common/Jit64Constants.h"
#include "Core/PowerPC/Jit64Common/Jit64PowerPCState.h"

#define QUANTIZED_REGS_TO_SAVE \
   (ABI_ALL_CALLER_SAVED \
         & ~(COMMON_BIT(RSCRATCH) | COMMON_BIT(RSCRATCH2) | COMMON_BIT(RSCRATCH_EXTRA) \
               | COMMON_BIT(XMM0 + 16) | COMMON_BIT(XMM1 + 16)))

#define QUANTIZED_REGS_TO_SAVE_LOAD (QUANTIZED_REGS_TO_SAVE | COMMON_BIT(RSCRATCH2))

static const PPC_ALIGNED(16) u64 double_fraction[2] = {UINT64_C(0x000fffffffffffff), 0};
static const PPC_ALIGNED(16) u64 double_explicit_top_bit[2] = {UINT64_C(0x0010000000000000), 0};
static const PPC_ALIGNED(16) u64 double_top_two_bits[2] = {UINT64_C(0xc000000000000000), 0};
static const PPC_ALIGNED(16) u64 double_bottom_bits[2] = {UINT64_C(0x07ffffffe0000000), 0};

/* Since the following float conversion functions are used in non-arithmetic PPC float
 * instructions, they must convert floats bitexact and never flush denormals to zero or turn SNaNs
 * into QNaNs. This means we can't use CVTSS2SD/CVTSD2SS. */

/* Another problem is that officially, converting doubles to single format results in undefined
 * behavior.  Relying on undefined behavior is a bug so no software should ever do this.
 * Super Mario 64 (on Wii VC) accidentally relies on this behavior.  See issue #11173 */

/* This is the same algorithm used in the interpreter (and actual hardware)
 * The documentation states that the conversion of a double with an outside the
 * valid range for a single (or a single denormal) is undefined.
 * But testing on actual hardware shows it always picks bits 0..1 and 5..34
 * unless the exponent is in the range of 874 to 896. */

static void gen_convert_double_to_single(emu_code_block_t *e)
{
   x64_emitter_t *emit = &e->m_code.emit;
   x64_fixup_branch_t Denormalize;
   /* Input in XMM0, output to RSCRATCH
    * Clobbers RSCRATCH/RSCRATCH2/XMM0/XMM1 */

   const void *start = common_x64_get_code_ptr(emit);

   /* Grab Exponent */
   common_x64_movq_xmm_mr(emit, common_x64_r(RSCRATCH), XMM0);
   common_x64_mov(emit, 64, common_x64_r(RSCRATCH2), common_x64_r(RSCRATCH));
   common_x64_shr(emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(52));
   common_x64_and(emit, 16, common_x64_r(RSCRATCH), common_x64_imm16(0x7ff));

   /* Check if the double is in the range of valid single subnormal */
   common_x64_sub(emit, 16, common_x64_r(RSCRATCH), common_x64_imm16(874));
   common_x64_cmp(emit, 16, common_x64_r(RSCRATCH), common_x64_imm16(896 - 874));
   Denormalize = common_x64_j_cc(emit, CC_NA, X64_JUMP_SHORT);

   /* Don't Denormalize */

   if (cpu_info.bBMI2FastParallelBitOps)
   {
      /* Extract bits 0-1 and 5-34 */
      common_x64_mov(
            emit, 64, common_x64_r(RSCRATCH), common_x64_imm64(UINT64_C(0xc7ffffffe0000000)));
      common_x64_pext(emit, 64, RSCRATCH, RSCRATCH2, common_x64_r(RSCRATCH));
   }
   else
   {
      /* We want bits 0, 1 */
      jit64_avx_op(e, 0x66, 0xDB /* PAND */, XMM1, common_x64_r(XMM0),
            JIT64_MCONST(e, double_top_two_bits), true, false, XMM0);
      common_x64_psrlq_i(emit, XMM1, 32);

      /* And 5 through to 34 */
      common_x64_pand(emit, XMM0, JIT64_MCONST(e, double_bottom_bits));
      common_x64_psrlq_i(emit, XMM0, 29);

      /* OR them together */
      common_x64_por(emit, XMM0, common_x64_r(XMM1));
      common_x64_movd_xmm_mr(emit, common_x64_r(RSCRATCH), XMM0);
   }
   common_x64_ret(emit);

   /* Denormalise */
   common_x64_set_jump_target(emit, Denormalize);

   /* shift = (905 - Exponent) plus the 21 bit double to single shift */
   common_x64_neg(emit, 16, common_x64_r(RSCRATCH));
   common_x64_add(emit, 16, common_x64_r(RSCRATCH), common_x64_imm16((905 + 21) - 874));
   common_x64_movq_xmm_rm(emit, XMM1, common_x64_r(RSCRATCH));

   /* XMM0 = fraction | UINT64_C(0x0010000000000000) */
   common_x64_pand(emit, XMM0, JIT64_MCONST(e, double_fraction));
   common_x64_por(emit, XMM0, JIT64_MCONST(e, double_explicit_top_bit));

   /* fraction >> shift */
   common_x64_psrlq(emit, XMM0, common_x64_r(XMM1));
   common_x64_movd_xmm_mr(emit, common_x64_r(RSCRATCH), XMM0);

   /* OR the sign bit in. */
   common_x64_shr(emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(32));
   common_x64_and(emit, 32, common_x64_r(RSCRATCH2), common_x64_imm32(0x80000000));

   common_x64_or(emit, 32, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH2));
   common_x64_ret(emit);

   common_jit_register(start, common_x64_get_code_ptr(emit), "JIT_cdts");
}

static void gen_frsqrte(emu_code_block_t *e)
{
   x64_emitter_t *emit = &e->m_code.emit;
   x64_fixup_branch_t complex, nan_or_inf, nonzero, skip_set_fx1, inf, negative, denormal,
         skip_set_fx2;
   const void *start = common_x64_get_code_ptr(emit);

   /* Assume input in XMM0.
    * This function clobbers all three RSCRATCH. */
   common_x64_movq_xmm_mr(emit, common_x64_r(RSCRATCH), XMM0);

   /* Extract exponent */
   common_x64_mov(emit, 64, common_x64_r(RSCRATCH_EXTRA), common_x64_r(RSCRATCH));
   common_x64_shr(emit, 64, common_x64_r(RSCRATCH_EXTRA), common_x64_imm8(52));

   /* Negatives, zeros, denormals, infinities and NaNs take the complex path. */
   common_x64_lea(emit, 32, RSCRATCH2, common_x64_mdisp(RSCRATCH_EXTRA, -1));
   common_x64_cmp(emit, 32, common_x64_r(RSCRATCH2), common_x64_imm32(0x7FE));
   complex = common_x64_j_cc(emit, CC_AE, X64_JUMP_NEAR);

   common_x64_sub(emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_imm32(0x3FD));
   common_x64_sar(emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_imm8(1));
   common_x64_mov(emit, 32, common_x64_r(RSCRATCH2), common_x64_imm32(0x3FF));
   common_x64_sub(emit, 32, common_x64_r(RSCRATCH2), common_x64_r(RSCRATCH_EXTRA));
   common_x64_shl(emit, 64, common_x64_r(RSCRATCH2),
         common_x64_imm8(52)); /* exponent = ((0x3FFLL << 52) - ((exponent - (0x3FELL << */
                               /* 52)) / 2)) & (0x7FFLL << 52); */

   common_x64_mov(emit, 64, common_x64_r(RSCRATCH_EXTRA), common_x64_r(RSCRATCH));
   common_x64_shr(emit, 64, common_x64_r(RSCRATCH_EXTRA), common_x64_imm8(48));
   common_x64_and(emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_imm8(0x1F));

   common_x64_push_r(emit, RSCRATCH2);
   common_x64_mov(emit, 64, common_x64_r(RSCRATCH2),
         common_x64_imm_ptr(JIT64_CONSTANT(e, common_frsqrte_expected)));

   common_x64_shr(emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(37));
   common_x64_and(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(0x7FF));
   common_x64_imul_r(emit, 32, RSCRATCH,
         common_x64_mcomplex(
               RSCRATCH2, RSCRATCH_EXTRA, SCALE_8, offsetof(common_base_and_dec_t, dec)));
   common_x64_add(emit, 32, common_x64_r(RSCRATCH),
         common_x64_mcomplex(
               RSCRATCH2, RSCRATCH_EXTRA, SCALE_8, offsetof(common_base_and_dec_t, base)));
   common_x64_shl(emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(26));

   common_x64_pop_r(emit, RSCRATCH2);
   common_x64_or(emit, 64, common_x64_r(RSCRATCH2),
         common_x64_r(RSCRATCH)); /* vali |= (s64)(frsqrte_expected_base[index] + */
                                  /* frsqrte_expected_dec[index] * (i % 2048)) << 26; */
   common_x64_movq_xmm_rm(emit, XMM0, common_x64_r(RSCRATCH2));
   common_x64_ret(emit);

   common_x64_set_jump_target(emit, complex);
   common_x64_and(emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_imm32(0x7FF));
   common_x64_cmp(emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_imm32(0x7FF));
   nan_or_inf = common_x64_j_cc(emit, CC_E, X64_JUMP_SHORT);

   common_x64_mov(emit, 64, common_x64_r(RSCRATCH2), common_x64_r(RSCRATCH));
   common_x64_shl(emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(1));
   nonzero = common_x64_j_cc(emit, CC_NZ, X64_JUMP_SHORT);

   /* +0.0 or -0.0 */
   common_x64_test(emit, 32, PPCSTATE(fpscr), common_x64_imm32(FPSCR_ZX));
   skip_set_fx1 = common_x64_j_cc(emit, CC_NZ, X64_JUMP_SHORT);
   common_x64_or(emit, 32, PPCSTATE(fpscr), common_x64_imm32(FPSCR_FX | FPSCR_ZX));
   common_x64_set_jump_target(emit, skip_set_fx1);
   common_x64_mov(
         emit, 64, common_x64_r(RSCRATCH2), common_x64_imm64(UINT64_C(0x7FF0000000000000)));
   common_x64_or(emit, 64, common_x64_r(RSCRATCH2), common_x64_r(RSCRATCH));
   common_x64_movq_xmm_rm(emit, XMM0, common_x64_r(RSCRATCH2));
   common_x64_ret(emit);

   /* SNaN or QNaN or +Inf or -Inf */
   common_x64_set_jump_target(emit, nan_or_inf);
   common_x64_mov(emit, 64, common_x64_r(RSCRATCH2), common_x64_r(RSCRATCH));
   common_x64_shl(emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(12));
   inf = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);
   common_x64_bts(emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(51));
   common_x64_movq_xmm_rm(emit, XMM0, common_x64_r(RSCRATCH));
   common_x64_ret(emit);
   common_x64_set_jump_target(emit, inf);
   common_x64_test(emit, 64, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH));
   negative = common_x64_j_cc(emit, CC_S, X64_JUMP_SHORT);
   common_x64_xorpd(emit, XMM0, common_x64_r(XMM0));
   common_x64_ret(emit);

   common_x64_set_jump_target(emit, nonzero);
   denormal = common_x64_j_cc(emit, CC_NC, X64_JUMP_SHORT);

   /* Negative sign */
   common_x64_set_jump_target(emit, negative);
   common_x64_test(emit, 32, PPCSTATE(fpscr), common_x64_imm32(FPSCR_VXSQRT));
   skip_set_fx2 = common_x64_j_cc(emit, CC_NZ, X64_JUMP_SHORT);
   common_x64_or(emit, 32, PPCSTATE(fpscr), common_x64_imm32(FPSCR_FX | FPSCR_VXSQRT));
   common_x64_set_jump_target(emit, skip_set_fx2);
   common_x64_mov(
         emit, 64, common_x64_r(RSCRATCH2), common_x64_imm64(UINT64_C(0x7FF8000000000000)));
   common_x64_movq_xmm_rm(emit, XMM0, common_x64_r(RSCRATCH2));
   common_x64_ret(emit);

   common_x64_set_jump_target(emit, denormal);
   common_x64_abi_push_registers_and_adjust_stack(emit, QUANTIZED_REGS_TO_SAVE, 8, 0);
   common_x64_abi_call_function(emit, (const void *)common_approximate_reciprocal_square_root);
   common_x64_abi_pop_registers_and_adjust_stack(emit, QUANTIZED_REGS_TO_SAVE, 8, 0);
   common_x64_ret(emit);

   common_jit_register(start, common_x64_get_code_ptr(emit), "JIT_Frsqrte");
}

static void gen_fres(emu_code_block_t *e)
{
   x64_emitter_t *emit = &e->m_code.emit;
   x64_fixup_branch_t zero, complex, skip_set_fx1;
   const void *start = common_x64_get_code_ptr(emit);

   /* Assume input in XMM0.
    * This function clobbers all three RSCRATCH. */
   common_x64_movq_xmm_mr(emit, common_x64_r(RSCRATCH), XMM0);

   /* Zero inputs set an exception and take the complex path. */
   common_x64_test(emit, 64, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH));
   zero = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);

   common_x64_mov(emit, 64, common_x64_r(RSCRATCH_EXTRA), common_x64_r(RSCRATCH));
   common_x64_shr(emit, 64, common_x64_r(RSCRATCH_EXTRA), common_x64_imm8(52));
   common_x64_mov(emit, 32, common_x64_r(RSCRATCH2), common_x64_r(RSCRATCH_EXTRA));
   common_x64_and(emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_imm32(0x7FF)); /* exp */
   common_x64_and(emit, 32, common_x64_r(RSCRATCH2), common_x64_imm32(0x800));      /* sign */
   common_x64_sub(emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_imm32(895));
   common_x64_cmp(emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_imm32(1149 - 895));
   /* Take the complex path for very large/small exponents. */
   complex = common_x64_j_cc(emit, CC_AE, X64_JUMP_SHORT); /* if (exp < 895 || exp >= 1149) */

   common_x64_sub(emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_imm32(0x7FD - 895));
   common_x64_neg(emit, 32, common_x64_r(RSCRATCH_EXTRA));
   common_x64_or(emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_r(RSCRATCH2));
   common_x64_shl(
         emit, 64, common_x64_r(RSCRATCH_EXTRA), common_x64_imm8(52)); /* vali = sign | exponent */

   common_x64_mov(emit, 64, common_x64_r(RSCRATCH2), common_x64_r(RSCRATCH));
   common_x64_shr(emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(37));
   common_x64_shr(emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(47));
   common_x64_and(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(0x3FF)); /* i % 1024 */
   common_x64_and(emit, 32, common_x64_r(RSCRATCH2), common_x64_imm8(0x1F));  /* i / 1024 */

   common_x64_push_r(emit, RSCRATCH_EXTRA);
   common_x64_mov(emit, 64, common_x64_r(RSCRATCH_EXTRA),
         common_x64_imm_ptr(JIT64_CONSTANT(e, common_fres_expected)));

   common_x64_imul_r(emit, 32, RSCRATCH,
         common_x64_mcomplex(
               RSCRATCH_EXTRA, RSCRATCH2, SCALE_8, offsetof(common_base_and_dec_t, dec)));
   common_x64_add(emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(1));
   common_x64_shr(emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(1));

   common_x64_mov(emit, 32, common_x64_r(RSCRATCH2),
         common_x64_mcomplex(
               RSCRATCH_EXTRA, RSCRATCH2, SCALE_8, offsetof(common_base_and_dec_t, base)));
   common_x64_sub(emit, 32, common_x64_r(RSCRATCH2), common_x64_r(RSCRATCH));
   common_x64_shl(emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(29));

   common_x64_pop_r(emit, RSCRATCH_EXTRA);

   common_x64_or(emit, 64, common_x64_r(RSCRATCH2),
         common_x64_r(RSCRATCH_EXTRA)); /* vali |= (s64)(fres_expected_base[i / 1024] - */
                                        /* (fres_expected_dec[i / 1024] * (i % 1024) + 1) / 2)
                                         * << 29 */
   common_x64_movq_xmm_rm(emit, XMM0, common_x64_r(RSCRATCH2));
   common_x64_ret(emit);

   /* Exception flags for zero input. */
   common_x64_set_jump_target(emit, zero);
   common_x64_test(emit, 32, PPCSTATE(fpscr), common_x64_imm32(FPSCR_ZX));
   skip_set_fx1 = common_x64_j_cc(emit, CC_NZ, X64_JUMP_SHORT);
   common_x64_or(emit, 32, PPCSTATE(fpscr), common_x64_imm32(FPSCR_FX | FPSCR_ZX));
   common_x64_set_jump_target(emit, skip_set_fx1);

   common_x64_set_jump_target(emit, complex);
   common_x64_abi_push_registers_and_adjust_stack(emit, QUANTIZED_REGS_TO_SAVE, 8, 0);
   common_x64_abi_call_function(emit, (const void *)common_approximate_reciprocal);
   common_x64_abi_pop_registers_and_adjust_stack(emit, QUANTIZED_REGS_TO_SAVE, 8, 0);
   common_x64_ret(emit);

   common_jit_register(start, common_x64_get_code_ptr(emit), "JIT_Fres");
}

static void gen_mfcr(emu_code_block_t *e)
{
   x64_emitter_t *emit = &e->m_code.emit;
   const void *start = common_x64_get_code_ptr(emit);

   /* Input: none
    * Output: RSCRATCH
    * This function clobbers all three RSCRATCH. */
   X64Reg dst = RSCRATCH;
   X64Reg tmp = RSCRATCH2;
   X64Reg cr_val = RSCRATCH_EXTRA;
   int i;

   common_x64_xor(emit, 32, common_x64_r(dst), common_x64_r(dst));
   /* Upper bits of tmp need to be zeroed. */
   common_x64_xor(emit, 32, common_x64_r(tmp), common_x64_r(tmp));
   for (i = 0; i < 8; i++)
   {
      if (i != 0)
         common_x64_shl(emit, 32, common_x64_r(dst), common_x64_imm8(4));

      common_x64_mov(emit, 64, common_x64_r(cr_val), PPCSTATE_CR(i));

      /* EQ: Bits 31-0 == 0; set flag bit 1 */
      common_x64_test(emit, 32, common_x64_r(cr_val), common_x64_r(cr_val));
      common_x64_setcc(emit, CC_Z, common_x64_r(tmp));
      common_x64_lea(emit, 32, dst, common_x64_mcomplex(dst, tmp, SCALE_2, 0));

      /* GT: Value > 0; set flag bit 2 */
      common_x64_test(emit, 64, common_x64_r(cr_val), common_x64_r(cr_val));
      common_x64_setcc(emit, CC_G, common_x64_r(tmp));
      common_x64_lea(emit, 32, dst, common_x64_mcomplex(dst, tmp, SCALE_4, 0));

      /* SO: Bit 59 set; set flag bit 0
       * LT: Bit 62 set; set flag bit 3 */
      common_x64_shr(emit, 64, common_x64_r(cr_val), common_x64_imm8(PPC_CR_EMU_SO_BIT));
      common_x64_and(emit, 32, common_x64_r(cr_val), common_x64_imm8(PPC_CR_LT | PPC_CR_SO));
      common_x64_or(emit, 32, common_x64_r(dst), common_x64_r(cr_val));
   }
   common_x64_ret(emit);

   common_jit_register(start, common_x64_get_code_ptr(emit), "JIT_Mfcr");
}

/* Inputs:
 * XMM0: First error term
 * XMM1: Result with potentially incorrect rounding
 * XMM2: Second error term, negated
 *
 * Outputs result with corrected rounding in XMM1.
 * Clobbers RSCRATCH, RSCRATCH2, XMM0, XMM2, and flags. */
static void gen_fmadds_eft(emu_code_block_t *e)
{
   x64_emitter_t *emit = &e->m_code.emit;
   x64_fixup_branch_t even_tie;
   const u8 *ret;

   /* Check if XMM1 is an even tie, i.e. check (input & 0x1fffffff) == 0x10000000 */
   common_x64_movq_xmm_mr(emit, common_x64_r(RSCRATCH), XMM1);
   common_x64_mov(emit, 32, common_x64_r(RSCRATCH2), common_x64_imm32(0x80000000));
   common_x64_lea(emit, 32, RSCRATCH2, common_x64_mcomplex(RSCRATCH2, RSCRATCH, SCALE_8, 0));
   common_x64_test(emit, 32, common_x64_r(RSCRATCH2), common_x64_r(RSCRATCH2));
   even_tie = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);

   ret = common_x64_get_code_ptr(emit);
   common_x64_ret(emit);

   /* Check if the error is 0 */
   common_x64_set_jump_target(emit, even_tie);
   common_x64_subsd(emit, XMM0, common_x64_r(XMM2));
   common_x64_xorpd(emit, XMM2, common_x64_r(XMM2));
   common_x64_ucomisd(emit, XMM0, common_x64_r(XMM2));
   common_x64_j_cc_to(emit, CC_E, ret);

   /* Round XMM1 up or down */
   common_x64_movq_xmm_mr(emit, common_x64_r(RSCRATCH2), XMM0);
   common_x64_xor(emit, 64, common_x64_r(RSCRATCH2), common_x64_r(RSCRATCH));
   common_x64_sar(emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(63));
   common_x64_or(emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(1));
   common_x64_add(emit, 64, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH2));
   common_x64_movq_xmm_rm(emit, XMM1, common_x64_r(RSCRATCH));
   common_x64_ret(emit);
}

static const PPC_ALIGNED(16) u64 double_msb[2] = {
      UINT64_C(0x8000000000000000), UINT64_C(0x8000000000000000)};
static const PPC_ALIGNED(16) u64 double_lsb[2] = {1, 1};

/* Inputs:
 * XMM0: First error terms
 * XMM1: Results with potentially incorrect rounding
 * XMM2: Second error terms, negated
 *
 * Outputs results with corrected rounding in XMM1. Clobbers RSCRATCH, XMM0-XMM3, and flags. */
static void gen_ps_madd_eft(emu_code_block_t *e)
{
   x64_emitter_t *emit = &e->m_code.emit;
   x64_fixup_branch_t even_tie;
   /* Check if XMM1 has an even tie, i.e. check (input & 0x1fffffff) == 0x10000000 */
   jit64_avx_shift(e, common_x64_vpsllq, common_x64_psllq, XMM3, XMM1, 35);
   if (cpu_info.bSSE4_1)
   {
      common_x64_pcmpeqq(emit, XMM3, JIT64_MCONST(e, double_msb));
   }
   else
   {
      common_x64_pcmpeqw(emit, XMM3, JIT64_MCONST(e, double_msb));
      common_x64_pshufd(emit, XMM3, common_x64_r(XMM3), 0xF5);
   }

   /* Just for performance, exit early if there is no even tie */
   if (cpu_info.bSSE4_1)
   {
      common_x64_ptest(emit, XMM3, common_x64_r(XMM3));
   }
   else
   {
      common_x64_pmovmskb(emit, RSCRATCH, common_x64_r(XMM3));
      common_x64_test(emit, 32, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH));
   }
   even_tie = common_x64_j_cc(emit, CC_NZ, X64_JUMP_SHORT);
   common_x64_ret(emit);
   common_x64_set_jump_target(emit, even_tie);

   /* Check if the error is zero */
   common_x64_subpd(emit, XMM0, common_x64_r(XMM2));
   common_x64_xorpd(emit, XMM2, common_x64_r(XMM2));
   common_x64_cmppd(emit, XMM2, common_x64_r(XMM0), CMP_EQ);

   /* Store -1 or 1 in XMM0 depending on whether we're rounding down or up */
   common_x64_pxor(emit, XMM0, common_x64_r(XMM1));
   common_x64_psrad(emit, XMM0, 31);
   common_x64_pshufd(emit, XMM0, common_x64_r(XMM0), 0xF5);
   common_x64_por(emit, XMM0, JIT64_MCONST(e, double_lsb));

   /* Round the elements that have both a non-zero error and an even tie */
   common_x64_pandn(emit, XMM2, common_x64_r(XMM3));
   common_x64_pand(emit, XMM0, common_x64_r(XMM2));
   common_x64_paddq(emit, XMM1, common_x64_r(XMM0));
   common_x64_ret(emit);
}

/* Safe + Fast Quantizers, originally from JITIL by magumagu */
static const PPC_ALIGNED(16) float m_65535[4] = {65535.0f, 65535.0f, 65535.0f, 65535.0f};
static const PPC_ALIGNED(16) float m_32767 = 32767.0f;
static const PPC_ALIGNED(16) float m_m32768 = -32768.0f;
static const PPC_ALIGNED(16) float m_255 = 255.0f;
static const PPC_ALIGNED(16) float m_127 = 127.0f;
static const PPC_ALIGNED(16) float m_m128 = -128.0f;

/* Sizes of the various quantized store types */
static const u8 s_sizes[8] = {32, 0, 0, 0, 8, 16, 8, 16};

/* How a quantized access reaches memory: in line as any other of a block, but one in a routine has
 * no PC and may not fault */
static int access_flags(bool is_inline)
{
   if (is_inline)
      return 0;
   return SAFE_LOADSTORE_NO_FASTMEM | SAFE_LOADSTORE_NO_PROLOG | SAFE_LOADSTORE_DR_ON
          | SAFE_LOADSTORE_NO_UPDATE_PC;
}

static void gen_quantized_store_float(emu_code_block_t *e, bool single)
{
   x64_emitter_t *emit = &e->m_code.emit;
   if (single)
   {
      /* Easy! */
      common_x64_movd_xmm_mr(emit, common_x64_r(RSCRATCH), XMM0);
   }
   else
   {
      if (cpu_info.bSSSE3)
      {
         common_x64_pshufb(emit, XMM0, JIT64_MCONST(e, pbswapShuffle2x4));
         common_x64_movq_xmm_mr(emit, common_x64_r(RSCRATCH), XMM0);
      }
      else
      {
         common_x64_movq_xmm_mr(emit, common_x64_r(RSCRATCH), XMM0);
         common_x64_rol(emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(32));
         common_x64_bswap(emit, 64, RSCRATCH);
      }
   }
}

void jit64_gen_quantized_store(emu_code_block_t *e, bool single, EQuantizeType type, int quantize)
{
   x64_emitter_t *emit = &e->m_code.emit;
   /* In: one or two single floats in XMM0, if quantize is -1, a quantization factor in RSCRATCH2 */

   const int size = s_sizes[type] * (single ? 1 : 2);
   int flags = access_flags(quantize != -1);

   /* illegal */
   if (type == QUANTIZE_INVALID1 || type == QUANTIZE_INVALID2 || type == QUANTIZE_INVALID3)
   {
      common_x64_ud2(emit);
      return;
   }

   if (type == QUANTIZE_FLOAT)
   {
      gen_quantized_store_float(e, single);
   }
   else if (single)
   {
      if (quantize == -1)
      {
         common_x64_shr(emit, 32, common_x64_r(RSCRATCH2), common_x64_imm8(5));
         common_x64_lea(emit, 64, RSCRATCH, JIT64_MCONST(e, m_quantizeTableS));
         common_x64_mulss(emit, XMM0, common_x64_mreg_sum(RSCRATCH2, RSCRATCH));
      }
      else if (quantize > 0)
      {
         common_x64_mulss(emit, XMM0, JIT64_MCONST_AT(e, m_quantizeTableS, quantize * 2));
      }

      switch (type)
      {
         case QUANTIZE_U8:
            common_x64_xorps(emit, XMM1, common_x64_r(XMM1));
            common_x64_maxss(emit, XMM0, common_x64_r(XMM1));
            common_x64_minss(emit, XMM0, JIT64_MCONST(e, m_255));
            break;
         case QUANTIZE_S8:
            common_x64_maxss(emit, XMM0, JIT64_MCONST(e, m_m128));
            common_x64_minss(emit, XMM0, JIT64_MCONST(e, m_127));
            break;
         case QUANTIZE_U16:
            common_x64_xorps(emit, XMM1, common_x64_r(XMM1));
            common_x64_maxss(emit, XMM0, common_x64_r(XMM1));
            common_x64_minss(emit, XMM0, JIT64_MCONST(e, m_65535));
            break;
         case QUANTIZE_S16:
            common_x64_maxss(emit, XMM0, JIT64_MCONST(e, m_m32768));
            common_x64_minss(emit, XMM0, JIT64_MCONST(e, m_32767));
            break;
         default:
            break;
      }

      common_x64_cvttss2si(emit, RSCRATCH, common_x64_r(XMM0));
   }
   else
   {
      if (quantize == -1)
      {
         common_x64_shr(emit, 32, common_x64_r(RSCRATCH2), common_x64_imm8(5));
         common_x64_lea(emit, 64, RSCRATCH, JIT64_MCONST(e, m_quantizeTableS));
         common_x64_movq_xmm_rm(emit, XMM1, common_x64_mreg_sum(RSCRATCH2, RSCRATCH));
         common_x64_mulps(emit, XMM0, common_x64_r(XMM1));
      }
      else if (quantize > 0)
      {
         common_x64_movq_xmm_rm(emit, XMM1, JIT64_MCONST_AT(e, m_quantizeTableS, quantize * 2));
         common_x64_mulps(emit, XMM0, common_x64_r(XMM1));
      }

      /* Special case: if we don't have PACKUSDW we need to clamp to zero as well so the shuffle
       * below can work */
      if (type == QUANTIZE_U16 && !cpu_info.bSSE4_1)
      {
         common_x64_xorps(emit, XMM1, common_x64_r(XMM1));
         common_x64_maxps(emit, XMM0, common_x64_r(XMM1));
      }

      /* According to Intel Docs CVTPS2DQ writes 0x80000000 if the source floating point value
       * is out of int32 range while it's OK for large negatives, it isn't for positives
       * I don't know whether the overflow actually happens in any games but it potentially can
       * cause problems, so we need some clamping */
      common_x64_minps(emit, XMM0, JIT64_MCONST(e, m_65535));
      common_x64_cvttps2dq(emit, XMM0, common_x64_r(XMM0));

      switch (type)
      {
         case QUANTIZE_U8:
            common_x64_packssdw(emit, XMM0, common_x64_r(XMM0));
            common_x64_packuswb(emit, XMM0, common_x64_r(XMM0));
            common_x64_movd_xmm_mr(emit, common_x64_r(RSCRATCH), XMM0);
            break;
         case QUANTIZE_S8:
            common_x64_packssdw(emit, XMM0, common_x64_r(XMM0));
            common_x64_packsswb(emit, XMM0, common_x64_r(XMM0));
            common_x64_movd_xmm_mr(emit, common_x64_r(RSCRATCH), XMM0);
            break;
         case QUANTIZE_U16:
            if (cpu_info.bSSE4_1)
            {
               common_x64_packusdw(
                     emit, XMM0, common_x64_r(XMM0)); /* AAAABBBB CCCCDDDD ... -> AABBCCDD ... */
               common_x64_movd_xmm_mr(
                     emit, common_x64_r(RSCRATCH), XMM0); /* AABBCCDD ... -> AABBCCDD */
               common_x64_bswap(emit, 32, RSCRATCH);      /* AABBCCDD -> DDCCBBAA */
               common_x64_rol(emit, 32, common_x64_r(RSCRATCH),
                     common_x64_imm8(16)); /* DDCCBBAA -> BBAADDCC */
            }
            else
            {
               /* We don't have PACKUSDW so we'll shuffle instead (assumes 32-bit values >= 0 and
                * < 65536) */
               common_x64_pshuflw(
                     emit, XMM0, common_x64_r(XMM0), 2); /* AABB0000 CCDD0000 ... -> CCDDAABB ... */
               common_x64_movd_xmm_mr(
                     emit, common_x64_r(RSCRATCH), XMM0); /* CCDDAABB ... -> CCDDAABB */
               common_x64_bswap(emit, 32, RSCRATCH);      /* CCDDAABB -> BBAADDCC */
            }
            break;
         case QUANTIZE_S16:
            common_x64_packssdw(emit, XMM0, common_x64_r(XMM0));
            common_x64_movd_xmm_mr(emit, common_x64_r(RSCRATCH), XMM0);
            common_x64_bswap(emit, 32, RSCRATCH);
            common_x64_rol(emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(16));
            break;
         default:
            break;
      }
   }

   if (!single)
      flags |= SAFE_LOADSTORE_NO_SWAP;

   jit64_safe_write_reg_to_reg(
         e, common_x64_r(RSCRATCH), RSCRATCH_EXTRA, size, 0, QUANTIZED_REGS_TO_SAVE, flags);
}

static void gen_quantized_load_float(emu_code_block_t *e, bool single, int flags)
{
   x64_emitter_t *emit = &e->m_code.emit;
   int size = single ? 32 : 64;

   jit64_safe_load_to_reg(e, RSCRATCH_EXTRA, common_x64_r(RSCRATCH_EXTRA), size, 0,
         QUANTIZED_REGS_TO_SAVE, false, flags);

   if (single)
   {
      common_x64_movd_xmm_rm(emit, XMM0, common_x64_r(RSCRATCH_EXTRA));
      common_x64_unpcklps(emit, XMM0, JIT64_MCONST(e, m_one));
   }
   else
   {
      common_x64_rol(emit, 64, common_x64_r(RSCRATCH_EXTRA), common_x64_imm8(32));
      common_x64_movq_xmm_rm(emit, XMM0, common_x64_r(RSCRATCH_EXTRA));
   }
}

void jit64_gen_quantized_load(emu_code_block_t *e, bool single, EQuantizeType type, int quantize)
{
   x64_emitter_t *emit = &e->m_code.emit;
   /* Note that this method assumes that inline methods know the value of quantize ahead of
    * time. The methods generated AOT assume that the quantize flag is placed in RSCRATCH in
    * the second lowest byte, ie: 0x0000xx00 */

   const int size = s_sizes[type] * (single ? 1 : 2);
   const bool extend = single && (type == QUANTIZE_S8 || type == QUANTIZE_S16);
   const int flags = access_flags(quantize != -1);

   /* illegal */
   if (type == QUANTIZE_INVALID1 || type == QUANTIZE_INVALID2 || type == QUANTIZE_INVALID3)
   {
      common_x64_ud2(emit);
      return;
   }

   /* Floats don't use quantization and can generate more optimal code */
   if (type == QUANTIZE_FLOAT)
   {
      gen_quantized_load_float(e, single, flags);
      return;
   }

   jit64_safe_load_to_reg(e, RSCRATCH_EXTRA, common_x64_r(RSCRATCH_EXTRA), size, 0,
         QUANTIZED_REGS_TO_SAVE_LOAD, extend, flags);
   if (!single && (type == QUANTIZE_U8 || type == QUANTIZE_S8))
   {
      /* TODO: Support not swapping in safeLoadToReg to avoid bswapping twice */
      common_x64_ror(emit, 16, common_x64_r(RSCRATCH_EXTRA), common_x64_imm8(8));
   }

   if (single)
   {
      common_x64_cvtsi2ss(emit, XMM0, common_x64_r(RSCRATCH_EXTRA));

      if (quantize == -1)
      {
         common_x64_shr(emit, 32, common_x64_r(RSCRATCH2), common_x64_imm8(5));
         common_x64_lea(emit, 64, RSCRATCH, JIT64_MCONST(e, m_dequantizeTableS));
         common_x64_mulss(emit, XMM0, common_x64_mreg_sum(RSCRATCH2, RSCRATCH));
      }
      else if (quantize > 0)
      {
         common_x64_mulss(emit, XMM0, JIT64_MCONST_AT(e, m_dequantizeTableS, quantize * 2));
      }
      common_x64_unpcklps(emit, XMM0, JIT64_MCONST(e, m_one));
   }
   else
   {
      switch (type)
      {
         case QUANTIZE_U8:
            common_x64_movd_xmm_rm(emit, XMM0, common_x64_r(RSCRATCH_EXTRA));
            if (cpu_info.bSSE4_1)
            {
               common_x64_pmovzxbd(emit, XMM0, common_x64_r(XMM0));
            }
            else
            {
               common_x64_pxor(emit, XMM1, common_x64_r(XMM1));
               common_x64_punpcklbw(emit, XMM0, common_x64_r(XMM1));
               common_x64_punpcklwd(emit, XMM0, common_x64_r(XMM1));
            }
            break;
         case QUANTIZE_S8:
            common_x64_movd_xmm_rm(emit, XMM0, common_x64_r(RSCRATCH_EXTRA));
            if (cpu_info.bSSE4_1)
            {
               common_x64_pmovsxbd(emit, XMM0, common_x64_r(XMM0));
            }
            else
            {
               common_x64_punpcklbw(emit, XMM0, common_x64_r(XMM0));
               common_x64_punpcklwd(emit, XMM0, common_x64_r(XMM0));
               common_x64_psrad(emit, XMM0, 24);
            }
            break;
         case QUANTIZE_U16:
            common_x64_rol(emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_imm8(16));
            common_x64_movd_xmm_rm(emit, XMM0, common_x64_r(RSCRATCH_EXTRA));
            if (cpu_info.bSSE4_1)
            {
               common_x64_pmovzxwd(emit, XMM0, common_x64_r(XMM0));
            }
            else
            {
               common_x64_pxor(emit, XMM1, common_x64_r(XMM1));
               common_x64_punpcklwd(emit, XMM0, common_x64_r(XMM1));
            }
            break;
         case QUANTIZE_S16:
            common_x64_rol(emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_imm8(16));
            common_x64_movd_xmm_rm(emit, XMM0, common_x64_r(RSCRATCH_EXTRA));
            if (cpu_info.bSSE4_1)
            {
               common_x64_pmovsxwd(emit, XMM0, common_x64_r(XMM0));
            }
            else
            {
               common_x64_punpcklwd(emit, XMM0, common_x64_r(XMM0));
               common_x64_psrad(emit, XMM0, 16);
            }
            break;
         default:
            break;
      }
      common_x64_cvtdq2ps(emit, XMM0, common_x64_r(XMM0));

      if (quantize == -1)
      {
         common_x64_shr(emit, 32, common_x64_r(RSCRATCH2), common_x64_imm8(5));
         common_x64_lea(emit, 64, RSCRATCH, JIT64_MCONST(e, m_dequantizeTableS));
         common_x64_movq_xmm_rm(emit, XMM1, common_x64_mreg_sum(RSCRATCH2, RSCRATCH));
         common_x64_mulps(emit, XMM0, common_x64_r(XMM1));
      }
      else if (quantize > 0)
      {
         common_x64_movq_xmm_rm(emit, XMM1, JIT64_MCONST_AT(e, m_dequantizeTableS, quantize * 2));
         common_x64_mulps(emit, XMM0, common_x64_r(XMM1));
      }
   }
}

/* The routines of one kind for the eight types, and the table of them the blocks call through */
static const u8 **gen_quantized_routines(emu_code_block_t *e, bool single, bool store)
{
   x64_emitter_t *emit = &e->m_code.emit;
   /* Aligned to 256 bytes as least significant byte needs to be zero (See: psq_lXX, psq_stXX). */
   const u8 **table = (const u8 **)common_x64_align_code_to(emit, 256);
   int type;

   common_x64_reserve_code_space(emit, 8 * sizeof(u8 *));

   for (type = 0; type < 8; type++)
   {
      const u8 *start = common_x64_get_code_ptr(emit);
      table[type] = common_x64_align_code4(emit);
      if (store)
         jit64_gen_quantized_store(e, single, (EQuantizeType)type, -1);
      else
         jit64_gen_quantized_load(e, single, (EQuantizeType)type, -1);
      common_x64_ret(emit);
      common_jit_register(start, common_x64_get_code_ptr(emit),
            store ? "JIT_QuantizedStore_%d_%d" : "JIT_QuantizedLoad_%d_%d", type, single);
   }

   return table;
}

void jit64_gen_common_routines(emu_code_block_t *e, CommonAsmRoutinesBase *routines)
{
   x64_emitter_t *emit = &e->m_code.emit;

   routines->frsqrte = common_x64_align_code4(emit);
   gen_frsqrte(e);
   routines->fres = common_x64_align_code4(emit);
   gen_fres(e);
   routines->mfcr = common_x64_align_code4(emit);
   gen_mfcr(e);
   routines->cdts = common_x64_align_code4(emit);
   gen_convert_double_to_single(e);
   routines->fmadds_eft = common_x64_align_code4(emit);
   gen_fmadds_eft(e);
   routines->ps_madd_eft = common_x64_align_code4(emit);
   gen_ps_madd_eft(e);

   routines->paired_load_quantized = gen_quantized_routines(e, false, false);
   routines->single_load_quantized = gen_quantized_routines(e, true, false);
   routines->paired_store_quantized = gen_quantized_routines(e, false, true);
   routines->single_store_quantized = gen_quantized_routines(e, true, true);
}
