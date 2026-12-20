// Copyright 2014 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/JitArm64/Jit.h"

#include <bit>

#include "Common/Arm64Emitter.h"
#include "Common/ArmCommon.h"
#include "Common/CommonTypes.h"
#include "Common/MathUtil.h"

#include "Core/PowerPC/Interpreter/Interpreter.h"
#include "Core/PowerPC/JitArm64/JitArm64_RegCache.h"
#include "Core/PowerPC/JitCommon/DivUtils.h"
#include "Core/PowerPC/PPCTables.h"

using namespace JitCommon;

#define CARRY_IF_NEEDED_COND(carry, inst_without_carry, inst_with_carry, ...)                      \
  do                                                                                               \
  {                                                                                                \
    if ((carry) && js.op->wantsCA)                                                                 \
      inst_with_carry(&m_code.emit, __VA_ARGS__);                                                  \
    else                                                                                           \
      inst_without_carry(&m_code.emit, __VA_ARGS__);                                               \
  } while (0)

#define CARRY_IF_NEEDED(inst_without_carry, inst_with_carry, ...)                                  \
  CARRY_IF_NEEDED_COND(true, inst_without_carry, inst_with_carry, __VA_ARGS__)

void JitArm64::ComputeRC0(ARM64Reg reg)
{
  gpr.BindCRToRegister(0, false);
  common_arm64_sxtw(&m_code.emit, gpr.CR(0), reg);
}

void JitArm64::ComputeRC0(u32 imm)
{
  gpr.BindCRToRegister(0, false);
  common_arm64_movi2r(&m_code.emit, gpr.CR(0), s64(s32(imm)));
}

void JitArm64::GenerateConstantOverflow(bool overflow)
{
  ARM64Reg WA = gpr.GetReg();

  if (overflow)
  {
    common_arm64_movi2r(&m_code.emit, WA, XER_OV_MASK | XER_SO_MASK);
    common_arm64_strb(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_so_ov));
  }
  else
  {
    common_arm64_ldrb(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_so_ov));
    common_arm64_and_imm(&m_code.emit, WA, WA,
                         common_arm64_logical_imm(~XER_OV_MASK, ARM64_GPR_B32));
    common_arm64_strb(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_so_ov));
  }

  gpr.Unlock(WA);
}

void JitArm64::ComputeCarry(ARM64Reg reg)
{
  js.carryFlag = CarryFlag::InPPCState;

  if (!js.op->wantsCA)
    return;

  if (CanMergeNextInstructions(1) && js.op[1].wantsCAInFlags)
  {
    common_arm64_cmp_imm(&m_code.emit, reg, 1, false);
    js.carryFlag = CarryFlag::InHostCarry;
  }
  else
  {
    common_arm64_strb(&m_code.emit, ARM64_INDEX_UNSIGNED, reg, PPC_REG, PPCSTATE_OFF(xer_ca));
  }
}

void JitArm64::ComputeCarry(bool carry)
{
  js.carryFlag = carry ? CarryFlag::ConstantTrue : CarryFlag::ConstantFalse;
}

void JitArm64::ComputeCarry()
{
  js.carryFlag = CarryFlag::InPPCState;

  if (!js.op->wantsCA)
    return;

  js.carryFlag = CarryFlag::InHostCarry;
  if (CanMergeNextInstructions(1) && js.op[1].opinfo->type == ::OpType::Integer)
    return;

  FlushCarry();
}

void JitArm64::LoadCarry()
{
  switch (js.carryFlag)
  {
  case CarryFlag::InPPCState:
  {
    auto WA = gpr.GetScopedReg();
    common_arm64_ldrb(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_ca));
    common_arm64_cmp_imm(&m_code.emit, WA, 1, false);
    break;
  }
  case CarryFlag::InHostCarry:
  {
    break;
  }
  case CarryFlag::ConstantTrue:
  {
    common_arm64_cmp(&m_code.emit, ARM64_REG_WZR, ARM64_REG_WZR);
    break;
  }
  case CarryFlag::ConstantFalse:
  {
    common_arm64_cmn(&m_code.emit, ARM64_REG_WZR, ARM64_REG_WZR);
    break;
  }
  }
}

void JitArm64::FlushCarry()
{
  switch (js.carryFlag)
  {
  case CarryFlag::InPPCState:
  {
    break;
  }
  case CarryFlag::InHostCarry:
  {
    auto WA = gpr.GetScopedReg();
    common_arm64_cset(&m_code.emit, WA, CC_CS);
    common_arm64_strb(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_ca));
    break;
  }
  case CarryFlag::ConstantTrue:
  {
    auto WA = gpr.GetScopedReg();
    common_arm64_movi2r(&m_code.emit, WA, 1);
    common_arm64_strb(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_ca));
    break;
  }
  case CarryFlag::ConstantFalse:
  {
    common_arm64_strb(&m_code.emit, ARM64_INDEX_UNSIGNED, ARM64_REG_WZR, PPC_REG,
                      PPCSTATE_OFF(xer_ca));
    break;
  }
  }

  js.carryFlag = CarryFlag::InPPCState;
}

void JitArm64::reg_imm(u32 d, u32 a, u32 value,
                       void (*op)(arm64_emitter_t*, ARM64Reg, ARM64Reg, u64, ARM64Reg), bool Rc)
{
  gpr.BindToRegister(d, d == a);
  {
    auto WA = gpr.GetScopedReg();
    op(&m_code.emit, gpr.R(d), gpr.R(a), value, WA);
  }

  if (Rc)
    ComputeRC0(gpr.R(d));
}

void JitArm64::arith_imm(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  u32 a = inst.RA, s = inst.RS;

  switch (inst.OPCD)
  {
  case 24:  // ori
  case 25:  // oris
  {
    const u32 immediate = inst.OPCD == 24 ? inst.UIMM : inst.UIMM << 16;
    reg_imm(a, s, immediate, common_arm64_orri2r);
    break;
  }
  case 28:  // andi
    reg_imm(a, s, inst.UIMM, common_arm64_andi2r, true);
    break;
  case 29:  // andis
    reg_imm(a, s, inst.UIMM << 16, common_arm64_andi2r, true);
    break;
  case 26:  // xori
  case 27:  // xoris
  {
    const u32 immediate = inst.OPCD == 26 ? inst.UIMM : inst.UIMM << 16;
    reg_imm(a, s, immediate, common_arm64_eori2r);
    break;
  }
  }
}

void JitArm64::addix(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  u32 d = inst.RD, a = inst.RA;

  u32 imm = (u32)(s32)inst.SIMM_16;
  if (inst.OPCD == 15)
  {
    imm <<= 16;
  }

  if (a)
  {
    gpr.BindToRegister(d, d == a);

    auto WA = gpr.GetScopedReg();
    common_arm64_addi2r(&m_code.emit, gpr.R(d), gpr.R(a), imm, WA);
  }
  else
  {
    // a == 0, implies zero register
    gpr.SetImmediate(d, imm);
  }
}

