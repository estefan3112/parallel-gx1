/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/JitArm64/Jit.h"

#include <string.h>

#include "Common/CPUDetect.h"
#include "Common/FloatUtils.h"
#include "Common/JitRegister.h"
#include "Common/Logging/LogC.h"
#include "Common/MathUtil.h"
#include "Common/MemoryUtil.h"
#include "Core/CoreTiming.h"
#include "Core/HW/CPU.h"

/* Input: X1 contains input, and D0 contains result of running the input through AArch64 FRECPE.
 * Output in X0 and memory (PPCState). Clobbers X0-X4 and flags. */
static void generate_fres(jit_arm64_t *jit)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_fixup_branch_t small_exponent, large_exponent, zero, skip_set_zx;

   /* The idea behind this implementation: AArch64's frecpe instruction calculates the exponent and
    * sign the same way as PowerPC's fresx does. For the special inputs zero, NaN and infinity,
    * even the mantissa matches. But the mantissa does not match for most other inputs, so in the
    * normal case we calculate the mantissa using the table-based algorithm from the interpreter. */

   common_arm64_ubfx(emit, ARM64_REG_X2, ARM64_REG_X1, 52, 11); /* Grab the exponent */
   common_arm64_fp_fmov(emit, ARM64_REG_X0, ARM64_REG_D0, false);
   common_arm64_and_imm(emit, ARM64_REG_X3, ARM64_REG_X1,
         common_arm64_logical_imm(COMMON_DOUBLE_SIGN, ARM64_GPR_B64));
   common_arm64_cmp_imm(emit, ARM64_REG_X2, 895, false);
   small_exponent = common_arm64_b_cc(emit, CC_LO);

   common_arm64_cmp_imm(emit, ARM64_REG_X2, 1148, false);
   large_exponent = common_arm64_b_cc(emit, CC_HI);

   common_arm64_ubfx(emit, ARM64_REG_X2, ARM64_REG_X1, 47, 5); /* Grab upper part of mantissa */
   common_arm64_movp2r(emit, ARM64_REG_X3, (const void *)&common_fres_expected);
   common_arm64_add_opt(emit, ARM64_REG_X2, ARM64_REG_X3, ARM64_REG_X2,
         common_arm64_arith_option_shift(ARM64_REG_X2, ARM64_SHIFT_LSL, 3));
   common_arm64_ubfx(emit, ARM64_REG_X1, ARM64_REG_X1, 37, 10); /* Grab lower part of mantissa */
   common_arm64_ldp(emit, ARM64_INDEX_SIGNED, ARM64_REG_W2, ARM64_REG_W3, ARM64_REG_X2, 0);
   common_arm64_movi2r(emit, ARM64_REG_W4, 1);
   common_arm64_madd(emit, ARM64_REG_W1, ARM64_REG_W3, ARM64_REG_W1, ARM64_REG_W4);
   common_arm64_sub_opt(emit, ARM64_REG_W1, ARM64_REG_W2, ARM64_REG_W1,
         common_arm64_arith_option_shift(ARM64_REG_W1, ARM64_SHIFT_LSR, 1));
   common_arm64_and_imm(emit, ARM64_REG_X0, ARM64_REG_X0,
         common_arm64_logical_imm(COMMON_DOUBLE_SIGN | COMMON_DOUBLE_EXP, ARM64_GPR_B64));
   common_arm64_orr_opt(emit, ARM64_REG_X0, ARM64_REG_X0, ARM64_REG_X1,
         common_arm64_arith_option_shift(ARM64_REG_X1, ARM64_SHIFT_LSL, 29));
   common_arm64_ret(emit, ARM64_REG_X30);

   common_arm64_set_jump_target(emit, small_exponent);
   common_arm64_tst_imm(emit, ARM64_REG_X1,
         common_arm64_logical_imm(COMMON_DOUBLE_EXP | COMMON_DOUBLE_FRAC, ARM64_GPR_B64));
   zero = common_arm64_b_cc(emit, CC_EQ);
   common_arm64_movi2r(emit, ARM64_REG_X4, UINT64_C(0x47efffffe0000000));
   common_arm64_orr(emit, ARM64_REG_X0, ARM64_REG_X3, ARM64_REG_X4);
   common_arm64_ret(emit, ARM64_REG_X30);

   common_arm64_set_jump_target(emit, zero);
   common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, ARM64_REG_W4, PPC_REG, PPCSTATE_OFF(fpscr));
   skip_set_zx = common_arm64_tbnz(emit, ARM64_REG_W4, 26);
   common_arm64_orri2r(emit, ARM64_REG_W4, ARM64_REG_W4, FPSCR_FX | FPSCR_ZX, ARM64_REG_W2);
   common_arm64_str(emit, ARM64_INDEX_UNSIGNED, ARM64_REG_W4, PPC_REG, PPCSTATE_OFF(fpscr));
   common_arm64_set_jump_target(emit, skip_set_zx);
   common_arm64_ret(emit, ARM64_REG_X30);

   common_arm64_set_jump_target(emit, large_exponent);
   common_arm64_cmp_imm(emit, ARM64_REG_X2, 0x7FF, false);
   common_arm64_csel(emit, ARM64_REG_X0, ARM64_REG_X0, ARM64_REG_X3, CC_EQ);
   common_arm64_ret(emit, ARM64_REG_X30);
}

/* Input: X1 contains input, and D0 contains result of running the input through AArch64 FRSQRTE.
 * Output in X0 and memory (PPCState). Clobbers X0-X3 and flags. */
