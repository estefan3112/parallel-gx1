// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/Jit64/Jit.h"

#include <cmath>
#include <limits>

#include "Common/Assert.h"
#include "Common/CPUDetect.h"
#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Common/x64Emitter.h"
#include "Core/Config/SessionSettings.h"
#include "Core/PowerPC/Jit64/RegCache/JitRegCache.h"
#include "Core/PowerPC/Jit64Common/Jit64PowerPCState.h"
#include "Core/PowerPC/PPCAnalyst.h"


alignas(16) static const u64 psSignBits[2] = {0x8000000000000000ULL, 0x0000000000000000ULL};
alignas(16) static const u64 psSignBits2[2] = {0x8000000000000000ULL, 0x8000000000000000ULL};
alignas(16) static const u64 psAbsMask[2] = {0x7FFFFFFFFFFFFFFFULL, 0xFFFFFFFFFFFFFFFFULL};
alignas(16) static const u64 psAbsMask2[2] = {0x7FFFFFFFFFFFFFFFULL, 0x7FFFFFFFFFFFFFFFULL};
alignas(16) static const u64 psGeneratedQNaN[2] = {0x7FF8000000000000ULL, 0x7FF8000000000000ULL};
alignas(16) static const double half_qnan_and_s32_max[2] = {0x7FFFFFFF, -0x80000};

// We can avoid calculating FPRF if it's not needed; every float operation resets it, so
// if it's going to be clobbered in a future instruction before being read, we can just
// not calculate it.
void Jit64::SetFPRFIfNeeded(const x64_oparg_t& input, bool single)
{
  // As far as we know, the games that use this flag only need FPRF for fmul and fmadd, but
  // FPRF is fast enough in JIT that we might as well just enable it for every float instruction
  // if the FPRF flag is set.
  if (!m_fprf || !js.op->wantsFPRF)
    return;

  X64Reg xmm = XMM0;
  if (common_x64_oparg_is_simple_reg(input))
    xmm = common_x64_oparg_get_simple_reg(input);
  else
    common_x64_movsd_rm(&m_code.emit, xmm, input);

  jit64_set_fprf(this, xmm, single);
}

void Jit64::FinalizeSingleResult(X64Reg output, const x64_oparg_t& input, bool packed,
                                 bool duplicate)
{
  // Most games don't need these. Zelda requires it though - some platforms get stuck without them.
  if (jo.accurateSinglePrecision)
  {
    if (packed)
    {
      common_x64_cvtpd2ps(&m_code.emit, output, input);
      SetFPRFIfNeeded(common_x64_r(output), true);
      common_x64_cvtps2pd(&m_code.emit, output, common_x64_r(output));
    }
    else
    {
      common_x64_cvtsd2ss(&m_code.emit, output, input);
      SetFPRFIfNeeded(common_x64_r(output), true);
      common_x64_cvtss2sd(&m_code.emit, output, common_x64_r(output));
      if (duplicate)
        common_x64_movddup(&m_code.emit, output, common_x64_r(output));
    }
  }
  else
  {
    if (!common_x64_oparg_is_simple_reg_eq(input, output))
    {
      if (duplicate)
        common_x64_movddup(&m_code.emit, output, input);
      else
        common_x64_movapd_rm(&m_code.emit, output, input);
    }

    SetFPRFIfNeeded(input, false);
  }
}

void Jit64::FinalizeDoubleResult(X64Reg output, const x64_oparg_t& input)
{
  if (!common_x64_oparg_is_simple_reg_eq(input, output))
    common_x64_movsd_rm(&m_code.emit, output, input);

  SetFPRFIfNeeded(input, false);
}

// Whether two of the inputs are the same, a missing one only the same as another missing one
static bool SameInput(const x64_oparg_t* a, const x64_oparg_t* b)
{
  return a && b ? common_x64_oparg_equals(*a, *b) : a == b;
}

