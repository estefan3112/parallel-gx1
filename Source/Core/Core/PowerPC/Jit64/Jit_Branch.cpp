// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/Jit64/Jit.h"

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/x64Emitter.h"
#include "Core/PowerPC/Gekko.h"
#include "Core/PowerPC/Jit64/RegCache/JitRegCache.h"
#include "Core/PowerPC/Jit64Common/Jit64PowerPCState.h"
#include "Core/PowerPC/PPCAnalyst.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"

// The branches are known good, or at least reasonably good.
// No need for a disable-mechanism.

// If defined, clears CR0 at blr and bl-s. If the assumption that
// flags never carry over between functions holds, then the task for
// an optimizer becomes much easier.

// #define ACID_TEST

// Zelda and many more games seem to pass the Acid Test.


void Jit64::sc(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITBranchOff);

  gpr.Flush();
  fpr.Flush();
  common_x64_mov(&m_code.emit, 32, PPCSTATE(pc), common_x64_imm32(js.compilerPC + 4));
  common_x64_lock(&m_code.emit);
  common_x64_or(&m_code.emit, 32, PPCSTATE(Exceptions), common_x64_imm32(EXCEPTION_SYSCALL));
  WriteExceptionExit();
}

void Jit64::rfi(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITBranchOff);

  gpr.Flush();
  fpr.Flush();

  // See Interpreter rfi for details
  const u32 mask = 0x87C0FFFF;
  const u32 clearMSR13 = 0xFFFBFFFF;  // Mask used to clear the bit MSR[13]
  // MSR = ((MSR & ~mask) | (SRR1 & mask)) & clearMSR13;
  common_x64_and(&m_code.emit, 32, PPCSTATE(msr), common_x64_imm32((~mask) & clearMSR13));
  common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), PPCSTATE_SRR1);
  common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(mask & clearMSR13));
  common_x64_or(&m_code.emit, 32, PPCSTATE(msr), common_x64_r(RSCRATCH));

  // Call MSRUpdated to update feature_flags. Only the bits that come from SRR1
  // are relevant for this, so it's fine to pass in RSCRATCH in place of msr.
  MSRUpdated(common_x64_r(RSCRATCH), RSCRATCH2);

  // NPC = SRR0;
  common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), PPCSTATE_SRR0);
  WriteRfiExitDestInRSCRATCH();
}

void Jit64::bx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITBranchOff);

  // We must always process the following sentence
  // even if the blocks are merged by PPCAnalyst::Flatten().
  if (inst.LK)
    common_x64_mov(&m_code.emit, 32, PPCSTATE_LR, common_x64_imm32(js.compilerPC + 4));

  // If this is not the last instruction of a block,
  // we will skip the rest process.
  // Because PPCAnalyst::Flatten() merged the blocks.
  if (!js.isLastInstruction)
  {
    if (inst.LK && !js.op->skipLRStack)
    {
      // We have to fake the stack as the RET instruction was not
      // found in the same block. This is a big overhead, but still
      // better than calling the dispatcher.
      FakeBLCall(js.compilerPC + 4);
    }
    return;
  }

  gpr.Flush();
  fpr.Flush();

#ifdef ACID_TEST
  if (inst.LK)
    common_x64_and(&m_code.emit, 32, PPCSTATE(cr), common_x64_imm32(~(0xFF000000)));
#endif
  if (js.op->branchIsIdleLoop)
  {
    WriteIdleExit(js.op->branchTo);
  }
  else
  {
    WriteExit(js.op->branchTo, inst.LK, js.compilerPC + 4);
  }
}

// TODO - optimize to hell and beyond
// TODO - make nice easy to optimize special cases for the most common
// variants of this instruction.
void Jit64::bcx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITBranchOff);

  // USES_CR

  x64_fixup_branch_t pCTRDontBranch;
  if ((inst.BO & BO_DONT_DECREMENT_FLAG) == 0)  // Decrement and test CTR
  {
    common_x64_sub(&m_code.emit, 32, PPCSTATE_CTR, common_x64_imm8(1));
    if (inst.BO & BO_BRANCH_IF_CTR_0)
      pCTRDontBranch = common_x64_j_cc(&m_code.emit, CC_NZ, X64_JUMP_NEAR);
    else
      pCTRDontBranch = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_NEAR);
  }

  x64_fixup_branch_t pConditionDontBranch;
  if ((inst.BO & BO_DONT_CHECK_CONDITION) == 0)  // Test a CR bit
  {
    pConditionDontBranch =
        JumpIfCRFieldBit(inst.BI >> 2, 3 - (inst.BI & 3), !(inst.BO_2 & BO_BRANCH_IF_TRUE));
  }

  if (inst.LK)
    common_x64_mov(&m_code.emit, 32, PPCSTATE_LR, common_x64_imm32(js.compilerPC + 4));

  // If this is not the last instruction of a block
  // and an unconditional branch, we will skip the rest process.
  // Because PPCAnalyst::Flatten() merged the blocks.
  if (!js.isLastInstruction && (inst.BO & BO_DONT_DECREMENT_FLAG) &&
      (inst.BO & BO_DONT_CHECK_CONDITION))
  {
    if (inst.LK && !js.op->skipLRStack)
    {
      // We have to fake the stack as the RET instruction was not
      // found in the same block. This is a big overhead, but still
      // better than calling the dispatcher.
      FakeBLCall(js.compilerPC + 4);
    }
    return;
  }

  {
    RCForkGuard gpr_guard = gpr.Fork();
    RCForkGuard fpr_guard = fpr.Fork();
    gpr.Flush();
    fpr.Flush();

    if (js.op->branchIsIdleLoop)
    {
      WriteIdleExit(js.op->branchTo);
    }
    else
    {
      WriteExit(js.op->branchTo, inst.LK, js.compilerPC + 4);
    }
  }

  if ((inst.BO & BO_DONT_CHECK_CONDITION) == 0)
    common_x64_set_jump_target(&m_code.emit, pConditionDontBranch);
  if ((inst.BO & BO_DONT_DECREMENT_FLAG) == 0)
    common_x64_set_jump_target(&m_code.emit, pCTRDontBranch);

  if (!analyzer.HasOption(PPCAnalyst::PPCAnalyzer::OPTION_CONDITIONAL_CONTINUE))
  {
    gpr.Flush();
    fpr.Flush();
    WriteExit(js.compilerPC + 4);
  }
}

