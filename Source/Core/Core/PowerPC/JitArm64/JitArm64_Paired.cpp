// Copyright 2015 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/JitArm64/Jit.h"

#include <utility>

#include "Common/Arm64Emitter.h"
#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Common/StringUtil.h"

#include "Core/Config/SessionSettings.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/PowerPC/JitArm64/JitArm64_RegCache.h"
#include "Core/PowerPC/PPCTables.h"
#include "Core/PowerPC/PowerPC.h"


void JitArm64::ps_mergeXX(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITPairedOff);
  FALLBACK_IF(inst.Rc);

  const u32 a = inst.FA;
  const u32 b = inst.FB;
  const u32 d = inst.FD;

  const bool singles = fpr.IsSingle(a) && fpr.IsSingle(b);
  const RegType type = singles ? RegType::Single : RegType::Register;
  const u8 size = singles ? 32 : 64;
  const auto reg_encoder =
      singles ? common_arm64_encode_reg_to_double : common_arm64_encode_reg_to_quad;

  const ARM64Reg VA = reg_encoder(fpr.R(a, type));
  const ARM64Reg VB = reg_encoder(fpr.R(b, type));
  const ARM64Reg VD = reg_encoder(fpr.RW(d, type));

  switch (inst.SUBOP10)
  {
  case 528:  // 00
    common_arm64_fp_trn1(&m_code.emit, size, VD, VA, VB);
    break;
  case 560:  // 01
    if (d != b)
    {
      if (d != a)
        common_arm64_fp_mov(&m_code.emit, VD, VA);
      if (a != b)
        common_arm64_fp_ins_elem(&m_code.emit, size, VD, 1, VB, 1);
    }
    else if (d != a)
    {
      common_arm64_fp_ins_elem(&m_code.emit, size, VD, 0, VA, 0);
    }
    break;
  case 592:  // 10
    common_arm64_fp_ext(&m_code.emit, VD, VA, VB, size >> 3);
    break;
  case 624:  // 11
    common_arm64_fp_trn2(&m_code.emit, size, VD, VA, VB);
    break;
  default:
    ASSERT_MSG(DYNA_REC, 0, "ps_merge - invalid op");
    break;
  }

  ASSERT_MSG(DYNA_REC, singles == (fpr.IsSingle(a) && fpr.IsSingle(b)),
             "Register allocation turned singles into doubles in the middle of ps_mergeXX");
}