x64_fixup_branch_t Jit64::HandleNaNs(UGeckoInstruction inst, X64Reg xmm, X64Reg clobber,
                                     const x64_oparg_t* Ra, const x64_oparg_t* Rb,
                                     const x64_oparg_t* Rc)
{
  //                      | PowerPC  | x86
  // ---------------------+----------+---------
  // input NaN precedence | 1*3 + 2  | 1*2 + 3
  // generated QNaN       | positive | negative
  //
  // Dragon Ball: Revenge of King Piccolo requires generated NaNs
  // to be positive, so we'll have to handle them manually.

  if (inst.OPCD != 4)
  {
    // not paired-single

    common_x64_ucomisd(&m_code.emit, xmm, common_x64_r(xmm));
    x64_fixup_branch_t handle_nan = common_x64_j_cc(&m_code.emit, CC_P, X64_JUMP_NEAR);
    jit64_switch_to_far_code(this);
    common_x64_set_jump_target(&m_code.emit, handle_nan);

    // If any inputs are NaNs, pick the first NaN of them
    x64_fixup_branch_t fixups[3];
    u32 num_fixups = 0;
    const auto check_input = [&](const x64_oparg_t& Rx) {
      common_x64_movddup(&m_code.emit, xmm, Rx);
      common_x64_ucomisd(&m_code.emit, xmm, common_x64_r(xmm));
      fixups[num_fixups++] = common_x64_j_cc(&m_code.emit, CC_P, X64_JUMP_SHORT);
    };
    if (Ra)
      check_input(*Ra);
    if (Rb && !SameInput(Ra, Rb))
      check_input(*Rb);
    if (Rc && !SameInput(Ra, Rc) && !SameInput(Rb, Rc))
      check_input(*Rc);

    // Otherwise, pick the PPC default NaN (will be finished below)
    common_x64_xorpd(&m_code.emit, xmm, common_x64_r(xmm));

    // Turn SNaNs into QNaNs (or finish writing the PPC default NaN)
    for (u32 i = 0; i < num_fixups; i++)
      common_x64_set_jump_target(&m_code.emit, fixups[i]);
    common_x64_orpd(&m_code.emit, xmm, JIT64_MCONST(this, psGeneratedQNaN));

    x64_fixup_branch_t done = common_x64_j(&m_code.emit, X64_JUMP_NEAR);
    jit64_switch_to_near_code(this);
    return done;
  }
  else
  {
    // paired-single

    ASSERT(xmm != clobber);

    if (cpu_info.bSSE4_1)
    {
      jit64_avx_op_imm(this, common_x64_vcmppd, common_x64_cmppd, clobber, common_x64_r(xmm),
                       common_x64_r(xmm), CMP_UNORD, XMM0);
      common_x64_ptest(&m_code.emit, clobber, common_x64_r(clobber));
      x64_fixup_branch_t handle_nan = common_x64_j_cc(&m_code.emit, CC_NZ, X64_JUMP_NEAR);
      jit64_switch_to_far_code(this);
      common_x64_set_jump_target(&m_code.emit, handle_nan);

      // Replace NaNs with PPC default NaN
      ASSERT_MSG(DYNA_REC, clobber == XMM0, "BLENDVPD implicitly uses XMM0");
      common_x64_blendvpd(&m_code.emit, xmm, JIT64_MCONST(this, psGeneratedQNaN));

      // If any inputs are NaNs, use those instead
      const auto check_input = [&](const x64_oparg_t& Rx) {
        jit64_avx_op_imm(this, common_x64_vcmppd, common_x64_cmppd, clobber, Rx, Rx, CMP_UNORD,
                         XMM0);
        common_x64_blendvpd(&m_code.emit, xmm, Rx);
      };
      if (Rc)
        check_input(*Rc);
      if (Rb && !SameInput(Rb, Rc))
        check_input(*Rb);
      if (Ra && !SameInput(Ra, Rb) && !SameInput(Ra, Rc))
        check_input(*Ra);
    }
    else
    {
      // SSE2 fallback

      RCX64Reg tmp = fpr.Scratch();
      RegCache::Realize(tmp);
      common_x64_movapd_rm(&m_code.emit, clobber, common_x64_r(xmm));
      common_x64_cmppd(&m_code.emit, clobber, common_x64_r(clobber), CMP_UNORD);
      common_x64_movmskpd(&m_code.emit, RSCRATCH, common_x64_r(clobber));
      common_x64_test(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH));
      x64_fixup_branch_t handle_nan = common_x64_j_cc(&m_code.emit, CC_NZ, X64_JUMP_NEAR);
      jit64_switch_to_far_code(this);
      common_x64_set_jump_target(&m_code.emit, handle_nan);

      // Replace NaNs with PPC default NaN
      common_x64_movapd_rm(&m_code.emit, tmp, common_x64_r(clobber));
      common_x64_andnpd(&m_code.emit, clobber, common_x64_r(xmm));
      common_x64_andpd(&m_code.emit, tmp, JIT64_MCONST(this, psGeneratedQNaN));
      common_x64_orpd(&m_code.emit, tmp, common_x64_r(clobber));
      common_x64_movapd_rm(&m_code.emit, xmm, tmp);

      // If any inputs are NaNs, use those instead
      const auto check_input = [&](const x64_oparg_t& Rx) {
        common_x64_movapd_rm(&m_code.emit, clobber, Rx);
        common_x64_cmppd(&m_code.emit, clobber, common_x64_r(clobber), CMP_ORD);
        common_x64_movapd_rm(&m_code.emit, tmp, common_x64_r(clobber));
        common_x64_andnpd(&m_code.emit, clobber, Rx);
        common_x64_andpd(&m_code.emit, xmm, tmp);
        common_x64_orpd(&m_code.emit, xmm, common_x64_r(clobber));
      };
      if (Rc)
        check_input(*Rc);
      if (Rb && !SameInput(Rb, Rc))
        check_input(*Rb);
      if (Ra && !SameInput(Ra, Rb) && !SameInput(Ra, Rc))
        check_input(*Ra);
    }

    // Turn SNaNs into QNaNs
    jit64_avx_op_imm(this, common_x64_vcmppd, common_x64_cmppd, clobber, common_x64_r(xmm),
                     common_x64_r(xmm), CMP_UNORD, XMM0);
    common_x64_andpd(&m_code.emit, clobber, JIT64_MCONST(this, psGeneratedQNaN));
    common_x64_orpd(&m_code.emit, xmm, common_x64_r(clobber));

    x64_fixup_branch_t done = common_x64_j(&m_code.emit, X64_JUMP_NEAR);
    jit64_switch_to_near_code(this);
    return done;
  }
}

void Jit64::fp_arith(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITFloatingPointOff);
  FALLBACK_IF(inst.Rc);
  FALLBACK_IF(jo.fp_exceptions || (jo.div_by_zero_exceptions && inst.SUBOP5 == 18));

  int a = inst.FA;
  int b = inst.FB;
  int c = inst.FC;
  int d = inst.FD;
  int arg2 = inst.SUBOP5 == 25 ? c : b;

  bool single = inst.OPCD == 4 || inst.OPCD == 59;
  // If both the inputs are known to have identical top and bottom halves, we can skip the MOVDDUP
  // at the end by using packed arithmetic instead.
  bool packed = inst.OPCD == 4 || (inst.OPCD == 59 && (js.op->fprIsDuplicated & COMMON_BIT(a)) &&
                                   (js.op->fprIsDuplicated & COMMON_BIT(arg2)));
  // Packed divides are slower than scalar divides on basically all x86, so this optimization isn't
  // worth it in that case.
  // Atoms (and a few really old CPUs) are also slower on packed operations than scalar ones.
  if (inst.OPCD == 59 && (inst.SUBOP5 == 18 || cpu_info.bAtom))
    packed = false;

  // the scalar and the packed form of an operation differ in their prefix alone
  const u8 op_prefix = packed ? 0x66 : 0xF2;
  u16 op = 0;
  bool reversible = false;
  bool round_rhs = false;
  bool preserve_inputs = false;
  switch (inst.SUBOP5)
  {
  case 18:
    preserve_inputs = m_accurate_nans;
    op = sseDIV;
    break;
  case 20:
    op = sseSUB;
    break;
  case 21:
    reversible = !m_accurate_nans;
    op = sseADD;
    break;
  case 25:
    reversible = true;
    round_rhs = single && !(js.op->fprIsSingle & COMMON_BIT(c));
    preserve_inputs = m_accurate_nans;
    op = sseMUL;
    break;
  default:
    ASSERT_MSG(DYNA_REC, 0, "fp_arith WTF!!!");
  }

  RCX64Reg Rd = fpr.Bind(d, !single ? RCMode::ReadWrite : RCMode::Write);
  RCOpArg Ra = fpr.Use(a, RCMode::Read);
  RCOpArg Rarg2 = fpr.Use(arg2, RCMode::Read);
  RegCache::Realize(Rd, Ra, Rarg2);

  X64Reg dest = X64Reg(Rd);
  if (preserve_inputs && (a == d || arg2 == d))
    dest = XMM1;
  if (round_rhs)
  {
    if (a == d && !preserve_inputs)
    {
      jit64_force_25_bit_precision(this, XMM0, Rarg2, XMM1);
      common_x64_write_sse_op(&m_code.emit, op_prefix, op, Rd, common_x64_r(XMM0), 0);
    }
    else
    {
      jit64_force_25_bit_precision(this, dest, Rarg2, XMM0);
      common_x64_write_sse_op(&m_code.emit, op_prefix, op, dest, Ra, 0);
    }
  }
  else
  {
    if (Ra.IsSimpleReg(dest))
    {
      common_x64_write_sse_op(&m_code.emit, op_prefix, op, dest, Rarg2, 0);
    }
    else if (reversible && Rarg2.IsSimpleReg(dest))
    {
      common_x64_write_sse_op(&m_code.emit, op_prefix, op, dest, Ra, 0);
    }
    else if (cpu_info.bAVX && Ra.IsSimpleReg())
    {
      common_x64_write_avx_op(&m_code.emit, op_prefix, op, dest, Ra.GetSimpleReg(), Rarg2, 0, 0);
    }
    else if (cpu_info.bAVX && reversible && Rarg2.IsSimpleReg())
    {
      common_x64_write_avx_op(&m_code.emit, op_prefix, op, dest, Rarg2.GetSimpleReg(), Ra, 0, 0);
    }
    else
    {
      if (Rarg2.IsSimpleReg(dest))
        dest = XMM1;

      if (packed)
        common_x64_movapd_rm(&m_code.emit, dest, Ra);
      else
        common_x64_movsd_rm(&m_code.emit, dest, Ra);
      common_x64_write_sse_op(&m_code.emit, op_prefix, op, dest,
                              a == arg2 ? common_x64_r(dest) : Rarg2, 0);
    }
  }

  if (m_accurate_nans)
  {
    const x64_oparg_t a_arg = Ra;
    const x64_oparg_t arg2_arg = Rarg2;
    switch (inst.SUBOP5)
    {
    case 18:
      common_x64_set_jump_target(&m_code.emit,
                                 HandleNaNs(inst, dest, XMM0, &a_arg, &arg2_arg, nullptr));
      break;
    case 25:
      common_x64_set_jump_target(&m_code.emit,
                                 HandleNaNs(inst, dest, XMM0, &a_arg, nullptr, &arg2_arg));
      break;
    }
  }

  if (single)
    FinalizeSingleResult(Rd, common_x64_r(dest), packed, true);
  else
    FinalizeDoubleResult(Rd, common_x64_r(dest));
}

