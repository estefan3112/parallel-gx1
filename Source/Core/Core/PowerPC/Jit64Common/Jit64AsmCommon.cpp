// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/Jit64Common/Jit64AsmCommon.h"

#include <utility>

#include "Common/CPUDetect.h"
#include "Common/CommonTypes.h"
#include "Common/FloatUtils.h"
#include "Common/Intrinsics.h"
#include "Common/JitRegister.h"
#include "Common/x64ABI.h"
#include "Common/x64Emitter.h"
#include "Core/PowerPC/Gekko.h"
#include "Core/PowerPC/Jit64Common/Jit64Constants.h"
#include "Core/PowerPC/Jit64Common/Jit64PowerPCState.h"

#define QUANTIZED_REGS_TO_SAVE                                                                     \
  (ABI_ALL_CALLER_SAVED &                                                                          \
   ~(COMMON_BIT(RSCRATCH) | COMMON_BIT(RSCRATCH2) | COMMON_BIT(RSCRATCH_EXTRA) |                   \
     COMMON_BIT(XMM0 + 16) | COMMON_BIT(XMM1 + 16)))

#define QUANTIZED_REGS_TO_SAVE_LOAD (QUANTIZED_REGS_TO_SAVE | COMMON_BIT(RSCRATCH2))

alignas(16) static const __m128i double_fraction = _mm_set_epi64x(0, 0x000fffffffffffff);
alignas(16) static const __m128i double_explicit_top_bit = _mm_set_epi64x(0, 0x0010000000000000);
alignas(16) static const __m128i double_top_two_bits = _mm_set_epi64x(0, 0xc000000000000000);
alignas(16) static const __m128i double_bottom_bits = _mm_set_epi64x(0, 0x07ffffffe0000000);

// Since the following float conversion functions are used in non-arithmetic PPC float
// instructions, they must convert floats bitexact and never flush denormals to zero or turn SNaNs
// into QNaNs. This means we can't use CVTSS2SD/CVTSD2SS.

// Another problem is that officially, converting doubles to single format results in undefined
// behavior.  Relying on undefined behavior is a bug so no software should ever do this.
// Super Mario 64 (on Wii VC) accidentally relies on this behavior.  See issue #11173

// This is the same algorithm used in the interpreter (and actual hardware)
// The documentation states that the conversion of a double with an outside the
// valid range for a single (or a single denormal) is undefined.
// But testing on actual hardware shows it always picks bits 0..1 and 5..34
// unless the exponent is in the range of 874 to 896.

void CommonAsmRoutines::GenConvertDoubleToSingle()
{
  // Input in XMM0, output to RSCRATCH
  // Clobbers RSCRATCH/RSCRATCH2/XMM0/XMM1

  const void* start = common_x64_get_code_ptr(&m_code.emit);

  // Grab Exponent
  common_x64_movq_xmm_mr(&m_code.emit, common_x64_r(RSCRATCH), XMM0);
  common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_r(RSCRATCH));
  common_x64_shr(&m_code.emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(52));
  common_x64_and(&m_code.emit, 16, common_x64_r(RSCRATCH), common_x64_imm16(0x7ff));

  // Check if the double is in the range of valid single subnormal
  common_x64_sub(&m_code.emit, 16, common_x64_r(RSCRATCH), common_x64_imm16(874));
  common_x64_cmp(&m_code.emit, 16, common_x64_r(RSCRATCH), common_x64_imm16(896 - 874));
  x64_fixup_branch_t Denormalize = common_x64_j_cc(&m_code.emit, CC_NA, X64_JUMP_SHORT);

  // Don't Denormalize

  if (cpu_info.bBMI2FastParallelBitOps)
  {
    // Extract bits 0-1 and 5-34
    common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH), common_x64_imm64(0xc7ffffffe0000000));
    common_x64_pext(&m_code.emit, 64, RSCRATCH, RSCRATCH2, common_x64_r(RSCRATCH));
  }
  else
  {
    // We want bits 0, 1
    avx_op(0x66, 0xDB /* PAND */, XMM1, common_x64_r(XMM0), MConst(double_top_two_bits));
    common_x64_psrlq_i(&m_code.emit, XMM1, 32);

    // And 5 through to 34
    common_x64_pand(&m_code.emit, XMM0, MConst(double_bottom_bits));
    common_x64_psrlq_i(&m_code.emit, XMM0, 29);

    // OR them together
    common_x64_por(&m_code.emit, XMM0, common_x64_r(XMM1));
    common_x64_movd_xmm_mr(&m_code.emit, common_x64_r(RSCRATCH), XMM0);
  }
  common_x64_ret(&m_code.emit);

  // Denormalise
  common_x64_set_jump_target(&m_code.emit, Denormalize);

  // shift = (905 - Exponent) plus the 21 bit double to single shift
  common_x64_neg(&m_code.emit, 16, common_x64_r(RSCRATCH));
  common_x64_add(&m_code.emit, 16, common_x64_r(RSCRATCH), common_x64_imm16((905 + 21) - 874));
  common_x64_movq_xmm_rm(&m_code.emit, XMM1, common_x64_r(RSCRATCH));

  // XMM0 = fraction | 0x0010000000000000
  common_x64_pand(&m_code.emit, XMM0, MConst(double_fraction));
  common_x64_por(&m_code.emit, XMM0, MConst(double_explicit_top_bit));

  // fraction >> shift
  common_x64_psrlq(&m_code.emit, XMM0, common_x64_r(XMM1));
  common_x64_movd_xmm_mr(&m_code.emit, common_x64_r(RSCRATCH), XMM0);

  // OR the sign bit in.
  common_x64_shr(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(32));
  common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH2), common_x64_imm32(0x80000000));

  common_x64_or(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH2));
  common_x64_ret(&m_code.emit);

  common_jit_register(start, common_x64_get_code_ptr(&m_code.emit), "JIT_cdts");
}