static void generate_frsqrte(jit_arm64_t *jit)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_fixup_branch_t not_positive_normal;
   const u8 *positive_normal;
   arm64_fixup_branch_t not_positive_normal_not_zero, skip_set_zx;
   const u8 *store_fpscr;
   const u8 *done;
   arm64_fixup_branch_t nan_or_inf, negative;

   /* The idea behind this implementation: AArch64's frsqrte instruction calculates the exponent and
    * sign the same way as PowerPC's frsqrtex does. For the special inputs zero, negative, NaN and
    * inf, even the mantissa matches. But the mantissa does not match for most other inputs, so in
    * the normal case we calculate the mantissa using the table-based algorithm from the
    * interpreter. */

   common_arm64_lsl(emit, ARM64_REG_X2, ARM64_REG_X1, 1);
   common_arm64_fp_fmov(emit, ARM64_REG_X0, ARM64_REG_D0, false);
   common_arm64_cls(emit, ARM64_REG_X3, ARM64_REG_X2);
   common_arm64_tst_imm(
         emit, ARM64_REG_X1, common_arm64_logical_imm(COMMON_DOUBLE_SIGN, ARM64_GPR_B64));
   common_arm64_ccmp_imm(emit, ARM64_REG_X3, COMMON_DOUBLE_EXP_WIDTH - 1, 2, CC_EQ);
   not_positive_normal = common_arm64_b_cc(emit, CC_HS);

   positive_normal = common_arm64_get_code_ptr(emit);
   common_arm64_ubfx(emit, ARM64_REG_X2, ARM64_REG_X1, 48, 5);
   common_arm64_movp2r(emit, ARM64_REG_X3, (const void *)&common_frsqrte_expected);
   common_arm64_add_opt(emit, ARM64_REG_X2, ARM64_REG_X3, ARM64_REG_X2,
         common_arm64_arith_option_shift(ARM64_REG_X2, ARM64_SHIFT_LSL, 3));
   common_arm64_ldp(emit, ARM64_INDEX_SIGNED, ARM64_REG_W3, ARM64_REG_W2, ARM64_REG_X2, 0);
   common_arm64_ubfx(emit, ARM64_REG_X1, ARM64_REG_X1, 37, 11);
   common_arm64_and_imm(emit, ARM64_REG_X0, ARM64_REG_X0,
         common_arm64_logical_imm(COMMON_DOUBLE_SIGN | COMMON_DOUBLE_EXP, ARM64_GPR_B64));
   common_arm64_madd(emit, ARM64_REG_W1, ARM64_REG_W1, ARM64_REG_W2, ARM64_REG_W3);
   common_arm64_orr_opt(emit, ARM64_REG_X0, ARM64_REG_X0, ARM64_REG_X1,
         common_arm64_arith_option_shift(ARM64_REG_X1, ARM64_SHIFT_LSL, 26));
   common_arm64_ret(emit, ARM64_REG_X30);

   common_arm64_set_jump_target(emit, not_positive_normal);
   common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, ARM64_REG_W3, PPC_REG, PPCSTATE_OFF(fpscr));
   not_positive_normal_not_zero = common_arm64_cbnz(emit, ARM64_REG_X2);

   /* Zero */
   skip_set_zx = common_arm64_tbnz(emit, ARM64_REG_W3, 26);
   common_arm64_orri2r(emit, ARM64_REG_W3, ARM64_REG_W3, FPSCR_FX | FPSCR_ZX, ARM64_REG_W2);
   store_fpscr = common_arm64_get_code_ptr(emit);
   common_arm64_str(emit, ARM64_INDEX_UNSIGNED, ARM64_REG_W3, PPC_REG, PPCSTATE_OFF(fpscr));
   common_arm64_set_jump_target(emit, skip_set_zx);
   done = common_arm64_get_code_ptr(emit);
   common_arm64_ret(emit, ARM64_REG_X30);

   common_arm64_set_jump_target(emit, not_positive_normal_not_zero);
   nan_or_inf = common_arm64_tbnz(emit, ARM64_REG_X1, 62);
   negative = common_arm64_tbnz(emit, ARM64_REG_X1, 63);

   /* "Normalize" denormal values.
    * The simplified calculation used here results in the upper 11 bits being incorrect,
    * but that's fine, because the code we jump to never reads those bits. */
   common_arm64_clz(emit, ARM64_REG_X3, ARM64_REG_X1);
   common_arm64_lslv(emit, ARM64_REG_X1, ARM64_REG_X1, ARM64_REG_X3);
   common_arm64_lsr(emit, ARM64_REG_X1, ARM64_REG_X1, 11);
   common_arm64_bfi(emit, ARM64_REG_X1, ARM64_REG_X3, 52, 12);
   common_arm64_b_to(emit, positive_normal);

   common_arm64_set_jump_target(emit, nan_or_inf);
   common_arm64_movi2r(emit, ARM64_REG_X2, UINT64_C(0xfff0000000000000));
   common_arm64_cmp(emit, ARM64_REG_X1, ARM64_REG_X2);
   common_arm64_b_cc_to(emit, CC_NEQ, done);

   common_arm64_set_jump_target(emit, negative);
   common_arm64_tbnz_to(emit, ARM64_REG_W3, 9, done);
   common_arm64_orri2r(emit, ARM64_REG_W3, ARM64_REG_W3, FPSCR_FX | FPSCR_VXSQRT, ARM64_REG_W2);
   common_arm64_b_to(emit, store_fpscr);
}

/* Input in X0, output in W1, clobbers X0-X3 and flags. */
static void generate_convert_double_to_single(jit_arm64_t *jit)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_fixup_branch_t denormal;

   common_arm64_ubfx(emit, ARM64_REG_X2, ARM64_REG_X0, 52, 11);
   common_arm64_lsr(emit, ARM64_REG_X1, ARM64_REG_X0, 32);
   common_arm64_sub_imm(emit, ARM64_REG_W3, ARM64_REG_W2, 874, false);
   common_arm64_cmp_imm(emit, ARM64_REG_W3, 896 - 874, false);
   denormal = common_arm64_b_cc(emit, CC_LS);

   common_arm64_bfxil(emit, ARM64_REG_X1, ARM64_REG_X0, 29, 30);
   common_arm64_ret(emit, ARM64_REG_X30);

   common_arm64_set_jump_target(emit, denormal);
   common_arm64_lsr(emit, ARM64_REG_X3, ARM64_REG_X0, 21);
   common_arm64_movz(emit, ARM64_REG_X0, 905, ARM64_SHIFT_AMOUNT_0);
   common_arm64_orr_imm(
         emit, ARM64_REG_W3, ARM64_REG_W3, common_arm64_logical_imm(0x80000000, ARM64_GPR_B32));
   common_arm64_sub(emit, ARM64_REG_W2, ARM64_REG_W0, ARM64_REG_W2);
   common_arm64_lsrv(emit, ARM64_REG_W2, ARM64_REG_W3, ARM64_REG_W2);
   common_arm64_and_imm(
         emit, ARM64_REG_X3, ARM64_REG_X1, common_arm64_logical_imm(0x80000000, ARM64_GPR_B64));
   common_arm64_orr(emit, ARM64_REG_X1, ARM64_REG_X3, ARM64_REG_X2);
   common_arm64_ret(emit, ARM64_REG_X30);
}

