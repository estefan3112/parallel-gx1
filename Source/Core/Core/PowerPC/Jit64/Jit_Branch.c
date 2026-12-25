/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/Jit64/Jit.h"

#include "Core/CoreTiming.h"
#include "Core/PowerPC/Interpreter/ExceptionUtils.h"

/* The branches are known good, or at least reasonably good.
 * No need for a disable-mechanism. */

/* If defined, clears CR0 at blr and bl-s. If the assumption that
 * flags never carry over between functions holds, then the task for
 * an optimizer becomes much easier. */

/* #define ACID_TEST */

/* Zelda and many more games seem to pass the Acid Test. */

void jit64_sc(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   reg_cache_t *gpr = &jit->gpr;
   reg_cache_t *fpr = &jit->fpr;
   JIT64_DISABLE(bJITBranchOff);

   rc_flush(gpr, RC_ALL_PREGS, RC_FLUSH_FULL);
   rc_flush(fpr, RC_ALL_PREGS, RC_FLUSH_FULL);
   common_x64_mov(emit, 32, PPCSTATE(pc), common_x64_imm32(js->compilerPC + 4));
   common_x64_lock(emit);
   common_x64_or(emit, 32, PPCSTATE(Exceptions), common_x64_imm32(EXCEPTION_SYSCALL));
   jit64_write_exception_exit(jit);
}

void jit64_rfi(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   reg_cache_t *fpr = &jit->fpr;
   /* See Interpreter rfi for details */
   const u32 mask = 0x87C0FFFF;
   const u32 clearMSR13 = 0xFFFBFFFF; /* Mask used to clear the bit MSR[13] */

   JIT64_DISABLE(bJITBranchOff);

   rc_flush(gpr, RC_ALL_PREGS, RC_FLUSH_FULL);
   rc_flush(fpr, RC_ALL_PREGS, RC_FLUSH_FULL);

   /* MSR = ((MSR & ~mask) | (SRR1 & mask)) & clearMSR13; */
   common_x64_and(emit, 32, PPCSTATE(msr), common_x64_imm32((~mask) & clearMSR13));
   common_x64_mov(emit, 32, common_x64_r(RSCRATCH), PPCSTATE_SRR1);
   common_x64_and(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(mask & clearMSR13));
   common_x64_or(emit, 32, PPCSTATE(msr), common_x64_r(RSCRATCH));

   /* Call MSRUpdated to update feature_flags. Only the bits that come from SRR1
    * are relevant for this, so it's fine to pass in RSCRATCH in place of msr. */
   jit64_msr_updated(jit, common_x64_r(RSCRATCH), RSCRATCH2);

   /* NPC = SRR0; */
   common_x64_mov(emit, 32, common_x64_r(RSCRATCH), PPCSTATE_SRR0);
   jit64_write_rfi_exit_dest_in_rscratch(jit);
}

void jit64_bx(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   reg_cache_t *gpr = &jit->gpr;
   reg_cache_t *fpr = &jit->fpr;
   JIT64_DISABLE(bJITBranchOff);

   /* We must always process the following sentence
    * even if the blocks are merged by the analyzer. */
   if (inst.LK)
      common_x64_mov(emit, 32, PPCSTATE_LR, common_x64_imm32(js->compilerPC + 4));

   /* If this is not the last instruction of a block,
    * we will skip the rest process.
    * Because the analyzer merged the blocks. */
   if (!js->isLastInstruction)
   {
      if (inst.LK && !js->op->skipLRStack)
      {
         /* We have to fake the stack as the RET instruction was not
          * found in the same block. This is a big overhead, but still
          * better than calling the dispatcher. */
         jit64_fake_bl_call(jit, js->compilerPC + 4);
      }
      return;
   }

   rc_flush(gpr, RC_ALL_PREGS, RC_FLUSH_FULL);
   rc_flush(fpr, RC_ALL_PREGS, RC_FLUSH_FULL);

#ifdef ACID_TEST
   if (inst.LK)
      common_x64_and(emit, 32, PPCSTATE(cr), common_x64_imm32(~(0xFF000000)));
#endif
   if (js->op->branchIsIdleLoop)
   {
      jit64_write_idle_exit(jit, js->op->branchTo);
   }
   else
   {
      jit64_write_exit(jit, js->op->branchTo, inst.LK, js->compilerPC + 4);
   }
}

/* TODO - optimize to hell and beyond
 * TODO - make nice easy to optimize special cases for the most common
 * variants of this instruction. */