void CommonAsmRoutines::GenFrsqrte()
{
  const void* start = common_x64_get_code_ptr(&m_code.emit);

  // Assume input in XMM0.
  // This function clobbers all three RSCRATCH.
  common_x64_movq_xmm_mr(&m_code.emit, common_x64_r(RSCRATCH), XMM0);

  // Extract exponent
  common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH_EXTRA), common_x64_r(RSCRATCH));
  common_x64_shr(&m_code.emit, 64, common_x64_r(RSCRATCH_EXTRA), common_x64_imm8(52));

  // Negatives, zeros, denormals, infinities and NaNs take the complex path.
  common_x64_lea(&m_code.emit, 32, RSCRATCH2, common_x64_mdisp(RSCRATCH_EXTRA, -1));
  common_x64_cmp(&m_code.emit, 32, common_x64_r(RSCRATCH2), common_x64_imm32(0x7FE));
  x64_fixup_branch_t complex = common_x64_j_cc(&m_code.emit, CC_AE, X64_JUMP_NEAR);

  common_x64_sub(&m_code.emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_imm32(0x3FD));
  common_x64_sar(&m_code.emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_imm8(1));
  common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH2), common_x64_imm32(0x3FF));
  common_x64_sub(&m_code.emit, 32, common_x64_r(RSCRATCH2), common_x64_r(RSCRATCH_EXTRA));
  common_x64_shl(&m_code.emit, 64, common_x64_r(RSCRATCH2),
                 common_x64_imm8(52));  // exponent = ((0x3FFLL << 52) - ((exponent - (0x3FELL <<
                                        // 52)) / 2)) & (0x7FFLL << 52);

  common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH_EXTRA), common_x64_r(RSCRATCH));
  common_x64_shr(&m_code.emit, 64, common_x64_r(RSCRATCH_EXTRA), common_x64_imm8(48));
  common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_imm8(0x1F));

  common_x64_push_r(&m_code.emit, RSCRATCH2);
  common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH2),
                 common_x64_imm_ptr(GetConstantFromPool(common_frsqrte_expected)));
  static_assert(sizeof(common_base_and_dec_t) == 8, "Unable to use SCALE_8; incorrect size");

  common_x64_shr(&m_code.emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(37));
  common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(0x7FF));
  common_x64_imul_r(&m_code.emit, 32, RSCRATCH,
                    common_x64_mcomplex(RSCRATCH2, RSCRATCH_EXTRA, SCALE_8,
                                        offsetof(common_base_and_dec_t, dec)));
  common_x64_add(&m_code.emit, 32, common_x64_r(RSCRATCH),
                 common_x64_mcomplex(RSCRATCH2, RSCRATCH_EXTRA, SCALE_8,
                                     offsetof(common_base_and_dec_t, base)));
  common_x64_shl(&m_code.emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(26));

  common_x64_pop_r(&m_code.emit, RSCRATCH2);
  common_x64_or(&m_code.emit, 64, common_x64_r(RSCRATCH2),
                common_x64_r(RSCRATCH));  // vali |= (s64)(frsqrte_expected_base[index] +
                                          // frsqrte_expected_dec[index] * (i % 2048)) << 26;
  common_x64_movq_xmm_rm(&m_code.emit, XMM0, common_x64_r(RSCRATCH2));
  common_x64_ret(&m_code.emit);

  common_x64_set_jump_target(&m_code.emit, complex);
  common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_imm32(0x7FF));
  common_x64_cmp(&m_code.emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_imm32(0x7FF));
  x64_fixup_branch_t nan_or_inf = common_x64_j_cc(&m_code.emit, CC_E, X64_JUMP_SHORT);

  common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_r(RSCRATCH));
  common_x64_shl(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(1));
  x64_fixup_branch_t nonzero = common_x64_j_cc(&m_code.emit, CC_NZ, X64_JUMP_SHORT);

  // +0.0 or -0.0
  common_x64_test(&m_code.emit, 32, PPCSTATE(fpscr), common_x64_imm32(FPSCR_ZX));
  x64_fixup_branch_t skip_set_fx1 = common_x64_j_cc(&m_code.emit, CC_NZ, X64_JUMP_SHORT);
  common_x64_or(&m_code.emit, 32, PPCSTATE(fpscr), common_x64_imm32(FPSCR_FX | FPSCR_ZX));
  common_x64_set_jump_target(&m_code.emit, skip_set_fx1);
  common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH2),
                 common_x64_imm64(0x7FF0'0000'0000'0000));
  common_x64_or(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_r(RSCRATCH));
  common_x64_movq_xmm_rm(&m_code.emit, XMM0, common_x64_r(RSCRATCH2));
  common_x64_ret(&m_code.emit);

  // SNaN or QNaN or +Inf or -Inf
  common_x64_set_jump_target(&m_code.emit, nan_or_inf);
  common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_r(RSCRATCH));
  common_x64_shl(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(12));
  x64_fixup_branch_t inf = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_SHORT);
  common_x64_bts(&m_code.emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(51));
  common_x64_movq_xmm_rm(&m_code.emit, XMM0, common_x64_r(RSCRATCH));
  common_x64_ret(&m_code.emit);
  common_x64_set_jump_target(&m_code.emit, inf);
  common_x64_test(&m_code.emit, 64, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH));
  x64_fixup_branch_t negative = common_x64_j_cc(&m_code.emit, CC_S, X64_JUMP_SHORT);
  common_x64_xorpd(&m_code.emit, XMM0, common_x64_r(XMM0));
  common_x64_ret(&m_code.emit);

  common_x64_set_jump_target(&m_code.emit, nonzero);
  x64_fixup_branch_t denormal = common_x64_j_cc(&m_code.emit, CC_NC, X64_JUMP_SHORT);

  // Negative sign
  common_x64_set_jump_target(&m_code.emit, negative);
  common_x64_test(&m_code.emit, 32, PPCSTATE(fpscr), common_x64_imm32(FPSCR_VXSQRT));
  x64_fixup_branch_t skip_set_fx2 = common_x64_j_cc(&m_code.emit, CC_NZ, X64_JUMP_SHORT);
  common_x64_or(&m_code.emit, 32, PPCSTATE(fpscr), common_x64_imm32(FPSCR_FX | FPSCR_VXSQRT));
  common_x64_set_jump_target(&m_code.emit, skip_set_fx2);
  common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH2),
                 common_x64_imm64(0x7FF8'0000'0000'0000));
  common_x64_movq_xmm_rm(&m_code.emit, XMM0, common_x64_r(RSCRATCH2));
  common_x64_ret(&m_code.emit);

  common_x64_set_jump_target(&m_code.emit, denormal);
  common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, QUANTIZED_REGS_TO_SAVE, 8, 0);
  common_x64_abi_call_function(&m_code.emit,
                               (const void*)common_approximate_reciprocal_square_root);
  common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, QUANTIZED_REGS_TO_SAVE, 8, 0);
  common_x64_ret(&m_code.emit);

  common_jit_register(start, common_x64_get_code_ptr(&m_code.emit), "JIT_Frsqrte");
}