/* Input in W0, output in X1, clobbers X0-X4 and flags. */
static void generate_convert_single_to_double(jit_arm64_t *jit)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_fixup_branch_t normal_or_nan, denormal;

   common_arm64_ubfx(emit, ARM64_REG_W1, ARM64_REG_W0, 23, 8);
   normal_or_nan = common_arm64_cbnz(emit, ARM64_REG_W1);

   common_arm64_and_imm(
         emit, ARM64_REG_W1, ARM64_REG_W0, common_arm64_logical_imm(0x007fffff, ARM64_GPR_B32));
   denormal = common_arm64_cbnz(emit, ARM64_REG_W1);

   /* Zero */
   common_arm64_lsl(emit, ARM64_REG_X1, ARM64_REG_X0, 32);
   common_arm64_ret(emit, ARM64_REG_X30);

   common_arm64_set_jump_target(emit, denormal);
   common_arm64_and_imm(
         emit, ARM64_REG_W2, ARM64_REG_W0, common_arm64_logical_imm(0x80000000, ARM64_GPR_B32));
   common_arm64_clz(emit, ARM64_REG_X3, ARM64_REG_X1);
   common_arm64_lsl(emit, ARM64_REG_X2, ARM64_REG_X2, 32);
   common_arm64_orr_imm(emit, ARM64_REG_X4, ARM64_REG_X3,
         common_arm64_logical_imm(UINT64_C(0xffffffffffffffc0), ARM64_GPR_B64));
   common_arm64_sub_opt(emit, ARM64_REG_X2, ARM64_REG_X2, ARM64_REG_X3,
         common_arm64_arith_option_shift(ARM64_REG_X3, ARM64_SHIFT_LSL, 52));
   common_arm64_add_imm(emit, ARM64_REG_X3, ARM64_REG_X4, 23, false);
   common_arm64_lslv(emit, ARM64_REG_X1, ARM64_REG_X1, ARM64_REG_X3);
   common_arm64_bfi(emit, ARM64_REG_X2, ARM64_REG_X1, 30, 22);
   common_arm64_movi2r(emit, ARM64_REG_X1, UINT64_C(0x3a90000000000000));
   common_arm64_add(emit, ARM64_REG_X1, ARM64_REG_X2, ARM64_REG_X1);
   common_arm64_ret(emit, ARM64_REG_X30);

   common_arm64_set_jump_target(emit, normal_or_nan);
   common_arm64_and_imm(
         emit, ARM64_REG_W2, ARM64_REG_W0, common_arm64_logical_imm(0x40000000, ARM64_GPR_B32));
   common_arm64_cmp_imm(emit, ARM64_REG_W1, 0xff, false);
   common_arm64_cset(emit, ARM64_REG_W4, CC_NEQ);
   common_arm64_and_imm(
         emit, ARM64_REG_W3, ARM64_REG_W0, common_arm64_logical_imm(0xc0000000, ARM64_GPR_B32));
   common_arm64_eor_opt(emit, ARM64_REG_W2, ARM64_REG_W4, ARM64_REG_W2,
         common_arm64_arith_option_shift(ARM64_REG_W2, ARM64_SHIFT_LSR, 30));
   common_arm64_movi2r(emit, ARM64_REG_X1, UINT64_C(0x3800000000000000));
   common_arm64_and_imm(
         emit, ARM64_REG_W4, ARM64_REG_W0, common_arm64_logical_imm(0x3fffffff, ARM64_GPR_B32));
   common_arm64_lsl(emit, ARM64_REG_X3, ARM64_REG_X3, 32);
   common_arm64_cmp_imm(emit, ARM64_REG_W2, 0, false);
   common_arm64_csel(emit, ARM64_REG_X1, ARM64_REG_X1, ARM64_REG_ZR, CC_NEQ);
   common_arm64_bfi(emit, ARM64_REG_X3, ARM64_REG_X4, 29, 30);
   common_arm64_orr(emit, ARM64_REG_X1, ARM64_REG_X3, ARM64_REG_X1);
   common_arm64_ret(emit, ARM64_REG_X30);
}