void Jit64::bcctrx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITBranchOff);

  // bcctrx doesn't decrement and/or test CTR
  DEBUG_ASSERT_MSG(POWERPC, inst.BO_2 & BO_DONT_DECREMENT_FLAG,
                   "bcctrx with decrement and test CTR option is invalid!");

  if (inst.BO_2 & BO_DONT_CHECK_CONDITION)
  {
    // BO_2 == 1z1zz -> b always

    // NPC = CTR & 0xfffffffc;
    gpr.Flush();
    fpr.Flush();

    common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), PPCSTATE_CTR);
    if (inst.LK_3)
      common_x64_mov(&m_code.emit, 32, PPCSTATE_LR,
                     common_x64_imm32(js.compilerPC + 4));  // LR = PC + 4;
    common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(0xFFFFFFFC));
    WriteExitDestInRSCRATCH(inst.LK_3, js.compilerPC + 4);
  }
  else
  {
    // Rare condition seen in (just some versions of?) Nintendo's NES Emulator

    // BO_2 == 001zy -> b if false
    // BO_2 == 011zy -> b if true

    x64_fixup_branch_t b =
        JumpIfCRFieldBit(inst.BI >> 2, 3 - (inst.BI & 3), !(inst.BO_2 & BO_BRANCH_IF_TRUE));
    common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), PPCSTATE_CTR);
    common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(0xFFFFFFFC));
    // MOV(32, PPCSTATE(pc), R(RSCRATCH)); => Already done in WriteExitDestInRSCRATCH()
    if (inst.LK_3)
      common_x64_mov(&m_code.emit, 32, PPCSTATE_LR,
                     common_x64_imm32(js.compilerPC + 4));  // LR = PC + 4;

    {
      RCForkGuard gpr_guard = gpr.Fork();
      RCForkGuard fpr_guard = fpr.Fork();
      gpr.Flush();
      fpr.Flush();
      WriteExitDestInRSCRATCH(inst.LK_3, js.compilerPC + 4);
      // Would really like to continue the block here, but it ends. TODO.
    }
    common_x64_set_jump_target(&m_code.emit, b);

    if (!analyzer.HasOption(PPCAnalyst::PPCAnalyzer::OPTION_CONDITIONAL_CONTINUE))
    {
      gpr.Flush();
      fpr.Flush();
      WriteExit(js.compilerPC + 4);
    }
  }
}

void Jit64::bclrx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITBranchOff);

  x64_fixup_branch_t pCTRDontBranch;
  if ((inst.BO & BO_DONT_DECREMENT_FLAG) == 0)  // Decrement and test CTR
  {
    common_x64_sub(&m_code.emit, 32, PPCSTATE_CTR, common_x64_imm8(1));
    if (inst.BO & BO_BRANCH_IF_CTR_0)
      pCTRDontBranch = common_x64_j_cc(&m_code.emit, CC_NZ, X64_JUMP_NEAR);
    else
      pCTRDontBranch = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_NEAR);
  }

  x64_fixup_branch_t pConditionDontBranch;
  if ((inst.BO & BO_DONT_CHECK_CONDITION) == 0)  // Test a CR bit
  {
    pConditionDontBranch =
        JumpIfCRFieldBit(inst.BI >> 2, 3 - (inst.BI & 3), !(inst.BO_2 & BO_BRANCH_IF_TRUE));
  }

// This below line can be used to prove that blr "eats flags" in practice.
// This observation could let us do some useful optimizations.
#ifdef ACID_TEST
  common_x64_and(&m_code.emit, 32, PPCSTATE(cr), common_x64_imm32(~(0xFF000000)));
#endif

  common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), PPCSTATE_LR);
  // We don't have to do this because WriteBLRExit handles it for us. Specifically, since we only
  // ever push divisible-by-four instruction addresses onto the stack, if the return address
  // matches, we're already good. If it doesn't match, the mispredicted-BLR code handles the fixup.
  if (!m_enable_blr_optimization)
    common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(0xFFFFFFFC));
  if (inst.LK)
    common_x64_mov(&m_code.emit, 32, PPCSTATE_LR, common_x64_imm32(js.compilerPC + 4));

  {
    RCForkGuard gpr_guard = gpr.Fork();
    RCForkGuard fpr_guard = fpr.Fork();
    gpr.Flush();
    fpr.Flush();

    if (js.op->branchIsIdleLoop)
    {
      WriteIdleExit(js.op->branchTo);
    }
    else
    {
      WriteBLRExit();
    }
  }

  if ((inst.BO & BO_DONT_CHECK_CONDITION) == 0)
    common_x64_set_jump_target(&m_code.emit, pConditionDontBranch);
  if ((inst.BO & BO_DONT_DECREMENT_FLAG) == 0)
    common_x64_set_jump_target(&m_code.emit, pCTRDontBranch);

  if (!analyzer.HasOption(PPCAnalyst::PPCAnalyzer::OPTION_CONDITIONAL_CONTINUE))
  {
    gpr.Flush();
    fpr.Flush();
    WriteExit(js.compilerPC + 4);
  }
}