void JitArm64::ps_arith(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITPairedOff);
  FALLBACK_IF(inst.Rc);
  FALLBACK_IF(jo.fp_exceptions);

  const u32 a = inst.FA;
  const u32 b = inst.FB;
  const u32 c = inst.FC;
  const u32 d = inst.FD;
  const u32 op5 = inst.SUBOP5;

  const bool muls = (op5 & ~0x1) == 12;
  const bool madds = (op5 & ~0x1) == 14;
  const bool use_c = op5 == 25 || (op5 & ~0x13) == 12;  // mul, muls, and all kinds of maddXX
  const bool use_b = op5 != 25 && !muls;                // mul and muls don't use B
  const bool duplicated_c = muls || madds;
  const bool fma = use_b && use_c;
  const bool negate_result = (op5 & ~0x1) == 30;
  const bool negate_b = op5 == 28 || op5 == 30;

  const bool nonfused_requested = fma && !config_get_bool(&Config::SESSION_USE_FMA);
  const bool error_free_transformation_requested = fma && m_accurate_fmadds;
  const bool round_c = use_c && !(js.op->fprIsSingle & COMMON_BIT(c));

  const auto inputs_are_singles_func = [&] {
    return fpr.IsSingle(a) && (!use_b || fpr.IsSingle(b)) && (!use_c || fpr.IsSingle(c));
  };

  const bool single =
      inputs_are_singles_func() && (error_free_transformation_requested || !nonfused_requested);
  const RegType type = single ? RegType::Single : RegType::Register;
  const u8 size = single ? 32 : 64;
  const auto reg_encoder =
      single ? common_arm64_encode_reg_to_double : common_arm64_encode_reg_to_quad;

  const bool nonfused = nonfused_requested && !single;
  const bool error_free_transformation = error_free_transformation_requested && !single;

  if (error_free_transformation)
  {
    gpr.Lock(ARM64_REG_W0, ARM64_REG_W30);
    fpr.Lock(ARM64_REG_Q0, ARM64_REG_Q1, ARM64_REG_Q2, ARM64_REG_Q3, ARM64_REG_Q4);
  }

  const ARM64Reg VA = reg_encoder(fpr.R(a, type));
  const ARM64Reg VB = use_b ? reg_encoder(fpr.R(b, type)) : ARM64_REG_INVALID_REG;
  const ARM64Reg VC = use_c ? reg_encoder(fpr.R(c, type)) : ARM64_REG_INVALID_REG;
  const ARM64Reg VD = reg_encoder(fpr.RW(d, type));

  {
    Arm64FPRCache::ScopedARM64Reg V0Q = ARM64_REG_INVALID_REG;
    Arm64FPRCache::ScopedARM64Reg V1Q = ARM64_REG_INVALID_REG;
    Arm64FPRCache::ScopedARM64Reg V2Q = ARM64_REG_INVALID_REG;

    ARM64Reg rounded_c_reg = VC;
    if (round_c)
    {
      if (error_free_transformation)
      {
        // This register happens to be free, so we can skip allocating one
        rounded_c_reg = ARM64_REG_Q3;
      }
      else
      {
        V0Q = fpr.GetScopedReg();
        rounded_c_reg = reg_encoder(V0Q);
      }
    }

    ARM64Reg result_reg = VD;
    ARM64Reg nonfused_reg = VD;
    if (error_free_transformation)
    {
      result_reg = reg_encoder(ARM64_REG_Q0);
      nonfused_reg = reg_encoder(ARM64_REG_Q0);
    }
    else
    {
      const bool need_fused_fma_reg =
          fma && !nonfused && (negate_b || VD != VB) && (VD == VA || VD == rounded_c_reg);
      const bool preserve_d =
          m_accurate_nans && (VD == VA || (use_b && VD == VB) || (use_c && VD == VC));
      if (need_fused_fma_reg || preserve_d)
      {
        if (V0Q == ARM64_REG_INVALID_REG)
          V0Q = fpr.GetScopedReg();
        result_reg = reg_encoder(V0Q);
        nonfused_reg = reg_encoder(V0Q);

        if (need_fused_fma_reg && round_c)
        {
          V1Q = fpr.GetScopedReg();
          rounded_c_reg = reg_encoder(V1Q);
        }
      }
      else if (fma && nonfused && VD == VB)
      {
        if (V0Q == ARM64_REG_INVALID_REG)
          V0Q = fpr.GetScopedReg();
        nonfused_reg = reg_encoder(V0Q);
      }
    }

    if (m_accurate_nans)
    {
      if (error_free_transformation)
      {
        // These registers happen to be free, so we can skip allocating new ones
        V1Q = ARM64_REG_Q1;
        V2Q = ARM64_REG_Q2;
      }
      else
      {
        if (V1Q == ARM64_REG_INVALID_REG)
          V1Q = fpr.GetScopedReg();

        if (duplicated_c || VD == result_reg)
          V2Q = fpr.GetScopedReg();
      }
    }

    if (round_c)
    {
      ASSERT_MSG(DYNA_REC, !single, "Tried to apply 25-bit precision to single");
      Force25BitPrecision(rounded_c_reg, VC);
    }

    // INVALID_REG until b is negated into a register
    ARM64Reg negated_b_reg = ARM64_REG_INVALID_REG;
    switch (op5)
    {
    case 12:  // ps_muls0: d = a * c.ps0
      common_arm64_fp_fmul_v_elem(&m_code.emit, size, result_reg, VA, rounded_c_reg, 0);
      break;
    case 13:  // ps_muls1: d = a * c.ps1
      common_arm64_fp_fmul_v_elem(&m_code.emit, size, result_reg, VA, rounded_c_reg, 1);
      break;
    case 14:  // ps_madds0: d = a * c.ps0 + b
      if (nonfused)
      {
        common_arm64_fp_fmul_v_elem(&m_code.emit, size, nonfused_reg, VA, rounded_c_reg, 0);
        common_arm64_fp_fadd_v(&m_code.emit, size, result_reg, nonfused_reg, VB);
      }
      else
      {
        if (result_reg != VB)
          common_arm64_fp_mov(&m_code.emit, result_reg, VB);
        common_arm64_fp_fmla_elem(&m_code.emit, size, result_reg, VA, rounded_c_reg, 0);
      }
      break;
    case 15:  // ps_madds1: d = a * c.ps1 + b
      if (nonfused)
      {
        common_arm64_fp_fmul_v_elem(&m_code.emit, size, nonfused_reg, VA, rounded_c_reg, 1);
        common_arm64_fp_fadd_v(&m_code.emit, size, result_reg, nonfused_reg, VB);
      }
      else
      {
        if (result_reg != VB)
          common_arm64_fp_mov(&m_code.emit, result_reg, VB);
        common_arm64_fp_fmla_elem(&m_code.emit, size, result_reg, VA, rounded_c_reg, 1);
      }
      break;
    case 18:  // ps_div
      common_arm64_fp_fdiv_v(&m_code.emit, size, result_reg, VA, VB);
      break;
    case 20:  // ps_sub
      common_arm64_fp_fsub_v(&m_code.emit, size, result_reg, VA, VB);
      break;
    case 21:  // ps_add
      common_arm64_fp_fadd_v(&m_code.emit, size, result_reg, VA, VB);
      break;
    case 25:  // ps_mul
      common_arm64_fp_fmul_v(&m_code.emit, size, result_reg, VA, rounded_c_reg);
      break;
    case 28:  // ps_msub:  d = a * c - b
    case 30:  // ps_nmsub: d = -(a * c - b)
      if (nonfused)
      {
        common_arm64_fp_fmul_v(&m_code.emit, size, nonfused_reg, VA, rounded_c_reg);
        common_arm64_fp_fsub_v(&m_code.emit, size, result_reg, nonfused_reg, VB);
      }
      else
      {
        common_arm64_fp_fneg_v(&m_code.emit, size, result_reg, VB);
        if (error_free_transformation)
        {
          common_arm64_fp_mov(&m_code.emit, ARM64_REG_Q4, result_reg);
          negated_b_reg = ARM64_REG_Q4;
        }
        common_arm64_fp_fmla(&m_code.emit, size, result_reg, VA, rounded_c_reg);
      }
      break;
    case 29:  // ps_madd:  d = a * c + b
    case 31:  // ps_nmadd: d = -(a * c + b)
      if (nonfused)
      {
        common_arm64_fp_fmul_v(&m_code.emit, size, nonfused_reg, VA, rounded_c_reg);
        common_arm64_fp_fadd_v(&m_code.emit, size, result_reg, nonfused_reg, VB);
      }
      else
      {
        if (result_reg != VB)
          common_arm64_fp_mov(&m_code.emit, result_reg, VB);
        common_arm64_fp_fmla(&m_code.emit, size, result_reg, VA, rounded_c_reg);
      }
      break;
    default:
      ASSERT_MSG(DYNA_REC, 0, "ps_arith - invalid op");
      break;
    }

    // Read the comment in the interpreter function NI_madd_msub to find out what's going on here
    if (error_free_transformation)
    {
      // We've calculated s := a + b (with a = VA * rounded_c_reg, b = negate_b ? -VB : VB)

      // a' := s - b
      // (Transformed into -a' := b - s)
      if (negate_b)
      {
        if (negated_b_reg == ARM64_REG_INVALID_REG)
        {
          common_arm64_fp_fneg_v(&m_code.emit, size, ARM64_REG_Q4, VB);
          negated_b_reg = ARM64_REG_Q4;
        }
        common_arm64_fp_fsub_v(&m_code.emit, size, ARM64_REG_Q1, negated_b_reg, result_reg);
      }
      else
      {
        common_arm64_fp_fsub_v(&m_code.emit, size, ARM64_REG_Q1, VB, result_reg);
      }

      // b' := s - a'
      // (Transformed into b' := s + -a')
      common_arm64_fp_fadd_v(&m_code.emit, size, ARM64_REG_Q2, result_reg, ARM64_REG_Q1);

      // da := a - a'
      // (Transformed into da := a + -a')
      if (nonfused)
      {
        switch (op5)
        {
        case 14:  // ps_madds0: d = a * c.ps0 + b
          common_arm64_fp_fmul_v_elem(&m_code.emit, size, ARM64_REG_Q3, VA, rounded_c_reg, 0);
          break;
        case 15:  // ps_madds1: d = a * c.ps1 + b
          common_arm64_fp_fmul_v_elem(&m_code.emit, size, ARM64_REG_Q3, VA, rounded_c_reg, 1);
          break;
        default:
          common_arm64_fp_fmul_v(&m_code.emit, size, ARM64_REG_Q3, VA, rounded_c_reg);
          break;
        }
        common_arm64_fp_fadd_v(&m_code.emit, size, ARM64_REG_Q1, ARM64_REG_Q3, ARM64_REG_Q1);
      }
      else
      {
        switch (op5)
        {
        case 14:  // ps_madds0: d = a * c.ps0 + b
          common_arm64_fp_fmla_elem(&m_code.emit, size, ARM64_REG_Q1, VA, rounded_c_reg, 0);
          break;
        case 15:  // ps_madds1: d = a * c.ps1 + b
          common_arm64_fp_fmla_elem(&m_code.emit, size, ARM64_REG_Q1, VA, rounded_c_reg, 1);
          break;
        default:
          common_arm64_fp_fmla(&m_code.emit, size, ARM64_REG_Q1, VA, rounded_c_reg);
          break;
        }
      }

      // db := b - b'
      // (Transformed into -db := b' - b)
      if (negate_b)
        common_arm64_fp_fadd_v(&m_code.emit, size, ARM64_REG_Q2, ARM64_REG_Q2, VB);
      else
        common_arm64_fp_fsub_v(&m_code.emit, size, ARM64_REG_Q2, ARM64_REG_Q2, VB);

      common_arm64_bl_to(&m_code.emit, GetAsmRoutines()->ps_madd_eft);
    }

    arm64_fixup_branch_t nan_fixup;
    if (m_accurate_nans)
    {
      const ARM64Reg nan_temp_reg =
          single ? common_arm64_encode_reg_to_single(V1Q) : common_arm64_encode_reg_to_double(V1Q);
      const ARM64Reg nan_temp_reg_paired = reg_encoder(V1Q);

      // Check if we need to handle NaNs

      common_arm64_fp_fmaxp(&m_code.emit, nan_temp_reg, result_reg);
      common_arm64_fp_fcmp_zero(&m_code.emit, nan_temp_reg);
      arm64_fixup_branch_t no_nan = common_arm64_b_cc(&m_code.emit, CCFlags::CC_VC);
      arm64_fixup_branch_t nan = common_arm64_b(&m_code.emit);
      common_arm64_set_jump_target(&m_code.emit, no_nan);

      SwitchToFarCode();
      common_arm64_set_jump_target(&m_code.emit, nan);

      // Pick the right NaNs

      const auto check_input = [&](ARM64Reg input) {
        common_arm64_fp_fcmeq(&m_code.emit, size, nan_temp_reg_paired, input, input);
        common_arm64_fp_bif(&m_code.emit, result_reg, input, nan_temp_reg_paired);
      };

      ARM64Reg c_reg_for_nan_purposes = VC;
      if (duplicated_c)
      {
        c_reg_for_nan_purposes = reg_encoder(V2Q);
        common_arm64_fp_dup_elem(&m_code.emit, size, c_reg_for_nan_purposes, VC, op5 & 0x1);
      }

      if (use_c)
        check_input(c_reg_for_nan_purposes);

      if (use_b && (!use_c || VB != c_reg_for_nan_purposes))
        check_input(VB);

      if ((!use_b || VA != VB) && (!use_c || VA != c_reg_for_nan_purposes))
        check_input(VA);

      // Make the NaNs quiet

      const ARM64Reg quiet_nan_reg = VD == result_reg ? reg_encoder(V2Q) : VD;

      common_arm64_fp_fadd_v(&m_code.emit, size, quiet_nan_reg, result_reg, result_reg);
      common_arm64_fp_fcmeq(&m_code.emit, size, nan_temp_reg_paired, result_reg, result_reg);
      if (negate_result)
        common_arm64_fp_fneg_v(&m_code.emit, size, result_reg, result_reg);
      if (VD == result_reg)
        common_arm64_fp_bif(&m_code.emit, VD, quiet_nan_reg, nan_temp_reg_paired);
      else  // quiet_nan_reg == VD
        common_arm64_fp_bit(&m_code.emit, VD, result_reg, nan_temp_reg_paired);

      nan_fixup = common_arm64_b(&m_code.emit);

      SwitchToNearCode();
    }

    // PowerPC's nmadd/nmsub perform rounding before the final negation, which is not the case
    // for any of AArch64's FMA instructions, so we negate using a separate instruction.
    if (negate_result)
      common_arm64_fp_fneg_v(&m_code.emit, size, VD, result_reg);
    else if (result_reg != VD)
      common_arm64_fp_mov(&m_code.emit, VD, result_reg);

    if (m_accurate_nans)
      common_arm64_set_jump_target(&m_code.emit, nan_fixup);
  }

  ASSERT_MSG(DYNA_REC, single == inputs_are_singles_func(),
             "Register allocation turned singles into doubles in the middle of ps_arith");

  fpr.FixSinglePrecision(d);

  if (error_free_transformation)
    gpr.Unlock(ARM64_REG_W0, ARM64_REG_W30);

  SetFPRFIfNeeded(true, VD);

  if (error_free_transformation)
    fpr.Unlock(ARM64_REG_Q0, ARM64_REG_Q1, ARM64_REG_Q2, ARM64_REG_Q3, ARM64_REG_Q4);
}

