// Copyright 2015 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/JitArm64/Jit.h"

#include "Common/Arm64Emitter.h"
#include "Common/CPUDetect.h"
#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Common/StringUtil.h"

#include "Core/Config/SessionSettings.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/PowerPC/Gekko.h"
#include "Core/PowerPC/JitArm64/JitArm64_RegCache.h"
#include "Core/PowerPC/PPCTables.h"
#include "Core/PowerPC/PowerPC.h"


void JitArm64::SetFPRFIfNeeded(bool single, ARM64Reg reg)
{
  if (!m_fprf || !js.op->wantsFPRF)
    return;

  gpr.Lock(ARM64_REG_W0, ARM64_REG_W1, ARM64_REG_W2, ARM64_REG_W3, ARM64_REG_W4, ARM64_REG_W30);

  const ARM64Reg routine_input_reg = single ? ARM64_REG_W0 : ARM64_REG_X0;
  if (common_arm64_is_vector(reg))
  {
    common_arm64_fp_fmov(&m_code.emit, routine_input_reg,
                         single ? common_arm64_encode_reg_to_single(reg) :
                                  common_arm64_encode_reg_to_double(reg),
                         false);
  }
  else if (reg != routine_input_reg)
  {
    common_arm64_mov(&m_code.emit, routine_input_reg, reg);
  }

  common_arm64_bl_to(&m_code.emit,
                     single ? GetAsmRoutines()->fprf_single : GetAsmRoutines()->fprf_double);

  gpr.Unlock(ARM64_REG_W0, ARM64_REG_W1, ARM64_REG_W2, ARM64_REG_W3, ARM64_REG_W4, ARM64_REG_W30);
}

// Emulate the odd truncation/rounding that the PowerPC does on the RHS operand before
// a single precision multiply. To be precise, it drops the low 28 bits of the mantissa,
// rounding to nearest as it does.
void JitArm64::Force25BitPrecision(ARM64Reg output, ARM64Reg input)
{
  if (common_arm64_is_quad(input))
  {
    common_arm64_fp_urshr_v(&m_code.emit, 64, output, input, 28);
    common_arm64_fp_shl_v(&m_code.emit, 64, output, output, 28);
  }
  else
  {
    common_arm64_fp_urshr(&m_code.emit, output, input, 28);
    common_arm64_fp_shl(&m_code.emit, output, output, 28);
  }
}