void JitArm64::boolX(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  int a = inst.RA, s = inst.RS, b = inst.RB;

  if (s == b)
  {
    if ((inst.SUBOP10 == 28 /* andx */) || (inst.SUBOP10 == 444 /* orx */))
    {
      if (a != s)
      {
        gpr.BindToRegister(a, false);
        common_arm64_mov(&m_code.emit, gpr.R(a), gpr.R(s));
      }
      if (inst.Rc)
        ComputeRC0(gpr.R(a));
    }
    else if ((inst.SUBOP10 == 476 /* nandx */) || (inst.SUBOP10 == 124 /* norx */))
    {
      gpr.BindToRegister(a, a == s);
      common_arm64_mvn(&m_code.emit, gpr.R(a), gpr.R(s));
      if (inst.Rc)
        ComputeRC0(gpr.R(a));
    }
    else if ((inst.SUBOP10 == 412 /* orcx */) || (inst.SUBOP10 == 284 /* eqvx */))
    {
      gpr.SetImmediate(a, 0xFFFFFFFF);
      if (inst.Rc)
        ComputeRC0(gpr.GetImm(a));
    }
    else if ((inst.SUBOP10 == 60 /* andcx */) || (inst.SUBOP10 == 316 /* xorx */))
    {
      gpr.SetImmediate(a, 0);
      if (inst.Rc)
        ComputeRC0(gpr.GetImm(a));
    }
    else
    {
      PanicAlert("WTF!");
    }
  }
  else if ((gpr.IsImm(s) && (gpr.GetImm(s) == 0 || gpr.GetImm(s) == 0xFFFFFFFF ||
                             common_arm64_logical_imm(gpr.GetImm(s), ARM64_GPR_B32).valid)) ||
           (gpr.IsImm(b) && (gpr.GetImm(b) == 0 || gpr.GetImm(b) == 0xFFFFFFFF ||
                             common_arm64_logical_imm(gpr.GetImm(b), ARM64_GPR_B32).valid)))
  {
    int i, j;
    if (gpr.IsImm(s))
    {
      i = s;
      j = b;
    }
    else
    {
      i = b;
      j = s;
    }

    bool complement_b = (inst.SUBOP10 == 60 /* andcx */) || (inst.SUBOP10 == 412 /* orcx */);
    const bool final_not = (inst.SUBOP10 == 476 /* nandx */) || (inst.SUBOP10 == 124 /* norx */);
    const bool is_and = (inst.SUBOP10 == 28 /* andx */) || (inst.SUBOP10 == 60 /* andcx */) ||
                        (inst.SUBOP10 == 476 /* nandx */);
    const bool is_or = (inst.SUBOP10 == 444 /* orx */) || (inst.SUBOP10 == 412 /* orcx */) ||
                       (inst.SUBOP10 == 124 /* norx */);
    const bool is_xor = (inst.SUBOP10 == 316 /* xorx */) || (inst.SUBOP10 == 284 /* eqvx */);

    u32 imm = gpr.GetImm(i);
    if ((complement_b && i == b) || (inst.SUBOP10 == 284 /* eqvx */))
    {
      imm = ~imm;
      complement_b = false;
    }

    const bool is_zero = imm == 0;
    const bool is_ones = imm == 0xFFFFFFFF;
    // If imm can be represented as arm64_logical_imm_t, so can ~imm.
    const auto log_imm = common_arm64_logical_imm(imm, ARM64_GPR_B32);

    if (is_xor)
    {
      if (is_zero)
      {
        if (a != j)
        {
          gpr.BindToRegister(a, false);
          common_arm64_mov(&m_code.emit, gpr.R(a), gpr.R(j));
        }
      }
      else
      {
        gpr.BindToRegister(a, a == j);
        if (is_ones)
        {
          common_arm64_mvn(&m_code.emit, gpr.R(a), gpr.R(j));
        }
        else
        {
          common_arm64_eor_imm(&m_code.emit, gpr.R(a), gpr.R(j), log_imm);
        }
      }
      if (inst.Rc)
        ComputeRC0(gpr.R(a));
    }
    else if (is_and)
    {
      if (is_zero)
      {
        gpr.SetImmediate(a, final_not ? 0xFFFFFFFF : 0);
        if (inst.Rc)
          ComputeRC0(gpr.GetImm(a));
      }
      else if (is_ones)
      {
        if (final_not || complement_b)
        {
          gpr.BindToRegister(a, a == j);
          common_arm64_mvn(&m_code.emit, gpr.R(a), gpr.R(j));
        }
        else if (a != j)
        {
          gpr.BindToRegister(a, false);
          common_arm64_mov(&m_code.emit, gpr.R(a), gpr.R(j));
        }
        if (inst.Rc)
          ComputeRC0(gpr.R(a));
      }
      else
      {
        if (!complement_b)
        {
          gpr.BindToRegister(a, a == j);
          common_arm64_and_imm(&m_code.emit, gpr.R(a), gpr.R(j), log_imm);
          if (final_not)
            common_arm64_mvn(&m_code.emit, gpr.R(a), gpr.R(a));
        }
        else
        {
          // No shorter instruction sequence is possible. Just materialize the
          // immediate in a register as usual, so subsequent uses can leech off
          // of it.
          gpr.BindToRegister(a, (a == i) || (a == j));
          common_arm64_bic(&m_code.emit, gpr.R(a), gpr.R(i), gpr.R(j));
        }
        if (inst.Rc)
          ComputeRC0(gpr.R(a));
      }
    }
    else if (is_or)
    {
      if (is_ones)
      {
        gpr.SetImmediate(a, final_not ? 0 : 0xFFFFFFFF);
        if (inst.Rc)
          ComputeRC0(gpr.GetImm(a));
      }
      else if (is_zero)
      {
        if (final_not || complement_b)
        {
          gpr.BindToRegister(a, a == j);
          common_arm64_mvn(&m_code.emit, gpr.R(a), gpr.R(j));
        }
        else if (a != j)
        {
          gpr.BindToRegister(a, false);
          common_arm64_mov(&m_code.emit, gpr.R(a), gpr.R(j));
        }
        if (inst.Rc)
          ComputeRC0(gpr.R(a));
      }
      else
      {
        if (!complement_b)
        {
          gpr.BindToRegister(a, a == j);
          common_arm64_orr_imm(&m_code.emit, gpr.R(a), gpr.R(j), log_imm);
          if (final_not)
            common_arm64_mvn(&m_code.emit, gpr.R(a), gpr.R(a));
        }
        else
        {
          // No shorter instruction sequence is possible. Just materialize the
          // immediate in a register as usual, so subsequent uses can leech off
          // of it.
          gpr.BindToRegister(a, (a == i) || (a == j));
          common_arm64_orn(&m_code.emit, gpr.R(a), gpr.R(i), gpr.R(j));
        }
        if (inst.Rc)
          ComputeRC0(gpr.R(a));
      }
    }
    else
    {
      PanicAlert("WTF!");
    }
  }
  else
  {
    gpr.BindToRegister(a, (a == s) || (a == b));
    if (inst.SUBOP10 == 28)  // andx
    {
      common_arm64_and(&m_code.emit, gpr.R(a), gpr.R(s), gpr.R(b));
    }
    else if (inst.SUBOP10 == 476)  // nandx
    {
      common_arm64_and(&m_code.emit, gpr.R(a), gpr.R(s), gpr.R(b));
      common_arm64_mvn(&m_code.emit, gpr.R(a), gpr.R(a));
    }
    else if (inst.SUBOP10 == 60)  // andcx
    {
      common_arm64_bic(&m_code.emit, gpr.R(a), gpr.R(s), gpr.R(b));
    }
    else if (inst.SUBOP10 == 444)  // orx
    {
      common_arm64_orr(&m_code.emit, gpr.R(a), gpr.R(s), gpr.R(b));
    }
    else if (inst.SUBOP10 == 124)  // norx
    {
      common_arm64_orr(&m_code.emit, gpr.R(a), gpr.R(s), gpr.R(b));
      common_arm64_mvn(&m_code.emit, gpr.R(a), gpr.R(a));
    }
    else if (inst.SUBOP10 == 412)  // orcx
    {
      common_arm64_orn(&m_code.emit, gpr.R(a), gpr.R(s), gpr.R(b));
    }
    else if (inst.SUBOP10 == 316)  // xorx
    {
      common_arm64_eor(&m_code.emit, gpr.R(a), gpr.R(s), gpr.R(b));
    }
    else if (inst.SUBOP10 == 284)  // eqvx
    {
      common_arm64_eon(&m_code.emit, gpr.R(a), gpr.R(b), gpr.R(s));
    }
    else
    {
      PanicAlert("WTF!");
    }
    if (inst.Rc)
      ComputeRC0(gpr.R(a));
  }
}

void JitArm64::addx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  FALLBACK_IF(inst.OE);

  int a = inst.RA, b = inst.RB, d = inst.RD;

  if (gpr.IsImm(a) || gpr.IsImm(b))
  {
    int imm_reg = gpr.IsImm(a) ? a : b;
    int in_reg = gpr.IsImm(a) ? b : a;
    int imm_value = gpr.GetImm(imm_reg);

    gpr.BindToRegister(d, d == in_reg);
    {
      auto WA = gpr.GetScopedReg();
      common_arm64_addi2r(&m_code.emit, gpr.R(d), gpr.R(in_reg), imm_value, WA);
    }
    if (inst.Rc)
      ComputeRC0(gpr.R(d));
  }
  else
  {
    gpr.BindToRegister(d, d == a || d == b);
    common_arm64_add(&m_code.emit, gpr.R(d), gpr.R(a), gpr.R(b));
    if (inst.Rc)
      ComputeRC0(gpr.R(d));
  }
}

void JitArm64::extsXx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  int a = inst.RA, s = inst.RS;
  int size = inst.SUBOP10 == 922 ? 16 : 8;

  gpr.BindToRegister(a, a == s);
  common_arm64_sbfm(&m_code.emit, gpr.R(a), gpr.R(s), 0, size - 1);
  if (inst.Rc)
    ComputeRC0(gpr.R(a));
}

void JitArm64::cntlzwx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  int a = inst.RA;
  int s = inst.RS;

  gpr.BindToRegister(a, a == s);
  common_arm64_clz(&m_code.emit, gpr.R(a), gpr.R(s));
  if (inst.Rc)
    ComputeRC0(gpr.R(a));
}

