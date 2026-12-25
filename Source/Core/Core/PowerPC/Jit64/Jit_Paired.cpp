// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/Jit64/Jit.h"

#include "Common/MsgHandler.h"
#include "Common/x64Emitter.h"
#include "Core/PowerPC/Jit64/RegCache/JitRegCache.h"
#include "Core/PowerPC/Jit64Common/Jit64Constants.h"


void Jit64::ps_mr(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITPairedOff);
  FALLBACK_IF(inst.Rc);

  int d = inst.FD;
  int b = inst.FB;
  if (d == b)
    return;

  RCOpArg Rb = fpr.Use(b, RCMode::Read);
  RCX64Reg Rd = fpr.Bind(d, RCMode::Write);
  RegCache::Realize(Rb, Rd);
  common_x64_movapd_rm(&m_code.emit, Rd, Rb);
}

void Jit64::ps_sum(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITPairedOff);
  FALLBACK_IF(inst.Rc);
  FALLBACK_IF(jo.fp_exceptions);

  int d = inst.FD;
  int a = inst.FA;
  int b = inst.FB;
  int c = inst.FC;

  RCOpArg Ra = fpr.Use(a, RCMode::Read);
  RCOpArg Rb = fpr.Use(b, RCMode::Read);
  RCOpArg Rc = fpr.Use(c, RCMode::Read);
  RCX64Reg Rd = fpr.Bind(d, RCMode::Write);
  RegCache::Realize(Ra, Rb, Rc, Rd);

  X64Reg tmp = XMM1;
  common_x64_movddup(&m_code.emit, tmp, Ra);  // {a.ps0, a.ps0}
  common_x64_addpd(&m_code.emit, tmp, Rb);    // {a.ps0 + b.ps0, a.ps0 + b.ps1}
  switch (inst.SUBOP5)
  {
  case 10:  // ps_sum0: {a.ps0 + b.ps1, c.ps1}
    common_x64_unpckhpd(&m_code.emit, tmp, Rc);
    break;
  case 11:  // ps_sum1: {c.ps0, a.ps0 + b.ps1}
    if (Rc.IsSimpleReg())
      common_x64_movsd_rm(&m_code.emit, tmp, Rc);
    else
      common_x64_movlpd_rm(&m_code.emit, tmp, Rc);
    break;
  default:
    PanicAlert("ps_sum WTF!!!");
  }
  // We're intentionally not calling HandleNaNs here.
  // For addition and subtraction specifically, x86's NaN behavior matches PPC's.
  FinalizeSingleResult(Rd, common_x64_r(tmp));
}

void Jit64::ps_muls(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITPairedOff);
  FALLBACK_IF(inst.Rc);
  FALLBACK_IF(jo.fp_exceptions);

  int d = inst.FD;
  int a = inst.FA;
  int c = inst.FC;
  bool round_input = !(js.op->fprIsSingle & COMMON_BIT(c));

  RCOpArg Ra = fpr.Use(a, RCMode::Read);
  RCOpArg Rc = fpr.Use(c, RCMode::Read);
  RCX64Reg Rd = fpr.Bind(d, RCMode::Write);
  RCX64Reg Rc_duplicated = m_accurate_nans ? fpr.Scratch() : fpr.Scratch(XMM1);
  RegCache::Realize(Ra, Rc, Rd, Rc_duplicated);

  switch (inst.SUBOP5)
  {
  case 12:  // ps_muls0
    common_x64_movddup(&m_code.emit, Rc_duplicated, Rc);
    break;
  case 13:  // ps_muls1
    jit64_avx_op_imm(this, common_x64_vshufpd, common_x64_shufpd, Rc_duplicated, Rc, Rc, 3, XMM0);
    break;
  default:
    PanicAlert("ps_muls WTF!!!");
  }

  if (round_input)
    jit64_force_25_bit_precision(this, XMM1, common_x64_r(Rc_duplicated), XMM0);
  else if (XMM1 != Rc_duplicated)
    common_x64_movapd_rm(&m_code.emit, XMM1, Rc_duplicated);
  common_x64_mulpd(&m_code.emit, XMM1, Ra);

  if (m_accurate_nans)
  {
    const x64_oparg_t a_arg = Ra;
    const x64_oparg_t c_arg = Rc_duplicated;
    const x64_fixup_branch_t handled_nans = HandleNaNs(inst, XMM1, XMM0, &a_arg, nullptr, &c_arg);
    common_x64_set_jump_target(&m_code.emit, handled_nans);
  }

  FinalizeSingleResult(Rd, common_x64_r(XMM1));
}