void jit64_bcx(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   reg_cache_t *gpr = &jit->gpr;
   reg_cache_t *fpr = &jit->fpr;
   x64_fixup_branch_t pCTRDontBranch, pConditionDontBranch;

   JIT64_DISABLE(bJITBranchOff);

   /* USES_CR */

   if ((inst.BO & BO_DONT_DECREMENT_FLAG) == 0)
   {
      /* Decrement and test CTR */
      common_x64_sub(emit, 32, PPCSTATE_CTR, common_x64_imm8(1));
      if (inst.BO & BO_BRANCH_IF_CTR_0)
         pCTRDontBranch = common_x64_j_cc(emit, CC_NZ, X64_JUMP_NEAR);
      else
         pCTRDontBranch = common_x64_j_cc(emit, CC_Z, X64_JUMP_NEAR);
   }

   if ((inst.BO & BO_DONT_CHECK_CONDITION) == 0)
   {
      /* Test a CR bit */
      pConditionDontBranch = jit64_jump_if_cr_field_bit(
            jit, inst.BI >> 2, 3 - (inst.BI & 3), !(inst.BO_2 & BO_BRANCH_IF_TRUE));
   }

   if (inst.LK)
      common_x64_mov(emit, 32, PPCSTATE_LR, common_x64_imm32(js->compilerPC + 4));

   /* If this is not the last instruction of a block
    * and an unconditional branch, we will skip the rest process.
    * Because the analyzer merged the blocks. */
   if (!js->isLastInstruction && (inst.BO & BO_DONT_DECREMENT_FLAG)
         && (inst.BO & BO_DONT_CHECK_CONDITION))
   {
      if (inst.LK && !js->op->skipLRStack)
      {
         /* We have to fake the stack as the RET instruction was not
          * found in the same block. This is a big overhead, but still
          * better than calling the dispatcher. */
         jit64_fake_bl_call(jit, js->compilerPC + 4);
      }
      return;
   }

   {
      rc_fork_t gpr_guard, fpr_guard;

      rc_fork(gpr, &gpr_guard);
      rc_fork(fpr, &fpr_guard);
      rc_flush(gpr, RC_ALL_PREGS, RC_FLUSH_FULL);
      rc_flush(fpr, RC_ALL_PREGS, RC_FLUSH_FULL);

      if (js->op->branchIsIdleLoop)
      {
         jit64_write_idle_exit(jit, js->op->branchTo);
      }
      else
      {
         jit64_write_exit(jit, js->op->branchTo, inst.LK, js->compilerPC + 4);
      }
      rc_end_fork(&fpr_guard);
      rc_end_fork(&gpr_guard);
   }

   if ((inst.BO & BO_DONT_CHECK_CONDITION) == 0)
      common_x64_set_jump_target(emit, pConditionDontBranch);
   if ((inst.BO & BO_DONT_DECREMENT_FLAG) == 0)
      common_x64_set_jump_target(emit, pCTRDontBranch);

   if (!(jit->base.analyzer.options & PPC_ANALYST_CONDITIONAL_CONTINUE))
   {
      rc_flush(gpr, RC_ALL_PREGS, RC_FLUSH_FULL);
      rc_flush(fpr, RC_ALL_PREGS, RC_FLUSH_FULL);
      jit64_write_exit(jit, js->compilerPC + 4, false, 0);
   }
}

void jit64_bcctrx(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   reg_cache_t *gpr = &jit->gpr;
   reg_cache_t *fpr = &jit->fpr;
   JIT64_DISABLE(bJITBranchOff);

   /* bcctrx doesn't decrement and/or test CTR */
   JIT64_DEBUG_ASSERT(inst.BO_2 & BO_DONT_DECREMENT_FLAG);

   if (inst.BO_2 & BO_DONT_CHECK_CONDITION)
   {
      /* BO_2 == 1z1zz -> b always */

      /* NPC = CTR & 0xfffffffc; */
      rc_flush(gpr, RC_ALL_PREGS, RC_FLUSH_FULL);
      rc_flush(fpr, RC_ALL_PREGS, RC_FLUSH_FULL);

      common_x64_mov(emit, 32, common_x64_r(RSCRATCH), PPCSTATE_CTR);
      if (inst.LK_3)
         common_x64_mov(emit, 32, PPCSTATE_LR, common_x64_imm32(js->compilerPC + 4));
      /* LR = PC + 4; */
      common_x64_and(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(0xFFFFFFFC));
      jit64_write_exit_dest_in_rscratch(jit, inst.LK_3, js->compilerPC + 4);
   }
   else
   {
      /* Rare condition seen in (just some versions of?) Nintendo's NES Emulator */

      /* BO_2 == 001zy -> b if false
       * BO_2 == 011zy -> b if true */

      x64_fixup_branch_t b = jit64_jump_if_cr_field_bit(
            jit, inst.BI >> 2, 3 - (inst.BI & 3), !(inst.BO_2 & BO_BRANCH_IF_TRUE));

      common_x64_mov(emit, 32, common_x64_r(RSCRATCH), PPCSTATE_CTR);
      common_x64_and(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(0xFFFFFFFC));
      /* MOV(32, PPCSTATE(pc), R(RSCRATCH)); => Already done in WriteExitDestInRSCRATCH() */
      if (inst.LK_3)
         common_x64_mov(emit, 32, PPCSTATE_LR, common_x64_imm32(js->compilerPC + 4));
      /* LR = PC + 4; */

      {
         rc_fork_t gpr_guard, fpr_guard;

         rc_fork(gpr, &gpr_guard);
         rc_fork(fpr, &fpr_guard);
         rc_flush(gpr, RC_ALL_PREGS, RC_FLUSH_FULL);
         rc_flush(fpr, RC_ALL_PREGS, RC_FLUSH_FULL);
         jit64_write_exit_dest_in_rscratch(jit, inst.LK_3, js->compilerPC + 4);
         /* Would really like to continue the block here, but it ends. TODO. */
         rc_end_fork(&fpr_guard);
         rc_end_fork(&gpr_guard);
      }
      common_x64_set_jump_target(emit, b);

      if (!(jit->base.analyzer.options & PPC_ANALYST_CONDITIONAL_CONTINUE))
      {
         rc_flush(gpr, RC_ALL_PREGS, RC_FLUSH_FULL);
         rc_flush(fpr, RC_ALL_PREGS, RC_FLUSH_FULL);
         jit64_write_exit(jit, js->compilerPC + 4, false, 0);
      }
   }
}