void CommonAsmRoutines::GenFres()
{
  const void* start = common_x64_get_code_ptr(&m_code.emit);

  // Assume input in XMM0.
  // This function clobbers all three RSCRATCH.
  common_x64_movq_xmm_mr(&m_code.emit, common_x64_r(RSCRATCH), XMM0);

  // Zero inputs set an exception and take the complex path.
  common_x64_test(&m_code.emit, 64, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH));
  x64_fixup_branch_t zero = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_SHORT);

  common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH_EXTRA), common_x64_r(RSCRATCH));
  common_x64_shr(&m_code.emit, 64, common_x64_r(RSCRATCH_EXTRA), common_x64_imm8(52));
  common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH2), common_x64_r(RSCRATCH_EXTRA));
  common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_imm32(0x7FF));  // exp
  common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH2), common_x64_imm32(0x800));       // sign
  common_x64_sub(&m_code.emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_imm32(895));
  common_x64_cmp(&m_code.emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_imm32(1149 - 895));
  // Take the complex path for very large/small exponents.
  x64_fixup_branch_t complex =
      common_x64_j_cc(&m_code.emit, CC_AE, X64_JUMP_SHORT);  // if (exp < 895 || exp >= 1149)

  common_x64_sub(&m_code.emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_imm32(0x7FD - 895));
  common_x64_neg(&m_code.emit, 32, common_x64_r(RSCRATCH_EXTRA));
  common_x64_or(&m_code.emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_r(RSCRATCH2));
  common_x64_shl(&m_code.emit, 64, common_x64_r(RSCRATCH_EXTRA),
                 common_x64_imm8(52));  // vali = sign | exponent

  common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_r(RSCRATCH));
  common_x64_shr(&m_code.emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(37));
  common_x64_shr(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(47));
  common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(0x3FF));  // i % 1024
  common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH2), common_x64_imm8(0x1F));   // i / 1024

  common_x64_push_r(&m_code.emit, RSCRATCH_EXTRA);
  common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH_EXTRA),
                 common_x64_imm_ptr(GetConstantFromPool(common_fres_expected)));
  static_assert(sizeof(common_base_and_dec_t) == 8, "Unable to use SCALE_8; incorrect size");

  common_x64_imul_r(&m_code.emit, 32, RSCRATCH,
                    common_x64_mcomplex(RSCRATCH_EXTRA, RSCRATCH2, SCALE_8,
                                        offsetof(common_base_and_dec_t, dec)));
  common_x64_add(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(1));
  common_x64_shr(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(1));

  common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH2),
                 common_x64_mcomplex(RSCRATCH_EXTRA, RSCRATCH2, SCALE_8,
                                     offsetof(common_base_and_dec_t, base)));
  common_x64_sub(&m_code.emit, 32, common_x64_r(RSCRATCH2), common_x64_r(RSCRATCH));
  common_x64_shl(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(29));

  common_x64_pop_r(&m_code.emit, RSCRATCH_EXTRA);

  common_x64_or(
      &m_code.emit, 64, common_x64_r(RSCRATCH2),
      common_x64_r(RSCRATCH_EXTRA));  // vali |= (s64)(fres_expected_base[i / 1024] -
                                      // (fres_expected_dec[i / 1024] * (i % 1024) + 1) / 2)
                                      // << 29
  common_x64_movq_xmm_rm(&m_code.emit, XMM0, common_x64_r(RSCRATCH2));
  common_x64_ret(&m_code.emit);

  // Exception flags for zero input.
  common_x64_set_jump_target(&m_code.emit, zero);
  common_x64_test(&m_code.emit, 32, PPCSTATE(fpscr), common_x64_imm32(FPSCR_ZX));
  x64_fixup_branch_t skip_set_fx1 = common_x64_j_cc(&m_code.emit, CC_NZ, X64_JUMP_SHORT);
  common_x64_or(&m_code.emit, 32, PPCSTATE(fpscr), common_x64_imm32(FPSCR_FX | FPSCR_ZX));
  common_x64_set_jump_target(&m_code.emit, skip_set_fx1);

  common_x64_set_jump_target(&m_code.emit, complex);
  common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, QUANTIZED_REGS_TO_SAVE, 8, 0);
  common_x64_abi_call_function(&m_code.emit, (const void*)common_approximate_reciprocal);
  common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, QUANTIZED_REGS_TO_SAVE, 8, 0);
  common_x64_ret(&m_code.emit);

  common_jit_register(start, common_x64_get_code_ptr(&m_code.emit), "JIT_Fres");
}