/* Input in X0. Outputs to memory (PPCState). Clobbers X0-X4 and flags. */
static void generate_fprf(jit_arm64_t *jit, bool single)
{
   arm64_emitter_t *emit = &jit->code.emit;
   const ARM64Reg input_reg = (single ? common_arm64_encode_reg_to_32(ARM64_REG_W0)
                                      : common_arm64_encode_reg_to_64(ARM64_REG_W0));
   const ARM64Reg cls_reg = (single ? common_arm64_encode_reg_to_32(ARM64_REG_W2)
                                    : common_arm64_encode_reg_to_64(ARM64_REG_W2));

   const ARM64Reg fprf_reg = ARM64_REG_W3;
   const ARM64Reg fpscr_reg = ARM64_REG_W4;

   const int input_size = single ? 32 : 64;
   const int input_exp_size = single ? COMMON_FLOAT_EXP_WIDTH : COMMON_DOUBLE_EXP_WIDTH;
   const u64 input_frac_mask = single ? COMMON_FLOAT_FRAC : COMMON_DOUBLE_FRAC;
   const u32 output_sign_mask = 0xC;

   arm64_fixup_branch_t not_zero;
   const u8 *write_fprf_and_ret;
   arm64_fixup_branch_t nan_or_inf;

   /* First of all, start the load of the old FPSCR value, in case it takes a while */
   common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, fpscr_reg, PPC_REG, PPCSTATE_OFF(fpscr));

   common_arm64_cmp_imm(emit, input_reg, 0,
         false); /* Grab sign bit (conveniently the same bit for floats as for integers) */
   common_arm64_lsl(emit, cls_reg, input_reg, 1);
   not_zero = common_arm64_cbnz(emit, cls_reg);

   /* exp == 0 && frac == 0 */
   common_arm64_movi2r(emit, ARM64_REG_W3, PPC_FPCLASS_PZ);
   common_arm64_movi2r(emit, ARM64_REG_W1, PPC_FPCLASS_NZ);
   common_arm64_csel(emit, fprf_reg, ARM64_REG_W1, ARM64_REG_W3, CC_LT);

   write_fprf_and_ret = common_arm64_get_code_ptr(emit);
   common_arm64_bfi(emit, fpscr_reg, fprf_reg, FPRF_SHIFT, FPRF_WIDTH);
   common_arm64_str(emit, ARM64_INDEX_UNSIGNED, fpscr_reg, PPC_REG, PPCSTATE_OFF(fpscr));
   common_arm64_ret(emit, ARM64_REG_X30);

   /* exp != 0 || frac != 0 */
   common_arm64_set_jump_target(emit, not_zero);
   common_arm64_cls(emit, cls_reg, cls_reg);

   /* All branches except the zero branch handle the sign in the same way.
    * Perform that handling before branching further */
   common_arm64_movi2r(emit, ARM64_REG_W3, PPC_FPCLASS_PN);
   common_arm64_movi2r(emit, ARM64_REG_W1, PPC_FPCLASS_NN);
   common_arm64_csel(emit, fprf_reg, ARM64_REG_W1, ARM64_REG_W3, CC_LT);

   common_arm64_cmp_imm(emit, cls_reg, input_exp_size - 1, false);
   common_arm64_b_cc_to(emit, CC_LO, write_fprf_and_ret); /* Branch if input is normal */

   /* exp == EXP_MASK || (exp == 0 && frac != 0) */
   nan_or_inf = common_arm64_tbnz(emit, input_reg, input_size - 2);

   /* exp == 0 && frac != 0 */
   common_arm64_orr_imm(emit, fprf_reg, fprf_reg,
         common_arm64_logical_imm(PPC_FPCLASS_PD & ~output_sign_mask, ARM64_GPR_B32));
   common_arm64_b_to(emit, write_fprf_and_ret);

   /* exp == EXP_MASK */
   common_arm64_set_jump_target(emit, nan_or_inf);
   common_arm64_movi2r(emit, ARM64_REG_W2, PPC_FPCLASS_QNAN);
   common_arm64_orr_imm(emit, ARM64_REG_W1, fprf_reg,
         common_arm64_logical_imm(PPC_FPCLASS_PINF & ~output_sign_mask, ARM64_GPR_B32));
   common_arm64_tst_imm(emit, input_reg,
         common_arm64_logical_imm(input_frac_mask, single ? ARM64_GPR_B32 : ARM64_GPR_B64));
   common_arm64_csel(emit, fprf_reg, ARM64_REG_W1, ARM64_REG_W2, CC_EQ);
   common_arm64_b_to(emit, write_fprf_and_ret);
}

/* Inputs:
 * D0: Result with potentially incorrect rounding
 * D1: First error term
 * D2: Second error term, negated
 *
 * Outputs result with corrected rounding in D0. Clobbers X0-X1, D1, and flags. */
static void generate_fmadds_eft(jit_arm64_t *jit)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_fixup_branch_t even_tie;
   const u8 *ret;

   /* Check if D0 is an even tie, i.e. check (input & 0x1fffffff) == 0x10000000 */
   common_arm64_fp_fmov(emit, ARM64_REG_X0, ARM64_REG_D0, false);
   common_arm64_movi2r(emit, ARM64_REG_W1, 0x80000000);
   common_arm64_cmp_opt(emit, ARM64_REG_W1, ARM64_REG_W0,
         common_arm64_arith_option_shift(ARM64_REG_W0, ARM64_SHIFT_LSL, 3));
   even_tie = common_arm64_b_cc(emit, CC_EQ);

   ret = common_arm64_get_code_ptr(emit);
   common_arm64_ret(emit, ARM64_REG_X30);

   /* Check if the error is 0 */
   common_arm64_set_jump_target(emit, even_tie);
   common_arm64_fp_fsub(emit, ARM64_REG_D1, ARM64_REG_D1, ARM64_REG_D2);
   common_arm64_fp_fcmp_zero(emit, ARM64_REG_D1);
   common_arm64_b_cc_to(emit, CC_EQ, ret);

   /* Round D0 up or down */
   common_arm64_movz(emit, ARM64_REG_X1, 1, ARM64_SHIFT_AMOUNT_0);
   common_arm64_cneg(emit, ARM64_REG_X1, ARM64_REG_X1, CC_LT);
   common_arm64_cmp_imm(emit, ARM64_REG_X0, 0, false);
   common_arm64_cneg(emit, ARM64_REG_X1, ARM64_REG_X1, CC_LT);
   common_arm64_add(emit, ARM64_REG_X0, ARM64_REG_X0, ARM64_REG_X1);
   common_arm64_fp_fmov(emit, ARM64_REG_D0, ARM64_REG_X0, false);
   common_arm64_ret(emit, ARM64_REG_X30);
}

/* Inputs:
 * Q0: Results with potentially incorrect rounding
 * Q1: First error terms
 * Q2: Second error terms, negated
 *
 * Outputs results with corrected rounding in Q0. Clobbers X0, Q1-Q4, and flags. */
