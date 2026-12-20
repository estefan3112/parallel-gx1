// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/Jit64/Jit.h"

#include <bit>
#include <limits>

#include "Common/Assert.h"
#include "Common/CPUDetect.h"
#include "Common/CommonTypes.h"
#include "Common/MathUtil.h"
#include "Common/SmallVector.h"
#include "Common/x64Emitter.h"

#include "Core/PowerPC/ConditionRegister.h"
#include "Core/PowerPC/Interpreter/ExceptionUtils.h"
#include "Core/PowerPC/Jit64/RegCache/JitRegCache.h"
#include "Core/PowerPC/Jit64Common/Jit64PowerPCState.h"
#include "Core/PowerPC/JitCommon/DivUtils.h"
#include "Core/PowerPC/PPCAnalyst.h"

using namespace JitCommon;

void Jit64::GenerateConstantOverflow(s64 val)
{
  GenerateConstantOverflow(val > std::numeric_limits<s32>::max() ||
                           val < std::numeric_limits<s32>::min());
}

void Jit64::GenerateConstantOverflow(bool overflow)
{
  if (overflow)
  {
    // XER[OV/SO] = 1
    common_x64_mov(&m_code.emit, 8, PPCSTATE(xer_so_ov),
                   common_x64_imm8(XER_OV_MASK | XER_SO_MASK));
  }
  else
  {
    // XER[OV] = 0
    common_x64_and(&m_code.emit, 8, PPCSTATE(xer_so_ov), common_x64_imm8(~XER_OV_MASK));
  }
}

// We could do overflow branchlessly, but unlike carry it seems to be quite a bit rarer.
void Jit64::GenerateOverflow(CCFlags cond)
{
  x64_fixup_branch_t jno = common_x64_j_cc(&m_code.emit, cond, X64_JUMP_SHORT);
  // XER[OV/SO] = 1
  common_x64_mov(&m_code.emit, 8, PPCSTATE(xer_so_ov), common_x64_imm8(XER_OV_MASK | XER_SO_MASK));
  x64_fixup_branch_t exit = common_x64_j(&m_code.emit, X64_JUMP_SHORT);
  common_x64_set_jump_target(&m_code.emit, jno);
  // XER[OV] = 0
  // We need to do this without modifying flags so as not to break stuff that assumes flags
  // aren't clobbered (carry, branch merging): speed doesn't really matter here (this is really
  // rare).
  static const u8 ovtable[4] = {0, 0, XER_SO_MASK, XER_SO_MASK};
  common_x64_movzx(&m_code.emit, 32, 8, RSCRATCH, PPCSTATE(xer_so_ov));
  common_x64_lea(&m_code.emit, 64, RSCRATCH2, MConst(ovtable));
  common_x64_mov(&m_code.emit, 8, common_x64_r(RSCRATCH), common_x64_mreg_sum(RSCRATCH, RSCRATCH2));
  common_x64_mov(&m_code.emit, 8, PPCSTATE(xer_so_ov), common_x64_r(RSCRATCH));
  common_x64_set_jump_target(&m_code.emit, exit);
}

void Jit64::FinalizeCarry(CCFlags cond)
{
  js.carryFlag = CarryFlag::InPPCState;
  if (js.op->wantsCA)
  {
    // Not actually merging instructions, but the effect is equivalent (we can't have
    // breakpoints/etc in between).
    if (CanMergeNextInstructions(1) && js.op[1].wantsCAInFlags)
    {
      if (cond == CC_C)
      {
        js.carryFlag = CarryFlag::InHostCarry;
      }
      else if (cond == CC_NC)
      {
        js.carryFlag = CarryFlag::InHostCarryInverted;
      }
      else
      {
        // convert the condition to a carry flag (is there a better way?)
        common_x64_setcc(&m_code.emit, cond, common_x64_r(RSCRATCH));
        common_x64_shr(&m_code.emit, 8, common_x64_r(RSCRATCH), common_x64_imm8(1));
        js.carryFlag = CarryFlag::InHostCarry;
      }
      m_code.emit.flags_locked = true;
    }
    else
    {
      JitSetCAIf(cond);
    }
  }
}

// Unconditional version
void Jit64::FinalizeCarry(bool ca)
{
  js.carryFlag = CarryFlag::InPPCState;
  if (js.op->wantsCA)
  {
    if (CanMergeNextInstructions(1) && js.op[1].wantsCAInFlags)
    {
      if (ca)
        common_x64_stc(&m_code.emit);
      else
        common_x64_clc(&m_code.emit);
      m_code.emit.flags_locked = true;
      js.carryFlag = CarryFlag::InHostCarry;
    }
    else if (ca)
    {
      JitSetCA();
    }
    else
    {
      JitClearCA();
    }
  }
}

void Jit64::FinalizeCarryOverflow(bool oe, bool inv)
{
  if (oe)
  {
    GenerateOverflow();
  }
  // Do carry
  FinalizeCarry(inv ? CC_NC : CC_C);
}

void Jit64::FlushCarry()
{
  switch (js.carryFlag)
  {
  case CarryFlag::InPPCState:
    break;
  case CarryFlag::InHostCarry:
    JitSetCAIf(CC_C);
    m_code.emit.flags_locked = false;
    break;
  case CarryFlag::InHostCarryInverted:
    JitSetCAIf(CC_NC);
    m_code.emit.flags_locked = false;
    break;
  }

  js.carryFlag = CarryFlag::InPPCState;
}

// Be careful; only set needs_test to false if we can be absolutely sure flags don't need
// to be recalculated and haven't been clobbered. Keep in mind not all instructions set
// sufficient flags -- for example, the flags from SHL/SHR are *not* sufficient for LT/GT
// branches, only EQ.
// The flags from any instruction that may set OF (such as ADD/SUB) can not be used for
// LT/GT either.
void Jit64::ComputeRC(preg_t preg, bool needs_test, bool needs_sext)
{
  RCOpArg arg = gpr.Use(preg, RCMode::Read);
  RegCache::Realize(arg);

  if (arg.IsImm())
  {
    const s32 value = arg.SImm32();
    arg.Unlock();
    FinalizeImmediateRC(value);
    return;
  }
  else if (needs_sext)
  {
    common_x64_movsx(&m_code.emit, 64, 32, RSCRATCH, arg);
    common_x64_mov(&m_code.emit, 64, PPCSTATE_CR(0), common_x64_r(RSCRATCH));
  }
  else
  {
    common_x64_mov(&m_code.emit, 64, PPCSTATE_CR(0), arg);
  }

  if (CheckMergedBranch(0))
  {
    // If the output operand to the cmp/rc op we're merging with the branch isn't used anymore, it'd
    // be better to flush it here so that we don't have to flush it on both sides of the branch.
    // The flush is before the TEST so that it can macro-op fusion with the conditional branch.
    gpr.Flush(~js.op->gprWillBeWritten & js.op->regsOut, RegCache::FlushMode::Undirty);
    if (needs_test)
      common_x64_test(&m_code.emit, 32, arg, arg);

    arg.Unlock();
    DoMergedBranchCondition();
  }
}

void Jit64::FinalizeImmediateRC(s32 value)
{
  common_x64_mov(&m_code.emit, 64, PPCSTATE_CR(0), common_x64_imm32(value));

  if (CheckMergedBranch(0))
    DoMergedBranchImmediate(value);
}

// we can't do this optimization in the emitter because MOVZX and AND have different effects on
// flags.
void Jit64::AndWithMask(X64Reg reg, u32 mask)
{
  if (mask == 0xffffffff)
    return;

  if (mask == 0)
    common_x64_xor(&m_code.emit, 32, common_x64_r(reg), common_x64_r(reg));
  else if (mask == 0xff)
    common_x64_movzx(&m_code.emit, 32, 8, reg, common_x64_r(reg));
  else if (mask == 0xffff)
    common_x64_movzx(&m_code.emit, 32, 16, reg, common_x64_r(reg));
  else
    common_x64_and(&m_code.emit, 32, common_x64_r(reg), common_x64_imm32(mask));
}

void Jit64::RotateLeft(int bits, X64Reg regOp, const x64_oparg_t& arg, u8 rotate)
{
  const bool is_same_reg = common_x64_oparg_is_simple_reg_eq(arg, regOp);

  if (cpu_info.bBMI2 && !is_same_reg && rotate != 0)
  {
    common_x64_rorx(&m_code.emit, bits, regOp, arg, bits - rotate);
    return;
  }

  if (!is_same_reg)
  {
    common_x64_mov(&m_code.emit, bits, common_x64_r(regOp), arg);
  }

  if (rotate != 0)
  {
    common_x64_rol(&m_code.emit, bits, common_x64_r(regOp), common_x64_imm8(rotate));
  }
}

// Following static functions are used in conjunction with regimmop
static u32 Add(u32 a, u32 b)
{
  return a + b;
}

static u32 Or(u32 a, u32 b)
{
  return a | b;
}

static u32 And(u32 a, u32 b)
{
  return a & b;
}

static u32 Xor(u32 a, u32 b)
{
  return a ^ b;
}

void Jit64::regimmop(int d, int a, bool binary, u32 value, Operation doop, enum x64_normal_op op,
                     bool Rc, bool carry)
{
  bool needs_test = doop == Add;
  // Be careful; addic treats r0 as r0, but addi treats r0 as zero.
  if (a || binary || carry)
  {
    carry &= js.op->wantsCA;
    RCOpArg Ra = gpr.Use(a, RCMode::Read);
    RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
    RegCache::Realize(Ra, Rd);
    if (doop == Add && Ra.IsSimpleReg() && !carry && d != a)
    {
      common_x64_lea(&m_code.emit, 32, Rd, common_x64_mdisp(Ra.GetSimpleReg(), value));
    }
    else
    {
      if (d != a)
        common_x64_mov(&m_code.emit, 32, Rd, Ra);
      common_x64_write_normal_op(
          &m_code.emit, 32, op, Rd,
          common_x64_imm32(value));  // m_GPR[d] = m_GPR[_inst.RA] + _inst.SIMM_16;
    }
    if (carry)
      FinalizeCarry(CC_C);
  }
  else if (doop == Add)
  {
    // a == 0, which for these instructions imply value = 0
    gpr.SetImmediate32(d, value);
  }
  else
  {
    ASSERT_MSG(DYNA_REC, 0, "WTF regimmop");
  }
  if (Rc)
    ComputeRC(d, needs_test, doop != And || (value & 0x80000000));
}

void Jit64::reg_imm(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  u32 d = inst.RD, a = inst.RA, s = inst.RS;
  switch (inst.OPCD)
  {
  case 14:  // addi
    // occasionally used as MOV
    if (a != 0 && d != a && inst.SIMM_16 == 0)
    {
      RCOpArg Ra = gpr.Use(a, RCMode::Read);
      RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
      RegCache::Realize(Ra, Rd);
      common_x64_mov(&m_code.emit, 32, Rd, Ra);
    }
    else
    {
      regimmop(d, a, false, (u32)(s32)inst.SIMM_16, Add, X64_NORMAL_ADD);  // addi
    }
    break;
  case 15:  // addis
    regimmop(d, a, false, (u32)inst.SIMM_16 << 16, Add, X64_NORMAL_ADD);
    break;
  case 24:  // ori
  case 25:  // oris
  {
    const u32 immediate = inst.OPCD == 24 ? inst.UIMM : inst.UIMM << 16;
    regimmop(a, s, true, immediate, Or, X64_NORMAL_OR);
    break;
  }
  case 28:  // andi
    regimmop(a, s, true, inst.UIMM, And, X64_NORMAL_AND, true);
    break;
  case 29:  // andis
    regimmop(a, s, true, inst.UIMM << 16, And, X64_NORMAL_AND, true);
    break;
  case 26:  // xori
  case 27:  // xoris
  {
    const u32 immediate = inst.OPCD == 26 ? inst.UIMM : inst.UIMM << 16;
    regimmop(a, s, true, immediate, Xor, X64_NORMAL_XOR, false);
    break;
  }
  case 12:  // addic
    regimmop(d, a, false, (u32)(s32)inst.SIMM_16, Add, X64_NORMAL_ADD, false, true);
    break;
  case 13:  // addic_rc
    regimmop(d, a, true, (u32)(s32)inst.SIMM_16, Add, X64_NORMAL_ADD, true, true);
    break;
  default:
    FALLBACK_IF(true);
  }
}