void Jit64::fmaddXX(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITFloatingPointOff);
  FALLBACK_IF(inst.Rc);
  FALLBACK_IF(jo.fp_exceptions);

  // We would like to emulate FMA instructions accurately without rounding error if possible, but
  // unfortunately, emulating FMA in software is just too slow on CPUs that are too old to have FMA
  // instructions, so we have the SESSION_USE_FMA setting to determine whether we should
  // emulate FMA instructions accurately or by a performing a multiply followed by a separate add.
  //
  // Why have a setting instead of just checking cpu_info.bFMA, you might wonder? Because for
  // netplay and TAS, it's important that everyone gets exactly the same results. The setting
  // is not user configurable - Dolphin automatically sets it based on what is supported by the
  // CPUs of everyone in the netplay room (or when not using netplay, simply the system's CPU).
  //
  // There is one circumstance where the software FMA path does get used: when an input recording
  // is created on a CPU that has FMA instructions and then gets played back on a CPU that doesn't.
  // (Or if the user just really wants to override the setting and knows how to do so.)
  const bool use_fma = config_get_bool(&SESSION_USE_FMA);
  const bool software_fma = use_fma && !cpu_info.bFMA;

  const int a = inst.FA;
  const int b = inst.FB;
  const int c = inst.FC;
  const int d = inst.FD;

  const bool subtract = inst.SUBOP5 == 28 || inst.SUBOP5 == 30;  // msub, nmsub
  const bool negate = inst.SUBOP5 == 30 || inst.SUBOP5 == 31;    // nmsub, nmadd
  const bool madds0 = inst.SUBOP5 == 14;
  const bool madds1 = inst.SUBOP5 == 15;
  const bool single = inst.OPCD == 4 || inst.OPCD == 59;
  const bool round_input = single && !(js.op->fprIsSingle & COMMON_BIT(c));

  const bool error_free_transformation = single && m_accurate_fmadds;
  const bool packed =
      inst.OPCD == 4 ||
      (!cpu_info.bAtom && !software_fma && !error_free_transformation && single &&
       (js.op->fprIsDuplicated & COMMON_BIT(a)) && (js.op->fprIsDuplicated & COMMON_BIT(b)) &&
       (js.op->fprIsDuplicated & COMMON_BIT(c)));

  const bool want_rc_rounded =
      (error_free_transformation || (software_fma && packed)) && round_input;
  const bool error_free_transformation_wants_rc_duplicated =
      (error_free_transformation && !want_rc_rounded) && (madds0 || madds1);
  const bool accurate_nans_wants_rc_duplicated = m_accurate_nans && (madds0 || madds1);
  const bool want_rc_duplicated =
      error_free_transformation_wants_rc_duplicated || accurate_nans_wants_rc_duplicated;

  const bool preserve_d_due_to_a_or_b =
      (m_accurate_nans || error_free_transformation) && (a == d || b == d);
  const bool preserve_d_due_to_c =
      c == d && ((m_accurate_nans && (!want_rc_duplicated || software_fma)) ||
                 (error_free_transformation && !want_rc_rounded));
  const bool preserve_d = preserve_d_due_to_a_or_b || preserve_d_due_to_c;

  X64Reg scratch_xmm = XMM0;
  X64Reg result_xmm = XMM1;
  X64Reg Rc_duplicated = XMM2;
  X64Reg Rc_rounded = XMM3;

  u32 scratch_registers = COMMON_BIT(XMM0 + 16) | COMMON_BIT(XMM1 + 16);

  RCX64Reg xmm2_guard;
  RCX64Reg xmm3_guard;
  if (error_free_transformation)
  {
    xmm2_guard = fpr.Scratch(XMM2);
    xmm3_guard = fpr.Scratch(XMM3);
    RegCache::Realize(xmm2_guard, xmm3_guard);
    scratch_registers |= COMMON_BIT(XMM2 + 16);
    scratch_registers |= COMMON_BIT(XMM3 + 16);
  }
  else if (software_fma)
  {
    xmm2_guard = fpr.Scratch(XMM2);
    RegCache::Realize(xmm2_guard);
    scratch_registers |= COMMON_BIT(XMM2 + 16);
  }

  RCOpArg Ra;
  RCOpArg Rb;
  RCOpArg Rc;
  RCX64Reg Rd;
  RCX64Reg result_xmm_guard;
  RCX64Reg Rc_duplicated_guard;
  if (software_fma)
  {
    Ra = packed || error_free_transformation ? fpr.Bind(a, RCMode::Read) : fpr.Use(a, RCMode::Read);
    Rb = packed || error_free_transformation ? fpr.Bind(b, RCMode::Read) : fpr.Use(b, RCMode::Read);
    Rc = packed || (error_free_transformation && !want_rc_rounded && !want_rc_duplicated) ?
             fpr.Bind(c, RCMode::Read) :
             fpr.Use(c, RCMode::Read);
    Rd = fpr.Bind(d, single ? RCMode::Write : RCMode::ReadWrite);
    if (preserve_d && packed)
    {
      result_xmm_guard = fpr.Scratch();
      RegCache::Realize(Ra, Rb, Rc, Rd, result_xmm_guard);
      result_xmm = X64Reg(result_xmm_guard);
      scratch_registers |= COMMON_BIT(result_xmm + 16);
    }
    else
    {
      RegCache::Realize(Ra, Rb, Rc, Rd);
      result_xmm = packed ? X64Reg(Rd) : XMM0;
    }
  }
  else
  {
    // For use_fma == true:
    //   Statistics suggests b is a lot less likely to be unbound in practice, so
    //   if we have to pick one of a or b to bind, let's make it b.
    Ra = error_free_transformation ? fpr.Bind(a, RCMode::Read) : fpr.Use(a, RCMode::Read);
    Rb =
        use_fma || error_free_transformation ? fpr.Bind(b, RCMode::Read) : fpr.Use(b, RCMode::Read);
    Rc = error_free_transformation && !want_rc_rounded && !want_rc_duplicated ?
             fpr.Bind(c, RCMode::Read) :
             fpr.Use(c, RCMode::Read);
    Rd = fpr.Bind(d, single ? RCMode::Write : RCMode::ReadWrite);
    RegCache::Realize(Ra, Rb, Rc, Rd);
  }

  if (error_free_transformation_wants_rc_duplicated ||
      (accurate_nans_wants_rc_duplicated &&
       ((!software_fma && !error_free_transformation) || (error_free_transformation && packed))))
  {
    Rc_duplicated_guard = fpr.Scratch();
    RegCache::Realize(Rc_duplicated_guard);
    Rc_duplicated = Rc_duplicated_guard;
    scratch_registers |= COMMON_BIT(Rc_duplicated + 16);
  }

  const auto registers_to_save = [&](u32 scratch_registers_to_save) {
    const u32 scratch_registers_not_to_save = scratch_registers & ~scratch_registers_to_save;
    return CallerSavedRegistersInUse(scratch_registers_to_save) & ~scratch_registers_not_to_save;
  };

  if (software_fma)
  {
    if (want_rc_rounded)
    {
      if (error_free_transformation && madds0)
      {
        common_x64_movddup(&m_code.emit, Rc_rounded, Rc);
        jit64_force_25_bit_precision(this, Rc_rounded, common_x64_r(Rc_rounded), XMM2);
      }
      else if (error_free_transformation && madds1)
      {
        jit64_avx_op_imm(this, common_x64_vshufpd, common_x64_shufpd, Rc_rounded, Rc, Rc, 3, XMM0);
        jit64_force_25_bit_precision(this, Rc_rounded, common_x64_r(Rc_rounded), XMM2);
      }
      else
      {
        jit64_force_25_bit_precision(this, Rc_rounded, Rc, XMM2);
      }
    }

    for (size_t i = (packed ? 1 : 0); i != std::numeric_limits<size_t>::max(); --i)
    {
      if (madds0 || (i == 0 && !madds1) || (want_rc_rounded && error_free_transformation && madds1))
      {
        if (want_rc_rounded)
          common_x64_movapd_rm(&m_code.emit, XMM1, common_x64_r(Rc_rounded));
        else if (round_input)
          jit64_force_25_bit_precision(this, XMM1, Rc, XMM2);
        else if (Rc.IsSimpleReg())
          common_x64_movapd_rm(&m_code.emit, XMM1, Rc);
        else
          common_x64_movsd_rm(&m_code.emit, XMM1, Rc);
      }
      else
      {
        common_x64_movhlps(&m_code.emit, XMM1, want_rc_rounded ? Rc_rounded : Rc.GetSimpleReg());
        if (round_input && !want_rc_rounded)
          jit64_force_25_bit_precision(this, XMM1, common_x64_r(XMM1), XMM2);
      }

      // Write the result from the previous loop iteration into result_xmm so we don't lose it.
      // It's important that this is done after reading Rc above, in case we have madds1 and
      // !want_rc_rounded and result_xmm == Rd == Rc.
      if (packed && i == 0)
        common_x64_movlhps(&m_code.emit, result_xmm, XMM0);

      if (i == 0)
      {
        if (Ra.IsSimpleReg())
          common_x64_movapd_rm(&m_code.emit, XMM0, Ra);
        else
          common_x64_movsd_rm(&m_code.emit, XMM0, Ra);

        if (Rb.IsSimpleReg())
          common_x64_movapd_rm(&m_code.emit, XMM2, Rb);
        else
          common_x64_movsd_rm(&m_code.emit, XMM2, Rb);
      }
      else
      {
        common_x64_movhlps(&m_code.emit, XMM0, Ra.GetSimpleReg());
        common_x64_movhlps(&m_code.emit, XMM2, Rb.GetSimpleReg());
      }

      if (subtract)
        common_x64_xorps(&m_code.emit, XMM2, JIT64_MCONST(this, psSignBits));

      u32 scratch_registers_to_save = 0;
      if (packed && i == 0)
        scratch_registers_to_save |= COMMON_BIT(result_xmm + 16);
      if (want_rc_rounded && (error_free_transformation || i == 1))
        scratch_registers_to_save |= COMMON_BIT(Rc_rounded + 16);

      const u32 registers_in_use = registers_to_save(scratch_registers_to_save);
      common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, registers_in_use, 0, 0);
      common_x64_abi_call_function(
          &m_code.emit, (const void*)(static_cast<double (*)(double, double, double)>(&std::fma)));
      common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, registers_in_use, 0, 0);
    }

    if (packed)
    {
      // result_xmm's upper lane has the result of the first loop iteration
      common_x64_movsd_mr(&m_code.emit, common_x64_r(result_xmm), XMM0);
    }
    else
    {
      DEBUG_ASSERT(result_xmm == XMM0);
    }

    if (want_rc_duplicated)
    {
      if (madds0)
        common_x64_movddup(&m_code.emit, Rc_duplicated, Rc);
      else if (madds1)
        jit64_avx_op_imm(this, common_x64_vshufpd, common_x64_shufpd, Rc_duplicated, Rc, Rc, 3,
                         XMM0);
      else
        DEBUG_ASSERT(false);
    }
  }
  else
  {
    if (madds0)
    {
      common_x64_movddup(&m_code.emit, result_xmm, Rc);
      if (want_rc_duplicated)
        common_x64_movapd_mr(&m_code.emit, common_x64_r(Rc_duplicated), result_xmm);
      if (round_input)
        jit64_force_25_bit_precision(this, result_xmm, common_x64_r(result_xmm), scratch_xmm);
    }
    else if (madds1)
    {
      jit64_avx_op_imm(this, common_x64_vshufpd, common_x64_shufpd, result_xmm, Rc, Rc, 3, XMM0);
      if (want_rc_duplicated)
        common_x64_movapd_mr(&m_code.emit, common_x64_r(Rc_duplicated), result_xmm);
      if (round_input)
        jit64_force_25_bit_precision(this, result_xmm, common_x64_r(result_xmm), scratch_xmm);
    }
    else
    {
      DEBUG_ASSERT(!want_rc_duplicated);
      if (round_input)
        jit64_force_25_bit_precision(this, result_xmm, Rc, scratch_xmm);
      else
        common_x64_movapd_rm(&m_code.emit, result_xmm, Rc);
    }
    if (want_rc_rounded)
      common_x64_movapd_mr(&m_code.emit, common_x64_r(Rc_rounded), result_xmm);

    if (use_fma)
    {
      if (subtract)
      {
        if (packed)
          common_x64_vfmsub132pd(&m_code.emit, result_xmm, Rb.GetSimpleReg(), Ra);
        else
          common_x64_vfmsub132sd(&m_code.emit, result_xmm, Rb.GetSimpleReg(), Ra);
      }
      else
      {
        if (packed)
          common_x64_vfmadd132pd(&m_code.emit, result_xmm, Rb.GetSimpleReg(), Ra);
        else
          common_x64_vfmadd132sd(&m_code.emit, result_xmm, Rb.GetSimpleReg(), Ra);
      }
    }
    else
    {
      if (packed)
      {
        common_x64_mulpd(&m_code.emit, result_xmm, Ra);
        if (subtract)
          common_x64_subpd(&m_code.emit, result_xmm, Rb);
        else
          common_x64_addpd(&m_code.emit, result_xmm, Rb);
      }
      else
      {
        common_x64_mulsd(&m_code.emit, result_xmm, Ra);
        if (subtract)
          common_x64_subsd(&m_code.emit, result_xmm, Rb);
        else
          common_x64_addsd(&m_code.emit, result_xmm, Rb);
      }
    }
  }

  if (m_accurate_nans && result_xmm == XMM0)
  {
    // HandleNaNs needs to clobber XMM0
    result_xmm = error_free_transformation ? XMM1 : Rd;
    common_x64_movapd_rm(&m_code.emit, result_xmm, common_x64_r(XMM0));
    DEBUG_ASSERT(!preserve_d);
  }

  x64_fixup_branch_t handled_nans;
  bool have_handled_nans = false;
  if (!packed && m_accurate_nans)
  {
    // The clobber register is unused when not packed.
    const x64_oparg_t a_arg = Ra;
    const x64_oparg_t b_arg = Rb;
    const x64_oparg_t c_arg = want_rc_duplicated ? common_x64_r(Rc_duplicated) : Rc;
    handled_nans = HandleNaNs(inst, result_xmm, XMM0, &a_arg, &b_arg, &c_arg);
    have_handled_nans = true;
  }

  // Read the comment in the interpreter function NI_madd_msub to find out what's going on here.
  if (error_free_transformation)
  {
    if (result_xmm != XMM1)
    {
      common_x64_movapd_rm(&m_code.emit, XMM1, common_x64_r(result_xmm));
      result_xmm = XMM1;
    }

    X64Reg Rc_rounded_duplicated = Rc.GetSimpleReg();
    u32 scratch_registers_to_save = COMMON_BIT(XMM1 + 16) | COMMON_BIT(XMM2 + 16);
    if (want_rc_rounded)
    {
      Rc_rounded_duplicated = Rc_rounded;
      scratch_registers_to_save |= COMMON_BIT(Rc_rounded);
    }
    else if (want_rc_duplicated)
    {
      Rc_rounded_duplicated = Rc_duplicated;
      scratch_registers_to_save |= COMMON_BIT(want_rc_duplicated);
    }

    // We've calculated s := a + b, with a = Ra * Rc_rounded_duplicated, b = subtract ? -Rb : Rb

    if (packed)
    {
      // a' := s - b
      if (subtract)
        jit64_avx_op(this, 0x66, sseADD, XMM0, common_x64_r(XMM1), Rb, true, false, XMM0);
      else
        jit64_avx_op(this, 0x66, sseSUB, XMM0, common_x64_r(XMM1), Rb, true, false, XMM0);

      // b' := s - a'
      jit64_avx_op(this, 0x66, sseSUB, XMM2, common_x64_r(XMM1), common_x64_r(XMM0), true, false,
                   XMM0);

      // da := a - a'
      if (software_fma)
      {
        scratch_registers_to_save |= COMMON_BIT(XMM0 + 16);
        const u32 registers_in_use_1 = registers_to_save(scratch_registers_to_save);
        common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, registers_in_use_1, 0, 0);

        jit64_avx_op(this, 0x00, sseXOR, XMM2, common_x64_r(XMM0), JIT64_MCONST(this, psSignBits),
                     true, false, XMM0);
        common_x64_movapd_rm(&m_code.emit, XMM0, common_x64_r(Rc_rounded_duplicated));
        common_x64_movapd_rm(&m_code.emit, XMM1, Ra);

        common_x64_abi_call_function(
            &m_code.emit,
            (const void*)(static_cast<double (*)(double, double, double)>(&std::fma)));

        // We will read from the upper lane of Rc_rounded_duplicated later,
        // so we need to make sure that that lane isn't overwritten.
        if (Rc_rounded_duplicated == XMM3)
          common_x64_movsd_rm(&m_code.emit, XMM3, common_x64_r(XMM0));
        else
          common_x64_movapd_rm(&m_code.emit, XMM3, common_x64_r(XMM0));

        common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, registers_in_use_1, 0, 0);

        scratch_registers_to_save &= ~COMMON_BIT(XMM0 + 16);
        scratch_registers_to_save |= COMMON_BIT(XMM3 + 16);
        const u32 registers_in_use_2 = registers_to_save(scratch_registers_to_save);
        common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, registers_in_use_2, 0, 0);

        common_x64_movhlps(&m_code.emit, XMM2, XMM0);
        common_x64_xorps(&m_code.emit, XMM2, JIT64_MCONST(this, psSignBits));
        common_x64_movhlps(&m_code.emit, XMM0, Rc_rounded_duplicated);
        common_x64_movhlps(&m_code.emit, XMM1, Ra.GetSimpleReg());

        common_x64_abi_call_function(
            &m_code.emit,
            (const void*)(static_cast<double (*)(double, double, double)>(&std::fma)));

        common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, registers_in_use_2, 0, 0);

        common_x64_unpcklpd(&m_code.emit, XMM0, common_x64_r(XMM3));
      }
      else if (use_fma)
      {
        common_x64_vfmsub231pd(&m_code.emit, XMM0, Rc_rounded_duplicated, Ra);
      }
      else
      {
        jit64_avx_op(this, 0x66, sseMUL, XMM3, common_x64_r(Rc_rounded_duplicated), Ra, true, false,
                     XMM0);
        jit64_avx_op(this, 0x66, sseSUB, XMM0, common_x64_r(XMM3), common_x64_r(XMM0), true, false,
                     XMM3);
      }

      // db := b - b'
      // (Transformed into -db := b' - b)
      if (subtract)
        jit64_avx_op(this, 0x66, sseADD, XMM2, common_x64_r(XMM2), Rb, true, false, XMM0);
      else
        jit64_avx_op(this, 0x66, sseSUB, XMM2, common_x64_r(XMM2), Rb, true, false, XMM0);

      common_x64_call(&m_code.emit, routines->ps_madd_eft);
    }
    else
    {
      // a' := s - b
      if (subtract)
        jit64_avx_op(this, 0xF2, sseADD, XMM0, common_x64_r(XMM1), Rb, false, false, XMM0);
      else
        jit64_avx_op(this, 0xF2, sseSUB, XMM0, common_x64_r(XMM1), Rb, false, false, XMM0);

      // b' := s - a'
      jit64_avx_op(this, 0xF2, sseSUB, XMM2, common_x64_r(XMM1), common_x64_r(XMM0), false, false,
                   XMM0);

      // da := a - a'
      if (software_fma)
      {
        const u32 registers_in_use = registers_to_save(scratch_registers_to_save);
        common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, registers_in_use, 0, 0);

        jit64_avx_op(this, 0x00, sseXOR, XMM2, common_x64_r(XMM0), JIT64_MCONST(this, psSignBits),
                     true, false, XMM0);
        common_x64_movapd_rm(&m_code.emit, XMM0, common_x64_r(Rc_rounded_duplicated));
        common_x64_movapd_rm(&m_code.emit, XMM1, Ra);

        common_x64_abi_call_function(
            &m_code.emit,
            (const void*)(static_cast<double (*)(double, double, double)>(&std::fma)));

        common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, registers_in_use, 0, 0);
      }
      else if (use_fma)
      {
        common_x64_vfmsub231sd(&m_code.emit, XMM0, Rc_rounded_duplicated, Ra);
      }
      else
      {
        jit64_avx_op(this, 0xF2, sseMUL, XMM3, common_x64_r(Rc_rounded_duplicated), Ra, false,
                     false, XMM0);
        jit64_avx_op(this, 0xF2, sseSUB, XMM0, common_x64_r(XMM3), common_x64_r(XMM0), false, false,
                     XMM3);
      }

      // db := b - b'
      // (Transformed into -db := b' - b)
      if (subtract)
        common_x64_addsd(&m_code.emit, XMM2, Rb);
      else
        common_x64_subsd(&m_code.emit, XMM2, Rb);

      common_x64_call(&m_code.emit, routines->fmadds_eft);
    }
  }

  // Using x64's nmadd/nmsub would require us to swap the sign of the addend
  // (i.e. PPC nmadd maps to x64 nmsub), which can cause problems with signed zeroes.
  // Also, PowerPC's nmadd/nmsub round before the final negation unlike x64's nmadd/nmsub.
  // So, negate using a separate instruction instead of using x64's nmadd/nmsub.
  if (negate)
    common_x64_xorpd(&m_code.emit, result_xmm,
                     JIT64_MCONST(this, packed ? psSignBits2 : psSignBits));

  if (packed && m_accurate_nans)
  {
    // If packed, the clobber register must be XMM0.
    const x64_oparg_t a_arg = Ra;
    const x64_oparg_t b_arg = Rb;
    const x64_oparg_t c_arg = want_rc_duplicated ? common_x64_r(Rc_duplicated) : Rc;
    handled_nans = HandleNaNs(inst, result_xmm, XMM0, &a_arg, &b_arg, &c_arg);
    have_handled_nans = true;
  }

  // If the handled_nans branch was taken in the non-packed case, that means the result is NaN,
  // so we can skip the XORPD and the error-free transformation. If the handled_nans branch was
  // taken in the packed case, we don't know if both of the results were NaN or only one, so we
  // can't skip anything.
  if (have_handled_nans)
    common_x64_set_jump_target(&m_code.emit, handled_nans);

  if (single)
    FinalizeSingleResult(Rd, common_x64_r(result_xmm), packed, true);
  else
    FinalizeDoubleResult(Rd, common_x64_r(result_xmm));
}