void JitArm64::negx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  int a = inst.RA;
  int d = inst.RD;

  FALLBACK_IF(inst.OE);

  gpr.BindToRegister(d, d == a);
  common_arm64_sub(&m_code.emit, gpr.R(d), ARM64_REG_WSP, gpr.R(a));
  if (inst.Rc)
    ComputeRC0(gpr.R(d));
}

void JitArm64::cmp(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);

  int crf = inst.CRFD;
  u32 a = inst.RA, b = inst.RB;

  gpr.BindCRToRegister(crf, false);
  ARM64Reg CR = gpr.CR(crf);

  if (gpr.IsImm(a) && gpr.IsImm(b))
  {
    s64 A = static_cast<s32>(gpr.GetImm(a));
    s64 B = static_cast<s32>(gpr.GetImm(b));
    common_arm64_movi2r(&m_code.emit, CR, A - B);
  }
  else if (gpr.IsImm(a) && !gpr.GetImm(a))
  {
    common_arm64_sxtw(&m_code.emit, CR, gpr.R(b));
    common_arm64_neg(&m_code.emit, CR, CR);
  }
  else if (gpr.IsImm(a, 0xFFFFFFFF))
  {
    common_arm64_sxtw(&m_code.emit, CR, gpr.R(b));
    common_arm64_mvn(&m_code.emit, CR, CR);
  }
  else if (gpr.IsImm(b) && (gpr.GetImm(b) & 0xFFF) == gpr.GetImm(b))
  {
    common_arm64_sxtw(&m_code.emit, CR, gpr.R(a));
    if (const u32 imm = gpr.GetImm(b); imm != 0)
      common_arm64_sub_imm(&m_code.emit, CR, CR, imm, false);
  }
  else if (gpr.IsImm(b) && (gpr.GetImm(b) & 0xFFF000) == gpr.GetImm(b))
  {
    common_arm64_sxtw(&m_code.emit, CR, gpr.R(a));
    common_arm64_sub_imm(&m_code.emit, CR, CR, gpr.GetImm(b) >> 12, true);
  }
  else if (gpr.IsImm(b) && (((~gpr.GetImm(b) + 1) & 0xFFF) == (~gpr.GetImm(b) + 1)))
  {
    common_arm64_sxtw(&m_code.emit, CR, gpr.R(a));
    common_arm64_add_imm(&m_code.emit, CR, CR, ~gpr.GetImm(b) + 1, false);
  }
  else if (gpr.IsImm(b) && (((~gpr.GetImm(b) + 1) & 0xFFF000) == (~gpr.GetImm(b) + 1)))
  {
    common_arm64_sxtw(&m_code.emit, CR, gpr.R(a));
    common_arm64_add_imm(&m_code.emit, CR, CR, (~gpr.GetImm(b) + 1) >> 12, true);
  }
  else
  {
    // If we're dealing with immediates, check their most significant bit to
    // see if we can skip sign extension.
    const auto should_sign_extend = [&](u32 reg) -> bool {
      return !gpr.IsImm(reg) || (gpr.GetImm(reg) & (1U << 31));
    };
    bool sign_extend_a = should_sign_extend(a);
    bool sign_extend_b = should_sign_extend(b);

    ARM64Reg RA = gpr.R(a);
    ARM64Reg RB = gpr.R(b);

    if (sign_extend_a)
    {
      common_arm64_sxtw(&m_code.emit, CR, RA);
      RA = CR;
    }
    else
    {
      RA = common_arm64_encode_reg_to_64(RA);
    }

    auto opt = common_arm64_arith_option_extend(RB, ARM64_EXTEND_SXTW, 0);
    if (!sign_extend_b)
    {
      opt = common_arm64_arith_option_shift(CR, ARM64_SHIFT_LSL, 0);
      RB = common_arm64_encode_reg_to_64(RB);
    }

    common_arm64_sub_opt(&m_code.emit, CR, RA, RB, opt);
  }
}

void JitArm64::cmpl(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);

  int crf = inst.CRFD;
  u32 a = inst.RA, b = inst.RB;

  gpr.BindCRToRegister(crf, false);
  ARM64Reg CR = gpr.CR(crf);

  if (gpr.IsImm(a) && gpr.IsImm(b))
  {
    u64 A = gpr.GetImm(a);
    u64 B = gpr.GetImm(b);
    common_arm64_movi2r(&m_code.emit, CR, A - B);
  }
  else if (gpr.IsImm(a) && !gpr.GetImm(a))
  {
    common_arm64_neg(&m_code.emit, CR, common_arm64_encode_reg_to_64(gpr.R(b)));
  }
  else if (gpr.IsImm(b) && (gpr.GetImm(b) & 0xFFF) == gpr.GetImm(b))
  {
    const u32 imm = gpr.GetImm(b);
    if (imm == 0)
      common_arm64_mov(&m_code.emit, common_arm64_encode_reg_to_32(CR), gpr.R(a));
    else
      common_arm64_sub_imm(&m_code.emit, CR, common_arm64_encode_reg_to_64(gpr.R(a)), imm, false);
  }
  else if (gpr.IsImm(b) && (gpr.GetImm(b) & 0xFFF000) == gpr.GetImm(b))
  {
    common_arm64_sub_imm(&m_code.emit, CR, common_arm64_encode_reg_to_64(gpr.R(a)),
                         gpr.GetImm(b) >> 12, true);
  }
  else
  {
    common_arm64_sub(&m_code.emit, CR, common_arm64_encode_reg_to_64(gpr.R(a)),
                     common_arm64_encode_reg_to_64(gpr.R(b)));
  }
}

void JitArm64::cmpi(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);

  u32 a = inst.RA;
  s64 B = inst.SIMM_16;
  int crf = inst.CRFD;

  gpr.BindCRToRegister(crf, false);
  ARM64Reg CR = gpr.CR(crf);

  if (gpr.IsImm(a))
  {
    s64 A = static_cast<s32>(gpr.GetImm(a));
    common_arm64_movi2r(&m_code.emit, CR, A - B);
    return;
  }

  common_arm64_sxtw(&m_code.emit, CR, gpr.R(a));

  if (B != 0)
  {
    auto WA = gpr.GetScopedReg();
    common_arm64_subi2r(&m_code.emit, CR, CR, B, common_arm64_encode_reg_to_64(WA));
  }
}

void JitArm64::cmpli(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  u32 a = inst.RA;
  u64 B = inst.UIMM;
  int crf = inst.CRFD;

  gpr.BindCRToRegister(crf, false);
  ARM64Reg CR = gpr.CR(crf);

  if (gpr.IsImm(a))
  {
    u64 A = gpr.GetImm(a);
    common_arm64_movi2r(&m_code.emit, CR, A - B);
    return;
  }

  if (!B)
  {
    common_arm64_mov(&m_code.emit, common_arm64_encode_reg_to_32(CR), gpr.R(a));
    return;
  }

  common_arm64_subi2r(&m_code.emit, CR, common_arm64_encode_reg_to_64(gpr.R(a)), B, CR);
}

void JitArm64::rlwinmx_internal(UGeckoInstruction inst, u32 sh)
{
  u32 a = inst.RA, s = inst.RS;
  const u32 mask = MakeRotationMask(inst.MB, inst.ME);

  if (mask == 0)
  {
    gpr.SetImmediate(a, 0);
    if (inst.Rc)
      ComputeRC0(0);
    return;
  }

  gpr.BindToRegister(a, a == s);

  if (sh == 0 && mask == 0xFFFFFFFF)
  {
    if (a != s)
      common_arm64_mov(&m_code.emit, gpr.R(a), gpr.R(s));
  }
  else if (sh == 0)
  {
    // Immediate mask
    common_arm64_and_imm(&m_code.emit, gpr.R(a), gpr.R(s),
                         common_arm64_logical_imm(mask, ARM64_GPR_B32));
  }
  else if (mask == 0xFFFFFFFF)
  {
    common_arm64_ror(&m_code.emit, gpr.R(a), gpr.R(s), 32 - sh);
  }
  else if (inst.ME == 31 && 31 < sh + inst.MB)
  {
    // Bit select of the upper part
    common_arm64_ubfx(&m_code.emit, gpr.R(a), gpr.R(s), 32 - sh, 32 - inst.MB);
  }
  else if (inst.ME == 31 - sh && 32 > sh + inst.MB)
  {
    // Bit select of the lower part
    common_arm64_ubfiz(&m_code.emit, gpr.R(a), gpr.R(s), sh, 32 - sh - inst.MB);
  }
  else
  {
    auto WA = gpr.GetScopedReg();
    common_arm64_movi2r(&m_code.emit, WA, mask);
    common_arm64_and_opt(&m_code.emit, gpr.R(a), WA, gpr.R(s),
                         common_arm64_arith_option_shift(gpr.R(s), ARM64_SHIFT_ROR, 32 - sh));
  }

  if (inst.Rc)
    ComputeRC0(gpr.R(a));
}