void JitArm64::fp_arith(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITFloatingPointOff);
  FALLBACK_IF(inst.Rc);
  FALLBACK_IF(jo.fp_exceptions || (jo.div_by_zero_exceptions && inst.SUBOP5 == 18));

  const u32 a = inst.FA;
  const u32 b = inst.FB;
  const u32 c = inst.FC;
  const u32 d = inst.FD;
  const u32 op5 = inst.SUBOP5;

  const bool use_c = op5 >= 25;  // fmul and all kinds of fmaddXX
  const bool use_b = op5 != 25;  // fmul uses no B
  const bool fma = use_b && use_c;
  const bool negate_result = (op5 & ~0x1) == 30;
  const bool negate_b = op5 == 28 || op5 == 30;

  const bool output_is_single = inst.OPCD == 59;
  const bool nonfused_requested = fma && !config_get_bool(&Config::SESSION_USE_FMA);
  const bool error_free_transformation_requested = fma && m_accurate_fmadds;
  const bool round_c = use_c && output_is_single && !(js.op->fprIsSingle & COMMON_BIT(c));

  const auto inputs_are_singles_func = [&] {
    return fpr.IsSingle(a, true) && (!use_b || fpr.IsSingle(b, true)) &&
           (!use_c || fpr.IsSingle(c, true));
  };

  const bool single = inputs_are_singles_func() && output_is_single &&
                      (error_free_transformation_requested || !nonfused_requested);
  const RegType type = single ? RegType::LowerPairSingle : RegType::LowerPair;
  const RegType type_out = output_is_single ?
                               (single ? RegType::DuplicatedSingle : RegType::Duplicated) :
                               RegType::LowerPair;
  const auto reg_encoder =
      single ? common_arm64_encode_reg_to_single : common_arm64_encode_reg_to_double;

  const bool nonfused = nonfused_requested && !single;
  const bool error_free_transformation =
      error_free_transformation_requested && !single && output_is_single;

  if (error_free_transformation)
  {
    gpr.Lock(ARM64_REG_W0, ARM64_REG_W1, ARM64_REG_W30);
    fpr.Lock(ARM64_REG_Q0, ARM64_REG_Q1, ARM64_REG_Q2);
  }

  const ARM64Reg VA = reg_encoder(fpr.R(a, type));
  const ARM64Reg VB = use_b ? reg_encoder(fpr.R(b, type)) : ARM64_REG_INVALID_REG;
  const ARM64Reg VC = use_c ? reg_encoder(fpr.R(c, type)) : ARM64_REG_INVALID_REG;
  const ARM64Reg VD = reg_encoder(fpr.RW(d, type_out));

  {
    Arm64FPRCache::ScopedARM64Reg V0Q = ARM64_REG_INVALID_REG;

    ARM64Reg rounded_c_reg = VC;
    if (round_c)
    {
      V0Q = fpr.GetScopedReg();
      rounded_c_reg = reg_encoder(V0Q);
    }

    ARM64Reg result_reg = VD;
    ARM64Reg nonfused_reg = VD;
    if (error_free_transformation)
    {
      result_reg = reg_encoder(ARM64_REG_Q0);
      nonfused_reg = reg_encoder(ARM64_REG_Q0);

      if (nonfused && V0Q == ARM64_REG_INVALID_REG)
        V0Q = fpr.GetScopedReg();
    }
    else
    {
      const bool preserve_d =
          m_accurate_nans && (VD == VA || (use_b && VD == VB) || (use_c && VD == VC));
      if (preserve_d)
      {
        if (V0Q == ARM64_REG_INVALID_REG)
          V0Q = fpr.GetScopedReg();
        result_reg = reg_encoder(V0Q);
        nonfused_reg = reg_encoder(V0Q);
      }
      else if (fma && nonfused && VD == VB)
      {
        if (V0Q == ARM64_REG_INVALID_REG)
          V0Q = fpr.GetScopedReg();
        nonfused_reg = reg_encoder(V0Q);
      }
    }

    if (round_c)
    {
      ASSERT_MSG(DYNA_REC, !single, "Tried to apply 25-bit precision to single");
      Force25BitPrecision(rounded_c_reg, VC);
    }

    switch (op5)
    {
    case 18:
      common_arm64_fp_fdiv(&m_code.emit, result_reg, VA, VB);
      break;
    case 20:
      common_arm64_fp_fsub(&m_code.emit, result_reg, VA, VB);
      break;
    case 21:
      common_arm64_fp_fadd(&m_code.emit, result_reg, VA, VB);
      break;
    case 25:
      common_arm64_fp_fmul(&m_code.emit, result_reg, VA, rounded_c_reg);
      break;
    // While it may seem like PowerPC's nmadd/nmsub map to AArch64's nmadd/msub [sic],
    // the subtly different definitions affect how signed zeroes are handled.
    // Also, PowerPC's nmadd/nmsub perform rounding before the final negation.
    // So, we negate using a separate FNEG instruction instead of using AArch64's nmadd/msub.
    case 28:  // fmsub: "D = A*C - B" vs "Vd = (-Va) + Vn*Vm"
    case 30:  // fnmsub: "D = -(A*C - B)" vs "Vd = -((-Va) + Vn*Vm)"
      if (nonfused)
      {
        common_arm64_fp_fmul(&m_code.emit, nonfused_reg, VA, rounded_c_reg);
        common_arm64_fp_fsub(&m_code.emit, result_reg, nonfused_reg, VB);
      }
      else
      {
        common_arm64_fp_fnmsub(&m_code.emit, result_reg, VA, rounded_c_reg, VB);
      }
      break;
    case 29:  // fmadd: "D = A*C + B" vs "Vd = Va + Vn*Vm"
    case 31:  // fnmadd: "D = -(A*C + B)" vs "Vd = -(Va + Vn*Vm)"
      if (nonfused)
      {
        common_arm64_fp_fmul(&m_code.emit, nonfused_reg, VA, rounded_c_reg);
        common_arm64_fp_fadd(&m_code.emit, result_reg, nonfused_reg, VB);
      }
      else
      {
        common_arm64_fp_fmadd(&m_code.emit, result_reg, VA, rounded_c_reg, VB);
      }
      break;
    default:
      ASSERT_MSG(DYNA_REC, 0, "fp_arith");
      break;
    }

    arm64_fixup_branch_t nan_fixups[4];
    u32 num_nan_fixups = 0;
    arm64_fixup_branch_t nan_early_fixup;
    bool has_nan_early_fixup = false;
    if (m_accurate_nans)
    {
      // Check if we need to handle NaNs
      common_arm64_fp_fcmp_zero(&m_code.emit, result_reg);
      arm64_fixup_branch_t no_nan = common_arm64_b_cc(&m_code.emit, CCFlags::CC_VC);
      arm64_fixup_branch_t nan = common_arm64_b(&m_code.emit);
      common_arm64_set_jump_target(&m_code.emit, no_nan);

      SwitchToFarCode();
      common_arm64_set_jump_target(&m_code.emit, nan);

      ARM64Reg inputs[3];
      u32 num_inputs = 0;
      inputs[num_inputs++] = VA;
      if (use_b && VA != VB)
        inputs[num_inputs++] = VB;
      if (use_c && VA != VC && (!use_b || VB != VC))
        inputs[num_inputs++] = VC;

      // If any inputs are NaNs, pick the first NaN of them and set its quiet bit.
      // However, we can skip checking the last input, because if exactly one input is NaN, AArch64
      // arithmetic instructions automatically pick that NaN and make it quiet, just like we want.
      for (u32 i = 0; i < num_inputs - 1; ++i)
      {
        const ARM64Reg input = inputs[i];

        common_arm64_fp_fcmp_zero(&m_code.emit, input);
        arm64_fixup_branch_t skip = common_arm64_b_cc(&m_code.emit, CCFlags::CC_VC);

        // Make the NaN quiet
        common_arm64_fp_fadd(&m_code.emit, VD, input, input);

        nan_fixups[num_nan_fixups++] = common_arm64_b(&m_code.emit);

        common_arm64_set_jump_target(&m_code.emit, skip);
      }

      if (negate_result)
      {
        // If we have a NaN, we must not execute FNEG.
        if (result_reg != VD)
          common_arm64_fp_mov(&m_code.emit, common_arm64_encode_reg_to_double(VD),
                              common_arm64_encode_reg_to_double(result_reg));
        nan_fixups[num_nan_fixups++] = common_arm64_b(&m_code.emit);
      }
      else
      {
        nan_early_fixup = common_arm64_b(&m_code.emit);
        has_nan_early_fixup = true;
      }

      SwitchToNearCode();
    }

    // Read the comment in the interpreter function NI_madd_msub to find out what's going on here
    if (error_free_transformation)
    {
      // We've calculated s := a + b (with a = VA * rounded_c_reg, b = negate_b ? -VB : VB)

      // a' := s - b
      if (negate_b)
        common_arm64_fp_fadd(&m_code.emit, ARM64_REG_D1, result_reg, VB);
      else
        common_arm64_fp_fsub(&m_code.emit, ARM64_REG_D1, result_reg, VB);

      // b' := s - a'
      common_arm64_fp_fsub(&m_code.emit, ARM64_REG_D2, result_reg, ARM64_REG_D1);

      // da := a - a'
      if (nonfused)
      {
        common_arm64_fp_fmul(&m_code.emit, common_arm64_encode_reg_to_double(V0Q), VA,
                             rounded_c_reg);
        common_arm64_fp_fsub(&m_code.emit, ARM64_REG_D1, common_arm64_encode_reg_to_double(V0Q),
                             ARM64_REG_D1);
      }
      else
      {
        common_arm64_fp_fnmsub(&m_code.emit, ARM64_REG_D1, VA, rounded_c_reg, ARM64_REG_D1);
      }

      // db := b - b'
      // (Transformed into -db := b' - b)
      if (negate_b)
        common_arm64_fp_fadd(&m_code.emit, ARM64_REG_D2, ARM64_REG_D2, VB);
      else
        common_arm64_fp_fsub(&m_code.emit, ARM64_REG_D2, ARM64_REG_D2, VB);

      common_arm64_bl_to(&m_code.emit, GetAsmRoutines()->fmadds_eft);
    }

    if (has_nan_early_fixup)
      common_arm64_set_jump_target(&m_code.emit, nan_early_fixup);

    // PowerPC's nmadd/nmsub perform rounding before the final negation, which is not the case
    // for any of AArch64's FMA instructions, so we negate using a separate instruction.
    if (negate_result)
      common_arm64_fp_fneg(&m_code.emit, VD, result_reg);
    else if (result_reg != VD)
      common_arm64_fp_mov(&m_code.emit, common_arm64_encode_reg_to_double(VD),
                          common_arm64_encode_reg_to_double(result_reg));

    for (u32 i = 0; i < num_nan_fixups; ++i)
      common_arm64_set_jump_target(&m_code.emit, nan_fixups[i]);
  }

  if (output_is_single)
  {
    ASSERT_MSG(DYNA_REC, single == inputs_are_singles_func(),
               "Register allocation turned singles into doubles in the middle of fp_arith");

    fpr.FixSinglePrecision(d);
  }

  if (error_free_transformation)
    gpr.Unlock(ARM64_REG_W0, ARM64_REG_W1, ARM64_REG_W30);

  SetFPRFIfNeeded(output_is_single, VD);

  if (error_free_transformation)
    fpr.Unlock(ARM64_REG_Q0, ARM64_REG_Q1, ARM64_REG_Q2);
}