bool Jit64::CheckMergedBranch(u32 crf) const
{
  if (!analyzer.HasOption(PPCAnalyst::PPCAnalyzer::OPTION_BRANCH_MERGE))
    return false;

  if (!CanMergeNextInstructions(1))
    return false;

  const UGeckoInstruction& next = js.op[1].inst;
  return (((next.OPCD == 16 /* bcx */) ||
           ((next.OPCD == 19) && (next.SUBOP10 == 528) /* bcctrx */) ||
           ((next.OPCD == 19) && (next.SUBOP10 == 16) /* bclrx */)) &&
          (next.BO & BO_DONT_DECREMENT_FLAG) && !(next.BO & BO_DONT_CHECK_CONDITION) &&
          static_cast<u32>(next.BI >> 2) == crf);
}

void Jit64::DoMergedBranch()
{
  // Code that handles successful PPC branching.
  const UGeckoInstruction& next = js.op[1].inst;
  const u32 nextPC = js.op[1].address;

  if (js.op[1].branchIsIdleLoop)
  {
    if (next.LK)
      common_x64_mov(&m_code.emit, 32, PPCSTATE_SPR(SPR_LR), common_x64_imm32(nextPC + 4));

    const u32 destination = js.op[1].branchTo;
    WriteIdleExit(destination);
  }
  else if (next.OPCD == 16)  // bcx
  {
    if (next.LK)
      common_x64_mov(&m_code.emit, 32, PPCSTATE_SPR(SPR_LR), common_x64_imm32(nextPC + 4));

    const u32 destination = js.op[1].branchTo;
    WriteExit(destination, next.LK, nextPC + 4);
  }
  else if ((next.OPCD == 19) && (next.SUBOP10 == 528))  // bcctrx
  {
    if (next.LK)
      common_x64_mov(&m_code.emit, 32, PPCSTATE_SPR(SPR_LR), common_x64_imm32(nextPC + 4));
    common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), PPCSTATE_SPR(SPR_CTR));
    common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(0xFFFFFFFC));
    WriteExitDestInRSCRATCH(next.LK, nextPC + 4);
  }
  else if ((next.OPCD == 19) && (next.SUBOP10 == 16))  // bclrx
  {
    common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), PPCSTATE_SPR(SPR_LR));
    if (!m_enable_blr_optimization)
      common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(0xFFFFFFFC));
    if (next.LK)
      common_x64_mov(&m_code.emit, 32, PPCSTATE_SPR(SPR_LR), common_x64_imm32(nextPC + 4));
    WriteBLRExit();
  }
  else
  {
    PanicAlert("WTF invalid branch");
  }
}

void Jit64::DoMergedBranchCondition()
{
  js.downcountAmount++;
  js.skipInstructions = 1;
  const UGeckoInstruction& next = js.op[1].inst;
  int test_bit = 3 - (next.BI & 3);
  bool condition = !!(next.BO & BO_BRANCH_IF_TRUE);
  const u32 nextPC = js.op[1].address;

  DEBUG_ASSERT(gpr.IsAllUnlocked());

  x64_fixup_branch_t pDontBranch;
  switch (test_bit)
  {
  case PowerPC::CR_LT_BIT:
    // Test < 0, so jump over if >= 0.
    pDontBranch = common_x64_j_cc(&m_code.emit, condition ? CC_GE : CC_L, X64_JUMP_NEAR);
    break;
  case PowerPC::CR_GT_BIT:
    // Test > 0, so jump over if <= 0.
    pDontBranch = common_x64_j_cc(&m_code.emit, condition ? CC_LE : CC_G, X64_JUMP_NEAR);
    break;
  case PowerPC::CR_EQ_BIT:
    // Test = 0, so jump over if != 0.
    pDontBranch = common_x64_j_cc(&m_code.emit, condition ? CC_NE : CC_E, X64_JUMP_NEAR);
    break;
  case PowerPC::CR_SO_BIT:
    // SO bit, do not branch (we don't emulate SO for cmp).
    pDontBranch = common_x64_j(&m_code.emit, X64_JUMP_NEAR);
    break;
  }

  {
    RCForkGuard gpr_guard = gpr.Fork();
    RCForkGuard fpr_guard = fpr.Fork();

    gpr.Flush();
    fpr.Flush();

    DoMergedBranch();
  }

  common_x64_set_jump_target(&m_code.emit, pDontBranch);

  if (!analyzer.HasOption(PPCAnalyst::PPCAnalyzer::OPTION_CONDITIONAL_CONTINUE))
  {
    gpr.Flush();
    fpr.Flush();
    WriteExit(nextPC + 4);
  }
}

void Jit64::DoMergedBranchImmediate(s64 val)
{
  js.downcountAmount++;
  js.skipInstructions = 1;
  const UGeckoInstruction& next = js.op[1].inst;
  int test_bit = 3 - (next.BI & 3);
  bool condition = !!(next.BO & BO_BRANCH_IF_TRUE);
  const u32 nextPC = js.op[1].address;

  DEBUG_ASSERT(gpr.IsAllUnlocked());

  bool branch = false;
  switch (test_bit)
  {
  case PowerPC::CR_LT_BIT:
    branch = condition ? val < 0 : val >= 0;
    break;
  case PowerPC::CR_GT_BIT:
    branch = condition ? val > 0 : val <= 0;
    break;
  case PowerPC::CR_EQ_BIT:
    branch = condition ? val == 0 : val != 0;
    break;
  case PowerPC::CR_SO_BIT:
    // SO bit, do not branch (we don't emulate SO for cmp).
    break;
  }

  if (branch)
  {
    gpr.Flush();
    fpr.Flush();
    DoMergedBranch();
  }
  else if (!analyzer.HasOption(PPCAnalyst::PPCAnalyzer::OPTION_CONDITIONAL_CONTINUE))
  {
    gpr.Flush();
    fpr.Flush();
    WriteExit(nextPC + 4);
  }
}

void Jit64::cmpXX(UGeckoInstruction inst)
{
  // USES_CR
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  int a = inst.RA;
  int b = inst.RB;
  u32 crf = inst.CRFD;
  bool merge_branch = CheckMergedBranch(crf);

  bool signedCompare = false;
  // the comparand, when it is known now
  bool has_imm_comparand = false;
  u32 imm_comparand = 0;
  switch (inst.OPCD)
  {
  // cmp / cmpl
  case 31:
    signedCompare = (inst.SUBOP10 == 0);
    if (gpr.IsImm(b))
    {
      has_imm_comparand = true;
      imm_comparand = gpr.Imm32(b);
    }
    break;

  // cmpli
  case 10:
    signedCompare = false;
    has_imm_comparand = true;
    imm_comparand = u32(inst.UIMM);
    break;

  // cmpi
  case 11:
    signedCompare = true;
    has_imm_comparand = true;
    imm_comparand = u32(s32(s16(inst.UIMM)));
    break;

  default:
    PanicAlert("cmpXX");
  }

  if (gpr.IsImm(a) && has_imm_comparand)
  {
    // Both registers contain immediate values, so we can pre-compile the compare result
    s64 compareResult = signedCompare ? s64(gpr.SImm32(a)) - s64(s32(imm_comparand)) :
                                        u64(gpr.Imm32(a)) - u64(imm_comparand);
    if (compareResult == (s32)compareResult)
    {
      common_x64_mov(&m_code.emit, 64, PPCSTATE_CR(crf), common_x64_imm32((u32)compareResult));
    }
    else
    {
      common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH), common_x64_imm64(compareResult));
      common_x64_mov(&m_code.emit, 64, PPCSTATE_CR(crf), common_x64_r(RSCRATCH));
    }

    if (merge_branch)
      DoMergedBranchImmediate(compareResult);

    return;
  }

  if (!gpr.IsImm(a) && !signedCompare && has_imm_comparand && imm_comparand == 0)
  {
    RCX64Reg Ra = gpr.Bind(a, RCMode::Read);
    RegCache::Realize(Ra);

    common_x64_mov(&m_code.emit, 64, PPCSTATE_CR(crf), Ra);
    if (merge_branch)
    {
      common_x64_test(&m_code.emit, 64, Ra, Ra);
      RegCache::Unlock(Ra);
      DoMergedBranchCondition();
    }
    return;
  }

  const bool comparand_needs_reg =
      !signedCompare && has_imm_comparand && (imm_comparand & 0x80000000U) != 0;

  RCOpArg Rb;
  x64_oparg_t comparand = {};
  if (inst.OPCD != 31)
  {
    // The comparand is from the instruction encoding, so we can't get it from the register cache.
    comparand = common_x64_imm32(imm_comparand);
  }
  else if (signedCompare && has_imm_comparand)
  {
    // Asking the register cache for the comparand might give us a register, but we prefer an imm.
    comparand = common_x64_imm32(imm_comparand);
  }
  else if (!has_imm_comparand || imm_comparand != 0)
  {
    // Ask the register cache for the comparand. We prefer getting a register,
    // but may also accept imm or memory depending on the circumstances.
    Rb = signedCompare ?
             gpr.Use(b, RCMode::Read) :
             (comparand_needs_reg ? gpr.Bind(b, RCMode::Read) : gpr.BindOrImm(b, RCMode::Read));
    RegCache::Realize(Rb);
    comparand = Rb;
  }

  const X64Reg input = RSCRATCH;
  if (gpr.IsImm(a))
  {
    if (signedCompare)
      common_x64_mov(&m_code.emit, 64, common_x64_r(input), common_x64_imm32(gpr.SImm32(a)));
    else
      common_x64_mov(&m_code.emit, 32, common_x64_r(input), common_x64_imm32(gpr.Imm32(a)));
  }
  else
  {
    RCOpArg Ra = gpr.Use(a, RCMode::Read);
    RegCache::Realize(Ra);
    if (signedCompare)
      common_x64_movsx(&m_code.emit, 64, 32, input, Ra);
    else
      common_x64_movzx(&m_code.emit, 64, 32, input, Ra);
  }

  if (has_imm_comparand && imm_comparand == 0)
  {
    common_x64_mov(&m_code.emit, 64, PPCSTATE_CR(crf), common_x64_r(input));
    // Place the comparison next to the branch for macro-op fusion
    if (merge_branch)
      common_x64_test(&m_code.emit, 64, common_x64_r(input), common_x64_r(input));
  }
  else
  {
    if (common_x64_oparg_is_imm(comparand))
    {
      if (comparand_needs_reg)
      {
        // sign extension will ruin this, so store it in a register
        common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH2), comparand);
        comparand = common_x64_r(RSCRATCH2);
      }
    }
    else
    {
      if (signedCompare)
      {
        common_x64_movsx(&m_code.emit, 64, 32, RSCRATCH2, comparand);
        comparand = common_x64_r(RSCRATCH2);
      }
    }

    common_x64_sub(&m_code.emit, 64, common_x64_r(input), comparand);
    common_x64_mov(&m_code.emit, 64, PPCSTATE_CR(crf), common_x64_r(input));
  }

  if (merge_branch)
  {
    RegCache::Unlock(Rb);
    DoMergedBranchCondition();
  }
}