void JitArm64::rlwinmx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);

  rlwinmx_internal(inst, inst.SH);
}

void JitArm64::rlwnmx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  const u32 a = inst.RA, b = inst.RB, s = inst.RS;

  if (gpr.IsImm(b))
  {
    rlwinmx_internal(inst, gpr.GetImm(b) & 0x1F);
    return;
  }

  const u32 mask = MakeRotationMask(inst.MB, inst.ME);

  gpr.BindToRegister(a, a == s || a == b);
  {
    auto WA = gpr.GetScopedReg();
    common_arm64_neg(&m_code.emit, WA, gpr.R(b));
    common_arm64_rorv(&m_code.emit, gpr.R(a), gpr.R(s), WA);
    common_arm64_andi2r(&m_code.emit, gpr.R(a), gpr.R(a), mask, WA);
  }

  if (inst.Rc)
    ComputeRC0(gpr.R(a));
}

void JitArm64::srawix(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);

  int a = inst.RA;
  int s = inst.RS;
  int amount = inst.SH;
  bool inplace_carry = CanMergeNextInstructions(1) && js.op[1].wantsCAInFlags;

  if (amount == 0)
  {
    gpr.BindToRegister(a, a == s);
    ARM64Reg RA = gpr.R(a);
    ARM64Reg RS = gpr.R(s);
    common_arm64_mov(&m_code.emit, RA, RS);
    ComputeCarry(false);

    if (inst.Rc)
      ComputeRC0(RA);
  }
  else
  {
    gpr.BindToRegister(a, a == s);
    ARM64Reg RA = gpr.R(a);
    ARM64Reg RS = gpr.R(s);

    if (js.op->wantsCA)
    {
      auto WA = gpr.GetScopedReg();
      ARM64Reg dest = inplace_carry ? ARM64Reg(WA) : ARM64_REG_WSP;
      if (a != s)
      {
        common_arm64_asr(&m_code.emit, RA, RS, amount);
        common_arm64_ands_opt(&m_code.emit, dest, RA, RS,
                              common_arm64_arith_option_shift(RS, ARM64_SHIFT_LSL, 32 - amount));
      }
      else
      {
        common_arm64_lsl(&m_code.emit, WA, RS, 32 - amount);
        common_arm64_asr(&m_code.emit, RA, RS, amount);
        common_arm64_ands(&m_code.emit, dest, WA, RA);
      }
      if (inplace_carry)
      {
        common_arm64_cmp_imm(&m_code.emit, dest, 1, false);
        ComputeCarry();
      }
      else
      {
        common_arm64_csinc(&m_code.emit, WA, ARM64_REG_WSP, ARM64_REG_WSP, CC_EQ);
        ComputeCarry(WA);
      }
    }
    else
    {
      common_arm64_asr(&m_code.emit, RA, RS, amount);
    }

    if (inst.Rc)
      ComputeRC0(RA);
  }
}

void JitArm64::addic(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);

  int a = inst.RA, d = inst.RD;
  bool rc = inst.OPCD == 13;
  s32 simm = inst.SIMM_16;

  gpr.BindToRegister(d, d == a);
  {
    auto WA = gpr.GetScopedReg();
    CARRY_IF_NEEDED(common_arm64_addi2r, common_arm64_addsi2r, gpr.R(d), gpr.R(a), simm, WA);
  }

  ComputeCarry();
  if (rc)
    ComputeRC0(gpr.R(d));
}

bool JitArm64::MultiplyImmediate(u32 imm, int a, int d, bool rc)
{
  if (imm == 1)
  {
    // Multiplication by one (1).
    if (d != a)
    {
      gpr.BindToRegister(d, false);
      common_arm64_mov(&m_code.emit, gpr.R(d), gpr.R(a));
    }
    if (rc)
      ComputeRC0(gpr.R(d));
  }
  else if (MathUtil::IsPow2(imm))
  {
    // Multiplication by a power of two (2^n).
    const int shift = MathUtil::IntLog2(imm);

    gpr.BindToRegister(d, d == a);
    common_arm64_lsl(&m_code.emit, gpr.R(d), gpr.R(a), shift);
    if (rc)
      ComputeRC0(gpr.R(d));
  }
  else if (MathUtil::IsPow2(imm - 1))
  {
    // Multiplication by a power of two plus one (2^n + 1).
    const int shift = MathUtil::IntLog2(imm - 1);

    gpr.BindToRegister(d, d == a);
    common_arm64_add_opt(&m_code.emit, gpr.R(d), gpr.R(a), gpr.R(a),
                         common_arm64_arith_option_shift(gpr.R(a), ARM64_SHIFT_LSL, shift));
    if (rc)
      ComputeRC0(gpr.R(d));
  }
  else if (MathUtil::IsPow2(~imm + 1))
  {
    // Multiplication by a negative power of two (-(2^n)).
    const int shift = MathUtil::IntLog2(~imm + 1);

    gpr.BindToRegister(d, d == a);
    common_arm64_neg_opt(&m_code.emit, gpr.R(d), gpr.R(a),
                         common_arm64_arith_option_shift(gpr.R(a), ARM64_SHIFT_LSL, shift));
    if (rc)
      ComputeRC0(gpr.R(d));
  }
  else if (MathUtil::IsPow2(~imm + 2))
  {
    // Multiplication by a negative power of two plus one (-(2^n) + 1).
    const int shift = MathUtil::IntLog2(~imm + 2);

    gpr.BindToRegister(d, d == a);
    common_arm64_sub_opt(&m_code.emit, gpr.R(d), gpr.R(a), gpr.R(a),
                         common_arm64_arith_option_shift(gpr.R(a), ARM64_SHIFT_LSL, shift));
    if (rc)
      ComputeRC0(gpr.R(d));
  }
  else
  {
    // Immediate did not match any known special cases.
    return false;
  }

  return true;
}

void JitArm64::mulli(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);

  int a = inst.RA, d = inst.RD;

  if (MultiplyImmediate((u32)(s32)inst.SIMM_16, a, d, false))
  {
    // Code is generated inside MultiplyImmediate, nothing to be done here.
  }
  else
  {
    const bool allocate_reg = d == a;
    gpr.BindToRegister(d, allocate_reg);

    // Reuse d to hold the immediate if possible, allocate a register otherwise.
    auto WA = allocate_reg ? gpr.GetScopedReg() : Arm64GPRCache::ScopedARM64Reg(gpr.R(d));

    common_arm64_movi2r(&m_code.emit, WA, (u32)(s32)inst.SIMM_16);
    common_arm64_mul(&m_code.emit, gpr.R(d), gpr.R(a), WA);
  }
}

void JitArm64::mullwx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  FALLBACK_IF(inst.OE);

  int a = inst.RA, b = inst.RB, d = inst.RD;

  if ((gpr.IsImm(a) && MultiplyImmediate(gpr.GetImm(a), b, d, inst.Rc)) ||
      (gpr.IsImm(b) && MultiplyImmediate(gpr.GetImm(b), a, d, inst.Rc)))
  {
    // Code is generated inside MultiplyImmediate, nothing to be done here.
  }
  else
  {
    gpr.BindToRegister(d, d == a || d == b);
    common_arm64_mul(&m_code.emit, gpr.R(d), gpr.R(a), gpr.R(b));
    if (inst.Rc)
      ComputeRC0(gpr.R(d));
  }
}

void JitArm64::mulhwx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);

  int a = inst.RA, b = inst.RB, d = inst.RD;

  gpr.BindToRegister(d, d == a || d == b);
  common_arm64_smull(&m_code.emit, common_arm64_encode_reg_to_64(gpr.R(d)), gpr.R(a), gpr.R(b));
  common_arm64_lsr(&m_code.emit, common_arm64_encode_reg_to_64(gpr.R(d)),
                   common_arm64_encode_reg_to_64(gpr.R(d)), 32);

  if (inst.Rc)
    ComputeRC0(gpr.R(d));
}

void JitArm64::mulhwux(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);

  int a = inst.RA, b = inst.RB, d = inst.RD;

  gpr.BindToRegister(d, d == a || d == b);
  common_arm64_umull(&m_code.emit, common_arm64_encode_reg_to_64(gpr.R(d)), gpr.R(a), gpr.R(b));
  common_arm64_lsr(&m_code.emit, common_arm64_encode_reg_to_64(gpr.R(d)),
                   common_arm64_encode_reg_to_64(gpr.R(d)), 32);

  if (inst.Rc)
    ComputeRC0(gpr.R(d));
}