void JitArm64::fp_logic(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITFloatingPointOff);
  FALLBACK_IF(inst.Rc);

  const u32 b = inst.FB;
  const u32 d = inst.FD;
  const u32 op10 = inst.SUBOP10;

  bool packed = inst.OPCD == 4;

  // MR with source === dest => no-op
  if (op10 == 72 && b == d)
    return;

  const bool single = fpr.IsSingle(b, !packed);
  const u8 size = single ? 32 : 64;

  if (packed)
  {
    const RegType type = single ? RegType::Single : RegType::Register;
    const auto reg_encoder =
        single ? common_arm64_encode_reg_to_double : common_arm64_encode_reg_to_quad;

    const ARM64Reg VB = reg_encoder(fpr.R(b, type));
    const ARM64Reg VD = reg_encoder(fpr.RW(d, type));

    switch (op10)
    {
    case 40:
      common_arm64_fp_fneg_v(&m_code.emit, size, VD, VB);
      break;
    case 72:
      common_arm64_fp_orr(&m_code.emit, VD, VB, VB);
      break;
    case 136:
      common_arm64_fp_fabs_v(&m_code.emit, size, VD, VB);
      common_arm64_fp_fneg_v(&m_code.emit, size, VD, VD);
      break;
    case 264:
      common_arm64_fp_fabs_v(&m_code.emit, size, VD, VB);
      break;
    default:
      ASSERT_MSG(DYNA_REC, 0, "fp_logic");
      break;
    }
  }
  else
  {
    const RegType type = single ? RegType::LowerPairSingle : RegType::LowerPair;
    const auto reg_encoder =
        single ? common_arm64_encode_reg_to_single : common_arm64_encode_reg_to_double;

    const ARM64Reg VB = fpr.R(b, type);
    const ARM64Reg VD = fpr.RW(d, type);

    switch (op10)
    {
    case 40:
      common_arm64_fp_fneg(&m_code.emit, reg_encoder(VD), reg_encoder(VB));
      break;
    case 72:
      common_arm64_fp_ins_elem(&m_code.emit, size, VD, 0, VB, 0);
      break;
    case 136:
      common_arm64_fp_fabs(&m_code.emit, reg_encoder(VD), reg_encoder(VB));
      common_arm64_fp_fneg(&m_code.emit, reg_encoder(VD), reg_encoder(VD));
      break;
    case 264:
      common_arm64_fp_fabs(&m_code.emit, reg_encoder(VD), reg_encoder(VB));
      break;
    default:
      ASSERT_MSG(DYNA_REC, 0, "fp_logic");
      break;
    }
  }

  ASSERT_MSG(DYNA_REC, single == fpr.IsSingle(b, !packed),
             "Register allocation turned singles into doubles in the middle of fp_logic");
}