void CommonAsmRoutines::GenMfcr()
{
  const void* start = common_x64_get_code_ptr(&m_code.emit);

  // Input: none
  // Output: RSCRATCH
  // This function clobbers all three RSCRATCH.
  X64Reg dst = RSCRATCH;
  X64Reg tmp = RSCRATCH2;
  X64Reg cr_val = RSCRATCH_EXTRA;
  common_x64_xor(&m_code.emit, 32, common_x64_r(dst), common_x64_r(dst));
  // Upper bits of tmp need to be zeroed.
  common_x64_xor(&m_code.emit, 32, common_x64_r(tmp), common_x64_r(tmp));
  for (int i = 0; i < 8; i++)
  {
    if (i != 0)
      common_x64_shl(&m_code.emit, 32, common_x64_r(dst), common_x64_imm8(4));

    common_x64_mov(&m_code.emit, 64, common_x64_r(cr_val), PPCSTATE_CR(i));

    // EQ: Bits 31-0 == 0; set flag bit 1
    common_x64_test(&m_code.emit, 32, common_x64_r(cr_val), common_x64_r(cr_val));
    common_x64_setcc(&m_code.emit, CC_Z, common_x64_r(tmp));
    common_x64_lea(&m_code.emit, 32, dst, common_x64_mcomplex(dst, tmp, SCALE_2, 0));

    // GT: Value > 0; set flag bit 2
    common_x64_test(&m_code.emit, 64, common_x64_r(cr_val), common_x64_r(cr_val));
    common_x64_setcc(&m_code.emit, CC_G, common_x64_r(tmp));
    common_x64_lea(&m_code.emit, 32, dst, common_x64_mcomplex(dst, tmp, SCALE_4, 0));

    // SO: Bit 59 set; set flag bit 0
    // LT: Bit 62 set; set flag bit 3
    common_x64_shr(&m_code.emit, 64, common_x64_r(cr_val), common_x64_imm8(PowerPC::CR_EMU_SO_BIT));
    common_x64_and(&m_code.emit, 32, common_x64_r(cr_val),
                   common_x64_imm8(PowerPC::CR_LT | PowerPC::CR_SO));
    common_x64_or(&m_code.emit, 32, common_x64_r(dst), common_x64_r(cr_val));
  }
  common_x64_ret(&m_code.emit);

  common_jit_register(start, common_x64_get_code_ptr(&m_code.emit), "JIT_Mfcr");
}

// Inputs:
// XMM0: First error term
// XMM1: Result with potentially incorrect rounding
// XMM2: Second error term, negated
//
// Outputs result with corrected rounding in XMM1.
// Clobbers RSCRATCH, RSCRATCH2, XMM0, XMM2, and flags.
void CommonAsmRoutines::GenerateFmaddsEft()
{
  // Check if XMM1 is an even tie, i.e. check (input & 0x1fffffff) == 0x10000000
  common_x64_movq_xmm_mr(&m_code.emit, common_x64_r(RSCRATCH), XMM1);
  common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH2), common_x64_imm32(0x80000000));
  common_x64_lea(&m_code.emit, 32, RSCRATCH2, common_x64_mcomplex(RSCRATCH2, RSCRATCH, SCALE_8, 0));
  common_x64_test(&m_code.emit, 32, common_x64_r(RSCRATCH2), common_x64_r(RSCRATCH2));
  x64_fixup_branch_t even_tie = common_x64_j_cc(&m_code.emit, CCFlags::CC_Z, X64_JUMP_SHORT);

  const u8* ret = common_x64_get_code_ptr(&m_code.emit);
  common_x64_ret(&m_code.emit);

  // Check if the error is 0
  common_x64_set_jump_target(&m_code.emit, even_tie);
  common_x64_subsd(&m_code.emit, XMM0, common_x64_r(XMM2));
  common_x64_xorpd(&m_code.emit, XMM2, common_x64_r(XMM2));
  common_x64_ucomisd(&m_code.emit, XMM0, common_x64_r(XMM2));
  common_x64_j_cc_to(&m_code.emit, CCFlags::CC_E, ret);

  // Round XMM1 up or down
  common_x64_movq_xmm_mr(&m_code.emit, common_x64_r(RSCRATCH2), XMM0);
  common_x64_xor(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_r(RSCRATCH));
  common_x64_sar(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(63));
  common_x64_or(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(1));
  common_x64_add(&m_code.emit, 64, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH2));
  common_x64_movq_xmm_rm(&m_code.emit, XMM1, common_x64_r(RSCRATCH));
  common_x64_ret(&m_code.emit);
}