static void generate_ps_madd_eft(jit_arm64_t *jit)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_fixup_branch_t even_tie;

   /* Check if Q0 has an even tie, i.e. check (input & 0x1fffffff) == 0x10000000 */
   common_arm64_movi2r(emit, ARM64_REG_X0, UINT64_C(0x8000000000000000));
   common_arm64_fp_shl_v(emit, 64, ARM64_REG_Q3, ARM64_REG_Q0, 35);
   common_arm64_fp_dup(emit, 64, ARM64_REG_Q4, ARM64_REG_X0);
   common_arm64_fp_cmeq(emit, 64, ARM64_REG_Q3, ARM64_REG_Q3, ARM64_REG_Q4);

   /* Just for performance, exit early if there is no even tie */
   common_arm64_fp_xtn(emit, 32, ARM64_REG_D4, ARM64_REG_Q3);
   if (cpu_info.bAFP)
   {
      common_arm64_fp_fcmp_zero(emit, ARM64_REG_D4);
      even_tie = common_arm64_b_cc(emit, CC_NEQ);
   }
   else
   {
      /* If we don't have AFP and the emulated software has NI set, subnormals will compare equal to
       * zero, so we can't use FCMP unless we were to put some shuffle instruction before it.
       * FMOV is a little slower than FCMP, but it's faster than adding an extra instruction. */
      common_arm64_fp_fmov(emit, ARM64_REG_X0, ARM64_REG_D4, false);
      even_tie = common_arm64_cbnz(emit, ARM64_REG_X0);
   }
   common_arm64_ret(emit, ARM64_REG_X30);
   common_arm64_set_jump_target(emit, even_tie);

   /* Check if the error is zero */
   common_arm64_fp_fsub_v(emit, 64, ARM64_REG_Q1, ARM64_REG_Q1, ARM64_REG_Q2);
   common_arm64_movz(emit, ARM64_REG_X0, 1, ARM64_SHIFT_AMOUNT_0);
   common_arm64_fp_fcmeq_zero(emit, 64, ARM64_REG_Q2, ARM64_REG_Q1);

   /* Store -1 or 1 in Q1 depending on whether we're rounding down or up */
   common_arm64_fp_eor(emit, ARM64_REG_Q1, ARM64_REG_Q1, ARM64_REG_Q0);
   common_arm64_fp_dup(emit, 64, ARM64_REG_Q4, ARM64_REG_X0);
   common_arm64_fp_sshr(emit, 64, ARM64_REG_Q1, ARM64_REG_Q1, 63);
   common_arm64_fp_orr(emit, ARM64_REG_Q1, ARM64_REG_Q1, ARM64_REG_Q4);

   /* Round the elements that have both a non-zero error and an even tie */
   common_arm64_fp_bic(emit, ARM64_REG_Q2, ARM64_REG_Q3, ARM64_REG_Q2);
   common_arm64_fp_and(emit, ARM64_REG_Q1, ARM64_REG_Q1, ARM64_REG_Q2);
   common_arm64_fp_add_v(emit, 64, ARM64_REG_Q0, ARM64_REG_Q0, ARM64_REG_Q1);
   common_arm64_ret(emit, ARM64_REG_X30);
}

/* ---- The loads and stores of paired singles, by the type in the GQR */

/* W0 is a temporary, W30 is LR, Q1 is a temporary, and so is W3 of the accesses' (used by
 * jit_arm64_emit_backpatch_routine). The value is in Q0. */
#define QUANTIZED_VALUE_REG ARM64_REG_D0
#define QUANTIZED_FPRS_TO_PUSH (~(COMMON_BIT(0) | COMMON_BIT(1)))

/* The formats, in the order the routines are generated, and the type each has in a GQR. Types 1
 * to 3 are illegal. */
static const struct quantized_format
{
   u8 type;
   u8 bits;
   bool is_signed;
} quantized_formats[5] = {
      {0, 32, false}, {4, 8, false}, {6, 8, true}, {5, 16, false}, {7, 16, true}};

/* The factor of scale_reg's index in a table, into Q1 */
static void load_scale(arm64_emitter_t *emit, ARM64Reg scale_reg, const float *table)
{
   const s32 load_offset = common_arm64_movpage2r(emit, ARM64_REG_X0, table);
   common_arm64_add_opt(emit, scale_reg, ARM64_REG_X0, scale_reg,
         common_arm64_arith_option_shift(scale_reg, ARM64_SHIFT_LSL, 3));
   common_arm64_fp_ldr(emit, 32, ARM64_INDEX_UNSIGNED, ARM64_REG_D1, scale_reg, load_offset);
}

static u32 quantized_flags(const struct quantized_format *format, bool pair)
{
   u32 flags = BACKPATCH_FLAG_FLOAT | (pair ? BACKPATCH_FLAG_PAIR : 0);
   if (format->bits == 32)
      return flags | BACKPATCH_FLAG_SIZE_32;
   return flags | (format->bits == 16 ? BACKPATCH_FLAG_SIZE_16 : BACKPATCH_FLAG_SIZE_8);
}

/* X1 is the address, X2 is the scale */
static void generate_quantized_load(
      jit_arm64_t *jit, const struct quantized_format *format, bool pair)
{
   arm64_emitter_t *emit = &jit->code.emit;
   const ARM64Reg reg = QUANTIZED_VALUE_REG;
   u32 gprs_to_push = ARM64_CALLER_SAVED_GPRS & ~(COMMON_BIT(0) | COMMON_BIT(3));

   if (!jit->base.jo.memcheck)
      gprs_to_push &= ~COMMON_BIT(1);
   if (format->bits == 32)
      gprs_to_push &= ~COMMON_BIT(2); /* there is no scale */

   jit_arm64_emit_backpatch_routine(jit, BACKPATCH_FLAG_LOAD | quantized_flags(format, pair),
         ARM64_ACCESS_AUTO, reg, ARM64_REG_X1, gprs_to_push, QUANTIZED_FPRS_TO_PUSH, true);

   if (format->bits != 32)
   {
      if (format->is_signed)
      {
         if (format->bits == 8)
            common_arm64_fp_sxtl(emit, 8, reg, reg);
         common_arm64_fp_sxtl(emit, 16, reg, reg);
         common_arm64_fp_scvtf_v(emit, 32, reg, reg);
      }
      else
      {
         if (format->bits == 8)
            common_arm64_fp_uxtl(emit, 8, reg, reg);
         common_arm64_fp_uxtl(emit, 16, reg, reg);
         common_arm64_fp_ucvtf_v(emit, 32, reg, reg);
      }
      load_scale(emit, ARM64_REG_X2, m_dequantizeTableS);
      common_arm64_fp_fmul_v_elem(emit, 32, reg, reg, ARM64_REG_D1, 0);
   }
   common_arm64_ret(emit, ARM64_REG_X30);
}