void JitArm64::fselx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITFloatingPointOff);
  FALLBACK_IF(inst.Rc);

  const u32 a = inst.FA;
  const u32 b = inst.FB;
  const u32 c = inst.FC;
  const u32 d = inst.FD;

  const bool b_and_c_singles = fpr.IsSingle(b, true) && fpr.IsSingle(c, true);
  const RegType b_and_c_type = b_and_c_singles ? RegType::LowerPairSingle : RegType::LowerPair;
  const auto b_and_c_reg_encoder =
      b_and_c_singles ? common_arm64_encode_reg_to_single : common_arm64_encode_reg_to_double;

  const bool a_single = fpr.IsSingle(a, true) && (b_and_c_singles || (a != b && a != c));
  const RegType a_type = a_single ? RegType::LowerPairSingle : RegType::LowerPair;
  const auto a_reg_encoder =
      a_single ? common_arm64_encode_reg_to_single : common_arm64_encode_reg_to_double;

  const ARM64Reg VA = fpr.R(a, a_type);
  const ARM64Reg VB = fpr.R(b, b_and_c_type);
  const ARM64Reg VC = fpr.R(c, b_and_c_type);

  // If a == d, the RW call below may change the type of a to double. This is okay, because the
  // actual value in the register is not altered by RW. So let's just assert before calling RW.
  ASSERT_MSG(DYNA_REC, a_single == fpr.IsSingle(a, true),
             "Register allocation turned singles into doubles in the middle of fselx");

  const ARM64Reg VD = fpr.RW(d, b_and_c_type);

  common_arm64_fp_fcmpe_zero(&m_code.emit, a_reg_encoder(VA));
  common_arm64_fp_fcsel(&m_code.emit, b_and_c_reg_encoder(VD), b_and_c_reg_encoder(VC),
                        b_and_c_reg_encoder(VB), CC_GE);

  ASSERT_MSG(DYNA_REC, b_and_c_singles == (fpr.IsSingle(b, true) && fpr.IsSingle(c, true)),
             "Register allocation turned singles into doubles in the middle of fselx");
}

void JitArm64::frspx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITFloatingPointOff);
  FALLBACK_IF(inst.Rc);
  FALLBACK_IF(jo.fp_exceptions);

  const u32 b = inst.FB;
  const u32 d = inst.FD;

  const bool single = fpr.IsSingle(b, true);
  if (single && (js.fpr_is_store_safe & COMMON_BIT(b)))
  {
    // Source is already in single precision, so no need to do anything but to copy to PSR1.
    const ARM64Reg VB = fpr.R(b, RegType::LowerPairSingle);
    const ARM64Reg VD = fpr.RW(d, RegType::DuplicatedSingle);

    if (b != d)
      common_arm64_fp_fmov(&m_code.emit, common_arm64_encode_reg_to_single(VD),
                           common_arm64_encode_reg_to_single(VB), false);

    ASSERT_MSG(DYNA_REC, fpr.IsSingle(b, true),
               "Register allocation turned singles into doubles in the middle of frspx");

    SetFPRFIfNeeded(true, VD);
  }
  else
  {
    const ARM64Reg VB = fpr.R(b, RegType::LowerPair);
    const ARM64Reg VD = fpr.RW(d, RegType::DuplicatedSingle);

    common_arm64_fp_fcvt(&m_code.emit, 32, 64, common_arm64_encode_reg_to_double(VD),
                         common_arm64_encode_reg_to_double(VB));

    SetFPRFIfNeeded(true, VD);
  }
}