void Jit64::fsign(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITFloatingPointOff);
  FALLBACK_IF(inst.Rc);

  int d = inst.FD;
  int b = inst.FB;
  bool packed = inst.OPCD == 4;

  RCOpArg src = fpr.Use(b, RCMode::Read);
  RCX64Reg Rd = fpr.Bind(d, RCMode::Write);
  RegCache::Realize(src, Rd);

  switch (inst.SUBOP10)
  {
  case 40:  // neg
    jit64_avx_op(this, 0x66, sseXOR, Rd, src, JIT64_MCONST(this, packed ? psSignBits2 : psSignBits),
                 packed, false, XMM0);
    break;
  case 136:  // nabs
    jit64_avx_op(this, 0x66, sseOR, Rd, src, JIT64_MCONST(this, packed ? psSignBits2 : psSignBits),
                 packed, false, XMM0);
    break;
  case 264:  // abs
    jit64_avx_op(this, 0x66, sseAND, Rd, src, JIT64_MCONST(this, packed ? psAbsMask2 : psAbsMask),
                 packed, false, XMM0);
    break;
  default:
    PanicAlert("fsign bleh");
    break;
  }
}

void Jit64::fselx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITFloatingPointOff);
  FALLBACK_IF(inst.Rc);

  int d = inst.FD;
  int a = inst.FA;
  int b = inst.FB;
  int c = inst.FC;

  bool packed = inst.OPCD == 4;  // ps_sel

  RCOpArg Ra = fpr.Use(a, RCMode::Read);
  RCOpArg Rb = fpr.Use(b, RCMode::Read);
  RCOpArg Rc = fpr.Use(c, RCMode::Read);
  RCX64Reg Rd = fpr.Bind(d, packed ? RCMode::Write : RCMode::ReadWrite);
  RegCache::Realize(Ra, Rb, Rc, Rd);

  common_x64_xorpd(&m_code.emit, XMM0, common_x64_r(XMM0));
  // This condition is very tricky; there's only one right way to handle both the case of
  // negative/positive zero and NaN properly.
  // (a >= -0.0 ? c : b) transforms into (0 > a ? b : c), hence the NLE.
  if (packed)
    common_x64_cmppd(&m_code.emit, XMM0, Ra, CMP_NLE);
  else
    common_x64_cmpsd(&m_code.emit, XMM0, Ra, CMP_NLE);

  if (cpu_info.bAVX)
  {
    // Prefer BLENDVPD over VBLENDVPD if the latter doesn't save any
    // instructions.
    //
    // VBLENDVPD allows separate source and destination registers, which can
    // eliminate a MOVAPD/MOVSD. However, on Intel since Skylake, VBLENDVPD
    // takes additional uops to execute compared to BLENDVPD (according to
    // https://uops.info). On AMD and older Intel microarchitectures there is no
    // difference.
    if (d == c)
    {
      common_x64_blendvpd(&m_code.emit, Rd, Rb);
      return;
    }

    X64Reg src1 = XMM1;
    if (Rc.IsSimpleReg())
    {
      src1 = Rc.GetSimpleReg();
    }
    else
    {
      common_x64_movapd_rm(&m_code.emit, XMM1, Rc);
    }

    if (packed)
    {
      common_x64_vblendvpd(&m_code.emit, Rd, src1, Rb, XMM0);
      return;
    }

    common_x64_vblendvpd(&m_code.emit, XMM1, src1, Rb, XMM0);
  }
  else if (cpu_info.bSSE4_1)
  {
    if (d == c)
    {
      common_x64_blendvpd(&m_code.emit, Rd, Rb);
      return;
    }

    common_x64_movapd_rm(&m_code.emit, XMM1, Rc);
    common_x64_blendvpd(&m_code.emit, XMM1, Rb);
  }
  else
  {
    common_x64_movapd_rm(&m_code.emit, XMM1, common_x64_r(XMM0));
    common_x64_andpd(&m_code.emit, XMM0, Rb);
    common_x64_andnpd(&m_code.emit, XMM1, Rc);
    common_x64_orpd(&m_code.emit, XMM1, common_x64_r(XMM0));
  }

  if (packed)
    common_x64_movapd_rm(&m_code.emit, Rd, common_x64_r(XMM1));
  else
    common_x64_movsd_rm(&m_code.emit, Rd, common_x64_r(XMM1));
}

