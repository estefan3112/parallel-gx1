// Copyright 2014 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/JitArm64/Jit.h"

#include "Common/Arm64Emitter.h"
#include "Common/CommonTypes.h"

#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/PowerPC/JitArm64/JitArm64_RegCache.h"
#include "Core/PowerPC/PPCTables.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"


void JitArm64::sc(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITBranchOff);

  gpr.Flush(FlushMode::Full, ARM64_REG_INVALID_REG);
  fpr.Flush(FlushMode::Full, ARM64_REG_INVALID_REG);

  {
    auto WA = gpr.GetScopedReg();
    common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(Exceptions));
    common_arm64_orr_imm(&m_code.emit, WA, WA,
                         common_arm64_logical_imm(EXCEPTION_SYSCALL, ARM64_GPR_B32));
    common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(Exceptions));
  }

  WriteExceptionExit(js.compilerPC + 4, false, true);
}

void JitArm64::rfi(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITBranchOff);

  gpr.Flush(FlushMode::Full, ARM64_REG_INVALID_REG);
  fpr.Flush(FlushMode::Full, ARM64_REG_INVALID_REG);

  // See Interpreter rfi for details
  const u32 mask = 0x87C0FFFF;
  const u32 clearMSR13 = 0xFFFBFFFF;  // Mask used to clear the bit MSR[13]
  // MSR = ((MSR & ~mask) | (SRR1 & mask)) & clearMSR13;
  // R0 = MSR location
  // R1 = MSR contents
  // R2 = Mask
  // R3 = Mask
  auto WA = gpr.GetScopedReg();
  {
    auto WB = gpr.GetScopedReg();
    auto WC = gpr.GetScopedReg();

    common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, WC, PPC_REG, PPCSTATE_OFF(msr));

    common_arm64_andi2r(&m_code.emit, WC, WC, (~mask) & clearMSR13, WA);  // rD = Masked MSR

    common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG,
                     PPCSTATE_OFF_SPR(SPR_SRR1));  // rB contains SRR1 here

    common_arm64_andi2r(&m_code.emit, WA, WA, mask & clearMSR13,
                        WB);                     // rB contains masked SRR1 here
    common_arm64_orr(&m_code.emit, WA, WA, WC);  // rB = Masked MSR OR masked SRR1

    common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG,
                     PPCSTATE_OFF(msr));  // STR rB in to rA
  }

  MSRUpdated(WA);

  common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF_SPR(SPR_SRR0));

  WriteExceptionExit(WA);
}

void JitArm64::bx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITBranchOff);

  Arm64GPRCache::ScopedARM64Reg WA = ARM64_REG_INVALID_REG;
  if (inst.LK)
  {
    WA = gpr.GetScopedReg();
    common_arm64_movi2r(&m_code.emit, WA, js.compilerPC + 4);
    common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF_SPR(SPR_LR));
  }

  if (!js.isLastInstruction)
  {
    if (inst.LK && !js.op->skipLRStack)
    {
      // We have to fake the stack as the RET instruction was not
      // found in the same block. This is a big overhead, but still
      // better than calling the dispatcher.
      FakeLKExit(js.compilerPC + 4, WA);
    }

    return;
  }

  gpr.Flush(FlushMode::Full, ARM64_REG_INVALID_REG);
  fpr.Flush(FlushMode::Full, ARM64_REG_INVALID_REG);

  if (js.op->branchIsIdleLoop)
  {
    if (WA == ARM64_REG_INVALID_REG)
      WA = gpr.GetScopedReg();

    // make idle loops go faster
    ARM64Reg XA = common_arm64_encode_reg_to_64(WA);

    common_arm64_movp2r(&m_code.emit, XA, (const void*)ct_global_idle);
    common_arm64_blr(&m_code.emit, XA);
    WA.Unlock();

    WriteExceptionExit(js.op->branchTo);
    return;
  }

  WriteExit(js.op->branchTo, inst.LK, js.compilerPC + 4, WA);
}

void JitArm64::bcx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITBranchOff);

  auto WA = gpr.GetScopedReg();
  // If WA isn't needed for WriteExit, it can be safely clobbered.
  auto WB = (inst.LK && !js.op->branchIsIdleLoop) ? gpr.GetScopedReg() :
                                                    Arm64GPRCache::ScopedARM64Reg(WA.GetReg());

  {
    arm64_fixup_branch_t pCTRDontBranch;
    if ((inst.BO & BO_DONT_DECREMENT_FLAG) == 0)  // Decrement and test CTR
    {
      common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF_SPR(SPR_CTR));
      common_arm64_subs_imm(&m_code.emit, WA, WA, 1, false);
      common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF_SPR(SPR_CTR));

      if (inst.BO & BO_BRANCH_IF_CTR_0)
        pCTRDontBranch = common_arm64_b_cc(&m_code.emit, CC_NEQ);
      else
        pCTRDontBranch = common_arm64_b_cc(&m_code.emit, CC_EQ);
    }

    arm64_fixup_branch_t pConditionDontBranch;

    if ((inst.BO & BO_DONT_CHECK_CONDITION) == 0)  // Test a CR bit
    {
      pConditionDontBranch =
          JumpIfCRFieldBit(inst.BI >> 2, 3 - (inst.BI & 3), !(inst.BO_2 & BO_BRANCH_IF_TRUE));
    }

    if (inst.LK)
    {
      common_arm64_movi2r(&m_code.emit, WA, js.compilerPC + 4);
      common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF_SPR(SPR_LR));
    }

    gpr.Flush(FlushMode::MaintainState, WB);
    fpr.Flush(FlushMode::MaintainState, ARM64_REG_INVALID_REG);

    if (js.op->branchIsIdleLoop)
    {
      // make idle loops go faster
      ARM64Reg XA = common_arm64_encode_reg_to_64(WA);

      common_arm64_movp2r(&m_code.emit, XA, (const void*)ct_global_idle);
      common_arm64_blr(&m_code.emit, XA);

      WriteExceptionExit(js.op->branchTo);
    }
    else
    {
      WriteExit(js.op->branchTo, inst.LK, js.compilerPC + 4, WA);
    }

    if ((inst.BO & BO_DONT_CHECK_CONDITION) == 0)
      common_arm64_set_jump_target(&m_code.emit, pConditionDontBranch);
    if ((inst.BO & BO_DONT_DECREMENT_FLAG) == 0)
      common_arm64_set_jump_target(&m_code.emit, pCTRDontBranch);
  }

  if (!analyzer.HasOption(PPCAnalyst::PPCAnalyzer::OPTION_CONDITIONAL_CONTINUE))
  {
    gpr.Flush(FlushMode::Full, WA);
    fpr.Flush(FlushMode::Full, ARM64_REG_INVALID_REG);
    WriteExit(js.compilerPC + 4);
  }
}