void JitArm64::FloatCompare(UGeckoInstruction inst, bool upper)
{
  const bool fprf = m_fprf && js.op->wantsFPRF;

  const u32 a = inst.FA;
  const u32 b = inst.FB;
  const int crf = inst.CRFD;

  // On the GC/Wii CPU, outputs are flushed to zero if FPSCR.NI is set, and inputs are never
  // flushed to zero. Ideally we would emulate FPSCR.NI by setting FPCR.FZ and FPCR.AH, but
  // unfortunately FPCR.AH is a very new feature that we can't rely on (as of 2021). For CPUs
  // without FPCR.AH, the best we can do (without killing the performance by explicitly flushing
  // outputs using bitwise operations) is to only set FPCR.FZ, which flushes both inputs and
  // outputs. This may cause problems in some cases, and one such case is Pokémon Battle Revolution,
  // which does not progress past the title screen if a denormal single compares equal to zero.
  // Workaround: Perform the comparison using a double operation instead. This ensures that denormal
  // singles behave correctly in comparisons, but we still have a problem with denormal doubles.
  const bool input_ftz_workaround = !cpu_info.bAFP && (!(js.fpr_is_store_safe & COMMON_BIT(a)) ||
                                                       !(js.fpr_is_store_safe & COMMON_BIT(b)));

  const bool singles = fpr.IsSingle(a, !upper) && fpr.IsSingle(b, !upper) && !input_ftz_workaround;
  const RegType lower_type = singles ? RegType::LowerPairSingle : RegType::LowerPair;
  const RegType upper_type = singles ? RegType::Single : RegType::Register;
  const auto reg_encoder =
      singles ? common_arm64_encode_reg_to_single : common_arm64_encode_reg_to_double;
  const auto paired_reg_encoder =
      singles ? common_arm64_encode_reg_to_double : common_arm64_encode_reg_to_quad;

  const bool upper_a = upper && !(js.op->fprIsDuplicated & COMMON_BIT(a));
  const bool upper_b = upper && !(js.op->fprIsDuplicated & COMMON_BIT(b));
  ARM64Reg VA = reg_encoder(fpr.R(a, upper_a ? upper_type : lower_type));
  ARM64Reg VB = reg_encoder(fpr.R(b, upper_b ? upper_type : lower_type));

  gpr.BindCRToRegister(crf, false);
  const ARM64Reg XA = gpr.CR(crf);

  Arm64GPRCache::ScopedARM64Reg fpscr_reg = ARM64_REG_INVALID_REG;
  if (fprf)
  {
    fpscr_reg = gpr.GetScopedReg();
    common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, fpscr_reg, PPC_REG, PPCSTATE_OFF(fpscr));
    common_arm64_and_imm(&m_code.emit, fpscr_reg, fpscr_reg,
                         common_arm64_logical_imm(~FPCC_MASK, ARM64_GPR_B32));
  }

  {
    Arm64FPRCache::ScopedARM64Reg V0Q;
    Arm64FPRCache::ScopedARM64Reg V1Q;
    if (upper_a)
    {
      V0Q = fpr.GetScopedReg();
      common_arm64_fp_dup_elem(&m_code.emit, singles ? 32 : 64, paired_reg_encoder(V0Q),
                               paired_reg_encoder(VA), 1);
      VA = reg_encoder(V0Q);
    }
    if (upper_b)
    {
      if (a == b)
      {
        VB = VA;
      }
      else
      {
        V1Q = fpr.GetScopedReg();
        common_arm64_fp_dup_elem(&m_code.emit, singles ? 32 : 64, paired_reg_encoder(V1Q),
                                 paired_reg_encoder(VB), 1);
        VB = reg_encoder(V1Q);
      }
    }

    common_arm64_fp_fcmp(&m_code.emit, VA, VB);
  }

  arm64_fixup_branch_t pNaN, pLesser, pGreater;
  arm64_fixup_branch_t continue1, continue2, continue3;

  if (a != b)
  {
    // if B > A goto Greater's jump target
    pGreater = common_arm64_b_cc(&m_code.emit, CC_GT);
    // if B < A, goto Lesser's jump target
    pLesser = common_arm64_b_cc(&m_code.emit, CC_MI);
  }

  pNaN = common_arm64_b_cc(&m_code.emit, CC_VS);

  // A == B
  common_arm64_movi2r(&m_code.emit, XA, 0);
  if (fprf)
    common_arm64_orr_imm(&m_code.emit, fpscr_reg, fpscr_reg,
                         common_arm64_logical_imm(PowerPC::CR_EQ << FPRF_SHIFT, ARM64_GPR_B32));

  continue1 = common_arm64_b(&m_code.emit);

  common_arm64_set_jump_target(&m_code.emit, pNaN);
  common_arm64_movi2r(&m_code.emit, XA, ~(1ULL << PowerPC::CR_EMU_LT_BIT));
  if (fprf)
    common_arm64_orr_imm(&m_code.emit, fpscr_reg, fpscr_reg,
                         common_arm64_logical_imm(PowerPC::CR_SO << FPRF_SHIFT, ARM64_GPR_B32));

  if (a != b)
  {
    continue2 = common_arm64_b(&m_code.emit);

    common_arm64_set_jump_target(&m_code.emit, pGreater);
    common_arm64_movi2r(&m_code.emit, XA, 1);
    if (fprf)
      common_arm64_orr_imm(&m_code.emit, fpscr_reg, fpscr_reg,
                           common_arm64_logical_imm(PowerPC::CR_GT << FPRF_SHIFT, ARM64_GPR_B32));

    continue3 = common_arm64_b(&m_code.emit);

    common_arm64_set_jump_target(&m_code.emit, pLesser);
    common_arm64_movi2r(&m_code.emit, XA, ~(1ULL << PowerPC::CR_EMU_SO_BIT));
    if (fprf)
      common_arm64_orr_imm(&m_code.emit, fpscr_reg, fpscr_reg,
                           common_arm64_logical_imm(PowerPC::CR_LT << FPRF_SHIFT, ARM64_GPR_B32));

    common_arm64_set_jump_target(&m_code.emit, continue2);
    common_arm64_set_jump_target(&m_code.emit, continue3);
  }
  common_arm64_set_jump_target(&m_code.emit, continue1);

  ASSERT_MSG(DYNA_REC, singles == (fpr.IsSingle(a, true) && fpr.IsSingle(b, true)),
             "Register allocation turned singles into doubles in the middle of fcmpX");

  if (fprf)
  {
    common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, fpscr_reg, PPC_REG, PPCSTATE_OFF(fpscr));
  }
}

void JitArm64::fcmpX(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITFloatingPointOff);
  FALLBACK_IF(jo.fp_exceptions);

  FloatCompare(inst);
}