void JitArm64::ps_sel(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITPairedOff);
  FALLBACK_IF(inst.Rc);

  const u32 a = inst.FA;
  const u32 b = inst.FB;
  const u32 c = inst.FC;
  const u32 d = inst.FD;

  const bool singles = fpr.IsSingle(a) && fpr.IsSingle(b) && fpr.IsSingle(c);
  const RegType type = singles ? RegType::Single : RegType::Register;
  const u8 size = singles ? 32 : 64;
  const auto reg_encoder =
      singles ? common_arm64_encode_reg_to_double : common_arm64_encode_reg_to_quad;

  const ARM64Reg VA = reg_encoder(fpr.R(a, type));
  const ARM64Reg VB = reg_encoder(fpr.R(b, type));
  const ARM64Reg VC = reg_encoder(fpr.R(c, type));
  const ARM64Reg VD = reg_encoder(fpr.RW(d, type));

  if (d != b && d != c)
  {
    common_arm64_fp_fcmge_zero(&m_code.emit, size, VD, VA);
    common_arm64_fp_bsl(&m_code.emit, VD, VC, VB);
  }
  else
  {
    const auto V0Q = fpr.GetScopedReg();
    const ARM64Reg V0 = reg_encoder(V0Q);
    common_arm64_fp_fcmge_zero(&m_code.emit, size, V0, VA);
    if (d == b)
      common_arm64_fp_bit(&m_code.emit, VD, VC, V0);
    else if (d == c)
      common_arm64_fp_bif(&m_code.emit, VD, VB, V0);
    else
      std::unreachable();
  }

  ASSERT_MSG(DYNA_REC, singles == (fpr.IsSingle(a) && fpr.IsSingle(b) && fpr.IsSingle(c)),
             "Register allocation turned singles into doubles in the middle of ps_sel");
}