void JitArm64::addzex(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  FALLBACK_IF(inst.OE);

  int a = inst.RA, d = inst.RD;

  if (gpr.IsImm(a) && (gpr.GetImm(a) == 0 || HasConstantCarry()))
  {
    const u32 imm = gpr.GetImm(a);
    const bool is_all_ones = imm == 0xFFFFFFFF;

    switch (js.carryFlag)
    {
    case CarryFlag::InPPCState:
    {
      gpr.BindToRegister(d, false);
      common_arm64_ldrb(&m_code.emit, ARM64_INDEX_UNSIGNED, gpr.R(d), PPC_REG,
                        PPCSTATE_OFF(xer_ca));
      ComputeCarry(false);
      break;
    }
    case CarryFlag::InHostCarry:
    {
      gpr.BindToRegister(d, false);
      common_arm64_cset(&m_code.emit, gpr.R(d), CCFlags::CC_CS);
      ComputeCarry(false);
      break;
    }
    case CarryFlag::ConstantTrue:
    {
      gpr.SetImmediate(d, imm + 1);
      ComputeCarry(is_all_ones);
      break;
    }
    case CarryFlag::ConstantFalse:
    {
      gpr.SetImmediate(d, imm);
      ComputeCarry(false);
      break;
    }
    }
  }
  else
  {
    switch (js.carryFlag)
    {
    case CarryFlag::InPPCState:
    {
      const bool allocate_reg = d == a;
      gpr.BindToRegister(d, allocate_reg);

      {
        auto WA = allocate_reg ? gpr.GetScopedReg() : Arm64GPRCache::ScopedARM64Reg(gpr.R(d));
        common_arm64_ldrb(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_ca));
        CARRY_IF_NEEDED(common_arm64_add, common_arm64_adds, gpr.R(d), gpr.R(a), WA);
      }

      ComputeCarry();
      break;
    }
    case CarryFlag::InHostCarry:
    {
      gpr.BindToRegister(d, d == a);
      CARRY_IF_NEEDED(common_arm64_adc, common_arm64_adcs, gpr.R(d), gpr.R(a), ARM64_REG_WZR);
      ComputeCarry();
      break;
    }
    case CarryFlag::ConstantTrue:
    {
      gpr.BindToRegister(d, d == a);
      CARRY_IF_NEEDED(common_arm64_add_imm, common_arm64_adds_imm, gpr.R(d), gpr.R(a), 1, false);
      ComputeCarry();
      break;
    }
    case CarryFlag::ConstantFalse:
    {
      if (d != a)
      {
        gpr.BindToRegister(d, false);
        common_arm64_mov(&m_code.emit, gpr.R(d), gpr.R(a));
      }

      ComputeCarry(false);
      break;
    }
    }
  }

  if (inst.Rc)
    ComputeRC0(gpr.R(d));
}

void JitArm64::subfex(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  FALLBACK_IF(inst.OE);

  const bool mex = inst.SUBOP10 & 32;
  const int a = inst.RA, b = inst.RB, d = inst.RD;

  const auto handle_imm = [&](const u32 i, const u32 j) {
    const u32 imm = ~i + j;
    const bool is_zero = imm == 0;
    const bool is_all_ones = imm == 0xFFFFFFFF;

    switch (js.carryFlag)
    {
    case CarryFlag::InPPCState:
    {
      gpr.BindToRegister(d, false);
      ARM64Reg RD = gpr.R(d);
      if (is_zero)
      {
        common_arm64_ldrb(&m_code.emit, ARM64_INDEX_UNSIGNED, RD, PPC_REG, PPCSTATE_OFF(xer_ca));
      }
      else
      {
        auto WA = gpr.GetScopedReg();
        common_arm64_ldrb(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_ca));
        common_arm64_addi2r(&m_code.emit, RD, WA, imm, RD);
      }
      break;
    }
    case CarryFlag::InHostCarry:
    {
      gpr.BindToRegister(d, false);
      ARM64Reg RD = gpr.R(d);
      if (is_zero)
      {
        // RD = 0 + carry
        common_arm64_cset(&m_code.emit, RD, CC_CS);
      }
      else if (is_all_ones)
      {
        // RD = -1 + carry = carry ? 0 : -1
        // CSETM sets the destination to -1 if the condition is true, 0
        // otherwise. Hence, the condition must be carry clear.
        common_arm64_csetm(&m_code.emit, RD, CC_CC);
      }
      else
      {
        common_arm64_movi2r(&m_code.emit, RD, imm);
        common_arm64_adc(&m_code.emit, RD, RD, ARM64_REG_WZR);
      }
      break;
    }
    case CarryFlag::ConstantTrue:
    {
      gpr.SetImmediate(d, imm + 1);
      break;
    }
    case CarryFlag::ConstantFalse:
    {
      gpr.SetImmediate(d, imm);
      break;
    }
    }

    const bool must_have_carry = interp_helper_carry(~i, j);
    const bool might_have_carry = is_all_ones;

    if (must_have_carry)
    {
      ComputeCarry(true);
    }
    else if (might_have_carry)
    {
      // carry stays as it is
    }
    else
    {
      ComputeCarry(false);
    }
  };

  if (!mex && a == b)
  {
    // Special case: subfe A, B, B is a common compiler idiom to copy the carry
    // flag to a register.
    // We handle this as-if we're dealing with two identical immediate values.
    // The exact values used here don't matter. We use zeroes.
    handle_imm(0, 0);
  }
  else if (gpr.IsImm(a) && (mex || gpr.IsImm(b)))
  {
    const u32 i = gpr.GetImm(a);
    const u32 j = mex ? -1 : gpr.GetImm(b);
    handle_imm(i, j);
  }
  else
  {
    gpr.BindToRegister(d, d == a || d == b);
    {
      Arm64GPRCache::ScopedARM64Reg RB;
      if (mex)
      {
        RB = gpr.GetScopedReg();
        common_arm64_movi2r(&m_code.emit, RB, -1);
      }
      else
      {
        RB = gpr.R(b);
      }

      if (js.carryFlag == CarryFlag::ConstantTrue)
      {
        CARRY_IF_NEEDED(common_arm64_sub, common_arm64_subs, gpr.R(d), RB, gpr.R(a));
      }
      else
      {
        LoadCarry();
        CARRY_IF_NEEDED(common_arm64_sbc, common_arm64_sbcs, gpr.R(d), RB, gpr.R(a));
      }
    }

    ComputeCarry();
  }

  if (inst.Rc)
    ComputeRC0(gpr.R(d));
}

void JitArm64::subfx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  FALLBACK_IF(inst.OE);

  const int a = inst.RA, b = inst.RB, d = inst.RD;
  const bool carry = !(inst.SUBOP10 & (1 << 5));

  if (gpr.IsImm(a))
  {
    const u32 imm = gpr.GetImm(a);

    if (imm == 0)
    {
      if (d != b)
      {
        gpr.BindToRegister(d, false);
        common_arm64_mov(&m_code.emit, gpr.R(d), gpr.R(b));
      }
      if (carry)
        ComputeCarry(true);
      if (inst.Rc)
        ComputeRC0(gpr.R(d));
      return;
    }

    const bool low_12 = (imm & 0xFFF) == imm;
    const bool high_12 = (imm & 0xFFF000) == imm;
    if (low_12 || high_12)
    {
      gpr.BindToRegister(d, d == b);
      CARRY_IF_NEEDED_COND(carry, common_arm64_sub_imm, common_arm64_subs_imm, gpr.R(d), gpr.R(b),
                           high_12 ? imm >> 12 : imm, high_12);
      if (carry)
        ComputeCarry();
      if (inst.Rc)
        ComputeRC0(gpr.R(d));
      return;
    }
  }

  if (gpr.IsImm(b, 0))
  {
    gpr.BindToRegister(d, d == a);
    CARRY_IF_NEEDED_COND(carry, common_arm64_neg, common_arm64_negs, gpr.R(d), gpr.R(a));
    if (carry)
      ComputeCarry();
    if (inst.Rc)
      ComputeRC0(gpr.R(d));
    return;
  }

  gpr.BindToRegister(d, d == a || d == b);

  // d = b - a
  CARRY_IF_NEEDED_COND(carry, common_arm64_sub, common_arm64_subs, gpr.R(d), gpr.R(b), gpr.R(a));
  if (carry)
    ComputeCarry();
  if (inst.Rc)
    ComputeRC0(gpr.R(d));
}