void Jit64::boolX(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  int a = inst.RA, s = inst.RS, b = inst.RB;
  bool needs_test = false;
  DEBUG_ASSERT_MSG(DYNA_REC, inst.OPCD == 31, "Invalid boolX");

  if (gpr.IsImm(s) || gpr.IsImm(b))
  {
    const int i = gpr.IsImm(s) ? s : b;
    const int j = gpr.IsImm(s) ? b : s;
    u32 imm = gpr.Imm32(i);

    bool complement_b = (inst.SUBOP10 == 60 /* andcx */) || (inst.SUBOP10 == 412 /* orcx */);
    const bool final_not = (inst.SUBOP10 == 476 /* nandx */) || (inst.SUBOP10 == 124 /* norx */);
    const bool is_and = (inst.SUBOP10 == 28 /* andx */) || (inst.SUBOP10 == 60 /* andcx */) ||
                        (inst.SUBOP10 == 476 /* nandx */);
    const bool is_or = (inst.SUBOP10 == 444 /* orx */) || (inst.SUBOP10 == 412 /* orcx */) ||
                       (inst.SUBOP10 == 124 /* norx */);
    const bool is_xor = (inst.SUBOP10 == 316 /* xorx */) || (inst.SUBOP10 == 284 /* eqvx */);

    // Precompute complement when possible
    if ((complement_b && gpr.IsImm(b)) || (inst.SUBOP10 == 284 /* eqvx */))
    {
      imm = ~imm;
      complement_b = false;
    }

    if (is_xor)
    {
      RCOpArg Rj = gpr.Use(j, RCMode::Read);
      RCX64Reg Ra = gpr.Bind(a, RCMode::Write);
      RegCache::Realize(Rj, Ra);
      if (imm == 0)
      {
        if (a != j)
          common_x64_mov(&m_code.emit, 32, Ra, Rj);
        needs_test = true;
      }
      else if (imm == 0xFFFFFFFF && !inst.Rc)
      {
        if (a != j)
          common_x64_mov(&m_code.emit, 32, Ra, Rj);
        common_x64_not(&m_code.emit, 32, Ra);
      }
      else if (a == j)
      {
        common_x64_xor(&m_code.emit, 32, Ra, common_x64_imm32(imm));
      }
      else if (s32(imm) >= -128 && s32(imm) <= 127)
      {
        common_x64_mov(&m_code.emit, 32, Ra, Rj);
        common_x64_xor(&m_code.emit, 32, Ra, common_x64_imm32(imm));
      }
      else
      {
        common_x64_mov(&m_code.emit, 32, Ra, common_x64_imm32(imm));
        common_x64_xor(&m_code.emit, 32, Ra, Rj);
      }
    }
    else if (is_and)
    {
      RCOpArg Rj = gpr.Use(j, RCMode::Read);
      RCX64Reg Ra = gpr.Bind(a, RCMode::Write);
      RegCache::Realize(Rj, Ra);

      if (imm == 0xFFFFFFFF)
      {
        if (a != j)
          common_x64_mov(&m_code.emit, 32, Ra, Rj);
        if (final_not || complement_b)
          common_x64_not(&m_code.emit, 32, Ra);
        needs_test = true;
      }
      else if (complement_b)
      {
        if (a != j)
          common_x64_mov(&m_code.emit, 32, Ra, Rj);
        common_x64_not(&m_code.emit, 32, Ra);
        common_x64_and(&m_code.emit, 32, Ra, common_x64_imm32(imm));
      }
      else
      {
        if (a == j)
        {
          common_x64_and(&m_code.emit, 32, Ra, common_x64_imm32(imm));
        }
        else if (s32(imm) >= -128 && s32(imm) <= 127)
        {
          common_x64_mov(&m_code.emit, 32, Ra, Rj);
          common_x64_and(&m_code.emit, 32, Ra, common_x64_imm32(imm));
        }
        else
        {
          common_x64_mov(&m_code.emit, 32, Ra, common_x64_imm32(imm));
          common_x64_and(&m_code.emit, 32, Ra, Rj);
        }

        if (final_not)
        {
          common_x64_not(&m_code.emit, 32, Ra);
          needs_test = true;
        }
      }
    }
    else if (is_or)
    {
      RCOpArg Rj = gpr.Use(j, RCMode::Read);
      RCX64Reg Ra = gpr.Bind(a, RCMode::Write);
      RegCache::Realize(Rj, Ra);

      if (imm == 0)
      {
        if (a != j)
          common_x64_mov(&m_code.emit, 32, Ra, Rj);
        if (final_not || complement_b)
          common_x64_not(&m_code.emit, 32, Ra);
        needs_test = true;
      }
      else if (complement_b)
      {
        if (a != j)
          common_x64_mov(&m_code.emit, 32, Ra, Rj);
        common_x64_not(&m_code.emit, 32, Ra);
        common_x64_or(&m_code.emit, 32, Ra, common_x64_imm32(imm));
      }
      else
      {
        if (a == j)
        {
          common_x64_or(&m_code.emit, 32, Ra, common_x64_imm32(imm));
        }
        else if (s32(imm) >= -128 && s32(imm) <= 127)
        {
          common_x64_mov(&m_code.emit, 32, Ra, Rj);
          common_x64_or(&m_code.emit, 32, Ra, common_x64_imm32(imm));
        }
        else
        {
          common_x64_mov(&m_code.emit, 32, Ra, common_x64_imm32(imm));
          common_x64_or(&m_code.emit, 32, Ra, Rj);
        }

        if (final_not)
        {
          common_x64_not(&m_code.emit, 32, Ra);
          needs_test = true;
        }
      }
    }
    else
    {
      PanicAlert("WTF!");
    }
  }
  else if (s == b)
  {
    if ((inst.SUBOP10 == 28 /* andx */) || (inst.SUBOP10 == 444 /* orx */))
    {
      if (a != s)
      {
        RCOpArg Rs = gpr.Use(s, RCMode::Read);
        RCX64Reg Ra = gpr.Bind(a, RCMode::Write);
        RegCache::Realize(Rs, Ra);
        common_x64_mov(&m_code.emit, 32, Ra, Rs);
      }
      else if (inst.Rc)
      {
        gpr.Bind(a, RCMode::Read).Realize();
      }
      needs_test = true;
    }
    else if ((inst.SUBOP10 == 476 /* nandx */) || (inst.SUBOP10 == 124 /* norx */))
    {
      if (a == s && !inst.Rc)
      {
        RCOpArg Ra = gpr.UseNoImm(a, RCMode::ReadWrite);
        RegCache::Realize(Ra);
        common_x64_not(&m_code.emit, 32, Ra);
      }
      else
      {
        RCOpArg Rs = gpr.Use(s, RCMode::Read);
        RCX64Reg Ra = gpr.Bind(a, RCMode::Write);
        RegCache::Realize(Rs, Ra);
        common_x64_mov(&m_code.emit, 32, Ra, Rs);
        common_x64_not(&m_code.emit, 32, Ra);
      }
      needs_test = true;
    }
    else if ((inst.SUBOP10 == 412 /* orcx */) || (inst.SUBOP10 == 284 /* eqvx */))
    {
      gpr.SetImmediate32(a, 0xFFFFFFFF);
    }
    else if ((inst.SUBOP10 == 60 /* andcx */) || (inst.SUBOP10 == 316 /* xorx */))
    {
      gpr.SetImmediate32(a, 0);
    }
    else
    {
      PanicAlert("WTF!");
    }
  }
  else if ((a == s) || (a == b))
  {
    RCOpArg Rb = gpr.Use(b, RCMode::Read);
    RCOpArg Rs = gpr.Use(s, RCMode::Read);
    RCOpArg operand = gpr.Use(a == s ? b : s, RCMode::Read);
    RCX64Reg Ra = gpr.Bind(a, RCMode::ReadWrite);
    RegCache::Realize(Rb, Rs, operand, Ra);

    if (inst.SUBOP10 == 28)  // andx
    {
      common_x64_and(&m_code.emit, 32, Ra, operand);
    }
    else if (inst.SUBOP10 == 476)  // nandx
    {
      common_x64_and(&m_code.emit, 32, Ra, operand);
      common_x64_not(&m_code.emit, 32, Ra);
      needs_test = true;
    }
    else if (inst.SUBOP10 == 60)  // andcx
    {
      if (cpu_info.bBMI1 && Rb.IsSimpleReg())
      {
        common_x64_andn(&m_code.emit, 32, Ra, Rb.GetSimpleReg(), Rs);
      }
      else if (a == b)
      {
        common_x64_not(&m_code.emit, 32, Ra);
        common_x64_and(&m_code.emit, 32, Ra, operand);
      }
      else
      {
        common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), operand);
        common_x64_not(&m_code.emit, 32, common_x64_r(RSCRATCH));
        common_x64_and(&m_code.emit, 32, Ra, common_x64_r(RSCRATCH));
      }
    }
    else if (inst.SUBOP10 == 444)  // orx
    {
      common_x64_or(&m_code.emit, 32, Ra, operand);
    }
    else if (inst.SUBOP10 == 124)  // norx
    {
      common_x64_or(&m_code.emit, 32, Ra, operand);
      common_x64_not(&m_code.emit, 32, Ra);
      needs_test = true;
    }
    else if (inst.SUBOP10 == 412)  // orcx
    {
      if (a == b)
      {
        common_x64_not(&m_code.emit, 32, Ra);
        common_x64_or(&m_code.emit, 32, Ra, operand);
      }
      else
      {
        common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), operand);
        common_x64_not(&m_code.emit, 32, common_x64_r(RSCRATCH));
        common_x64_or(&m_code.emit, 32, Ra, common_x64_r(RSCRATCH));
      }
    }
    else if (inst.SUBOP10 == 316)  // xorx
    {
      common_x64_xor(&m_code.emit, 32, Ra, operand);
    }
    else if (inst.SUBOP10 == 284)  // eqvx
    {
      common_x64_not(&m_code.emit, 32, Ra);
      common_x64_xor(&m_code.emit, 32, Ra, operand);
    }
    else
    {
      PanicAlert("WTF");
    }
  }
  else
  {
    RCOpArg Rb = gpr.Use(b, RCMode::Read);
    RCOpArg Rs = gpr.Use(s, RCMode::Read);
    RCX64Reg Ra = gpr.Bind(a, RCMode::Write);
    RegCache::Realize(Rb, Rs, Ra);

    if (inst.SUBOP10 == 28)  // andx
    {
      common_x64_mov(&m_code.emit, 32, Ra, Rs);
      common_x64_and(&m_code.emit, 32, Ra, Rb);
    }
    else if (inst.SUBOP10 == 476)  // nandx
    {
      common_x64_mov(&m_code.emit, 32, Ra, Rs);
      common_x64_and(&m_code.emit, 32, Ra, Rb);
      common_x64_not(&m_code.emit, 32, Ra);
      needs_test = true;
    }
    else if (inst.SUBOP10 == 60)  // andcx
    {
      if (cpu_info.bBMI1 && Rb.IsSimpleReg())
      {
        common_x64_andn(&m_code.emit, 32, Ra, Rb.GetSimpleReg(), Rs);
      }
      else
      {
        common_x64_mov(&m_code.emit, 32, Ra, Rb);
        common_x64_not(&m_code.emit, 32, Ra);
        common_x64_and(&m_code.emit, 32, Ra, Rs);
      }
    }
    else if (inst.SUBOP10 == 444)  // orx
    {
      common_x64_mov(&m_code.emit, 32, Ra, Rs);
      common_x64_or(&m_code.emit, 32, Ra, Rb);
    }
    else if (inst.SUBOP10 == 124)  // norx
    {
      common_x64_mov(&m_code.emit, 32, Ra, Rs);
      common_x64_or(&m_code.emit, 32, Ra, Rb);
      common_x64_not(&m_code.emit, 32, Ra);
      needs_test = true;
    }
    else if (inst.SUBOP10 == 412)  // orcx
    {
      common_x64_mov(&m_code.emit, 32, Ra, Rb);
      common_x64_not(&m_code.emit, 32, Ra);
      common_x64_or(&m_code.emit, 32, Ra, Rs);
    }
    else if (inst.SUBOP10 == 316)  // xorx
    {
      common_x64_mov(&m_code.emit, 32, Ra, Rs);
      common_x64_xor(&m_code.emit, 32, Ra, Rb);
    }
    else if (inst.SUBOP10 == 284)  // eqvx
    {
      common_x64_mov(&m_code.emit, 32, Ra, Rs);
      common_x64_not(&m_code.emit, 32, Ra);
      common_x64_xor(&m_code.emit, 32, Ra, Rb);
    }
    else
    {
      PanicAlert("WTF!");
    }
  }
  if (inst.Rc)
    ComputeRC(a, needs_test);
}