void JitArm64::fctiwx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITFloatingPointOff);
  FALLBACK_IF(inst.Rc);
  FALLBACK_IF(jo.fp_exceptions);

  const u32 b = inst.FB;
  const u32 d = inst.FD;

  const bool single = fpr.IsSingle(b, true);
  const bool is_fctiwzx = inst.SUBOP10 == 15;

  const ARM64Reg VB = fpr.R(b, single ? RegType::LowerPairSingle : RegType::LowerPair);
  const ARM64Reg VD = fpr.RW(d, RegType::LowerPair);

  // TODO: The upper 32 bits of the result are set to 0xfff80000, except for -0.0 where should be
  // set to 0xfff80001 (TODO).

  if (single)
  {
    const auto V0 = fpr.GetScopedReg();

    common_arm64_fp_fcmp_zero(&m_code.emit, common_arm64_encode_reg_to_single(VB));

    if (is_fctiwzx)
    {
      common_arm64_fp_fcvts(&m_code.emit, common_arm64_encode_reg_to_single(VD),
                            common_arm64_encode_reg_to_single(VB), ARM64_ROUND_Z);
    }
    else
    {
      common_arm64_fp_frinti(&m_code.emit, common_arm64_encode_reg_to_single(VD),
                             common_arm64_encode_reg_to_single(VB));
      common_arm64_fp_fcvts(&m_code.emit, common_arm64_encode_reg_to_single(VD),
                            common_arm64_encode_reg_to_single(VD), ARM64_ROUND_Z);
    }

    // For NaN, select 0x80000000
    common_arm64_fp_movi(&m_code.emit, 32, common_arm64_encode_reg_to_single(V0), 0x80, 24);
    common_arm64_fp_fcsel(&m_code.emit, common_arm64_encode_reg_to_single(VD),
                          common_arm64_encode_reg_to_single(V0),
                          common_arm64_encode_reg_to_single(VD), CC_VS);

    // Generate 0xFFF8'0000'0000'0000ULL
    common_arm64_fp_movi(&m_code.emit, 64, common_arm64_encode_reg_to_double(V0),
                         0xFFFF'0000'0000'0000ULL, 0);
    common_arm64_fp_bic_imm(&m_code.emit, 16, common_arm64_encode_reg_to_double(V0), 0x7, 0);

    common_arm64_fp_orr(&m_code.emit, common_arm64_encode_reg_to_double(VD),
                        common_arm64_encode_reg_to_double(VD),
                        common_arm64_encode_reg_to_double(V0));
  }
  else
  {
    const auto WA = gpr.GetScopedReg();
    const auto WB = gpr.GetScopedReg();

    common_arm64_fp_fcmp_zero(&m_code.emit, common_arm64_encode_reg_to_double(VB));

    if (is_fctiwzx)
    {
      common_arm64_fp_fcvts(&m_code.emit, WA, common_arm64_encode_reg_to_double(VB), ARM64_ROUND_Z);
    }
    else
    {
      common_arm64_fp_frinti(&m_code.emit, common_arm64_encode_reg_to_double(VD),
                             common_arm64_encode_reg_to_double(VB));
      common_arm64_fp_fcvts(&m_code.emit, WA, common_arm64_encode_reg_to_double(VD), ARM64_ROUND_Z);
    }

    // For NaN, select 0x80000000
    common_arm64_movi2r(&m_code.emit, WB, 0x80000000);
    common_arm64_csel(&m_code.emit, WA, WB, WA, CC_VS);

    common_arm64_orr_imm(&m_code.emit, common_arm64_encode_reg_to_64(WA),
                         common_arm64_encode_reg_to_64(WA),
                         common_arm64_logical_imm(0xFFF8'0000'0000'0000ULL, ARM64_GPR_B64));
    common_arm64_fp_fmov(&m_code.emit, common_arm64_encode_reg_to_double(VD),
                         common_arm64_encode_reg_to_64(WA), false);
  }

  ASSERT_MSG(DYNA_REC, b == d || single == fpr.IsSingle(b, true),
             "Register allocation turned singles into doubles in the middle of fctiwzx");
}

void JitArm64::fresx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITFloatingPointOff);
  FALLBACK_IF(inst.Rc);
  FALLBACK_IF(jo.fp_exceptions || jo.div_by_zero_exceptions);

  const u32 b = inst.FB;
  const u32 d = inst.FD;
  fpr.Lock(ARM64_REG_Q0);

  const ARM64Reg VB = fpr.R(b, RegType::LowerPair);
  const ARM64Reg VD = fpr.RW(d, RegType::Duplicated);

  gpr.Lock(ARM64_REG_W0, ARM64_REG_W1, ARM64_REG_W2, ARM64_REG_W3, ARM64_REG_W4, ARM64_REG_W30);

  common_arm64_fp_fmov(&m_code.emit, ARM64_REG_X1, common_arm64_encode_reg_to_double(VB), false);
  common_arm64_fp_frecpe(&m_code.emit, ARM64_REG_D0, common_arm64_encode_reg_to_double(VB));

  common_arm64_bl_to(&m_code.emit, GetAsmRoutines()->fres);

  common_arm64_fp_fmov(&m_code.emit, common_arm64_encode_reg_to_double(VD), ARM64_REG_X0, false);

  SetFPRFIfNeeded(false, ARM64_REG_X0);

  gpr.Unlock(ARM64_REG_W0, ARM64_REG_W1, ARM64_REG_W2, ARM64_REG_W3, ARM64_REG_W4, ARM64_REG_W30);
  fpr.Unlock(ARM64_REG_Q0);
}

void JitArm64::frsqrtex(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITFloatingPointOff);
  FALLBACK_IF(inst.Rc);
  FALLBACK_IF(jo.fp_exceptions || jo.div_by_zero_exceptions);

  const u32 b = inst.FB;
  const u32 d = inst.FD;

  fpr.Lock(ARM64_REG_Q0);

  const ARM64Reg VB = fpr.R(b, RegType::LowerPair);
  const ARM64Reg VD = fpr.RW(d, RegType::LowerPair);

  gpr.Lock(ARM64_REG_W0, ARM64_REG_W1, ARM64_REG_W2, ARM64_REG_W3, ARM64_REG_W30);

  common_arm64_fp_fmov(&m_code.emit, ARM64_REG_X1, common_arm64_encode_reg_to_double(VB), false);
  common_arm64_fp_frsqrte(&m_code.emit, ARM64_REG_D0, common_arm64_encode_reg_to_double(VB));

  common_arm64_bl_to(&m_code.emit, GetAsmRoutines()->frsqrte);

  common_arm64_fp_fmov(&m_code.emit, common_arm64_encode_reg_to_double(VD), ARM64_REG_X0, false);

  SetFPRFIfNeeded(false, ARM64_REG_X0);

  gpr.Unlock(ARM64_REG_W0, ARM64_REG_W1, ARM64_REG_W2, ARM64_REG_W3, ARM64_REG_W30);
  fpr.Unlock(ARM64_REG_Q0);
}