void JitArm64::ps_sumX(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITPairedOff);
  FALLBACK_IF(inst.Rc);
  FALLBACK_IF(jo.fp_exceptions);

  const u32 a = inst.FA;
  const u32 b = inst.FB;
  const u32 c = inst.FC;
  const u32 d = inst.FD;

  const bool upper = inst.SUBOP5 & 0x1;

  const bool singles = fpr.IsSingle(a) && fpr.IsSingle(b) && fpr.IsSingle(c);
  const RegType type = singles ? RegType::Single : RegType::Register;
  const u8 size = singles ? 32 : 64;
  const auto reg_encoder =
      singles ? common_arm64_encode_reg_to_double : common_arm64_encode_reg_to_quad;
  const auto scalar_reg_encoder =
      singles ? common_arm64_encode_reg_to_single : common_arm64_encode_reg_to_double;

  const ARM64Reg VA = fpr.R(a, type);
  const ARM64Reg VB = fpr.R(b, type);
  const ARM64Reg VC = fpr.R(c, type);
  const ARM64Reg VD = fpr.RW(d, type);

  {
    const auto V0 = fpr.GetScopedReg();

    common_arm64_fp_dup_elem(&m_code.emit, size, reg_encoder(V0), reg_encoder(VB), 1);

    if (m_accurate_nans)
    {
      // If the first input is NaN, set the temp register for the second input to 0. This is
      // because:
      //
      // - If the second input is also NaN, setting it to 0 ensures that the first NaN will be
      // picked.
      // - If only the first input is NaN, setting the second input to 0 has no effect on the
      // result.
      //
      // Either way, we can then do an FADD as usual, and the FADD will make the NaN quiet.
      common_arm64_fp_fcmp_zero(&m_code.emit, scalar_reg_encoder(VA));
      arm64_fixup_branch_t a_not_nan = common_arm64_b_cc(&m_code.emit, CCFlags::CC_VC);
      common_arm64_fp_movi(&m_code.emit, 64, scalar_reg_encoder(V0), 0, 0);
      common_arm64_set_jump_target(&m_code.emit, a_not_nan);
    }

    if (upper)
    {
      common_arm64_fp_fadd(&m_code.emit, scalar_reg_encoder(V0), scalar_reg_encoder(V0),
                           scalar_reg_encoder(VA));
      common_arm64_fp_trn1(&m_code.emit, size, reg_encoder(VD), reg_encoder(VC), reg_encoder(V0));
    }
    else if (d != c)
    {
      common_arm64_fp_fadd(&m_code.emit, scalar_reg_encoder(VD), scalar_reg_encoder(V0),
                           scalar_reg_encoder(VA));
      common_arm64_fp_ins_elem(&m_code.emit, size, VD, 1, VC, 1);
    }
    else
    {
      common_arm64_fp_fadd(&m_code.emit, scalar_reg_encoder(V0), scalar_reg_encoder(V0),
                           scalar_reg_encoder(VA));
      common_arm64_fp_ins_elem(&m_code.emit, size, VD, 0, V0, 0);
    }
  }

  ASSERT_MSG(DYNA_REC, singles == (fpr.IsSingle(a) && fpr.IsSingle(b) && fpr.IsSingle(c)),
             "Register allocation turned singles into doubles in the middle of ps_sumX");

  fpr.FixSinglePrecision(d);

  SetFPRFIfNeeded(true, VD);
}