void Jit64::ps_mergeXX(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITPairedOff);
  FALLBACK_IF(inst.Rc);

  int d = inst.FD;
  int a = inst.FA;
  int b = inst.FB;

  RCOpArg Ra = fpr.Use(a, RCMode::Read);
  RCOpArg Rb = fpr.Use(b, RCMode::Read);
  RCX64Reg Rd = fpr.Bind(d, RCMode::Write);
  RegCache::Realize(Ra, Rb, Rd);

  switch (inst.SUBOP10)
  {
  case 528:
    jit64_avx_op(this, 0x66, 0x14 /* UNPCKLPD */, Rd, Ra, Rb, true, false, XMM0);
    break;  // 00
  case 560:
    if (d != b)
      jit64_avx_op_imm(this, common_x64_vshufpd, common_x64_shufpd, Rd, Ra, Rb, 2, XMM0);
    else if (Ra.IsSimpleReg())
      common_x64_movsd_rm(&m_code.emit, Rd, Ra);
    else
      common_x64_movlpd_rm(&m_code.emit, Rd, Ra);
    break;  // 01
  case 592:
    jit64_avx_op_imm(this, common_x64_vshufpd, common_x64_shufpd, Rd, Ra, Rb, 1, XMM0);
    break;  // 10
  case 624:
    jit64_avx_op(this, 0x66, 0x15 /* UNPCKHPD */, Rd, Ra, Rb, true, false, XMM0);
    break;  // 11
  default:
    ASSERT_MSG(DYNA_REC, 0, "ps_merge - invalid op");
  }
}

void Jit64::ps_rsqrte(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITFloatingPointOff);
  FALLBACK_IF(inst.Rc);
  FALLBACK_IF(jo.fp_exceptions || jo.div_by_zero_exceptions);
  int b = inst.FB;
  int d = inst.FD;

  RCX64Reg scratch_guard = gpr.Scratch(RSCRATCH_EXTRA);
  RCX64Reg Rb = fpr.Bind(b, RCMode::Read);
  RCX64Reg Rd = fpr.Bind(d, RCMode::Write);
  RegCache::Realize(scratch_guard, Rb, Rd);

  common_x64_movsd_rm(&m_code.emit, XMM0, Rb);
  common_x64_call(&m_code.emit, routines->frsqrte);
  common_x64_movsd_mr(&m_code.emit, Rd, XMM0);

  common_x64_movhlps(&m_code.emit, XMM0, Rb);
  common_x64_call(&m_code.emit, routines->frsqrte);
  common_x64_movlhps(&m_code.emit, Rd, XMM0);

  FinalizeSingleResult(Rd, Rd);
}

void Jit64::ps_res(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITFloatingPointOff);
  FALLBACK_IF(inst.Rc);
  FALLBACK_IF(jo.fp_exceptions || jo.div_by_zero_exceptions);
  int b = inst.FB;
  int d = inst.FD;

  RCX64Reg scratch_guard = gpr.Scratch(RSCRATCH_EXTRA);
  RCX64Reg Rb = fpr.Bind(b, RCMode::Read);
  RCX64Reg Rd = fpr.Bind(d, RCMode::Write);
  RegCache::Realize(scratch_guard, Rb, Rd);

  common_x64_movsd_rm(&m_code.emit, XMM0, Rb);
  common_x64_call(&m_code.emit, routines->fres);
  common_x64_movsd_mr(&m_code.emit, Rd, XMM0);

  common_x64_movhlps(&m_code.emit, XMM0, Rb);
  common_x64_call(&m_code.emit, routines->fres);
  common_x64_movlhps(&m_code.emit, Rd, XMM0);

  FinalizeSingleResult(Rd, Rd);
}

void Jit64::ps_cmpXX(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITFloatingPointOff);
  FALLBACK_IF(jo.fp_exceptions);

  FloatCompare(inst, !!(inst.SUBOP10 & 64));
}