void JitArm64::subfzex(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  FALLBACK_IF(inst.OE);

  int a = inst.RA, d = inst.RD;

  if (gpr.IsImm(a) && HasConstantCarry())
  {
    const u32 imm = ~gpr.GetImm(a);
    const u32 carry = js.carryFlag == CarryFlag::ConstantTrue;
    gpr.SetImmediate(d, imm + carry);
    ComputeCarry(interp_helper_carry(imm, carry));
  }
  else if (gpr.IsImm(a, 0) && js.carryFlag == CarryFlag::InHostCarry)
  {
    gpr.BindToRegister(d, false);
    // RD = ~0 + carry = -1 + carry = carry ? 0 : -1
    // Note that CSETM sets the destination to -1 if the condition is true,
    // and 0 otherwise. Hence, the condition must be carry clear.
    common_arm64_csetm(&m_code.emit, gpr.R(d), CC_CC);
    // Carry remains unchanged.
  }
  else if (gpr.IsImm(a, 0xFFFFFFFF) && js.carryFlag == CarryFlag::InHostCarry)
  {
    gpr.BindToRegister(d, false);
    // RD = ~(-1) + carry = 0 + carry = carry ? 1 : 0
    common_arm64_cset(&m_code.emit, gpr.R(d), CC_CS);
    ComputeCarry(false);
  }
  else
  {
    gpr.BindToRegister(d, d == a);

    switch (js.carryFlag)
    {
    case CarryFlag::InPPCState:
    {
      {
        auto WA = gpr.GetScopedReg();
        common_arm64_ldrb(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_ca));
        common_arm64_mvn(&m_code.emit, gpr.R(d), gpr.R(a));
        CARRY_IF_NEEDED(common_arm64_add, common_arm64_adds, gpr.R(d), gpr.R(d), WA);
      }
      ComputeCarry();
      break;
    }
    case CarryFlag::InHostCarry:
    {
      CARRY_IF_NEEDED(common_arm64_sbc, common_arm64_sbcs, gpr.R(d), ARM64_REG_WZR, gpr.R(a));
      ComputeCarry();
      break;
    }
    case CarryFlag::ConstantTrue:
    {
      CARRY_IF_NEEDED(common_arm64_neg, common_arm64_negs, gpr.R(d), gpr.R(a));
      ComputeCarry();
      break;
    }
    case CarryFlag::ConstantFalse:
    {
      common_arm64_mvn(&m_code.emit, gpr.R(d), gpr.R(a));
      ComputeCarry(false);
      break;
    }
    }
  }

  if (inst.Rc)
    ComputeRC0(gpr.R(d));
}

void JitArm64::subfic(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);

  int a = inst.RA, d = inst.RD;
  s32 imm = inst.SIMM_16;

  const bool will_read = d == a;
  gpr.BindToRegister(d, will_read);
  ARM64Reg RD = gpr.R(d);

  if (imm == -1)
  {
    // d = -1 - a = ~a
    common_arm64_mvn(&m_code.emit, RD, gpr.R(a));
    // CA is always set in this case
    ComputeCarry(true);
  }
  else
  {
    const bool is_zero = imm == 0;

    // d = imm - a
    {
      Arm64GPRCache::ScopedARM64Reg WA(ARM64_REG_WZR);
      if (!is_zero)
      {
        WA = will_read ? gpr.GetScopedReg() : Arm64GPRCache::ScopedARM64Reg(RD);
        common_arm64_movi2r(&m_code.emit, WA, imm);
      }

      CARRY_IF_NEEDED(common_arm64_sub, common_arm64_subs, RD, WA, gpr.R(a));
    }

    ComputeCarry();
  }
}

void JitArm64::addex(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  FALLBACK_IF(inst.OE);

  bool mex = inst.SUBOP10 & 32;
  int a = inst.RA, b = inst.RB, d = inst.RD;

  if (gpr.IsImm(a) && (mex || gpr.IsImm(b)))
  {
    const u32 i = gpr.GetImm(a), j = mex ? -1 : gpr.GetImm(b);
    const u32 imm = i + j;
    const bool is_zero = imm == 0;
    const bool is_all_ones = imm == 0xFFFFFFFF;

    switch (js.carryFlag)
    {
    case CarryFlag::InPPCState:
    {
      gpr.BindToRegister(d, false);
      ARM64Reg RD = gpr.R(d);
      if (is_zero)
      {
        common_arm64_ldrb(&m_code.emit, ARM64_INDEX_UNSIGNED, RD, PPC_REG, PPCSTATE_OFF(xer_ca));
      }
      else
      {
        auto WA = gpr.GetScopedReg();
        common_arm64_ldrb(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_ca));
        common_arm64_addi2r(&m_code.emit, RD, WA, imm, RD);
      }
      break;
    }
    case CarryFlag::InHostCarry:
    {
      gpr.BindToRegister(d, false);
      ARM64Reg RD = gpr.R(d);
      if (is_zero)
      {
        // RD = 0 + carry = carry ? 1 : 0
        common_arm64_cset(&m_code.emit, RD, CC_CS);
      }
      else if (is_all_ones)
      {
        // RD = -1 + carry = carry ? 0 : -1
        // Note that CSETM sets the destination to -1 if the condition is true,
        // and 0 otherwise. Hence, the condition must be carry clear.
        common_arm64_csetm(&m_code.emit, RD, CC_CC);
      }
      else
      {
        common_arm64_movi2r(&m_code.emit, RD, imm);
        common_arm64_adc(&m_code.emit, RD, RD, ARM64_REG_WZR);
      }
      break;
    }
    case CarryFlag::ConstantTrue:
    {
      gpr.SetImmediate(d, imm + 1);
      break;
    }
    case CarryFlag::ConstantFalse:
    {
      gpr.SetImmediate(d, imm);
      break;
    }
    }

    const bool must_have_carry = interp_helper_carry(i, j);
    const bool might_have_carry = is_all_ones;

    if (must_have_carry)
    {
      ComputeCarry(true);
    }
    else if (might_have_carry)
    {
      // carry stays as it is
    }
    else
    {
      ComputeCarry(false);
    }
  }
  else
  {
    gpr.BindToRegister(d, d == a || d == b);
    {
      Arm64GPRCache::ScopedARM64Reg RB;
      if (mex)
      {
        RB = gpr.GetScopedReg();
        common_arm64_movi2r(&m_code.emit, RB, -1);
      }
      else
      {
        RB = gpr.R(b);
      }

      if (js.carryFlag == CarryFlag::ConstantFalse)
      {
        CARRY_IF_NEEDED(common_arm64_add, common_arm64_adds, gpr.R(d), gpr.R(a), RB);
      }
      else
      {
        LoadCarry();
        CARRY_IF_NEEDED(common_arm64_adc, common_arm64_adcs, gpr.R(d), gpr.R(a), RB);
      }
    }

    ComputeCarry();
  }

  if (inst.Rc)
    ComputeRC0(gpr.R(d));
}

void JitArm64::addcx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  FALLBACK_IF(inst.OE);

  int a = inst.RA, b = inst.RB, d = inst.RD;

  gpr.BindToRegister(d, d == a || d == b);
  CARRY_IF_NEEDED(common_arm64_add, common_arm64_adds, gpr.R(d), gpr.R(a), gpr.R(b));

  ComputeCarry();
  if (inst.Rc)
    ComputeRC0(gpr.R(d));
}

void JitArm64::divwux(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  FALLBACK_IF(inst.OE);

  int a = inst.RA, b = inst.RB, d = inst.RD;

  if (gpr.IsImm(b))
  {
    const u32 divisor = gpr.GetImm(b);

    if (divisor == 0)
    {
      gpr.SetImmediate(d, 0);
      if (inst.Rc)
        ComputeRC0(0);
    }
    else
    {
      const bool allocate_reg = d == a;
      gpr.BindToRegister(d, allocate_reg);

      ARM64Reg RD = gpr.R(d);
      ARM64Reg RA = gpr.R(a);

      if (MathUtil::IsPow2(divisor))
      {
        int shift = MathUtil::IntLog2(divisor);
        if (shift)
          common_arm64_lsr(&m_code.emit, RD, RA, shift);
        else if (d != a)
          common_arm64_mov(&m_code.emit, RD, RA);
      }
      else
      {
        UnsignedMagic m = UnsignedDivisionConstants(divisor);

        auto WI = allocate_reg ? gpr.GetScopedReg() : Arm64GPRCache::ScopedARM64Reg(RD);
        ARM64Reg XD = common_arm64_encode_reg_to_64(RD);

        common_arm64_movi2r(&m_code.emit, WI, m.multiplier);

        if (m.fast)
        {
          common_arm64_umull(&m_code.emit, XD, RA, WI);
        }
        else
        {
          common_arm64_umaddl(&m_code.emit, XD, RA, WI, common_arm64_encode_reg_to_64(WI));
        }

        common_arm64_lsr(&m_code.emit, XD, XD, 32 + m.shift);
      }

      if (inst.Rc)
        ComputeRC0(gpr.R(d));
    }
  }
  else
  {
    gpr.BindToRegister(d, d == a || d == b);

    // d = a / b
    common_arm64_udiv(&m_code.emit, gpr.R(d), gpr.R(a), gpr.R(b));

    if (inst.Rc)
      ComputeRC0(gpr.R(d));
  }
}