void Jit64::fmrx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITFloatingPointOff);
  FALLBACK_IF(inst.Rc);

  int d = inst.FD;
  int b = inst.FB;

  if (d == b)
    return;

  RCOpArg Rd = fpr.Use(d, RCMode::Write);
  RegCache::Realize(Rd);
  if (Rd.IsSimpleReg())
  {
    RCOpArg Rb = fpr.Use(b, RCMode::Read);
    RegCache::Realize(Rb);
    // We have to use MOVLPD if b isn't loaded because "MOVSD reg, mem" sets the upper bits (64+)
    // to zero and we don't want that.
    if (!Rb.IsSimpleReg())
      common_x64_movlpd_rm(&m_code.emit, Rd.GetSimpleReg(), Rb);
    else
      common_x64_movsd_mr(&m_code.emit, Rd, Rb.GetSimpleReg());
  }
  else
  {
    RCOpArg Rb = fpr.Bind(b, RCMode::Read);
    RegCache::Realize(Rb);
    common_x64_movsd_mr(&m_code.emit, Rd, Rb.GetSimpleReg());
  }
}

void Jit64::FloatCompare(UGeckoInstruction inst, bool upper)
{
  bool fprf = m_fprf && js.op->wantsFPRF;
  // bool ordered = !!(inst.SUBOP10 & 32);
  int a = inst.FA;
  int b = inst.FB;
  u32 crf = inst.CRFD;
  int output[4] = {PPC_CR_SO, PPC_CR_EQ, PPC_CR_GT, PPC_CR_LT};

  // Merge neighboring fcmp and cror (the primary use of cror).
  UGeckoInstruction next = js.op[1].inst;
  if ((analyzer.options & PPC_ANALYST_CROR_MERGE) &&
      jit_base_can_merge_next_instructions(this, 1) && next.OPCD == 19 && next.SUBOP10 == 449 &&
      static_cast<u32>(next.CRBA >> 2) == crf && static_cast<u32>(next.CRBB >> 2) == crf &&
      static_cast<u32>(next.CRBD >> 2) == crf)
  {
    js.skipInstructions = 1;
    js.downcountAmount++;
    int dst = 3 - (next.CRBD & 3);
    output[3 - (next.CRBD & 3)] &= ~(1 << dst);
    output[3 - (next.CRBA & 3)] |= 1 << dst;
    output[3 - (next.CRBB & 3)] |= 1 << dst;
  }

  RCOpArg Ra = upper ? fpr.Bind(a, RCMode::Read) : fpr.Use(a, RCMode::Read);
  RCX64Reg Rb = fpr.Bind(b, RCMode::Read);
  RegCache::Realize(Ra, Rb);

  if (fprf)
    common_x64_and(&m_code.emit, 32, PPCSTATE(fpscr), common_x64_imm32(~FPCC_MASK));

  if (upper)
  {
    common_x64_movhlps(&m_code.emit, XMM0, Ra.GetSimpleReg());
    common_x64_movhlps(&m_code.emit, XMM1, Rb);
    common_x64_ucomisd(&m_code.emit, XMM1, common_x64_r(XMM0));
  }
  else
  {
    common_x64_ucomisd(&m_code.emit, Rb, Ra);
  }

  x64_fixup_branch_t pNaN, pLesser, pGreater;
  x64_fixup_branch_t continue1, continue2, continue3;

  if (a != b)
  {
    // if B > A, goto Lesser's jump target
    pLesser = common_x64_j_cc(&m_code.emit, CC_A, X64_JUMP_SHORT);
  }

  // if (B != B) or (A != A), goto NaN's jump target
  pNaN = common_x64_j_cc(&m_code.emit, CC_P, X64_JUMP_SHORT);

  if (a != b)
  {
    // if B < A, goto Greater's jump target
    // JB can't precede the NaN check because it doesn't test ZF
    pGreater = common_x64_j_cc(&m_code.emit, CC_B, X64_JUMP_SHORT);
  }

  common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH),
                 common_x64_imm64(ppc_cr_table[output[PPC_CR_EQ_BIT]]));
  if (fprf)
    common_x64_or(&m_code.emit, 32, PPCSTATE(fpscr), common_x64_imm32(PPC_CR_EQ << FPRF_SHIFT));

  continue1 = common_x64_j(&m_code.emit, X64_JUMP_SHORT);

  common_x64_set_jump_target(&m_code.emit, pNaN);
  common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH),
                 common_x64_imm64(ppc_cr_table[output[PPC_CR_SO_BIT]]));
  if (fprf)
    common_x64_or(&m_code.emit, 32, PPCSTATE(fpscr), common_x64_imm32(PPC_CR_SO << FPRF_SHIFT));

  if (a != b)
  {
    continue2 = common_x64_j(&m_code.emit, X64_JUMP_SHORT);

    common_x64_set_jump_target(&m_code.emit, pGreater);
    common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH),
                   common_x64_imm64(ppc_cr_table[output[PPC_CR_GT_BIT]]));
    if (fprf)
      common_x64_or(&m_code.emit, 32, PPCSTATE(fpscr), common_x64_imm32(PPC_CR_GT << FPRF_SHIFT));
    continue3 = common_x64_j(&m_code.emit, X64_JUMP_SHORT);

    common_x64_set_jump_target(&m_code.emit, pLesser);
    common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH),
                   common_x64_imm64(ppc_cr_table[output[PPC_CR_LT_BIT]]));
    if (fprf)
      common_x64_or(&m_code.emit, 32, PPCSTATE(fpscr), common_x64_imm32(PPC_CR_LT << FPRF_SHIFT));
  }

  common_x64_set_jump_target(&m_code.emit, continue1);
  if (a != b)
  {
    common_x64_set_jump_target(&m_code.emit, continue2);
    common_x64_set_jump_target(&m_code.emit, continue3);
  }

  common_x64_mov(&m_code.emit, 64, PPCSTATE_CR(crf), common_x64_r(RSCRATCH));
}