alignas(16) static const __m128i double_msb = _mm_set_epi64x(0x8000000000000000,
                                                             0x8000000000000000);
alignas(16) static const __m128i double_lsb = _mm_set_epi64x(1, 1);

// Inputs:
// XMM0: First error terms
// XMM1: Results with potentially incorrect rounding
// XMM2: Second error terms, negated
//
// Outputs results with corrected rounding in XMM1. Clobbers RSCRATCH, XMM0-XMM3, and flags.
void CommonAsmRoutines::GeneratePsMaddEft()
{
  // Check if XMM1 has an even tie, i.e. check (input & 0x1fffffff) == 0x10000000
  avx_op(common_x64_vpsllq, common_x64_psllq, XMM3, XMM1, 35);
  if (cpu_info.bSSE4_1)
  {
    common_x64_pcmpeqq(&m_code.emit, XMM3, MConst(double_msb));
  }
  else
  {
    common_x64_pcmpeqw(&m_code.emit, XMM3, MConst(double_msb));
    common_x64_pshufd(&m_code.emit, XMM3, common_x64_r(XMM3), 0xF5);
  }

  // Just for performance, exit early if there is no even tie
  if (cpu_info.bSSE4_1)
  {
    common_x64_ptest(&m_code.emit, XMM3, common_x64_r(XMM3));
  }
  else
  {
    common_x64_pmovmskb(&m_code.emit, RSCRATCH, common_x64_r(XMM3));
    common_x64_test(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH));
  }
  x64_fixup_branch_t even_tie = common_x64_j_cc(&m_code.emit, CCFlags::CC_NZ, X64_JUMP_SHORT);
  common_x64_ret(&m_code.emit);
  common_x64_set_jump_target(&m_code.emit, even_tie);

  // Check if the error is zero
  common_x64_subpd(&m_code.emit, XMM0, common_x64_r(XMM2));
  common_x64_xorpd(&m_code.emit, XMM2, common_x64_r(XMM2));
  common_x64_cmppd(&m_code.emit, XMM2, common_x64_r(XMM0), CMP_EQ);

  // Store -1 or 1 in XMM0 depending on whether we're rounding down or up
  common_x64_pxor(&m_code.emit, XMM0, common_x64_r(XMM1));
  common_x64_psrad(&m_code.emit, XMM0, 31);
  common_x64_pshufd(&m_code.emit, XMM0, common_x64_r(XMM0), 0xF5);
  common_x64_por(&m_code.emit, XMM0, MConst(double_lsb));

  // Round the elements that have both a non-zero error and an even tie
  common_x64_pandn(&m_code.emit, XMM2, common_x64_r(XMM3));
  common_x64_pand(&m_code.emit, XMM0, common_x64_r(XMM2));
  common_x64_paddq(&m_code.emit, XMM1, common_x64_r(XMM0));
  common_x64_ret(&m_code.emit);
}

// Safe + Fast Quantizers, originally from JITIL by magumagu
alignas(16) static const float m_65535[4] = {65535.0f, 65535.0f, 65535.0f, 65535.0f};
alignas(16) static const float m_32767 = 32767.0f;
alignas(16) static const float m_m32768 = -32768.0f;
alignas(16) static const float m_255 = 255.0f;
alignas(16) static const float m_127 = 127.0f;
alignas(16) static const float m_m128 = -128.0f;

// Sizes of the various quantized store types
constexpr u8 sizes[8] = {32, 0, 0, 0, 8, 16, 8, 16};

void CommonAsmRoutines::GenQuantizedStores()
{
  // Aligned to 256 bytes as least significant byte needs to be zero (See: Jit64::psq_stXX).
  paired_store_quantized =
      reinterpret_cast<const u8**>(common_x64_align_code_to(&m_code.emit, 256));
  common_x64_reserve_code_space(&m_code.emit, 8 * sizeof(u8*));

  for (int type = 0; type < 8; type++)
  {
    paired_store_quantized[type] =
        GenQuantizedStoreRuntime(false, static_cast<EQuantizeType>(type));
  }
}

// See comment in header for in/outs.
void CommonAsmRoutines::GenQuantizedSingleStores()
{
  // Aligned to 256 bytes as least significant byte needs to be zero (See: Jit64::psq_stXX).
  single_store_quantized =
      reinterpret_cast<const u8**>(common_x64_align_code_to(&m_code.emit, 256));
  common_x64_reserve_code_space(&m_code.emit, 8 * sizeof(u8*));

  for (int type = 0; type < 8; type++)
    single_store_quantized[type] = GenQuantizedStoreRuntime(true, static_cast<EQuantizeType>(type));
}

const u8* CommonAsmRoutines::GenQuantizedStoreRuntime(bool single, EQuantizeType type)
{
  const void* start = common_x64_get_code_ptr(&m_code.emit);
  const u8* load = common_x64_align_code4(&m_code.emit);
  GenQuantizedStore(single, type, -1);
  common_x64_ret(&m_code.emit);
  common_jit_register(start, common_x64_get_code_ptr(&m_code.emit), "JIT_QuantizedStore_%d_%d",
                      static_cast<int>(std::to_underlying(type)), single ? 1 : 0);

  return load;
}