void JitArm64::divwx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  FALLBACK_IF(inst.OE);

  int a = inst.RA, b = inst.RB, d = inst.RD;

  if (gpr.IsImm(a, 0))
  {
    // Zero divided by anything is always zero
    gpr.SetImmediate(d, 0);
    if (inst.Rc)
      ComputeRC0(0);
  }
  else if (gpr.IsImm(a))
  {
    const u32 dividend = gpr.GetImm(a);

    gpr.BindToRegister(d, d == a || d == b);

    ARM64Reg RB = gpr.R(b);
    ARM64Reg RD = gpr.R(d);

    arm64_fixup_branch_t overflow1 = common_arm64_cbz(&m_code.emit, RB);
    arm64_fixup_branch_t overflow2;
    if (dividend == 0x80000000)
    {
      common_arm64_cmn_imm(&m_code.emit, RB, 1, false);
      overflow2 = common_arm64_b_cc(&m_code.emit, CC_EQ);
    }
    common_arm64_sdiv(&m_code.emit, RD, gpr.R(a), RB);
    arm64_fixup_branch_t done = common_arm64_b(&m_code.emit);

    common_arm64_set_jump_target(&m_code.emit, overflow1);
    if (dividend == 0x80000000)
      common_arm64_set_jump_target(&m_code.emit, overflow2);

    common_arm64_movi2r(&m_code.emit, RD, dividend & 0x80000000 ? 0xFFFFFFFF : 0);

    common_arm64_set_jump_target(&m_code.emit, done);

    if (inst.Rc)
      ComputeRC0(RD);
  }
  else if (gpr.IsImm(b))
  {
    const s32 divisor = s32(gpr.GetImm(b));

    const bool allocate_reg = a == d;
    gpr.BindToRegister(d, allocate_reg);

    // Handle 0, 1, and -1 explicitly
    if (divisor == 0)
    {
      common_arm64_asr(&m_code.emit, gpr.R(d), gpr.R(a), 31);
    }
    else if (divisor == 1)
    {
      if (d != a)
        common_arm64_mov(&m_code.emit, gpr.R(d), gpr.R(a));
    }
    else if (divisor == -1)
    {
      // Rd = (Ra == 0x80000000) ? 0xFFFFFFFF : -Ra
      common_arm64_negs(&m_code.emit, gpr.R(d), gpr.R(a));
      common_arm64_csinv(&m_code.emit, gpr.R(d), gpr.R(d), ARM64_REG_WZR, CCFlags::CC_VC);
    }
    else if (divisor == 2 || divisor == -2)
    {
      ARM64Reg RA = gpr.R(a);
      ARM64Reg RD = gpr.R(d);

      common_arm64_add_opt(&m_code.emit, RD, RA, RA,
                           common_arm64_arith_option_shift(RA, ARM64_SHIFT_LSR, 31));

      if (divisor < 0)
        common_arm64_neg_opt(&m_code.emit, RD, RD,
                             common_arm64_arith_option_shift(RD, ARM64_SHIFT_ASR, 1));
      else
        common_arm64_asr(&m_code.emit, RD, RD, 1);
    }
    else if (MathUtil::IsPow2(divisor) || MathUtil::IsPow2(-static_cast<s64>(divisor)))
    {
      const u32 abs_val = static_cast<u32>(std::abs(static_cast<s64>(divisor)));

      ARM64Reg RA = gpr.R(a);
      ARM64Reg RD = gpr.R(d);

      auto WA = allocate_reg ? gpr.GetScopedReg() : Arm64GPRCache::ScopedARM64Reg(RD);

      common_arm64_tst(&m_code.emit, RA, RA);
      common_arm64_addi2r(&m_code.emit, WA, RA, abs_val - 1, WA);
      common_arm64_csel(&m_code.emit, WA, RA, WA, CCFlags::CC_PL);

      if (divisor < 0)
        common_arm64_neg_opt(
            &m_code.emit, RD, WA,
            common_arm64_arith_option_shift(WA, ARM64_SHIFT_ASR, MathUtil::IntLog2(abs_val)));
      else
        common_arm64_asr(&m_code.emit, RD, WA, MathUtil::IntLog2(abs_val));
    }
    else
    {
      // Optimize signed 32-bit integer division by a constant
      SignedMagic m = SignedDivisionConstants(divisor);

      ARM64Reg RD = gpr.R(d);
      auto WA = gpr.GetScopedReg();
      auto WB = allocate_reg ? gpr.GetScopedReg() : Arm64GPRCache::ScopedARM64Reg(RD);

      ARM64Reg XD = common_arm64_encode_reg_to_64(RD);
      ARM64Reg XA = common_arm64_encode_reg_to_64(WA);
      ARM64Reg XB = common_arm64_encode_reg_to_64(WB);

      common_arm64_sxtw(&m_code.emit, XA, gpr.R(a));
      common_arm64_movi2r(&m_code.emit, XB, s64(m.multiplier));

      if (divisor > 0 && m.multiplier < 0)
      {
        common_arm64_mul(&m_code.emit, XD, XA, XB);
        common_arm64_add_opt(&m_code.emit, XD, XA, XD,
                             common_arm64_arith_option_shift(XD, ARM64_SHIFT_LSR, 32));
        common_arm64_lsr(&m_code.emit, WA, WA, 31);
        common_arm64_add_opt(&m_code.emit, RD, WA, RD,
                             common_arm64_arith_option_shift(RD, ARM64_SHIFT_ASR, m.shift));
      }
      else if (divisor < 0 && m.multiplier > 0)
      {
        common_arm64_mneg(&m_code.emit, XD, XA, XB);
        common_arm64_add_opt(&m_code.emit, XA, XD, XA,
                             common_arm64_arith_option_shift(XA, ARM64_SHIFT_LSR, 32));
        common_arm64_lsr(&m_code.emit, RD, WA, 31);
        common_arm64_add_opt(&m_code.emit, RD, RD, WA,
                             common_arm64_arith_option_shift(WA, ARM64_SHIFT_ASR, m.shift));
      }
      else if (m.multiplier > 0)
      {
        common_arm64_mul(&m_code.emit, XD, XA, XB);
        common_arm64_asr(&m_code.emit, XD, XD, 32 + m.shift);
        common_arm64_add_opt(&m_code.emit, RD, RD, WA,
                             common_arm64_arith_option_shift(WA, ARM64_SHIFT_LSR, 31));
      }
      else
      {
        common_arm64_mul(&m_code.emit, XD, XA, XB);
        common_arm64_lsr(&m_code.emit, XA, XD, 63);
        common_arm64_asr(&m_code.emit, XD, XD, 32 + m.shift);
        common_arm64_add(&m_code.emit, RD, WA, RD);
      }
    }

    if (inst.Rc)
      ComputeRC0(gpr.R(d));
  }
  else
  {
    FlushCarry();

    gpr.BindToRegister(d, d == a || d == b);

    ARM64Reg RA = gpr.R(a);
    ARM64Reg RB = gpr.R(b);
    ARM64Reg RD = gpr.R(d);

    arm64_fixup_branch_t overflow1 = common_arm64_cbz(&m_code.emit, RB);
    common_arm64_negs(&m_code.emit, ARM64_REG_WZR, RA);    // Is RA 0x80000000?
    common_arm64_ccmn_imm(&m_code.emit, RB, 1, 0, CC_VS);  // Is RB -1?
    arm64_fixup_branch_t overflow2 = common_arm64_b_cc(&m_code.emit, CC_EQ);
    common_arm64_sdiv(&m_code.emit, RD, RA, RB);
    arm64_fixup_branch_t done = common_arm64_b(&m_code.emit);

    common_arm64_set_jump_target(&m_code.emit, overflow1);
    common_arm64_set_jump_target(&m_code.emit, overflow2);

    common_arm64_asr(&m_code.emit, RD, RA, 31);

    common_arm64_set_jump_target(&m_code.emit, done);

    if (inst.Rc)
      ComputeRC0(RD);
  }
}