void Jit64::fcmpX(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITFloatingPointOff);
  FALLBACK_IF(jo.fp_exceptions);

  FloatCompare(inst);
}

void Jit64::fctiwx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITFloatingPointOff);
  FALLBACK_IF(inst.Rc);
  FALLBACK_IF(jo.fp_exceptions);

  int d = inst.RD;
  int b = inst.RB;

  RCOpArg Rb = fpr.Use(b, RCMode::Read);
  RCX64Reg Rd = fpr.Bind(d, RCMode::Write);
  RegCache::Realize(Rb, Rd);

  // Intel uses 0x80000000 as a generic error code while PowerPC uses clamping:
  //
  // input       | output fctiw | output CVTPD2DQ
  // ------------+--------------+----------------
  // > +2^31 - 1 | 0x7fffffff   | 0x80000000
  // < -2^31     | 0x80000000   | 0x80000000
  // any NaN     | 0x80000000   | 0x80000000
  //
  // The upper 32 bits of the result are set to 0xfff80000,
  // except for -0.0 where they are set to 0xfff80001 (TODO).

  common_x64_movapd_rm(&m_code.emit, XMM0, JIT64_MCONST(this, half_qnan_and_s32_max));
  common_x64_minsd(&m_code.emit, XMM0, Rb);
  switch (inst.SUBOP10)
  {
  // fctiwx
  case 14:
    common_x64_cvtpd2dq(&m_code.emit, XMM0, common_x64_r(XMM0));
    break;

  // fctiwzx
  case 15:
    common_x64_cvttpd2dq(&m_code.emit, XMM0, common_x64_r(XMM0));
    break;
  }
  // d[64+] must not be modified
  common_x64_movsd_mr(&m_code.emit, Rd, XMM0);
}