void Jit64::extsXx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  int a = inst.RA, s = inst.RS;
  int size = inst.SUBOP10 == 922 ? 16 : 8;

  {
    RCOpArg Rs = gpr.UseNoImm(s, RCMode::Read);
    RCX64Reg Ra = gpr.Bind(a, RCMode::Write);
    RegCache::Realize(Rs, Ra);
    common_x64_movsx(&m_code.emit, 32, size, Ra, Rs);
  }
  if (inst.Rc)
    ComputeRC(a);
}

void Jit64::subfic(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  int a = inst.RA, d = inst.RD, imm = inst.SIMM_16;

  RCOpArg Ra = gpr.Use(a, RCMode::Read);
  RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
  RegCache::Realize(Ra, Rd);

  if (imm == 0)
  {
    if (d != a)
      common_x64_mov(&m_code.emit, 32, Rd, Ra);

    // Flags act exactly like subtracting from 0
    common_x64_neg(&m_code.emit, 32, Rd);
    // Output carry is inverted
    FinalizeCarry(CC_NC);
  }
  else if (imm == -1)
  {
    if (d != a)
      common_x64_mov(&m_code.emit, 32, Rd, Ra);

    common_x64_not(&m_code.emit, 32, Rd);
    // CA is always set in this case
    FinalizeCarry(true);
  }
  else if (d == a)
  {
    common_x64_not(&m_code.emit, 32, Rd);
    common_x64_add(&m_code.emit, 32, Rd, common_x64_imm32(imm + 1));
    // Output carry is normal
    FinalizeCarry(CC_C);
  }
  else
  {
    common_x64_mov(&m_code.emit, 32, Rd, common_x64_imm32(imm));
    common_x64_sub(&m_code.emit, 32, Rd, Ra);
    // Output carry is inverted
    FinalizeCarry(CC_NC);
  }
  // This instruction has no RC flag
}

void Jit64::subfx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  int a = inst.RA, b = inst.RB, d = inst.RD;
  const bool carry = !(inst.SUBOP10 & (1 << 5));

  if (gpr.IsImm(a))
  {
    s32 j = gpr.SImm32(a);
    RCOpArg Rb = gpr.Use(b, RCMode::Read);
    RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
    RegCache::Realize(Rb, Rd);

    if (j == 0)
    {
      if (d != b)
        common_x64_mov(&m_code.emit, 32, Rd, Rb);
      if (carry)
        FinalizeCarry(true);
      if (inst.OE)
        GenerateConstantOverflow(false);
    }
    else if (d == b)
    {
      common_x64_sub(&m_code.emit, 32, Rd, common_x64_imm32(j));
      if (carry)
        FinalizeCarry(CC_NC);
      if (inst.OE)
        GenerateOverflow();
    }
    else if (Rb.IsSimpleReg() && !carry && !inst.OE)
    {
      common_x64_lea(&m_code.emit, 32, Rd, common_x64_mdisp(Rb.GetSimpleReg(), -j));
    }
    else
    {
      common_x64_mov(&m_code.emit, 32, Rd, Rb);
      common_x64_sub(&m_code.emit, 32, Rd, common_x64_imm32(j));
      if (carry)
        FinalizeCarry(CC_NC);
      if (inst.OE)
        GenerateOverflow();
    }
  }
  else if (gpr.IsImm(b) && gpr.Imm32(b) == 0)
  {
    RCOpArg Ra = gpr.Use(a, RCMode::Read);
    RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
    RegCache::Realize(Ra, Rd);

    if (d != a)
      common_x64_mov(&m_code.emit, 32, Rd, Ra);
    common_x64_neg(&m_code.emit, 32, Rd);
    if (carry)
      FinalizeCarry(CC_NC);
    if (inst.OE)
      GenerateOverflow();
  }
  else
  {
    RCOpArg Ra = gpr.Use(a, RCMode::Read);
    RCOpArg Rb = gpr.Use(b, RCMode::Read);
    RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
    RegCache::Realize(Ra, Rb, Rd);

    if (d == a && d != b)
    {
      // special case, because sub isn't reversible
      common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), Ra);
      common_x64_mov(&m_code.emit, 32, Rd, Rb);
      common_x64_sub(&m_code.emit, 32, Rd, common_x64_r(RSCRATCH));
    }
    else
    {
      if (d != b)
        common_x64_mov(&m_code.emit, 32, Rd, Rb);
      common_x64_sub(&m_code.emit, 32, Rd, Ra);
    }
    if (carry)
      FinalizeCarry(CC_NC);
    if (inst.OE)
      GenerateOverflow();
  }
  if (inst.Rc)
    ComputeRC(d);
}

void Jit64::MultiplyImmediate(u32 imm, int a, int d, bool overflow)
{
  RCOpArg Ra = gpr.UseNoImm(a, RCMode::Read);
  RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
  RegCache::Realize(Ra, Rd);

  if (imm == (u32)-1)
  {
    if (d != a)
      common_x64_mov(&m_code.emit, 32, Rd, Ra);
    common_x64_neg(&m_code.emit, 32, Rd);
    return;
  }

  // skip these if we need to check overflow flag
  if (!overflow)
  {
    // power of 2; just a shift
    if (MathUtil::IsPow2(imm))
    {
      u32 shift = MathUtil::IntLog2(imm);
      // use LEA if it saves an op
      if (d != a && shift <= 3 && shift >= 1 && Ra.IsSimpleReg())
      {
        common_x64_lea(&m_code.emit, 32, Rd,
                       common_x64_mscaled(Ra.GetSimpleReg(), SCALE_1 << shift, 0));
      }
      else
      {
        if (d != a)
          common_x64_mov(&m_code.emit, 32, Rd, Ra);
        if (shift)
          common_x64_shl(&m_code.emit, 32, Rd, common_x64_imm8(shift));
      }
      return;
    }

    // We could handle factors of 2^N*3, 2^N*5, and 2^N*9 using lea+shl, but testing shows
    // it seems to be slower overall.
    static constexpr u8 lea_scales[3] = {3, 5, 9};
    for (size_t i = 0; i < 3; i++)
    {
      if (imm == lea_scales[i] && Ra.IsSimpleReg())
      {
        common_x64_lea(&m_code.emit, 32, Rd,
                       common_x64_mcomplex(Ra.GetSimpleReg(), Ra.GetSimpleReg(), SCALE_2 << i, 0));
        return;
      }
    }
  }

  // if we didn't find any better options
  common_x64_imul_ri(&m_code.emit, 32, Rd, Ra, common_x64_imm32(imm));
}

void Jit64::mulli(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  int a = inst.RA, d = inst.RD;
  u32 imm = inst.SIMM_16;

  MultiplyImmediate(imm, a, d, false);
}

void Jit64::mullwx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  int a = inst.RA, b = inst.RB, d = inst.RD;

  if (gpr.IsImm(a) || gpr.IsImm(b))
  {
    u32 imm = gpr.IsImm(a) ? gpr.Imm32(a) : gpr.Imm32(b);
    int src = gpr.IsImm(a) ? b : a;
    MultiplyImmediate(imm, src, d, inst.OE);
    if (inst.OE)
      GenerateOverflow();
  }
  else
  {
    RCOpArg Ra = gpr.Use(a, RCMode::Read);
    RCOpArg Rb = gpr.Use(b, RCMode::Read);
    RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
    RegCache::Realize(Ra, Rb, Rd);

    if (d == a)
    {
      common_x64_imul_r(&m_code.emit, 32, Rd, Rb);
    }
    else if (d == b)
    {
      common_x64_imul_r(&m_code.emit, 32, Rd, Ra);
    }
    else
    {
      common_x64_mov(&m_code.emit, 32, Rd, Rb);
      common_x64_imul_r(&m_code.emit, 32, Rd, Ra);
    }
    if (inst.OE)
      GenerateOverflow();
  }
  if (inst.Rc)
    ComputeRC(d);
}

void Jit64::mulhwXx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  int a = inst.RA, b = inst.RB, d = inst.RD;
  bool sign = inst.SUBOP10 == 75;

  if (sign)
  {
    RCOpArg Ra = gpr.Use(a, RCMode::Read);
    RCOpArg Rb = gpr.UseNoImm(b, RCMode::Read);
    RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
    RCX64Reg eax = gpr.Scratch(EAX);
    RCX64Reg edx = gpr.Scratch(EDX);
    RegCache::Realize(Ra, Rb, Rd, eax, edx);

    common_x64_mov(&m_code.emit, 32, eax, Ra);
    common_x64_imul(&m_code.emit, 32, Rb);
    common_x64_mov(&m_code.emit, 32, Rd, edx);
  }
  else
  {
    // Not faster for signed because we'd need two movsx.
    // We need to bind everything to registers since the top 32 bits need to be zero.
    int src = d == b ? a : b;
    int other = src == b ? a : b;

    RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
    RCX64Reg Rsrc = gpr.Bind(src, RCMode::Read);
    RCOpArg Rother = gpr.Use(other, RCMode::Read);
    RegCache::Realize(Rd, Rsrc, Rother);

    if (other != d)
      common_x64_mov(&m_code.emit, 32, Rd, Rother);
    common_x64_imul_r(&m_code.emit, 64, Rd, Rsrc);
    common_x64_shr(&m_code.emit, 64, Rd, common_x64_imm8(32));
  }
  if (inst.Rc)
    ComputeRC(d);
}