void JitArm64::ps_res(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITPairedOff);
  FALLBACK_IF(inst.Rc);
  FALLBACK_IF(jo.fp_exceptions || jo.div_by_zero_exceptions);

  const u32 b = inst.FB;
  const u32 d = inst.FD;

  gpr.Lock(ARM64_REG_W0, ARM64_REG_W1, ARM64_REG_W2, ARM64_REG_W3, ARM64_REG_W4, ARM64_REG_W30);
  fpr.Lock(ARM64_REG_Q0);

  const ARM64Reg VB = fpr.R(b, RegType::Register);
  const ARM64Reg VD = fpr.RW(d, RegType::Register);

  common_arm64_fp_fmov(&m_code.emit, ARM64_REG_X1, common_arm64_encode_reg_to_double(VB), false);
  common_arm64_fp_frecpe_v(&m_code.emit, 64, ARM64_REG_Q0, common_arm64_encode_reg_to_quad(VB));
  common_arm64_bl_to(&m_code.emit, GetAsmRoutines()->fres);
  common_arm64_fp_umov(&m_code.emit, 64, ARM64_REG_X1, common_arm64_encode_reg_to_quad(VB), 1);
  common_arm64_fp_dup_elem(&m_code.emit, 64, ARM64_REG_Q0, ARM64_REG_Q0, 1);
  common_arm64_fp_fmov(&m_code.emit, common_arm64_encode_reg_to_double(VD), ARM64_REG_X0, false);
  common_arm64_bl_to(&m_code.emit, GetAsmRoutines()->fres);
  common_arm64_fp_ins(&m_code.emit, 64, common_arm64_encode_reg_to_quad(VD), 1, ARM64_REG_X0);

  gpr.Unlock(ARM64_REG_W0, ARM64_REG_W1, ARM64_REG_W2, ARM64_REG_W3, ARM64_REG_W4, ARM64_REG_W30);
  fpr.Unlock(ARM64_REG_Q0);

  fpr.FixSinglePrecision(d);

  SetFPRFIfNeeded(true, VD);
}