/* X1 is the scale, X2 is the address */
static void generate_quantized_store(
      jit_arm64_t *jit, const struct quantized_format *format, bool pair)
{
   arm64_emitter_t *emit = &jit->code.emit;
   const ARM64Reg reg = QUANTIZED_VALUE_REG;
   u32 gprs_to_push = ARM64_CALLER_SAVED_GPRS & ~(COMMON_BIT(0) | COMMON_BIT(1));

   if (!jit->base.jo.memcheck)
      gprs_to_push &= ~COMMON_BIT(2);
   if (!jit->base.jo.fastmem)
      gprs_to_push &= ~COMMON_BIT(3);

   if (format->bits != 32)
   {
      load_scale(emit, ARM64_REG_X1, m_quantizeTableS);
      if (pair)
         common_arm64_fp_fmul_v_elem(emit, 32, reg, reg, ARM64_REG_D1, 0);
      else
         common_arm64_fp_fmul_v(emit, 32, reg, reg, ARM64_REG_D1);

      if (format->is_signed)
      {
         common_arm64_fp_fcvtzs(emit, 32, reg, reg);
         common_arm64_fp_sqxtn(emit, 16, reg, reg);
         if (format->bits == 8)
            common_arm64_fp_sqxtn(emit, 8, reg, reg);
      }
      else
      {
         common_arm64_fp_fcvtzu(emit, 32, reg, reg);
         common_arm64_fp_uqxtn(emit, 16, reg, reg);
         if (format->bits == 8)
            common_arm64_fp_uqxtn(emit, 8, reg, reg);
      }
   }

   jit_arm64_emit_backpatch_routine(jit, BACKPATCH_FLAG_STORE | quantized_flags(format, pair),
         ARM64_ACCESS_AUTO, reg, ARM64_REG_X2, gprs_to_push, QUANTIZED_FPRS_TO_PUSH, true);
   common_arm64_ret(emit, ARM64_REG_X30);
}

/* Room in the code for the addresses of the routines of each type */
static const u8 **reserve_routine_table(jit_arm64_t *jit)
{
   const u8 **table = (const u8 **)(void *)(common_arm64_align_code16(&jit->code.emit)
         + jit->code.writable_region_diff);
   common_arm64_reserve_code_space(&jit->code.emit, 8 * sizeof(u8 *));
   return table;
}

/* The routines for pairs, then those for one value, then the table of each */
static void generate_quantized(jit_arm64_t *jit, bool store)
{
   arm64_emitter_t *emit = &jit->code.emit;
   const u8 *start = common_arm64_get_code_ptr(emit);
   const u8 *routines[2][8];
   const u8 **tables[2];
   u32 single, i;

   common_arm64_brk(emit, store ? 0x101 : 100);
   for (single = 0; single < 2; single++)
   {
      for (i = 0; i < 8; i++)
         routines[single][i] = start; /* illegal */
      for (i = 0; i < 5; i++)
      {
         const struct quantized_format *format = &quantized_formats[i];
         routines[single][format->type] = common_arm64_get_code_ptr(emit);
         if (store)
            generate_quantized_store(jit, format, !single);
         else
            generate_quantized_load(jit, format, !single);
      }
   }
   common_jit_register(start, common_arm64_get_code_ptr(emit),
         store ? "JIT_QuantizedStore" : "JIT_QuantizedLoad");

   for (single = 0; single < 2; single++)
   {
      tables[single] = reserve_routine_table(jit);
      memcpy((void *)tables[single], routines[single], sizeof(routines[single]));
   }

   if (store)
   {
      jit->routines.paired_store_quantized = tables[0];
      jit->routines.single_store_quantized = tables[1];
   }
   else
   {
      jit->routines.paired_load_quantized = tables[0];
      jit->routines.single_load_quantized = tables[1];
   }
}

static void generate_common_asm(jit_arm64_t *jit)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit->routines.fres = common_arm64_get_code_ptr(emit);
   generate_fres(jit);
   common_jit_register(jit->routines.fres, common_arm64_get_code_ptr(emit), "JIT_fres");

   jit->routines.frsqrte = common_arm64_get_code_ptr(emit);
   generate_frsqrte(jit);
   common_jit_register(jit->routines.frsqrte, common_arm64_get_code_ptr(emit), "JIT_frsqrte");

   jit->routines.cdts = common_arm64_get_code_ptr(emit);
   generate_convert_double_to_single(jit);
   common_jit_register(jit->routines.cdts, common_arm64_get_code_ptr(emit), "JIT_cdts");

   jit->routines.cstd = common_arm64_get_code_ptr(emit);
   generate_convert_single_to_double(jit);
   common_jit_register(jit->routines.cstd, common_arm64_get_code_ptr(emit), "JIT_cstd");

   jit->routines.fprf_single = common_arm64_get_code_ptr(emit);
   generate_fprf(jit, true);
   jit->routines.fprf_double = common_arm64_get_code_ptr(emit);
   generate_fprf(jit, false);
   common_jit_register(jit->routines.fprf_single, common_arm64_get_code_ptr(emit), "JIT_FPRF");

   jit->routines.fmadds_eft = common_arm64_get_code_ptr(emit);
   generate_fmadds_eft(jit);
   common_jit_register(jit->routines.fmadds_eft, common_arm64_get_code_ptr(emit), "JIT_fmadds_eft");

   jit->routines.ps_madd_eft = common_arm64_get_code_ptr(emit);
   generate_ps_madd_eft(jit);
   common_jit_register(
         jit->routines.ps_madd_eft, common_arm64_get_code_ptr(emit), "JIT_ps_madd_eft");

   generate_quantized(jit, false);
   generate_quantized(jit, true);
}