// Since the following float conversion functions are used in non-arithmetic PPC float
// instructions, they must convert floats bitexact and never flush denormals to zero or turn SNaNs
// into QNaNs. This means we can't just use FCVT/FCVTL/FCVTN.

void JitArm64::ConvertDoubleToSingleLower(size_t guest_reg, ARM64Reg dest_reg, ARM64Reg src_reg)
{
  if ((js.fpr_is_store_safe & COMMON_BIT(guest_reg)) &&
      (js.op->fprIsSingle & COMMON_BIT(guest_reg)))
  {
    common_arm64_fp_fcvt(&m_code.emit, 32, 64, common_arm64_encode_reg_to_double(dest_reg),
                         common_arm64_encode_reg_to_double(src_reg));
    return;
  }

  FlushCarry();

  const u32 gpr_saved = gpr.GetCallerSavedUsed() & (COMMON_BIT(0) | COMMON_BIT(1) | COMMON_BIT(2) |
                                                    COMMON_BIT(3) | COMMON_BIT(30));
  common_arm64_abi_push_registers(&m_code.emit, gpr_saved);

  common_arm64_fp_fmov(&m_code.emit, ARM64_REG_X0, common_arm64_encode_reg_to_double(src_reg),
                       false);
  common_arm64_bl_to(&m_code.emit, cdts);
  common_arm64_fp_fmov(&m_code.emit, common_arm64_encode_reg_to_single(dest_reg), ARM64_REG_W1,
                       false);

  common_arm64_abi_pop_registers(&m_code.emit, gpr_saved, 0);
}

void JitArm64::ConvertDoubleToSinglePair(size_t guest_reg, ARM64Reg dest_reg, ARM64Reg src_reg)
{
  if ((js.fpr_is_store_safe & COMMON_BIT(guest_reg)) &&
      (js.op->fprIsSingle & COMMON_BIT(guest_reg)))
  {
    common_arm64_fp_fcvtn(&m_code.emit, 32, common_arm64_encode_reg_to_double(dest_reg),
                          common_arm64_encode_reg_to_double(src_reg));
    return;
  }

  FlushCarry();

  const u32 gpr_saved = gpr.GetCallerSavedUsed() & (COMMON_BIT(0) | COMMON_BIT(1) | COMMON_BIT(2) |
                                                    COMMON_BIT(3) | COMMON_BIT(30));
  common_arm64_abi_push_registers(&m_code.emit, gpr_saved);

  common_arm64_fp_fmov(&m_code.emit, ARM64_REG_X0, common_arm64_encode_reg_to_double(src_reg),
                       false);
  common_arm64_bl_to(&m_code.emit, cdts);
  common_arm64_fp_umov(&m_code.emit, 64, ARM64_REG_X0, src_reg, 1);
  common_arm64_fp_fmov(&m_code.emit, common_arm64_encode_reg_to_single(dest_reg), ARM64_REG_W1,
                       false);
  common_arm64_bl_to(&m_code.emit, cdts);
  common_arm64_fp_ins(&m_code.emit, 32, dest_reg, 1, ARM64_REG_W1);

  common_arm64_abi_pop_registers(&m_code.emit, gpr_saved, 0);
}

void JitArm64::ConvertSingleToDoubleLower(size_t guest_reg, ARM64Reg dest_reg, ARM64Reg src_reg,
                                          ARM64Reg scratch_reg)
{
  ASSERT(scratch_reg != src_reg);

  if (js.fpr_is_store_safe & COMMON_BIT(guest_reg))
  {
    common_arm64_fp_fcvt(&m_code.emit, 64, 32, common_arm64_encode_reg_to_double(dest_reg),
                         common_arm64_encode_reg_to_double(src_reg));
    return;
  }

  const bool switch_to_farcode = !IsInFarCode();

  FlushCarry();

  // Do we know that the input isn't NaN, and that the input isn't denormal or FPCR.FZ is not set?
  // (This check unfortunately also catches zeroes)

  arm64_fixup_branch_t fast;
  if (scratch_reg != ARM64_REG_INVALID_REG)
  {
    common_arm64_fp_fabs(&m_code.emit, common_arm64_encode_reg_to_single(scratch_reg),
                         common_arm64_encode_reg_to_single(src_reg));
    common_arm64_fp_fcmp_zero(&m_code.emit, common_arm64_encode_reg_to_single(scratch_reg));
    fast = common_arm64_b_cc(&m_code.emit, CCFlags::CC_GT);

    if (switch_to_farcode)
    {
      arm64_fixup_branch_t slow = common_arm64_b(&m_code.emit);

      SwitchToFarCode();
      common_arm64_set_jump_target(&m_code.emit, slow);
    }
  }

  // If no (or if we don't have a scratch register), call the bit-exact routine

  const u32 gpr_saved = gpr.GetCallerSavedUsed() & (COMMON_BIT(0) | COMMON_BIT(1) | COMMON_BIT(2) |
                                                    COMMON_BIT(3) | COMMON_BIT(4) | COMMON_BIT(30));
  common_arm64_abi_push_registers(&m_code.emit, gpr_saved);

  common_arm64_fp_fmov(&m_code.emit, ARM64_REG_W0, common_arm64_encode_reg_to_single(src_reg),
                       false);
  common_arm64_bl_to(&m_code.emit, cstd);
  common_arm64_fp_fmov(&m_code.emit, common_arm64_encode_reg_to_double(dest_reg), ARM64_REG_X1,
                       false);

  common_arm64_abi_pop_registers(&m_code.emit, gpr_saved, 0);

  // If yes, do a fast conversion with FCVT

  if (scratch_reg != ARM64_REG_INVALID_REG)
  {
    arm64_fixup_branch_t continue1 = common_arm64_b(&m_code.emit);

    if (switch_to_farcode)
      SwitchToNearCode();

    common_arm64_set_jump_target(&m_code.emit, fast);

    common_arm64_fp_fcvt(&m_code.emit, 64, 32, common_arm64_encode_reg_to_double(dest_reg),
                         common_arm64_encode_reg_to_double(src_reg));

    common_arm64_set_jump_target(&m_code.emit, continue1);
  }
}