void Jit64::divwux(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  int a = inst.RA, b = inst.RB, d = inst.RD;

  if (gpr.IsImm(b))
  {
    u32 divisor = gpr.Imm32(b);
    if (divisor == 0)
    {
      gpr.SetImmediate32(d, 0);
      if (inst.OE)
        GenerateConstantOverflow(true);
    }
    else
    {
      if (MathUtil::IsPow2(divisor))
      {
        u32 shift = MathUtil::IntLog2(divisor);

        RCOpArg Ra = gpr.Use(a, RCMode::Read);
        RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
        RegCache::Realize(Ra, Rd);

        if (d != a)
          common_x64_mov(&m_code.emit, 32, Rd, Ra);
        if (shift)
          common_x64_shr(&m_code.emit, 32, Rd, common_x64_imm8(shift));
      }
      else
      {
        UnsignedMagic m = UnsignedDivisionConstants(divisor);

        // Test for failure in round-up method
        if (!m.fast)
        {
          // If failed, use slower round-down method
          RCOpArg Ra = gpr.Use(a, RCMode::Read);
          RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
          RegCache::Realize(Ra, Rd);

          common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(m.multiplier));
          if (d != a)
            common_x64_mov(&m_code.emit, 32, Rd, Ra);
          common_x64_imul_r(&m_code.emit, 64, Rd, common_x64_r(RSCRATCH));
          common_x64_add(&m_code.emit, 64, Rd, common_x64_r(RSCRATCH));
          common_x64_shr(&m_code.emit, 64, Rd, common_x64_imm8(m.shift + 32));
        }
        else
        {
          // If success, use faster round-up method
          RCX64Reg Ra = gpr.Bind(a, RCMode::Read);
          RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
          RegCache::Realize(Ra, Rd);

          // Three-operand IMUL sign extends the immediate to 64 bits, so we may only
          // use it when the magic number has its most significant bit set to 0
          if ((m.multiplier & 0x80000000) == 0)
          {
            common_x64_imul_ri(&m_code.emit, 64, Rd, Ra, common_x64_imm32(m.multiplier));
          }
          else if (d == a)
          {
            common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH),
                           common_x64_imm32(m.multiplier));
            common_x64_imul_r(&m_code.emit, 64, Rd, common_x64_r(RSCRATCH));
          }
          else
          {
            common_x64_mov(&m_code.emit, 32, Rd, common_x64_imm32(m.multiplier));
            common_x64_imul_r(&m_code.emit, 64, Rd, Ra);
          }
          common_x64_shr(&m_code.emit, 64, Rd, common_x64_imm8(m.shift + 32));
        }
      }
      if (inst.OE)
        GenerateConstantOverflow(false);
    }
  }
  else
  {
    RCOpArg Ra = gpr.Use(a, RCMode::Read);
    RCX64Reg Rb = gpr.Bind(b, RCMode::Read);
    RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
    // no register choice (do we need to do this?)
    RCX64Reg eax = gpr.Scratch(EAX);
    RCX64Reg edx = gpr.Scratch(EDX);
    RegCache::Realize(Ra, Rb, Rd, eax, edx);

    common_x64_mov(&m_code.emit, 32, eax, Ra);
    common_x64_xor(&m_code.emit, 32, edx, edx);
    common_x64_test(&m_code.emit, 32, Rb, Rb);
    x64_fixup_branch_t not_div_by_zero = common_x64_j_cc(&m_code.emit, CC_NZ, X64_JUMP_SHORT);
    common_x64_mov(&m_code.emit, 32, Rd, edx);
    if (inst.OE)
    {
      GenerateConstantOverflow(true);
    }
    x64_fixup_branch_t end = common_x64_j(&m_code.emit, X64_JUMP_SHORT);
    common_x64_set_jump_target(&m_code.emit, not_div_by_zero);
    common_x64_div(&m_code.emit, 32, Rb);
    common_x64_mov(&m_code.emit, 32, Rd, eax);
    if (inst.OE)
    {
      GenerateConstantOverflow(false);
    }
    common_x64_set_jump_target(&m_code.emit, end);
  }
  if (inst.Rc)
    ComputeRC(d);
}

void Jit64::divwx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  int a = inst.RA, b = inst.RB, d = inst.RD;

  if (gpr.IsImm(a))
  {
    // Constant dividend
    const u32 dividend = gpr.Imm32(a);

    if (dividend == 0)
    {
      if (inst.OE)
      {
        RCOpArg Rb = gpr.Use(b, RCMode::Read);
        RegCache::Realize(Rb);

        common_x64_cmp_or_test(&m_code.emit, 32, Rb, common_x64_imm32(0));
        GenerateOverflow(CC_NZ);
      }

      // Zero divided by anything is always zero
      gpr.SetImmediate32(d, 0);
    }
    else
    {
      RCX64Reg Rb = gpr.Bind(b, RCMode::Read);
      RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
      // no register choice
      RCX64Reg eax = gpr.Scratch(EAX);
      RCX64Reg edx = gpr.Scratch(EDX);
      RegCache::Realize(Rb, Rd, eax, edx);

      // Check for divisor == 0
      common_x64_test(&m_code.emit, 32, Rb, Rb);

      x64_fixup_branch_t done;

      if (d == b && (dividend & 0x80000000) == 0 && !inst.OE)
      {
        // Divisor is 0, skip to the end
        // No need to explicitly set destination to 0 due to overlapping registers
        done = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_SHORT);
        // Otherwise, proceed to normal path
      }
      else
      {
        x64_fixup_branch_t normal_path;
        if (dividend == 0x80000000)
        {
          // Divisor is 0, proceed to overflow case
          const x64_fixup_branch_t overflow = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_SHORT);
          // Otherwise, check for divisor == -1
          common_x64_cmp(&m_code.emit, 32, Rb, common_x64_imm32(0xFFFFFFFF));
          normal_path = common_x64_j_cc(&m_code.emit, CC_NE, X64_JUMP_SHORT);

          common_x64_set_jump_target(&m_code.emit, overflow);
        }
        else
        {
          // Divisor is not 0, take normal path
          normal_path = common_x64_j_cc(&m_code.emit, CC_NZ, X64_JUMP_SHORT);
          // Otherwise, proceed to overflow case
        }

        // Set Rd to all ones or all zeroes
        if (dividend & 0x80000000)
          common_x64_mov(&m_code.emit, 32, Rd, common_x64_imm32(0xFFFFFFFF));
        else if (d != b)
          common_x64_xor(&m_code.emit, 32, Rd, Rd);

        if (inst.OE)
          GenerateConstantOverflow(true);

        done = common_x64_j(&m_code.emit, X64_JUMP_SHORT);

        common_x64_set_jump_target(&m_code.emit, normal_path);
      }

      common_x64_mov(&m_code.emit, 32, eax, common_x64_imm32(dividend));
      common_x64_cdq(&m_code.emit);
      common_x64_idiv(&m_code.emit, 32, Rb);
      common_x64_mov(&m_code.emit, 32, Rd, eax);

      if (inst.OE)
        GenerateConstantOverflow(false);

      common_x64_set_jump_target(&m_code.emit, done);
    }
  }
  else if (gpr.IsImm(b))
  {
    // Constant divisor
    const s32 divisor = gpr.SImm32(b);
    RCOpArg Ra = gpr.Use(a, RCMode::Read);
    RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
    RegCache::Realize(Ra, Rd);

    // Handle 0, 1, and -1 explicitly
    if (divisor == 0)
    {
      if (d != a)
        common_x64_mov(&m_code.emit, 32, Rd, Ra);
      common_x64_sar(&m_code.emit, 32, Rd, common_x64_imm8(31));
      if (inst.OE)
        GenerateConstantOverflow(true);
    }
    else if (divisor == 1)
    {
      if (d != a)
        common_x64_mov(&m_code.emit, 32, Rd, Ra);
      if (inst.OE)
        GenerateConstantOverflow(false);
    }
    else if (divisor == -1)
    {
      if (d != a)
        common_x64_mov(&m_code.emit, 32, Rd, Ra);

      common_x64_neg(&m_code.emit, 32, Rd);
      const x64_fixup_branch_t normal = common_x64_j_cc(&m_code.emit, CC_NO, X64_JUMP_SHORT);

      common_x64_mov(&m_code.emit, 32, Rd, common_x64_imm32(0xFFFFFFFF));
      if (inst.OE)
        GenerateConstantOverflow(true);
      const x64_fixup_branch_t done = common_x64_j(&m_code.emit, X64_JUMP_SHORT);

      common_x64_set_jump_target(&m_code.emit, normal);
      if (inst.OE)
        GenerateConstantOverflow(false);

      common_x64_set_jump_target(&m_code.emit, done);
    }
    else if (divisor == 2 || divisor == -2)
    {
      X64Reg tmp = RSCRATCH;
      X64Reg sign = tmp;

      if (!Ra.IsSimpleReg())
      {
        // Load dividend from memory
        common_x64_mov(&m_code.emit, 32, common_x64_r(tmp), Ra);
        common_x64_mov(&m_code.emit, 32, Rd, common_x64_r(tmp));
      }
      else if (d == a)
      {
        // Make a copy of the dividend
        common_x64_mov(&m_code.emit, 32, common_x64_r(tmp), Ra);
      }
      else
      {
        // Copy dividend directly into destination
        common_x64_mov(&m_code.emit, 32, Rd, Ra);
        tmp = Ra.GetSimpleReg();
        sign = Rd;
      }

      common_x64_shr(&m_code.emit, 32, common_x64_r(sign), common_x64_imm8(31));
      common_x64_add(&m_code.emit, 32, Rd, common_x64_r(tmp));
      common_x64_sar(&m_code.emit, 32, Rd, common_x64_imm8(1));

      if (divisor < 0)
        common_x64_neg(&m_code.emit, 32, Rd);

      if (inst.OE)
        GenerateConstantOverflow(false);
    }
    else if (MathUtil::IsPow2(divisor) || MathUtil::IsPow2(-static_cast<s64>(divisor)))
    {
      const u32 abs_val = static_cast<u32>(std::abs(static_cast<s64>(divisor)));

      X64Reg dividend, sum, src;
      CCFlags cond = CC_NS;

      if (!Ra.IsSimpleReg())
      {
        dividend = RSCRATCH;
        sum = Rd;
        src = RSCRATCH;

        // Load dividend from memory
        common_x64_mov(&m_code.emit, 32, common_x64_r(dividend), Ra);
      }
      else if (d == a)
      {
        // Rd holds the dividend, while RSCRATCH holds the sum
        // This is the reverse of the other cases
        dividend = Rd;
        sum = RSCRATCH;
        src = RSCRATCH;
        // Negate condition to compensate for the swapped values
        cond = CC_S;
      }
      else
      {
        // Use dividend from register directly
        dividend = Ra.GetSimpleReg();
        sum = Rd;
        src = dividend;
      }

      common_x64_test(&m_code.emit, 32, common_x64_r(dividend), common_x64_r(dividend));
      common_x64_lea(&m_code.emit, 32, sum, common_x64_mdisp(dividend, abs_val - 1));
      common_x64_cmovcc(&m_code.emit, 32, Rd, common_x64_r(src), cond);
      common_x64_sar(&m_code.emit, 32, Rd, common_x64_imm8(MathUtil::IntLog2(abs_val)));

      if (divisor < 0)
        common_x64_neg(&m_code.emit, 32, Rd);

      if (inst.OE)
        GenerateConstantOverflow(false);
    }
    else
    {
      // Optimize signed 32-bit integer division by a constant
      SignedMagic m = SignedDivisionConstants(divisor);

      common_x64_movsx(&m_code.emit, 64, 32, RSCRATCH, Ra);

      if (divisor > 0 && m.multiplier < 0)
      {
        common_x64_imul_ri(&m_code.emit, 64, Rd, common_x64_r(RSCRATCH),
                           common_x64_imm32(m.multiplier));
        common_x64_shr(&m_code.emit, 64, Rd, common_x64_imm8(32));
        common_x64_add(&m_code.emit, 32, Rd, common_x64_r(RSCRATCH));
        common_x64_shr(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(31));
        common_x64_sar(&m_code.emit, 32, Rd, common_x64_imm8(m.shift));
      }
      else if (divisor < 0 && m.multiplier > 0)
      {
        common_x64_imul_ri(&m_code.emit, 64, Rd, common_x64_r(RSCRATCH),
                           common_x64_imm32(m.multiplier));
        common_x64_shr(&m_code.emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(32));
        common_x64_sub(&m_code.emit, 32, common_x64_r(RSCRATCH), Rd);
        common_x64_mov(&m_code.emit, 32, Rd, common_x64_r(RSCRATCH));
        common_x64_shr(&m_code.emit, 32, Rd, common_x64_imm8(31));
        common_x64_sar(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(m.shift));
      }
      else if (m.multiplier > 0)
      {
        common_x64_imul_ri(&m_code.emit, 64, Rd, common_x64_r(RSCRATCH),
                           common_x64_imm32(m.multiplier));
        common_x64_shr(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(31));
        common_x64_sar(&m_code.emit, 64, common_x64_r(Rd), common_x64_imm8(32 + m.shift));
      }
      else
      {
        common_x64_imul_ri(&m_code.emit, 64, RSCRATCH, common_x64_r(RSCRATCH),
                           common_x64_imm32(m.multiplier));
        common_x64_mov(&m_code.emit, 64, Rd, common_x64_r(RSCRATCH));
        common_x64_shr(&m_code.emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(63));
        common_x64_sar(&m_code.emit, 64, common_x64_r(Rd), common_x64_imm8(32 + m.shift));
      }

      common_x64_add(&m_code.emit, 32, Rd, common_x64_r(RSCRATCH));

      if (inst.OE)
        GenerateConstantOverflow(false);
    }
  }
  else
  {
    RCOpArg Ra = gpr.Use(a, RCMode::Read);
    RCX64Reg Rb = gpr.Bind(b, RCMode::Read);
    RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
    // no register choice
    RCX64Reg eax = gpr.Scratch(EAX);
    RCX64Reg edx = gpr.Scratch(EDX);
    RegCache::Realize(Ra, Rb, Rd, eax, edx);

    common_x64_mov(&m_code.emit, 32, eax, Ra);
    common_x64_test(&m_code.emit, 32, Rb, Rb);
    const x64_fixup_branch_t overflow = common_x64_j_cc(&m_code.emit, CC_E, X64_JUMP_SHORT);

    common_x64_cmp(&m_code.emit, 32, eax, common_x64_imm32(0x80000000));
    const x64_fixup_branch_t normal_path1 = common_x64_j_cc(&m_code.emit, CC_NE, X64_JUMP_SHORT);

    common_x64_cmp(&m_code.emit, 32, Rb, common_x64_imm32(0xFFFFFFFF));
    const x64_fixup_branch_t normal_path2 = common_x64_j_cc(&m_code.emit, CC_NE, X64_JUMP_SHORT);

    common_x64_set_jump_target(&m_code.emit, overflow);
    common_x64_sar(&m_code.emit, 32, eax, common_x64_imm8(31));
    if (inst.OE)
    {
      GenerateConstantOverflow(true);
    }
    const x64_fixup_branch_t done = common_x64_j(&m_code.emit, X64_JUMP_SHORT);

    common_x64_set_jump_target(&m_code.emit, normal_path1);
    common_x64_set_jump_target(&m_code.emit, normal_path2);

    common_x64_cdq(&m_code.emit);
    common_x64_idiv(&m_code.emit, 32, Rb);
    if (inst.OE)
    {
      GenerateConstantOverflow(false);
    }

    common_x64_set_jump_target(&m_code.emit, done);
    common_x64_mov(&m_code.emit, 32, Rd, eax);
  }
  if (inst.Rc)
    ComputeRC(d);
}