void jit_arm64_generate_asm(jit_arm64_t *jit)
{
   arm64_emitter_t *emit = &jit->code.emit;
   /* This value is all of the callee saved registers that we are required to save.
    * According to the AACPS64 we need to save R19 ~ R30 and Q8 ~ Q15. */
   const u32 ALL_CALLEE_SAVED = 0x7FF80000;
   const u32 ALL_CALLEE_SAVED_FPR = 0x0000FF00;
   u32 regs_to_save = ALL_CALLEE_SAVED;
   u32 regs_to_save_fpr = ALL_CALLEE_SAVED_FPR;
   arm64_fixup_branch_t to_start_of_timing_slice, bail;
   cpu_manager_t *cpu;
   arm64_fixup_branch_t exit, in_budget;

   common_jit_page_write_enable_execute_disable(jit->code.region);

   jit->routines.enter_code = common_arm64_get_code_ptr(emit);

   common_arm64_abi_push_registers(emit, regs_to_save);
   common_arm64_fp_abi_push_registers(emit, regs_to_save_fpr, ARM64_REG_X8);

   common_arm64_movp2r(emit, PPC_REG, jit->base.m_ppc_state);

   /* Store the stack pointer, so we can reset it if the BLR optimization fails. */
   common_arm64_add_imm(emit, ARM64_REG_X8, ARM64_REG_SP, 0, false);
   common_arm64_str(
         emit, ARM64_INDEX_UNSIGNED, ARM64_REG_X8, PPC_REG, PPCSTATE_OFF(stored_stack_pointer));

   common_arm64_subi2r(emit, ARM64_REG_X8, ARM64_REG_X8, JIT_BLR_STACK_BUDGET, ARM64_REG_X9);
   common_arm64_str(
         emit, ARM64_INDEX_UNSIGNED, ARM64_REG_X8, PPC_REG, PPCSTATE_OFF(blr_stack_limit));

   /* Push {nullptr; -1} as invalid destination on the stack. */
   common_arm64_movi2r(emit, ARM64_REG_X8, UINT64_C(0xFFFFFFFFFFFFFFFF));
   common_arm64_stp(emit, ARM64_INDEX_PRE, ARM64_REG_ZR, ARM64_REG_X8, ARM64_REG_SP, -16);

   /* The PC will be loaded into DISPATCHER_PC after the call to CoreTiming::Advance().
    * Advance() does an exception check so we don't know what PC to use until afterwards. */
   to_start_of_timing_slice = common_arm64_b(emit);

   /* If we align the dispatcher to a page then we can load its location with one ADRP instruction
    * do
    * {
    *   CoreTiming::Advance();  // <-- Checks for exceptions (changes PC)
    *   DISPATCHER_PC = PC;
    *   do
    *   {
    * dispatcher_no_check:
    *     ExecuteBlock(jit_base_dispatch());
    * dispatcher:
    *   } while (m_ppc_state->downcount > 0);
    * do_timing:
    *   NPC = PC = DISPATCHER_PC;
    * } while (cpu_state(cpu) == CPU_STATE_RUNNING); */
   common_arm64_align_code_page(emit);
   jit->routines.dispatcher = common_arm64_get_code_ptr(emit);
   common_log(COMMON_LOG_LWARNING, COMMON_LOG_DYNA_REC, __FILE__, __LINE__, "Dispatcher is %p",
         (const void *)(jit->routines.dispatcher));

   /* Downcount Check
    * The result of slice decrementation should be in flags if somebody jumped here */
   bail = common_arm64_b_cc(emit, CC_LE);

   jit->routines.dispatcher_no_timing_check = common_arm64_get_code_ptr(emit);

   cpu = core_system_cpu(jit->base.m_system);

   jit->routines.dispatcher_no_check = common_arm64_get_code_ptr(emit);

   if (jit->base.blocks.entry_points)
   {
      /* Check if there is a block */
      ARM64Reg feature_flags = ARM64_REG_W8;
      ARM64Reg pc_and_feature_flags = ARM64_REG_X9;
      ARM64Reg cache_base = ARM64_REG_X10;
      ARM64Reg block = ARM64_REG_X11;

      arm64_fixup_branch_t not_found;

      common_arm64_ldr(
            emit, ARM64_INDEX_UNSIGNED, feature_flags, PPC_REG, PPCSTATE_OFF(feature_flags));
      common_arm64_movp2r(emit, cache_base, jit->base.blocks.entry_points);
      /* The entry points map is indexed by ((feature_flags << 30) | (pc >> 2)).
       * The map contains 8-byte pointers and that means we need to shift feature_flags
       * left by 33 bits and pc left by 1 bit to get the correct offset in the map. */
      common_arm64_lsl(emit, pc_and_feature_flags, common_arm64_encode_reg_to_64(DISPATCHER_PC), 1);
      common_arm64_bfi(
            emit, pc_and_feature_flags, common_arm64_encode_reg_to_64(feature_flags), 33, 31);
      common_arm64_ldr_reg(
            emit, block, cache_base, common_arm64_arith_option(pc_and_feature_flags, false));

      not_found = common_arm64_cbz(emit, block);
      common_arm64_br(emit, block);
      common_arm64_set_jump_target(emit, not_found);
   }
   else
   {
      ARM64Reg pc_masked = ARM64_REG_W8;
      ARM64Reg cache_base = ARM64_REG_X9;
      ARM64Reg block = ARM64_REG_X10;
      ARM64Reg pc = ARM64_REG_W11;
      ARM64Reg feature_flags = ARM64_REG_W12;
      ARM64Reg feature_flags_2 = ARM64_REG_W13;
      ARM64Reg entry = ARM64_REG_X14;

      arm64_fixup_branch_t not_found, pc_mismatch, feature_flags_mismatch;

      /* iCache[(address >> 2) & iCache_Mask]; */
      common_arm64_movp2r(emit, cache_base, jit->base.blocks.fallback);
      common_arm64_ubfx(
            emit, pc_masked, DISPATCHER_PC, 2, common_int_log2(JIT_FALLBACK_ELEMENTS) - 2);
      common_arm64_ldr_reg(emit, block, cache_base,
            common_arm64_arith_option(common_arm64_encode_reg_to_64(pc_masked), true));
      not_found = common_arm64_cbz(emit, block);

      /* b.effective_address != addr || b.feature_flags != feature_flags */
      common_arm64_ldp(emit, ARM64_INDEX_SIGNED, feature_flags, pc, block,
            offsetof(jit_block_t, feature_flags));
      common_arm64_ldr(
            emit, ARM64_INDEX_UNSIGNED, feature_flags_2, PPC_REG, PPCSTATE_OFF(feature_flags));
      common_arm64_cmp(emit, pc, DISPATCHER_PC);
      pc_mismatch = common_arm64_b_cc(emit, CC_NEQ);

      common_arm64_ldr(
            emit, ARM64_INDEX_UNSIGNED, entry, block, offsetof(jit_block_t, normal_entry));
      common_arm64_cmp(emit, feature_flags, feature_flags_2);
      feature_flags_mismatch = common_arm64_b_cc(emit, CC_NEQ);

      /* return blocks[block_num].normal_entry; */
      common_arm64_br(emit, entry);

      common_arm64_set_jump_target(emit, not_found);
      common_arm64_set_jump_target(emit, pc_mismatch);
      common_arm64_set_jump_target(emit, feature_flags_mismatch);
   }

   common_arm64_str(emit, ARM64_INDEX_UNSIGNED, DISPATCHER_PC, PPC_REG, PPCSTATE_OFF(pc));

   /* There is no point in calling the dispatcher in the fast lookup table
    * case, since the assembly dispatcher would already have found a block. */
   if (!jit->base.blocks.entry_points)
   {
      arm64_fixup_branch_t no_block_available;

      /* Call C version of Dispatch(). */
      common_arm64_movp2r(emit, ARM64_REG_X8, (void *)(&jit_base_dispatch));
      common_arm64_movp2r(emit, ARM64_REG_X0, &jit->base);
      common_arm64_blr(emit, ARM64_REG_X8);

      no_block_available = common_arm64_cbz(emit, ARM64_REG_X0);

      common_arm64_br(emit, ARM64_REG_X0);

      common_arm64_set_jump_target(emit, no_block_available);
   }

   /* Call JIT */
   jit_arm64_reset_stack(jit);
   common_arm64_abi_call_function2(emit, (const void *)(&jit_base_compile),
         common_arm64_arg_ptr(&jit->base), common_arm64_arg_reg(DISPATCHER_PC));

   common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, DISPATCHER_PC, PPC_REG, PPCSTATE_OFF(pc));

   /* If jitting triggered an ISI exception, MSR.DR may have changed */
   jit_arm64_emit_update_membase(jit);

   /* A block that was interpreted instead took its time from the downcount */
   common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, ARM64_REG_W8, PPC_REG, PPCSTATE_OFF(downcount));
   common_arm64_cmp_imm(emit, ARM64_REG_W8, 0, false);
   common_arm64_b_to(emit, jit->routines.dispatcher);

   common_arm64_set_jump_target(emit, bail);
   jit->routines.do_timing = common_arm64_get_code_ptr(emit);
   /* Write the current PC out to PPCSTATE */
   common_arm64_stp(
         emit, ARM64_INDEX_SIGNED, DISPATCHER_PC, DISPATCHER_PC, PPC_REG, PPCSTATE_OFF(pc));

   /* Check the state pointer to see if we are exiting
    * Gets checked on at the end of every slice */
   common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, ARM64_REG_W8, ARM64_REG_X8,
         common_arm64_movpage2r(emit, ARM64_REG_X8, cpu_state_ptr(cpu)));
   exit = common_arm64_cbnz(emit, ARM64_REG_W8);

   /* A slice ends here: drop the BLR optimization's frames where the guest left too many, down to
    * the invalid destination pushed first */
   in_budget = jit_arm64_check_blr_stack(jit, ARM64_REG_X8);
   common_arm64_ldr(
         emit, ARM64_INDEX_UNSIGNED, ARM64_REG_X8, PPC_REG, PPCSTATE_OFF(stored_stack_pointer));
   common_arm64_sub_imm(emit, ARM64_REG_SP, ARM64_REG_X8, 16, false);
   common_arm64_set_jump_target(emit, in_budget);

   common_arm64_set_jump_target(emit, to_start_of_timing_slice);
   common_arm64_abi_call_function0(emit, (const void *)(ct_global_advance));

   /* When we've just entered the jit we need to update the membase
    * GlobalAdvance also checks exceptions after which we need to
    * update the membase so it makes sense to do this here. */
   jit_arm64_emit_update_membase(jit);

   /* Load the PC back into DISPATCHER_PC (the exception handler might have changed it) */
   common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, DISPATCHER_PC, PPC_REG, PPCSTATE_OFF(pc));

   /* We can safely assume that downcount >= 1 */
   common_arm64_b_to(emit, jit->routines.dispatcher_no_check);

   jit->routines.dispatcher_exit = common_arm64_get_code_ptr(emit);
   common_arm64_set_jump_target(emit, exit);

   /* Reset the stack pointer, since the BLR optimization may have pushed things onto the stack
    * without popping them. */
   common_arm64_ldr(
         emit, ARM64_INDEX_UNSIGNED, ARM64_REG_X8, PPC_REG, PPCSTATE_OFF(stored_stack_pointer));
   common_arm64_add_imm(emit, ARM64_REG_SP, ARM64_REG_X8, 0, false);

   common_arm64_fp_abi_pop_registers(emit, regs_to_save_fpr, ARM64_REG_X8);
   common_arm64_abi_pop_registers(emit, regs_to_save, 0);
   common_arm64_ret(emit, ARM64_REG_X30);

   common_jit_register(jit->routines.enter_code, common_arm64_get_code_ptr(emit), "JIT_Dispatcher");

   generate_common_asm(jit);

   common_arm64_flush_icache(emit);
   common_jit_page_write_disable_execute_enable(jit->code.region);
}