void CommonAsmRoutines::GenQuantizedLoads()
{
  // Aligned to 256 bytes as least significant byte needs to be zero (See: Jit64::psq_lXX).
  paired_load_quantized = reinterpret_cast<const u8**>(common_x64_align_code_to(&m_code.emit, 256));
  common_x64_reserve_code_space(&m_code.emit, 8 * sizeof(u8*));

  for (int type = 0; type < 8; type++)
    paired_load_quantized[type] = GenQuantizedLoadRuntime(false, static_cast<EQuantizeType>(type));
}

void CommonAsmRoutines::GenQuantizedSingleLoads()
{
  // Aligned to 256 bytes as least significant byte needs to be zero (See: Jit64::psq_lXX).
  single_load_quantized = reinterpret_cast<const u8**>(common_x64_align_code_to(&m_code.emit, 256));
  common_x64_reserve_code_space(&m_code.emit, 8 * sizeof(u8*));

  for (int type = 0; type < 8; type++)
    single_load_quantized[type] = GenQuantizedLoadRuntime(true, static_cast<EQuantizeType>(type));
}

const u8* CommonAsmRoutines::GenQuantizedLoadRuntime(bool single, EQuantizeType type)
{
  const void* start = common_x64_get_code_ptr(&m_code.emit);
  const u8* load = common_x64_align_code4(&m_code.emit);
  GenQuantizedLoad(single, type, -1);
  common_x64_ret(&m_code.emit);
  common_jit_register(start, common_x64_get_code_ptr(&m_code.emit), "JIT_QuantizedLoad_%d_%d",
                      static_cast<int>(std::to_underlying(type)), single ? 1 : 0);

  return load;
}

void QuantizedMemoryRoutines::GenQuantizedStore(bool single, EQuantizeType type, int quantize)
{
  // In: one or two single floats in XMM0, if quantize is -1, a quantization factor in RSCRATCH2

  int size = sizes[type] * (single ? 1 : 2);
  bool isInline = quantize != -1;

  // illegal
  if (type == QUANTIZE_INVALID1 || type == QUANTIZE_INVALID2 || type == QUANTIZE_INVALID3)
  {
    common_x64_ud2(&m_code.emit);
    return;
  }

  if (type == QUANTIZE_FLOAT)
  {
    GenQuantizedStoreFloat(single, isInline);
  }
  else if (single)
  {
    if (quantize == -1)
    {
      common_x64_shr(&m_code.emit, 32, common_x64_r(RSCRATCH2), common_x64_imm8(5));
      common_x64_lea(&m_code.emit, 64, RSCRATCH, MConst(m_quantizeTableS));
      common_x64_mulss(&m_code.emit, XMM0, common_x64_mreg_sum(RSCRATCH2, RSCRATCH));
    }
    else if (quantize > 0)
    {
      common_x64_mulss(&m_code.emit, XMM0, MConst(m_quantizeTableS, quantize * 2));
    }

    switch (type)
    {
    case QUANTIZE_U8:
      common_x64_xorps(&m_code.emit, XMM1, common_x64_r(XMM1));
      common_x64_maxss(&m_code.emit, XMM0, common_x64_r(XMM1));
      common_x64_minss(&m_code.emit, XMM0, MConst(m_255));
      break;
    case QUANTIZE_S8:
      common_x64_maxss(&m_code.emit, XMM0, MConst(m_m128));
      common_x64_minss(&m_code.emit, XMM0, MConst(m_127));
      break;
    case QUANTIZE_U16:
      common_x64_xorps(&m_code.emit, XMM1, common_x64_r(XMM1));
      common_x64_maxss(&m_code.emit, XMM0, common_x64_r(XMM1));
      common_x64_minss(&m_code.emit, XMM0, MConst(m_65535));
      break;
    case QUANTIZE_S16:
      common_x64_maxss(&m_code.emit, XMM0, MConst(m_m32768));
      common_x64_minss(&m_code.emit, XMM0, MConst(m_32767));
      break;
    default:
      break;
    }

    common_x64_cvttss2si(&m_code.emit, RSCRATCH, common_x64_r(XMM0));
  }
  else
  {
    if (quantize == -1)
    {
      common_x64_shr(&m_code.emit, 32, common_x64_r(RSCRATCH2), common_x64_imm8(5));
      common_x64_lea(&m_code.emit, 64, RSCRATCH, MConst(m_quantizeTableS));
      common_x64_movq_xmm_rm(&m_code.emit, XMM1, common_x64_mreg_sum(RSCRATCH2, RSCRATCH));
      common_x64_mulps(&m_code.emit, XMM0, common_x64_r(XMM1));
    }
    else if (quantize > 0)
    {
      common_x64_movq_xmm_rm(&m_code.emit, XMM1, MConst(m_quantizeTableS, quantize * 2));
      common_x64_mulps(&m_code.emit, XMM0, common_x64_r(XMM1));
    }

    bool hasPACKUSDW = cpu_info.bSSE4_1;

    // Special case: if we don't have PACKUSDW we need to clamp to zero as well so the shuffle
    // below can work
    if (type == QUANTIZE_U16 && !hasPACKUSDW)
    {
      common_x64_xorps(&m_code.emit, XMM1, common_x64_r(XMM1));
      common_x64_maxps(&m_code.emit, XMM0, common_x64_r(XMM1));
    }

    // According to Intel Docs CVTPS2DQ writes 0x80000000 if the source floating point value
    // is out of int32 range while it's OK for large negatives, it isn't for positives
    // I don't know whether the overflow actually happens in any games but it potentially can
    // cause problems, so we need some clamping
    common_x64_minps(&m_code.emit, XMM0, MConst(m_65535));
    common_x64_cvttps2dq(&m_code.emit, XMM0, common_x64_r(XMM0));

    switch (type)
    {
    case QUANTIZE_U8:
      common_x64_packssdw(&m_code.emit, XMM0, common_x64_r(XMM0));
      common_x64_packuswb(&m_code.emit, XMM0, common_x64_r(XMM0));
      common_x64_movd_xmm_mr(&m_code.emit, common_x64_r(RSCRATCH), XMM0);
      break;
    case QUANTIZE_S8:
      common_x64_packssdw(&m_code.emit, XMM0, common_x64_r(XMM0));
      common_x64_packsswb(&m_code.emit, XMM0, common_x64_r(XMM0));
      common_x64_movd_xmm_mr(&m_code.emit, common_x64_r(RSCRATCH), XMM0);
      break;
    case QUANTIZE_U16:
      if (hasPACKUSDW)
      {
        common_x64_packusdw(&m_code.emit, XMM0,
                            common_x64_r(XMM0));  // AAAABBBB CCCCDDDD ... -> AABBCCDD ...
        common_x64_movd_xmm_mr(&m_code.emit, common_x64_r(RSCRATCH),
                               XMM0);                  // AABBCCDD ... -> AABBCCDD
        common_x64_bswap(&m_code.emit, 32, RSCRATCH);  // AABBCCDD -> DDCCBBAA
        common_x64_rol(&m_code.emit, 32, common_x64_r(RSCRATCH),
                       common_x64_imm8(16));  // DDCCBBAA -> BBAADDCC
      }
      else
      {
        // We don't have PACKUSDW so we'll shuffle instead (assumes 32-bit values >= 0 and < 65536)
        common_x64_pshuflw(&m_code.emit, XMM0, common_x64_r(XMM0),
                           2);  // AABB0000 CCDD0000 ... -> CCDDAABB ...
        common_x64_movd_xmm_mr(&m_code.emit, common_x64_r(RSCRATCH),
                               XMM0);                  // CCDDAABB ... -> CCDDAABB
        common_x64_bswap(&m_code.emit, 32, RSCRATCH);  // CCDDAABB -> BBAADDCC
      }
      break;
    case QUANTIZE_S16:
      common_x64_packssdw(&m_code.emit, XMM0, common_x64_r(XMM0));
      common_x64_movd_xmm_mr(&m_code.emit, common_x64_r(RSCRATCH), XMM0);
      common_x64_bswap(&m_code.emit, 32, RSCRATCH);
      common_x64_rol(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(16));
      break;
    default:
      break;
    }
  }

  int flags = isInline ? 0 :
                         SAFE_LOADSTORE_NO_FASTMEM | SAFE_LOADSTORE_NO_PROLOG |
                             SAFE_LOADSTORE_DR_ON | SAFE_LOADSTORE_NO_UPDATE_PC;
  if (!single)
    flags |= SAFE_LOADSTORE_NO_SWAP;

  SafeWriteRegToReg(RSCRATCH, RSCRATCH_EXTRA, size, 0, QUANTIZED_REGS_TO_SAVE, flags);
}