void Jit64::addx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  int a = inst.RA, b = inst.RB, d = inst.RD;
  bool carry = !(inst.SUBOP10 & (1 << 8));

  if (gpr.IsImm(a) || gpr.IsImm(b))
  {
    const int i = gpr.IsImm(a) ? a : b;
    const int j = gpr.IsImm(a) ? b : a;
    const s32 imm = gpr.SImm32(i);
    RCOpArg Rj = gpr.Use(j, RCMode::Read);
    RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
    RegCache::Realize(Rj, Rd);

    if (imm == 0)
    {
      if (d != j)
        common_x64_mov(&m_code.emit, 32, Rd, Rj);
      if (carry)
        FinalizeCarry(false);
      if (inst.OE)
        GenerateConstantOverflow(false);
    }
    else if (d == j)
    {
      common_x64_add(&m_code.emit, 32, Rd, common_x64_imm32(imm));
      if (carry)
        FinalizeCarry(CC_C);
      if (inst.OE)
        GenerateOverflow();
    }
    else if (Rj.IsSimpleReg() && !carry && !inst.OE)
    {
      common_x64_lea(&m_code.emit, 32, Rd, common_x64_mdisp(Rj.GetSimpleReg(), imm));
    }
    else if (imm >= -128 && imm <= 127)
    {
      common_x64_mov(&m_code.emit, 32, Rd, Rj);
      common_x64_add(&m_code.emit, 32, Rd, common_x64_imm32(imm));
      if (carry)
        FinalizeCarry(CC_C);
      if (inst.OE)
        GenerateOverflow();
    }
    else
    {
      common_x64_mov(&m_code.emit, 32, Rd, common_x64_imm32(imm));
      common_x64_add(&m_code.emit, 32, Rd, Rj);
      if (carry)
        FinalizeCarry(CC_C);
      if (inst.OE)
        GenerateOverflow();
    }
  }
  else
  {
    RCOpArg Ra = gpr.Use(a, RCMode::Read);
    RCOpArg Rb = gpr.Use(b, RCMode::Read);
    RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
    RegCache::Realize(Ra, Rb, Rd);

    if (d == a || d == b)
    {
      RCOpArg& Rnotd = (d == a) ? Rb : Ra;
      common_x64_add(&m_code.emit, 32, Rd, Rnotd);
    }
    else if (Ra.IsSimpleReg() && Rb.IsSimpleReg() && !carry && !inst.OE)
    {
      common_x64_lea(&m_code.emit, 32, Rd,
                     common_x64_mreg_sum(Ra.GetSimpleReg(), Rb.GetSimpleReg()));
    }
    else
    {
      common_x64_mov(&m_code.emit, 32, Rd, Ra);
      common_x64_add(&m_code.emit, 32, Rd, Rb);
    }
    if (carry)
      FinalizeCarry(CC_C);
    if (inst.OE)
      GenerateOverflow();
  }
  if (inst.Rc)
    ComputeRC(d);
}

void Jit64::arithXex(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  bool regsource = !(inst.SUBOP10 & 64);  // addex or subfex
  bool mex = !!(inst.SUBOP10 & 32);       // addmex/subfmex or addzex/subfzex
  bool add = !!(inst.SUBOP10 & 2);        // add or sub
  int a = inst.RA;
  int b = regsource ? inst.RB : a;
  int d = inst.RD;
  bool same_input_sub = !add && regsource && a == b;

  if (js.carryFlag == CarryFlag::InPPCState)
    JitGetAndClearCAOV(inst.OE);
  else
    m_code.emit.flags_locked = false;

  bool invertedCarry = false;
  // Special case: subfe A, B, B is a common compiler idiom
  if (same_input_sub)
  {
    RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
    RegCache::Realize(Rd);

    // Convert carry to borrow
    if (js.carryFlag != CarryFlag::InHostCarryInverted)
      common_x64_cmc(&m_code.emit);
    common_x64_sbb(&m_code.emit, 32, Rd, Rd);
    invertedCarry = true;
  }
  else if (!add && regsource && d == b)
  {
    RCOpArg Ra = gpr.Use(a, RCMode::Read);
    RCX64Reg Rd = gpr.Bind(d, RCMode::ReadWrite);
    RegCache::Realize(Ra, Rd);

    if (js.carryFlag != CarryFlag::InHostCarryInverted)
      common_x64_cmc(&m_code.emit);
    common_x64_sbb(&m_code.emit, 32, Rd, Ra);
    invertedCarry = true;
  }
  else
  {
    RCOpArg Ra = gpr.Use(a, RCMode::Read);
    RCOpArg Rb = gpr.Use(b, RCMode::Read);
    RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
    RCOpArg source =
        regsource ? gpr.Use(d == b ? a : b, RCMode::Read) : RCOpArg::Imm32(mex ? 0xFFFFFFFF : 0);
    RegCache::Realize(Ra, Rb, Rd, source);

    if (d != a && d != b)
      common_x64_mov(&m_code.emit, 32, Rd, Ra);
    if (!add)
      common_x64_not(&m_code.emit, 32, Rd);
    // if the source is an immediate, we can invert carry by going from add -> sub and doing src =
    // -1 - src
    if (js.carryFlag == CarryFlag::InHostCarryInverted && source.IsImm())
    {
      common_x64_sbb(&m_code.emit, 32, Rd, common_x64_imm32(-1 - source.SImm32()));
      invertedCarry = true;
    }
    else
    {
      if (js.carryFlag == CarryFlag::InHostCarryInverted)
        common_x64_cmc(&m_code.emit);
      common_x64_adc(&m_code.emit, 32, Rd, source);
    }
  }
  FinalizeCarryOverflow(inst.OE, invertedCarry);
  if (inst.Rc)
    ComputeRC(d);
}