void JitArm64::ConvertSingleToDoublePair(size_t guest_reg, ARM64Reg dest_reg, ARM64Reg src_reg,
                                         ARM64Reg scratch_reg)
{
  ASSERT(scratch_reg != src_reg);

  if (js.fpr_is_store_safe & COMMON_BIT(guest_reg))
  {
    common_arm64_fp_fcvtl(&m_code.emit, 64, common_arm64_encode_reg_to_double(dest_reg),
                          common_arm64_encode_reg_to_double(src_reg));
    return;
  }

  const bool switch_to_farcode = !IsInFarCode();

  FlushCarry();

  // Do we know that neither input is NaN, and that neither input is denormal or FPCR.FZ is not set?
  // (This check unfortunately also catches zeroes)

  arm64_fixup_branch_t fast;
  if (scratch_reg != ARM64_REG_INVALID_REG)
  {
    // Set each 32-bit element of scratch_reg to 0x0000'0000 or 0xFFFF'FFFF depending on whether
    // the absolute value of the corresponding element in src_reg compares greater than 0
    common_arm64_fp_movi(&m_code.emit, 64, common_arm64_encode_reg_to_double(scratch_reg), 0, 0);
    common_arm64_fp_facgt(&m_code.emit, 32, common_arm64_encode_reg_to_double(scratch_reg),
                          common_arm64_encode_reg_to_double(src_reg),
                          common_arm64_encode_reg_to_double(scratch_reg));

    // 0x0000'0000'0000'0000 (zero)     -> 0x0000'0000'0000'0000 (zero)
    // 0x0000'0000'FFFF'FFFF (denormal) -> 0xFF00'0000'FFFF'FFFF (normal)
    // 0xFFFF'FFFF'0000'0000 (NaN)      -> 0x00FF'FFFF'0000'0000 (normal)
    // 0xFFFF'FFFF'FFFF'FFFF (NaN)      -> 0xFFFF'FFFF'FFFF'FFFF (NaN)
    common_arm64_fp_ins_elem(&m_code.emit, 8, common_arm64_encode_reg_to_double(scratch_reg), 7,
                             common_arm64_encode_reg_to_double(scratch_reg), 0);

    // Is scratch_reg a NaN (0xFFFF'FFFF'FFFF'FFFF)?
    common_arm64_fp_fcmp_zero(&m_code.emit, common_arm64_encode_reg_to_double(scratch_reg));
    fast = common_arm64_b_cc(&m_code.emit, CCFlags::CC_VS);

    if (switch_to_farcode)
    {
      arm64_fixup_branch_t slow = common_arm64_b(&m_code.emit);

      SwitchToFarCode();
      common_arm64_set_jump_target(&m_code.emit, slow);
    }
  }

  // If no (or if we don't have a scratch register), call the bit-exact routine

  const u32 gpr_saved = gpr.GetCallerSavedUsed() & (COMMON_BIT(0) | COMMON_BIT(1) | COMMON_BIT(2) |
                                                    COMMON_BIT(3) | COMMON_BIT(4) | COMMON_BIT(30));
  common_arm64_abi_push_registers(&m_code.emit, gpr_saved);

  common_arm64_fp_fmov(&m_code.emit, ARM64_REG_W0, common_arm64_encode_reg_to_single(src_reg),
                       false);
  common_arm64_bl_to(&m_code.emit, cstd);
  common_arm64_fp_umov(&m_code.emit, 32, ARM64_REG_W0, src_reg, 1);
  common_arm64_fp_fmov(&m_code.emit, common_arm64_encode_reg_to_double(dest_reg), ARM64_REG_X1,
                       false);
  common_arm64_bl_to(&m_code.emit, cstd);
  common_arm64_fp_ins(&m_code.emit, 64, dest_reg, 1, ARM64_REG_X1);

  common_arm64_abi_pop_registers(&m_code.emit, gpr_saved, 0);

  // If yes, do a fast conversion with FCVTL

  if (scratch_reg != ARM64_REG_INVALID_REG)
  {
    arm64_fixup_branch_t continue1 = common_arm64_b(&m_code.emit);

    if (switch_to_farcode)
      SwitchToNearCode();

    common_arm64_set_jump_target(&m_code.emit, fast);
    common_arm64_fp_fcvtl(&m_code.emit, 64, common_arm64_encode_reg_to_double(dest_reg),
                          common_arm64_encode_reg_to_double(src_reg));

    common_arm64_set_jump_target(&m_code.emit, continue1);
  }
}

bool JitArm64::IsFPRStoreSafe(size_t guest_reg) const
{
  return (js.fpr_is_store_safe & COMMON_BIT(guest_reg));
}