void QuantizedMemoryRoutines::GenQuantizedStoreFloat(bool single, bool isInline)
{
  if (single)
  {
    // Easy!
    common_x64_movd_xmm_mr(&m_code.emit, common_x64_r(RSCRATCH), XMM0);
  }
  else
  {
    if (cpu_info.bSSSE3)
    {
      common_x64_pshufb(&m_code.emit, XMM0, MConst(pbswapShuffle2x4));
      common_x64_movq_xmm_mr(&m_code.emit, common_x64_r(RSCRATCH), XMM0);
    }
    else
    {
      common_x64_movq_xmm_mr(&m_code.emit, common_x64_r(RSCRATCH), XMM0);
      common_x64_rol(&m_code.emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(32));
      common_x64_bswap(&m_code.emit, 64, RSCRATCH);
    }
  }
}

void QuantizedMemoryRoutines::GenQuantizedLoad(bool single, EQuantizeType type, int quantize)
{
  // Note that this method assumes that inline methods know the value of quantize ahead of
  // time. The methods generated AOT assume that the quantize flag is placed in RSCRATCH in
  // the second lowest byte, ie: 0x0000xx00

  int size = sizes[type] * (single ? 1 : 2);
  bool isInline = quantize != -1;

  // illegal
  if (type == QUANTIZE_INVALID1 || type == QUANTIZE_INVALID2 || type == QUANTIZE_INVALID3)
  {
    common_x64_ud2(&m_code.emit);
    return;
  }

  // Floats don't use quantization and can generate more optimal code
  if (type == QUANTIZE_FLOAT)
  {
    GenQuantizedLoadFloat(single, isInline);
    return;
  }

  bool extend = single && (type == QUANTIZE_S8 || type == QUANTIZE_S16);

  u32 regsToSave = QUANTIZED_REGS_TO_SAVE_LOAD;
  int flags = isInline ? 0 :
                         SAFE_LOADSTORE_NO_FASTMEM | SAFE_LOADSTORE_NO_PROLOG |
                             SAFE_LOADSTORE_DR_ON | SAFE_LOADSTORE_NO_UPDATE_PC;
  SafeLoadToReg(RSCRATCH_EXTRA, common_x64_r(RSCRATCH_EXTRA), size, 0, regsToSave, extend, flags);
  if (!single && (type == QUANTIZE_U8 || type == QUANTIZE_S8))
  {
    // TODO: Support not swapping in safeLoadToReg to avoid bswapping twice
    common_x64_ror(&m_code.emit, 16, common_x64_r(RSCRATCH_EXTRA), common_x64_imm8(8));
  }

  if (single)
  {
    common_x64_cvtsi2ss(&m_code.emit, XMM0, common_x64_r(RSCRATCH_EXTRA));

    if (quantize == -1)
    {
      common_x64_shr(&m_code.emit, 32, common_x64_r(RSCRATCH2), common_x64_imm8(5));
      common_x64_lea(&m_code.emit, 64, RSCRATCH, MConst(m_dequantizeTableS));
      common_x64_mulss(&m_code.emit, XMM0, common_x64_mreg_sum(RSCRATCH2, RSCRATCH));
    }
    else if (quantize > 0)
    {
      common_x64_mulss(&m_code.emit, XMM0, MConst(m_dequantizeTableS, quantize * 2));
    }
    common_x64_unpcklps(&m_code.emit, XMM0, MConst(m_one));
  }
  else
  {
    switch (type)
    {
    case QUANTIZE_U8:
      common_x64_movd_xmm_rm(&m_code.emit, XMM0, common_x64_r(RSCRATCH_EXTRA));
      if (cpu_info.bSSE4_1)
      {
        common_x64_pmovzxbd(&m_code.emit, XMM0, common_x64_r(XMM0));
      }
      else
      {
        common_x64_pxor(&m_code.emit, XMM1, common_x64_r(XMM1));
        common_x64_punpcklbw(&m_code.emit, XMM0, common_x64_r(XMM1));
        common_x64_punpcklwd(&m_code.emit, XMM0, common_x64_r(XMM1));
      }
      break;
    case QUANTIZE_S8:
      common_x64_movd_xmm_rm(&m_code.emit, XMM0, common_x64_r(RSCRATCH_EXTRA));
      if (cpu_info.bSSE4_1)
      {
        common_x64_pmovsxbd(&m_code.emit, XMM0, common_x64_r(XMM0));
      }
      else
      {
        common_x64_punpcklbw(&m_code.emit, XMM0, common_x64_r(XMM0));
        common_x64_punpcklwd(&m_code.emit, XMM0, common_x64_r(XMM0));
        common_x64_psrad(&m_code.emit, XMM0, 24);
      }
      break;
    case QUANTIZE_U16:
      common_x64_rol(&m_code.emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_imm8(16));
      common_x64_movd_xmm_rm(&m_code.emit, XMM0, common_x64_r(RSCRATCH_EXTRA));
      if (cpu_info.bSSE4_1)
      {
        common_x64_pmovzxwd(&m_code.emit, XMM0, common_x64_r(XMM0));
      }
      else
      {
        common_x64_pxor(&m_code.emit, XMM1, common_x64_r(XMM1));
        common_x64_punpcklwd(&m_code.emit, XMM0, common_x64_r(XMM1));
      }
      break;
    case QUANTIZE_S16:
      common_x64_rol(&m_code.emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_imm8(16));
      common_x64_movd_xmm_rm(&m_code.emit, XMM0, common_x64_r(RSCRATCH_EXTRA));
      if (cpu_info.bSSE4_1)
      {
        common_x64_pmovsxwd(&m_code.emit, XMM0, common_x64_r(XMM0));
      }
      else
      {
        common_x64_punpcklwd(&m_code.emit, XMM0, common_x64_r(XMM0));
        common_x64_psrad(&m_code.emit, XMM0, 16);
      }
      break;
    default:
      break;
    }
    common_x64_cvtdq2ps(&m_code.emit, XMM0, common_x64_r(XMM0));

    if (quantize == -1)
    {
      common_x64_shr(&m_code.emit, 32, common_x64_r(RSCRATCH2), common_x64_imm8(5));
      common_x64_lea(&m_code.emit, 64, RSCRATCH, MConst(m_dequantizeTableS));
      common_x64_movq_xmm_rm(&m_code.emit, XMM1, common_x64_mreg_sum(RSCRATCH2, RSCRATCH));
      common_x64_mulps(&m_code.emit, XMM0, common_x64_r(XMM1));
    }
    else if (quantize > 0)
    {
      common_x64_movq_xmm_rm(&m_code.emit, XMM1, MConst(m_dequantizeTableS, quantize * 2));
      common_x64_mulps(&m_code.emit, XMM0, common_x64_r(XMM1));
    }
  }
}

void QuantizedMemoryRoutines::GenQuantizedLoadFloat(bool single, bool isInline)
{
  int size = single ? 32 : 64;
  bool extend = false;

  u32 regsToSave = QUANTIZED_REGS_TO_SAVE;
  int flags = isInline ? 0 :
                         SAFE_LOADSTORE_NO_FASTMEM | SAFE_LOADSTORE_NO_PROLOG |
                             SAFE_LOADSTORE_DR_ON | SAFE_LOADSTORE_NO_UPDATE_PC;
  SafeLoadToReg(RSCRATCH_EXTRA, common_x64_r(RSCRATCH_EXTRA), size, 0, regsToSave, extend, flags);

  if (single)
  {
    common_x64_movd_xmm_rm(&m_code.emit, XMM0, common_x64_r(RSCRATCH_EXTRA));
    common_x64_unpcklps(&m_code.emit, XMM0, MConst(m_one));
  }
  else
  {
    common_x64_rol(&m_code.emit, 64, common_x64_r(RSCRATCH_EXTRA), common_x64_imm8(32));
    common_x64_movq_xmm_rm(&m_code.emit, XMM0, common_x64_r(RSCRATCH_EXTRA));
  }
}