void JitArm64::bcctrx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITBranchOff);

  // Rare condition seen in (just some versions of?) Nintendo's NES Emulator
  // BO_2 == 001zy -> b if false
  // BO_2 == 011zy -> b if true
  FALLBACK_IF(!(inst.BO_2 & BO_DONT_CHECK_CONDITION));

  // bcctrx doesn't decrement and/or test CTR
  ASSERT_MSG(DYNA_REC, inst.BO_2 & BO_DONT_DECREMENT_FLAG,
             "bcctrx with decrement and test CTR option is invalid!");

  // BO_2 == 1z1zz -> b always

  // NPC = CTR & 0xfffffffc;
  gpr.Flush(FlushMode::Full, ARM64_REG_INVALID_REG);
  fpr.Flush(FlushMode::Full, ARM64_REG_INVALID_REG);

  Arm64GPRCache::ScopedARM64Reg WB = ARM64_REG_INVALID_REG;
  if (inst.LK_3)
  {
    WB = gpr.GetScopedReg();
    common_arm64_movi2r(&m_code.emit, WB, js.compilerPC + 4);
    common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, WB, PPC_REG, PPCSTATE_OFF_SPR(SPR_LR));
  }

  auto WA = gpr.GetScopedReg();

  common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF_SPR(SPR_CTR));
  common_arm64_and_imm(&m_code.emit, WA, WA, common_arm64_logical_imm(~0x3, ARM64_GPR_B32));

  WriteExit(WA, inst.LK_3, js.compilerPC + 4, WB);
}

void JitArm64::bclrx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITBranchOff);

  bool conditional =
      (inst.BO & BO_DONT_DECREMENT_FLAG) == 0 || (inst.BO & BO_DONT_CHECK_CONDITION) == 0;

  auto WA = gpr.GetScopedReg();
  Arm64GPRCache::ScopedARM64Reg WB;
  if (conditional || inst.LK)
    WB = gpr.GetScopedReg();

  {
    arm64_fixup_branch_t pCTRDontBranch;
    if ((inst.BO & BO_DONT_DECREMENT_FLAG) == 0)  // Decrement and test CTR
    {
      common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF_SPR(SPR_CTR));
      common_arm64_subs_imm(&m_code.emit, WA, WA, 1, false);
      common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF_SPR(SPR_CTR));

      if (inst.BO & BO_BRANCH_IF_CTR_0)
        pCTRDontBranch = common_arm64_b_cc(&m_code.emit, CC_NEQ);
      else
        pCTRDontBranch = common_arm64_b_cc(&m_code.emit, CC_EQ);
    }

    arm64_fixup_branch_t pConditionDontBranch;
    if ((inst.BO & BO_DONT_CHECK_CONDITION) == 0)  // Test a CR bit
    {
      pConditionDontBranch =
          JumpIfCRFieldBit(inst.BI >> 2, 3 - (inst.BI & 3), !(inst.BO_2 & BO_BRANCH_IF_TRUE));
    }

    common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF_SPR(SPR_LR));
    common_arm64_and_imm(&m_code.emit, WA, WA, common_arm64_logical_imm(~0x3, ARM64_GPR_B32));

    if (inst.LK)
    {
      common_arm64_movi2r(&m_code.emit, WB, js.compilerPC + 4);
      common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, WB, PPC_REG, PPCSTATE_OFF_SPR(SPR_LR));
    }

    gpr.Flush(conditional ? FlushMode::MaintainState : FlushMode::Full, WB);
    fpr.Flush(conditional ? FlushMode::MaintainState : FlushMode::Full, ARM64_REG_INVALID_REG);

    if (js.op->branchIsIdleLoop)
    {
      // make idle loops go faster
      ARM64Reg XA = common_arm64_encode_reg_to_64(WA);

      common_arm64_movp2r(&m_code.emit, XA, (const void*)ct_global_idle);
      common_arm64_blr(&m_code.emit, XA);

      WriteExceptionExit(js.op->branchTo);
    }
    else
    {
      WriteBLRExit(WA);
    }

    if ((inst.BO & BO_DONT_CHECK_CONDITION) == 0)
      common_arm64_set_jump_target(&m_code.emit, pConditionDontBranch);
    if ((inst.BO & BO_DONT_DECREMENT_FLAG) == 0)
      common_arm64_set_jump_target(&m_code.emit, pCTRDontBranch);
  }

  if (!analyzer.HasOption(PPCAnalyst::PPCAnalyzer::OPTION_CONDITIONAL_CONTINUE))
  {
    gpr.Flush(FlushMode::Full, WA);
    fpr.Flush(FlushMode::Full, ARM64_REG_INVALID_REG);
    WriteExit(js.compilerPC + 4);
  }
}