void JitArm64::slwx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);

  int a = inst.RA, b = inst.RB, s = inst.RS;

  if (gpr.IsImm(b))
  {
    u32 i = gpr.GetImm(b);
    if (i & 0x20)
    {
      gpr.SetImmediate(a, 0);
      if (inst.Rc)
        ComputeRC0(0);
    }
    else
    {
      gpr.BindToRegister(a, a == s);
      common_arm64_lsl(&m_code.emit, gpr.R(a), gpr.R(s), i & 0x1F);
      if (inst.Rc)
        ComputeRC0(gpr.R(a));
    }
  }
  else
  {
    gpr.BindToRegister(a, a == b || a == s);

    // On PowerPC, shifting a 32-bit register by an amount from 32 to 63 results in 0.
    // We emulate this by using a 64-bit operation and then discarding the top 32 bits.
    common_arm64_lslv(&m_code.emit, common_arm64_encode_reg_to_64(gpr.R(a)),
                      common_arm64_encode_reg_to_64(gpr.R(s)),
                      common_arm64_encode_reg_to_64(gpr.R(b)));
    if (inst.Rc)
      ComputeRC0(gpr.R(a));
    common_arm64_mov(&m_code.emit, gpr.R(a), gpr.R(a));
  }
}

void JitArm64::srwx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);

  int a = inst.RA, b = inst.RB, s = inst.RS;

  if (gpr.IsImm(b))
  {
    u32 amount = gpr.GetImm(b);
    if (amount & 0x20)
    {
      gpr.SetImmediate(a, 0);
      if (inst.Rc)
        ComputeRC0(0);
    }
    else
    {
      gpr.BindToRegister(a, a == s);
      common_arm64_lsr(&m_code.emit, gpr.R(a), gpr.R(s), amount & 0x1F);
      if (inst.Rc)
        ComputeRC0(gpr.R(a));
    }
  }
  else
  {
    gpr.BindToRegister(a, a == b || a == s);

    common_arm64_lsrv(&m_code.emit, common_arm64_encode_reg_to_64(gpr.R(a)),
                      common_arm64_encode_reg_to_64(gpr.R(s)),
                      common_arm64_encode_reg_to_64(gpr.R(b)));

    if (inst.Rc)
      ComputeRC0(gpr.R(a));
  }
}

void JitArm64::srawx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);

  int a = inst.RA, b = inst.RB, s = inst.RS;

  if (gpr.IsImm(b))
  {
    int amount = gpr.GetImm(b);

    bool special = amount & 0x20;
    amount &= 0x1f;

    if (special)
    {
      gpr.BindToRegister(a, a == s);

      if (js.op->wantsCA)
      {
        // Set the carry flag to the sign bit of s
        common_arm64_cmn(&m_code.emit, gpr.R(s), gpr.R(s));
        ComputeCarry();
      }

      common_arm64_asr(&m_code.emit, gpr.R(a), gpr.R(s), 31);
    }
    else if (amount == 0)
    {
      if (a != s)
      {
        gpr.BindToRegister(a, false);

        common_arm64_mov(&m_code.emit, gpr.R(a), gpr.R(s));
      }

      ComputeCarry(false);
    }
    else if (!js.op->wantsCA)
    {
      gpr.BindToRegister(a, a == s);

      common_arm64_asr(&m_code.emit, gpr.R(a), gpr.R(s), amount);
    }
    else
    {
      gpr.BindToRegister(a, a == s);
      auto WA = gpr.GetScopedReg();

      if (a != s)
      {
        common_arm64_asr(&m_code.emit, gpr.R(a), gpr.R(s), amount);

        // To compute the PPC carry flag, we do the following:
        // 1. Take the bits which were shifted out, and create a temporary where they are in the
        //    most significant positions (followed by zeroes).
        // 2. Bitwise AND this temporary with the result of ASR. (Each bit which was shifted out
        //    gets ANDed with a copy of the sign bit.)
        // 3. Set the carry to the inverse of the Z flag. (The carry is set iff the sign bit was 1
        //    and at least one of the bits which were shifted out were 1.)
        common_arm64_tst_opt(
            &m_code.emit, gpr.R(a), gpr.R(s),
            common_arm64_arith_option_shift(gpr.R(s), ARM64_SHIFT_LSL, 32 - amount));
      }
      else
      {
        // TODO: If we implement register renaming, we can use the above approach for a == s too

        common_arm64_lsl(&m_code.emit, WA, gpr.R(s), 32 - amount);
        common_arm64_asr(&m_code.emit, gpr.R(a), gpr.R(s), amount);
        common_arm64_tst(&m_code.emit, WA, gpr.R(a));
      }

      common_arm64_cset(&m_code.emit, WA, CC_NEQ);
      ComputeCarry(WA);
    }
  }
  else
  {
    const bool will_read = a == b || a == s;
    gpr.BindToRegister(a, will_read);

    auto WA =
        will_read || js.op->wantsCA ? gpr.GetScopedReg() : Arm64GPRCache::ScopedARM64Reg(gpr.R(a));

    common_arm64_lsl(&m_code.emit, common_arm64_encode_reg_to_64(WA),
                     common_arm64_encode_reg_to_64(gpr.R(s)), 32);
    common_arm64_asrv(&m_code.emit, common_arm64_encode_reg_to_64(WA),
                      common_arm64_encode_reg_to_64(WA), common_arm64_encode_reg_to_64(gpr.R(b)));
    common_arm64_lsr(&m_code.emit, common_arm64_encode_reg_to_64(gpr.R(a)),
                     common_arm64_encode_reg_to_64(WA), 32);

    if (js.op->wantsCA)
    {
      common_arm64_tst(&m_code.emit, gpr.R(a), WA);
      common_arm64_cset(&m_code.emit, WA, CC_NEQ);
      ComputeCarry(WA);
    }
  }

  if (inst.Rc)
    ComputeRC0(gpr.R(a));
}

void JitArm64::rlwimix(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);

  const int a = inst.RA, s = inst.RS;
  const u32 mask = MakeRotationMask(inst.MB, inst.ME);

  const u32 lsb = 31 - inst.ME;
  const u32 width = inst.ME - inst.MB + 1;
  const u32 rot_dist = inst.SH ? 32 - inst.SH : 0;

  if (mask == 0 || (a == s && inst.SH == 0))
  {
    // Do Nothing
  }
  else if (mask == 0xFFFFFFFF)
  {
    if (inst.SH || a != s)
      gpr.BindToRegister(a, a == s);

    if (inst.SH)
      common_arm64_ror(&m_code.emit, gpr.R(a), gpr.R(s), rot_dist);
    else if (a != s)
      common_arm64_mov(&m_code.emit, gpr.R(a), gpr.R(s));
  }
  else if (lsb == 0 && inst.MB <= inst.ME && rot_dist + width <= 32)
  {
    // Destination is in least significant position
    // No mask inversion
    // Source field pre-rotation is contiguous
    gpr.BindToRegister(a, true);
    common_arm64_bfxil(&m_code.emit, gpr.R(a), gpr.R(s), rot_dist, width);
  }
  else if (inst.SH == 0 && inst.MB <= inst.ME)
  {
    // No rotation
    // No mask inversion
    gpr.BindToRegister(a, true);
    auto WA = gpr.GetScopedReg();
    common_arm64_ubfx(&m_code.emit, WA, gpr.R(s), lsb, width);
    common_arm64_bfi(&m_code.emit, gpr.R(a), WA, lsb, width);
  }
  else if (inst.SH && inst.MB <= inst.ME)
  {
    // No mask inversion
    gpr.BindToRegister(a, true);
    if ((rot_dist + lsb) % 32 == 0)
    {
      common_arm64_bfi(&m_code.emit, gpr.R(a), gpr.R(s), lsb, width);
    }
    else
    {
      auto WA = gpr.GetScopedReg();
      common_arm64_ror(&m_code.emit, WA, gpr.R(s), (rot_dist + lsb) % 32);
      common_arm64_bfi(&m_code.emit, gpr.R(a), WA, lsb, width);
    }
  }
  else
  {
    gpr.BindToRegister(a, true);
    ARM64Reg RA = gpr.R(a);
    auto WA = gpr.GetScopedReg();
    const u32 inverted_mask = ~mask;

    common_arm64_and_imm(&m_code.emit, WA, gpr.R(s),
                         common_arm64_logical_imm(std::rotl(mask, rot_dist), ARM64_GPR_B32));
    common_arm64_and_imm(&m_code.emit, RA, RA,
                         common_arm64_logical_imm(inverted_mask, ARM64_GPR_B32));
    common_arm64_orr_opt(&m_code.emit, RA, RA, WA,
                         common_arm64_arith_option_shift(WA, ARM64_SHIFT_ROR, rot_dist));
  }

  if (inst.Rc)
    ComputeRC0(gpr.R(a));
}