void Jit64::rlwinmx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  int a = inst.RA;
  int s = inst.RS;

  const bool left_shift = inst.SH && inst.MB == 0 && inst.ME == 31 - inst.SH;
  const bool right_shift = inst.SH && inst.ME == 31 && inst.MB == 32 - inst.SH;
  const bool field_extract = inst.SH && inst.ME == 31 && inst.MB > 32 - inst.SH;
  const u32 mask = MakeRotationMask(inst.MB, inst.ME);
  const u32 prerotate_mask = std::rotr(mask, inst.SH);
  const bool simple_mask = mask == 0xff || mask == 0xffff;
  const bool simple_prerotate_mask = prerotate_mask == 0xff || prerotate_mask == 0xffff;
  // In case of a merged branch, track whether or not we've set flags.
  // If not, we need to do a test later to get them.
  bool needs_test = true;
  // If we know the high bit can't be set, we can avoid doing a sign extend for flag storage.
  bool needs_sext = true;
  int mask_size = inst.ME - inst.MB + 1;

  if (simple_mask && !(inst.SH & (mask_size - 1)) && !gpr.IsBound(s) && !gpr.IsImm(s))
  {
    // optimized case: byte/word extract from m_ppc_state

    // Note: If a == s, calling Realize(Ra) will allocate a host register for Rs,
    // so we have to get mem_source from Rs before calling Realize(Ra)

    RCOpArg Rs = gpr.Use(s, RCMode::Read);
    RegCache::Realize(Rs);
    x64_oparg_t mem_source = Rs.Location();
    if (inst.SH)
      common_x64_oparg_add_mem_offset(&mem_source, (32 - inst.SH) >> 3);
    Rs.Unlock();

    RCX64Reg Ra = gpr.Bind(a, RCMode::Write);
    RegCache::Realize(Ra);
    common_x64_movzx(&m_code.emit, 32, mask_size, Ra, mem_source);

    needs_sext = false;
  }
  else
  {
    RCOpArg Rs = gpr.UseNoImm(s, RCMode::Read);
    RCX64Reg Ra = gpr.Bind(a, RCMode::Write);
    RegCache::Realize(Rs, Ra);

    if (a != s && left_shift && Rs.IsSimpleReg() && inst.SH <= 3)
    {
      common_x64_lea(&m_code.emit, 32, Ra,
                     common_x64_mscaled(Rs.GetSimpleReg(), SCALE_1 << inst.SH, 0));
    }
    // optimized case: byte/word extract plus rotate
    else if (simple_prerotate_mask && !left_shift)
    {
      common_x64_movzx(&m_code.emit, 32, prerotate_mask == 0xff ? 8 : 16, Ra, Rs);
      if (inst.SH)
        common_x64_rol(&m_code.emit, 32, Ra, common_x64_imm8(inst.SH));
      needs_sext = (mask & 0x80000000) != 0;
    }
    // Use BEXTR where possible: Only AMD implements this in one uop
    else if (field_extract && cpu_info.bBMI1 && cpu_info.vendor == CPU_VENDOR_AMD)
    {
      common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH),
                     common_x64_imm32((mask_size << 8) | (32 - inst.SH)));
      common_x64_bextr(&m_code.emit, 32, Ra, Rs, RSCRATCH);
      needs_sext = false;
    }
    else if (left_shift)
    {
      if (a != s)
        common_x64_mov(&m_code.emit, 32, Ra, Rs);

      common_x64_shl(&m_code.emit, 32, Ra, common_x64_imm8(inst.SH));
    }
    else if (right_shift)
    {
      if (a != s)
        common_x64_mov(&m_code.emit, 32, Ra, Rs);

      common_x64_shr(&m_code.emit, 32, Ra, common_x64_imm8(inst.MB));
      needs_sext = false;
    }
    else
    {
      RotateLeft(32, Ra, Rs, inst.SH);

      if (!(inst.MB == 0 && inst.ME == 31))
      {
        // we need flags if we're merging the branch
        if (inst.Rc && CheckMergedBranch(0))
          common_x64_and(&m_code.emit, 32, Ra, common_x64_imm32(mask));
        else
          AndWithMask(Ra, mask);
        needs_sext = inst.MB == 0;
        needs_test = false;
      }
    }
  }

  if (inst.Rc)
    ComputeRC(a, needs_test, needs_sext);
}

void Jit64::rlwimix(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  int a = inst.RA;
  int s = inst.RS;

  const u32 mask = MakeRotationMask(inst.MB, inst.ME);
  const bool left_shift = mask == 0U - (1U << inst.SH);
  const bool right_shift = mask == (1U << inst.SH) - 1;
  bool needs_test = false;

  if (mask == 0 || (a == s && inst.SH == 0))
  {
    needs_test = true;
  }
  else if (mask == 0xFFFFFFFF)
  {
    RCOpArg Rs = gpr.Use(s, RCMode::Read);
    RCX64Reg Ra = gpr.Bind(a, RCMode::Write);
    RegCache::Realize(Rs, Ra);
    RotateLeft(32, Ra, Rs, inst.SH);
    needs_test = true;
  }
  else if (gpr.IsImm(s))
  {
    RCX64Reg Ra = gpr.Bind(a, RCMode::ReadWrite);
    RegCache::Realize(Ra);
    AndWithMask(Ra, ~mask);
    common_x64_or(&m_code.emit, 32, Ra, common_x64_imm32(std::rotl(gpr.Imm32(s), inst.SH) & mask));
  }
  else if (gpr.IsImm(a))
  {
    const u32 maskA = gpr.Imm32(a) & ~mask;

    RCOpArg Rs = gpr.Use(s, RCMode::Read);
    RCX64Reg Ra = gpr.Bind(a, RCMode::Write);
    RegCache::Realize(Rs, Ra);

    if (inst.SH == 0)
    {
      common_x64_mov(&m_code.emit, 32, Ra, Rs);
      AndWithMask(Ra, mask);
    }
    else if (left_shift)
    {
      common_x64_mov(&m_code.emit, 32, Ra, Rs);
      common_x64_shl(&m_code.emit, 32, Ra, common_x64_imm8(inst.SH));
    }
    else if (right_shift)
    {
      common_x64_mov(&m_code.emit, 32, Ra, Rs);
      common_x64_shr(&m_code.emit, 32, Ra, common_x64_imm8(32 - inst.SH));
    }
    else
    {
      RotateLeft(32, Ra, Rs, inst.SH);
      AndWithMask(Ra, mask);
    }

    if (maskA)
      common_x64_or(&m_code.emit, 32, Ra, common_x64_imm32(maskA));
    else
      needs_test = true;
  }
  else if (inst.SH)
  {
    // TODO: perhaps consider pinsrb or abuse of AH
    RCOpArg Rs = gpr.Use(s, RCMode::Read);
    RCX64Reg Ra = gpr.Bind(a, RCMode::ReadWrite);
    RegCache::Realize(Rs, Ra);

    if (left_shift)
    {
      common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), Rs);
      common_x64_shl(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(inst.SH));
    }
    else if (right_shift)
    {
      common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), Rs);
      common_x64_shr(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(32 - inst.SH));
    }
    else
    {
      RotateLeft(32, RSCRATCH, Rs, inst.SH);
    }

    if (mask == 0xFF || mask == 0xFFFF)
    {
      common_x64_mov(&m_code.emit, mask == 0xFF ? 8 : 16, Ra, common_x64_r(RSCRATCH));
      needs_test = true;
    }
    else
    {
      if (!left_shift && !right_shift)
        AndWithMask(RSCRATCH, mask);
      AndWithMask(Ra, ~mask);
      common_x64_or(&m_code.emit, 32, Ra, common_x64_r(RSCRATCH));
    }
  }
  else
  {
    RCX64Reg Rs = gpr.Bind(s, RCMode::Read);
    RCX64Reg Ra = gpr.Bind(a, RCMode::ReadWrite);
    RegCache::Realize(Rs, Ra);

    if (mask == 0xFF || mask == 0xFFFF)
    {
      common_x64_mov(&m_code.emit, mask == 0xFF ? 8 : 16, Ra, Rs);
      needs_test = true;
    }
    else
    {
      common_x64_xor(&m_code.emit, 32, Ra, Rs);
      AndWithMask(Ra, ~mask);
      common_x64_xor(&m_code.emit, 32, Ra, Rs);
    }
  }
  if (inst.Rc)
    ComputeRC(a, needs_test);
}

void Jit64::rlwnmx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  int a = inst.RA, b = inst.RB, s = inst.RS;

  const u32 mask = MakeRotationMask(inst.MB, inst.ME);
  if (gpr.IsImm(b))
  {
    u32 amount = gpr.Imm32(b) & 0x1f;
    RCX64Reg Ra = gpr.Bind(a, RCMode::Write);
    RCOpArg Rs = gpr.Use(s, RCMode::Read);
    RegCache::Realize(Ra, Rs);

    RotateLeft(32, Ra, Rs, amount);

    // we need flags if we're merging the branch
    if (inst.Rc && CheckMergedBranch(0))
      common_x64_and(&m_code.emit, 32, Ra, common_x64_imm32(mask));
    else
      AndWithMask(Ra, mask);
  }
  else
  {
    RCX64Reg ecx = gpr.Scratch(ECX);  // no register choice
    RCX64Reg Ra = gpr.Bind(a, RCMode::Write);
    RCOpArg Rb = gpr.Use(b, RCMode::Read);
    RCOpArg Rs = gpr.Use(s, RCMode::Read);
    RegCache::Realize(ecx, Ra, Rb, Rs);

    common_x64_mov(&m_code.emit, 32, ecx, Rb);
    if (a != s)
    {
      common_x64_mov(&m_code.emit, 32, Ra, Rs);
    }
    common_x64_rol(&m_code.emit, 32, Ra, ecx);
    // we need flags if we're merging the branch
    if (inst.Rc && CheckMergedBranch(0))
      common_x64_and(&m_code.emit, 32, Ra, common_x64_imm32(mask));
    else
      AndWithMask(Ra, mask);
  }
  if (inst.Rc)
    ComputeRC(a, false);
}

void Jit64::negx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  int a = inst.RA;
  int d = inst.RD;

  {
    RCOpArg Ra = gpr.UseNoImm(a, RCMode::Read);
    RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
    RegCache::Realize(Ra, Rd);

    if (a != d)
      common_x64_mov(&m_code.emit, 32, Rd, Ra);
    common_x64_neg(&m_code.emit, 32, Rd);
    if (inst.OE)
      GenerateOverflow();
  }
  if (inst.Rc)
    ComputeRC(d, false);
}

void Jit64::srwx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  int a = inst.RA;
  int b = inst.RB;
  int s = inst.RS;

  if (gpr.IsImm(b))
  {
    u32 amount = gpr.Imm32(b);
    if (amount & 0x20)
    {
      gpr.SetImmediate32(a, 0);
    }
    else
    {
      RCX64Reg Ra = gpr.Bind(a, RCMode::Write);
      RCOpArg Rs = gpr.Use(s, RCMode::Read);
      RegCache::Realize(Ra, Rs);

      if (a != s)
        common_x64_mov(&m_code.emit, 32, Ra, Rs);

      amount &= 0x1f;
      if (amount != 0)
        common_x64_shr(&m_code.emit, 32, Ra, common_x64_imm8(amount));
    }
  }
  else if (cpu_info.bBMI2)
  {
    RCX64Reg Ra = gpr.Bind(a, RCMode::Write);
    RCX64Reg Rb = gpr.Bind(b, RCMode::Read);
    RCX64Reg Rs = gpr.Bind(s, RCMode::Read);
    RegCache::Realize(Ra, Rb, Rs);

    // Rs must be in register: This is a 64-bit operation, using an x64_oparg_t will have invalid
    // results
    common_x64_shrx(&m_code.emit, 64, Ra, Rs, Rb);
  }
  else
  {
    RCX64Reg ecx = gpr.Scratch(ECX);  // no register choice
    RCX64Reg Ra = gpr.Bind(a, RCMode::Write);
    RCOpArg Rb = gpr.Use(b, RCMode::Read);
    RCOpArg Rs = gpr.Use(s, RCMode::Read);
    RegCache::Realize(ecx, Ra, Rb, Rs);

    common_x64_mov(&m_code.emit, 32, ecx, Rb);
    if (a != s)
      common_x64_mov(&m_code.emit, 32, Ra, Rs);
    common_x64_shr(&m_code.emit, 64, Ra, ecx);
  }
  // Shift of 0 doesn't update flags, so we need to test just in case
  if (inst.Rc)
    ComputeRC(a);
}