void JitArm64::ps_rsqrte(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITPairedOff);
  FALLBACK_IF(inst.Rc);
  FALLBACK_IF(jo.fp_exceptions || jo.div_by_zero_exceptions);

  const u32 b = inst.FB;
  const u32 d = inst.FD;

  gpr.Lock(ARM64_REG_W0, ARM64_REG_W1, ARM64_REG_W2, ARM64_REG_W3, ARM64_REG_W30);
  fpr.Lock(ARM64_REG_Q0);

  const ARM64Reg VB = fpr.R(b, RegType::Register);
  const ARM64Reg VD = fpr.RW(d, RegType::Register);

  common_arm64_fp_fmov(&m_code.emit, ARM64_REG_X1, common_arm64_encode_reg_to_double(VB), false);
  common_arm64_fp_frsqrte_v(&m_code.emit, 64, ARM64_REG_Q0, common_arm64_encode_reg_to_quad(VB));
  common_arm64_bl_to(&m_code.emit, GetAsmRoutines()->frsqrte);
  common_arm64_fp_umov(&m_code.emit, 64, ARM64_REG_X1, common_arm64_encode_reg_to_quad(VB), 1);
  common_arm64_fp_dup_elem(&m_code.emit, 64, ARM64_REG_Q0, ARM64_REG_Q0, 1);
  common_arm64_fp_fmov(&m_code.emit, common_arm64_encode_reg_to_double(VD), ARM64_REG_X0, false);
  common_arm64_bl_to(&m_code.emit, GetAsmRoutines()->frsqrte);
  common_arm64_fp_ins(&m_code.emit, 64, common_arm64_encode_reg_to_quad(VD), 1, ARM64_REG_X0);

  gpr.Unlock(ARM64_REG_W0, ARM64_REG_W1, ARM64_REG_W2, ARM64_REG_W3, ARM64_REG_W30);
  fpr.Unlock(ARM64_REG_Q0);

  fpr.FixSinglePrecision(d);

  SetFPRFIfNeeded(true, VD);
}

void JitArm64::ps_cmpXX(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITPairedOff);
  FALLBACK_IF(jo.fp_exceptions);

  const bool upper = inst.SUBOP10 & 64;
  FloatCompare(inst, upper);
}