void Jit64::frspx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITFloatingPointOff);
  FALLBACK_IF(inst.Rc);
  FALLBACK_IF(jo.fp_exceptions);
  int b = inst.FB;
  int d = inst.FD;
  bool packed = (js.op->fprIsDuplicated & COMMON_BIT(b)) && !cpu_info.bAtom;

  RCOpArg Rb = fpr.Bind(b, RCMode::Read);
  RCX64Reg Rd = fpr.Bind(d, RCMode::Write);
  RegCache::Realize(Rb, Rd);

  FinalizeSingleResult(Rd, Rb, packed, true);
}

void Jit64::frsqrtex(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITFloatingPointOff);
  FALLBACK_IF(inst.Rc);
  FALLBACK_IF(jo.fp_exceptions || jo.div_by_zero_exceptions);
  int b = inst.FB;
  int d = inst.FD;

  RCX64Reg scratch_guard = gpr.Scratch(RSCRATCH_EXTRA);
  RCOpArg Rb = fpr.Use(b, RCMode::Read);
  RCX64Reg Rd = fpr.Bind(d, RCMode::Write);
  RegCache::Realize(scratch_guard, Rb, Rd);

  common_x64_movapd_rm(&m_code.emit, XMM0, Rb);
  common_x64_call(&m_code.emit, routines->frsqrte);
  FinalizeDoubleResult(Rd, common_x64_r(XMM0));
}

void Jit64::fresx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITFloatingPointOff);
  FALLBACK_IF(inst.Rc);
  FALLBACK_IF(jo.fp_exceptions || jo.div_by_zero_exceptions);
  int b = inst.FB;
  int d = inst.FD;

  RCX64Reg scratch_guard = gpr.Scratch(RSCRATCH_EXTRA);
  RCOpArg Rb = fpr.Use(b, RCMode::Read);
  RCX64Reg Rd = fpr.Bind(d, RCMode::Write);
  RegCache::Realize(scratch_guard, Rb, Rd);

  common_x64_movapd_rm(&m_code.emit, XMM0, Rb);
  common_x64_call(&m_code.emit, routines->fres);
  common_x64_movddup(&m_code.emit, Rd, common_x64_r(XMM0));
  SetFPRFIfNeeded(common_x64_r(XMM0), true);
}