void jit64_bclrx(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   reg_cache_t *gpr = &jit->gpr;
   reg_cache_t *fpr = &jit->fpr;
   x64_fixup_branch_t pCTRDontBranch, pConditionDontBranch;

   JIT64_DISABLE(bJITBranchOff);

   if ((inst.BO & BO_DONT_DECREMENT_FLAG) == 0)
   {
      /* Decrement and test CTR */
      common_x64_sub(emit, 32, PPCSTATE_CTR, common_x64_imm8(1));
      if (inst.BO & BO_BRANCH_IF_CTR_0)
         pCTRDontBranch = common_x64_j_cc(emit, CC_NZ, X64_JUMP_NEAR);
      else
         pCTRDontBranch = common_x64_j_cc(emit, CC_Z, X64_JUMP_NEAR);
   }

   if ((inst.BO & BO_DONT_CHECK_CONDITION) == 0)
   {
      /* Test a CR bit */
      pConditionDontBranch = jit64_jump_if_cr_field_bit(
            jit, inst.BI >> 2, 3 - (inst.BI & 3), !(inst.BO_2 & BO_BRANCH_IF_TRUE));
   }

/* This below line can be used to prove that blr "eats flags" in practice.
 * This observation could let us do some useful optimizations. */
#ifdef ACID_TEST
   common_x64_and(emit, 32, PPCSTATE(cr), common_x64_imm32(~(0xFF000000)));
#endif

   common_x64_mov(emit, 32, common_x64_r(RSCRATCH), PPCSTATE_LR);
   /* We don't have to do this because WriteBLRExit handles it for us. Specifically, since we only
    * ever push divisible-by-four instruction addresses onto the stack, if the return address
    * matches, we're already good. If it doesn't match, the mispredicted-BLR code handles the
    * fixup. */
   if (!jit->base.m_enable_blr_optimization)
      common_x64_and(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(0xFFFFFFFC));
   if (inst.LK)
      common_x64_mov(emit, 32, PPCSTATE_LR, common_x64_imm32(js->compilerPC + 4));

   {
      rc_fork_t gpr_guard, fpr_guard;

      rc_fork(gpr, &gpr_guard);
      rc_fork(fpr, &fpr_guard);
      rc_flush(gpr, RC_ALL_PREGS, RC_FLUSH_FULL);
      rc_flush(fpr, RC_ALL_PREGS, RC_FLUSH_FULL);

      if (js->op->branchIsIdleLoop)
      {
         jit64_write_idle_exit(jit, js->op->branchTo);
      }
      else
      {
         jit64_write_blr_exit(jit);
      }
      rc_end_fork(&fpr_guard);
      rc_end_fork(&gpr_guard);
   }

   if ((inst.BO & BO_DONT_CHECK_CONDITION) == 0)
      common_x64_set_jump_target(emit, pConditionDontBranch);
   if ((inst.BO & BO_DONT_DECREMENT_FLAG) == 0)
      common_x64_set_jump_target(emit, pCTRDontBranch);

   if (!(jit->base.analyzer.options & PPC_ANALYST_CONDITIONAL_CONTINUE))
   {
      rc_flush(gpr, RC_ALL_PREGS, RC_FLUSH_FULL);
      rc_flush(fpr, RC_ALL_PREGS, RC_FLUSH_FULL);
      jit64_write_exit(jit, js->compilerPC + 4, false, 0);
   }
}