void Jit64::slwx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  int a = inst.RA;
  int b = inst.RB;
  int s = inst.RS;

  if (gpr.IsImm(b))
  {
    u32 amount = gpr.Imm32(b);
    if (amount & 0x20)
    {
      gpr.SetImmediate32(a, 0);
    }
    else
    {
      RCX64Reg Ra = gpr.Bind(a, RCMode::Write);
      RCOpArg Rs = gpr.Use(s, RCMode::Read);
      RegCache::Realize(Ra, Rs);

      if (a != s)
        common_x64_mov(&m_code.emit, 32, Ra, Rs);

      amount &= 0x1f;
      if (amount != 0)
        common_x64_shl(&m_code.emit, 32, Ra, common_x64_imm8(amount));
    }

    if (inst.Rc)
      ComputeRC(a);
  }
  else if (cpu_info.bBMI2)
  {
    RCX64Reg Ra = gpr.Bind(a, RCMode::Write);
    RCX64Reg Rb = gpr.Bind(b, RCMode::Read);
    RCOpArg Rs = gpr.UseNoImm(s, RCMode::Read);
    RegCache::Realize(Ra, Rb, Rs);

    common_x64_shlx(&m_code.emit, 64, Ra, Rs, Rb);
    if (inst.Rc)
    {
      common_x64_and(&m_code.emit, 32, Ra, Ra);
      RegCache::Unlock(Ra, Rb, Rs);
      ComputeRC(a, false);
    }
    else
    {
      common_x64_movzx(&m_code.emit, 64, 32, Ra, Ra);
    }
  }
  else
  {
    RCX64Reg ecx = gpr.Scratch(ECX);  // no register choice
    RCX64Reg Ra = gpr.Bind(a, RCMode::Write);
    RCOpArg Rb = gpr.Use(b, RCMode::Read);
    RCOpArg Rs = gpr.Use(s, RCMode::Read);
    RegCache::Realize(ecx, Ra, Rb, Rs);

    common_x64_mov(&m_code.emit, 32, ecx, Rb);
    if (a != s)
      common_x64_mov(&m_code.emit, 32, Ra, Rs);
    common_x64_shl(&m_code.emit, 64, Ra, ecx);
    if (inst.Rc)
    {
      common_x64_and(&m_code.emit, 32, Ra, Ra);
      RegCache::Unlock(ecx, Ra, Rb, Rs);
      ComputeRC(a, false);
    }
    else
    {
      common_x64_movzx(&m_code.emit, 64, 32, Ra, Ra);
    }
  }
}

void Jit64::srawx(UGeckoInstruction inst)
{
  // USES_XER
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  int a = inst.RA;
  int b = inst.RB;
  int s = inst.RS;

  if (gpr.IsImm(b))
  {
    u32 amount = gpr.Imm32(b);
    RCX64Reg Ra = gpr.Bind(a, RCMode::Write);
    RCOpArg Rs = gpr.Use(s, RCMode::Read);
    RegCache::Realize(Ra, Rs);

    if (a != s)
      common_x64_mov(&m_code.emit, 32, Ra, Rs);

    bool special = amount & 0x20;
    amount &= 0x1f;

    if (special)
    {
      common_x64_sar(&m_code.emit, 32, Ra, common_x64_imm8(31));
      FinalizeCarry(CC_NZ);
    }
    else if (amount == 0)
    {
      FinalizeCarry(false);
    }
    else if (!js.op->wantsCA)
    {
      common_x64_sar(&m_code.emit, 32, Ra, common_x64_imm8(amount));
      FinalizeCarry(CC_NZ);
    }
    else
    {
      common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), Ra);
      common_x64_sar(&m_code.emit, 32, Ra, common_x64_imm8(amount));
      common_x64_shl(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(32 - amount));
      common_x64_test(&m_code.emit, 32, Ra, common_x64_r(RSCRATCH));
      FinalizeCarry(CC_NZ);
    }
  }
  else if (cpu_info.bBMI2)
  {
    RCX64Reg Ra = gpr.Bind(a, RCMode::Write);
    RCX64Reg Rb = gpr.Bind(b, RCMode::Read);
    RCOpArg Rs = gpr.Use(s, RCMode::Read);
    RegCache::Realize(Ra, Rb, Rs);

    X64Reg tmp = RSCRATCH;
    if (a == s && a != b)
      tmp = Ra;
    else
      common_x64_mov(&m_code.emit, 32, common_x64_r(tmp), Rs);

    common_x64_shl(&m_code.emit, 64, common_x64_r(tmp), common_x64_imm8(32));
    common_x64_sarx(&m_code.emit, 64, Ra, common_x64_r(tmp), Rb);
    if (js.op->wantsCA)
    {
      common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), Ra);
      common_x64_shr(&m_code.emit, 64, Ra, common_x64_imm8(32));
      common_x64_test(&m_code.emit, 32, Ra, common_x64_r(RSCRATCH));
    }
    else
    {
      common_x64_shr(&m_code.emit, 64, Ra, common_x64_imm8(32));
    }
    FinalizeCarry(CC_NZ);
  }
  else
  {
    RCX64Reg ecx = gpr.Scratch(ECX);  // no register choice
    RCX64Reg Ra = gpr.Bind(a, RCMode::Write);
    RCOpArg Rb = gpr.Use(b, RCMode::Read);
    RCOpArg Rs = gpr.Use(s, RCMode::Read);
    RegCache::Realize(ecx, Ra, Rb, Rs);

    common_x64_mov(&m_code.emit, 32, ecx, Rb);
    if (a != s)
      common_x64_mov(&m_code.emit, 32, Ra, Rs);
    common_x64_shl(&m_code.emit, 64, Ra, common_x64_imm8(32));
    common_x64_sar(&m_code.emit, 64, Ra, ecx);
    if (js.op->wantsCA)
    {
      common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), Ra);
      common_x64_shr(&m_code.emit, 64, Ra, common_x64_imm8(32));
      common_x64_test(&m_code.emit, 32, Ra, common_x64_r(RSCRATCH));
    }
    else
    {
      common_x64_shr(&m_code.emit, 64, Ra, common_x64_imm8(32));
    }
    FinalizeCarry(CC_NZ);
  }
  if (inst.Rc)
    ComputeRC(a);
}

void Jit64::srawix(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  int a = inst.RA;
  int s = inst.RS;
  int amount = inst.SH;

  if (amount != 0)
  {
    RCX64Reg Ra = gpr.Bind(a, RCMode::Write);
    RCOpArg Rs = gpr.Use(s, RCMode::Read);
    RegCache::Realize(Ra, Rs);

    if (!js.op->wantsCA)
    {
      if (a != s)
        common_x64_mov(&m_code.emit, 32, Ra, Rs);
      common_x64_sar(&m_code.emit, 32, Ra, common_x64_imm8(amount));
    }
    else
    {
      common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), Rs);
      if (a != s)
        common_x64_mov(&m_code.emit, 32, Ra, common_x64_r(RSCRATCH));
      // some optimized common cases that can be done in slightly fewer ops
      if (amount == 1)
      {
        common_x64_shr(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(31));  // sign
        common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH), Ra);  // (sign && carry)
        common_x64_sar(&m_code.emit, 32, Ra, common_x64_imm8(1));
        common_x64_mov(
            &m_code.emit, 8, PPCSTATE(xer_ca),
            common_x64_r(
                RSCRATCH));  // XER.CA = sign && carry, aka (input&0x80000001) == 0x80000001
      }
      else
      {
        common_x64_sar(&m_code.emit, 32, Ra, common_x64_imm8(amount));
        common_x64_shl(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(32 - amount));
        common_x64_test(&m_code.emit, 32, common_x64_r(RSCRATCH), Ra);
        FinalizeCarry(CC_NZ);
      }
    }
  }
  else
  {
    FinalizeCarry(false);
    RCX64Reg Ra = gpr.Bind(a, RCMode::Write);
    RCOpArg Rs = gpr.Use(s, RCMode::Read);
    RegCache::Realize(Ra, Rs);

    if (a != s)
      common_x64_mov(&m_code.emit, 32, Ra, Rs);
  }
  if (inst.Rc)
    ComputeRC(a);
}

// count leading zeroes
void Jit64::cntlzwx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);
  int a = inst.RA;
  int s = inst.RS;
  bool needs_test = false;

  {
    RCX64Reg Ra = gpr.Bind(a, RCMode::Write);
    RCOpArg Rs = gpr.UseNoImm(s, RCMode::Read);
    RegCache::Realize(Ra, Rs);

    if (cpu_info.bLZCNT)
    {
      common_x64_lzcnt(&m_code.emit, 32, Ra, Rs);
      needs_test = true;
    }
    else
    {
      common_x64_bsr(&m_code.emit, 32, Ra, Rs);
      x64_fixup_branch_t gotone = common_x64_j_cc(&m_code.emit, CC_NZ, X64_JUMP_SHORT);
      common_x64_mov(&m_code.emit, 32, Ra, common_x64_imm32(63));
      common_x64_set_jump_target(&m_code.emit, gotone);
      common_x64_xor(&m_code.emit, 32, Ra, common_x64_imm8(0x1f));  // flip order
    }
  }

  if (inst.Rc)
    ComputeRC(a, needs_test, false);
}

void Jit64::twX(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITIntegerOff);

  s32 a = inst.RA;

  if (inst.OPCD == 3)  // twi
  {
    RCOpArg Ra = gpr.UseNoImm(a, RCMode::Read);
    RegCache::Realize(Ra);
    common_x64_cmp(&m_code.emit, 32, Ra, common_x64_imm32((s32)(s16)inst.SIMM_16));
  }
  else  // tw
  {
    s32 b = inst.RB;
    RCX64Reg Ra = gpr.Bind(a, RCMode::Read);
    RCOpArg Rb = gpr.Use(b, RCMode::Read);
    RegCache::Realize(Ra, Rb);
    common_x64_cmp(&m_code.emit, 32, Ra, Rb);
  }

  constexpr CCFlags conditions[5] = {CC_A, CC_B, CC_E, CC_G, CC_L};
  Common::SmallVector<x64_fixup_branch_t, 5> fixups;

  for (size_t i = 0; i < 5; i++)
  {
    if (inst.TO & (1 << i))
    {
      x64_fixup_branch_t f = common_x64_j_cc(&m_code.emit, conditions[i], X64_JUMP_NEAR);
      fixups.push_back(f);
    }
  }

  if (!fixups.empty())
  {
    SwitchToFarCode();

    RCForkGuard gpr_guard = gpr.Fork();
    RCForkGuard fpr_guard = fpr.Fork();

    for (const x64_fixup_branch_t& fixup : fixups)
    {
      common_x64_set_jump_target(&m_code.emit, fixup);
    }
    common_x64_lock(&m_code.emit);
    common_x64_or(&m_code.emit, 32, PPCSTATE(Exceptions), common_x64_imm32(EXCEPTION_PROGRAM));
    common_x64_mov(&m_code.emit, 32, PPCSTATE_SRR1,
                   common_x64_imm32(static_cast<u32>(ProgramExceptionCause::Trap)));

    gpr.Flush();
    fpr.Flush();

    common_x64_mov(&m_code.emit, 32, PPCSTATE(pc), common_x64_imm32(js.compilerPC));
    WriteExceptionExit();

    SwitchToNearCode();
  }

  if (!analyzer.HasOption(PPCAnalyst::PPCAnalyzer::OPTION_CONDITIONAL_CONTINUE))
  {
    gpr.Flush();
    fpr.Flush();
    WriteExit(js.compilerPC + 4);
  }
}
