/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/JitArm64/Jit.h"

#include "Core/CoreTiming.h"

void jit_arm64_sc(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   JIT_ARM64_DISABLE(bJITBranchOff);

   arm64_gpr_flush(gpr, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);
   arm64_fpr_flush(fpr, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);

   {
      ARM64Reg WA = arm64_rc_get_reg(gpr);

      common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(Exceptions));
      common_arm64_orr_imm(
            emit, WA, WA, common_arm64_logical_imm(EXCEPTION_SYSCALL, ARM64_GPR_B32));
      common_arm64_str(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(Exceptions));
      arm64_rc_unlock_reg(gpr, WA);
   }

   jit_arm64_write_exception_exit(jit, js->compilerPC + 4, false, true);
}

void jit_arm64_rfi(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   /* See Interpreter rfi for details */
   const u32 mask = 0x87C0FFFF;
   const u32 clearMSR13 = 0xFFFBFFFF; /* Mask used to clear the bit MSR[13] */
   ARM64Reg WA;

   JIT_ARM64_DISABLE(bJITBranchOff);

   arm64_gpr_flush(gpr, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);
   arm64_fpr_flush(fpr, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);

   /* MSR = ((MSR & ~mask) | (SRR1 & mask)) & clearMSR13;
    * R0 = MSR location
    * R1 = MSR contents
    * R2 = Mask
    * R3 = Mask */
   WA = arm64_rc_get_reg(gpr);
   {
      ARM64Reg WB = arm64_rc_get_reg(gpr);
      ARM64Reg WC = arm64_rc_get_reg(gpr);

      common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, WC, PPC_REG, PPCSTATE_OFF(msr));

      common_arm64_andi2r(emit, WC, WC, (~mask) & clearMSR13, WA); /* rD = Masked MSR */

      common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG,
            PPCSTATE_OFF_SPR(SPR_SRR1)); /* rB contains SRR1 here */

      common_arm64_andi2r(emit, WA, WA, mask & clearMSR13, WB); /* rB contains masked SRR1 here */
      common_arm64_orr(emit, WA, WA, WC);                       /* rB = Masked MSR OR masked SRR1 */

      common_arm64_str(
            emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(msr)); /* STR rB in to rA */
      arm64_rc_unlock_reg(gpr, WB);
      arm64_rc_unlock_reg(gpr, WC);
   }

   jit_arm64_msr_updated(jit, WA);

   common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF_SPR(SPR_SRR0));

   jit_arm64_write_exception_exit_reg(jit, WA, false, false);
   arm64_rc_unlock_reg(gpr, WA);
}

void jit_arm64_bx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   ARM64Reg WA = ARM64_REG_INVALID_REG;

   JIT_ARM64_DISABLE(bJITBranchOff);

   if (inst.LK)
   {
      WA = arm64_rc_get_reg(gpr);
      common_arm64_movi2r(emit, WA, js->compilerPC + 4);
      common_arm64_str(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF_SPR(SPR_LR));
   }

   if (!js->isLastInstruction)
   {
      if (inst.LK && !js->op->skipLRStack)
      {
         /* We have to fake the stack as the RET instruction was not
          * found in the same block. This is a big overhead, but still
          * better than calling the dispatcher. */
         jit_arm64_fake_lk_exit(jit, js->compilerPC + 4, WA);
      }

      arm64_rc_unlock_reg(gpr, WA);
      return;
   }

   arm64_gpr_flush(gpr, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);
   arm64_fpr_flush(fpr, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);

   if (js->op->branchIsIdleLoop)
   {
      ARM64Reg XA;

      if (WA == ARM64_REG_INVALID_REG)
         WA = arm64_rc_get_reg(gpr);

      /* make idle loops go faster */
      XA = common_arm64_encode_reg_to_64(WA);

      common_arm64_movp2r(emit, XA, (const void *)ct_global_idle);
      common_arm64_blr(emit, XA);
      arm64_rc_unlock_reg(gpr, WA);
      WA = ARM64_REG_INVALID_REG;

      jit_arm64_write_exception_exit(jit, js->op->branchTo, false, false);
      arm64_rc_unlock_reg(gpr, WA);
      return;
   }

   jit_arm64_write_exit(jit, js->op->branchTo, inst.LK, js->compilerPC + 4, WA);
   arm64_rc_unlock_reg(gpr, WA);
}

void jit_arm64_bcx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   ARM64Reg WA;
   bool needs_wa;
   ARM64Reg WB;

   JIT_ARM64_DISABLE(bJITBranchOff);

   WA = arm64_rc_get_reg(gpr);
   /* If WA isn't needed for WriteExit, it can be safely clobbered. */
   needs_wa = inst.LK && !js->op->branchIsIdleLoop;
   WB = needs_wa ? arm64_rc_get_reg(gpr) : WA;

   {
      arm64_fixup_branch_t pCTRDontBranch, pConditionDontBranch;

      if ((inst.BO & BO_DONT_DECREMENT_FLAG) == 0)
      {
         /* Decrement and test CTR */
         common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF_SPR(SPR_CTR));
         common_arm64_subs_imm(emit, WA, WA, 1, false);
         common_arm64_str(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF_SPR(SPR_CTR));

         if (inst.BO & BO_BRANCH_IF_CTR_0)
            pCTRDontBranch = common_arm64_b_cc(emit, CC_NEQ);
         else
            pCTRDontBranch = common_arm64_b_cc(emit, CC_EQ);
      }

      if ((inst.BO & BO_DONT_CHECK_CONDITION) == 0)
      {
         /* Test a CR bit */
         pConditionDontBranch = jit_arm64_jump_if_cr_field_bit(
               jit, inst.BI >> 2, 3 - (inst.BI & 3), !(inst.BO_2 & BO_BRANCH_IF_TRUE));
      }

      if (inst.LK)
      {
         common_arm64_movi2r(emit, WA, js->compilerPC + 4);
         common_arm64_str(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF_SPR(SPR_LR));
      }

      arm64_gpr_flush(gpr, ARM64_FLUSH_MAINTAIN_STATE, WB);
      arm64_fpr_flush(fpr, ARM64_FLUSH_MAINTAIN_STATE, ARM64_REG_INVALID_REG);

      if (js->op->branchIsIdleLoop)
      {
         /* make idle loops go faster */
         ARM64Reg XA = common_arm64_encode_reg_to_64(WA);

         common_arm64_movp2r(emit, XA, (const void *)ct_global_idle);
         common_arm64_blr(emit, XA);

         jit_arm64_write_exception_exit(jit, js->op->branchTo, false, false);
      }
      else
      {
         jit_arm64_write_exit(jit, js->op->branchTo, inst.LK, js->compilerPC + 4, WA);
      }

      if ((inst.BO & BO_DONT_CHECK_CONDITION) == 0)
         common_arm64_set_jump_target(emit, pConditionDontBranch);
      if ((inst.BO & BO_DONT_DECREMENT_FLAG) == 0)
         common_arm64_set_jump_target(emit, pCTRDontBranch);
   }

   if (!(jit->base.analyzer.options & PPC_ANALYST_CONDITIONAL_CONTINUE))
   {
      arm64_gpr_flush(gpr, ARM64_FLUSH_FULL, WA);
      arm64_fpr_flush(fpr, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);
      jit_arm64_write_exit(jit, js->compilerPC + 4, false, 0, ARM64_REG_INVALID_REG);
   }
   if (needs_wa)
      arm64_rc_unlock_reg(gpr, WB);
   arm64_rc_unlock_reg(gpr, WA);
}

void jit_arm64_bcctrx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   ARM64Reg WB = ARM64_REG_INVALID_REG;
   ARM64Reg WA;

   JIT_ARM64_DISABLE(bJITBranchOff);

   /* Rare condition seen in (just some versions of?) Nintendo's NES Emulator
    * BO_2 == 001zy -> b if false
    * BO_2 == 011zy -> b if true */
   JIT_ARM64_FALLBACK_IF(!(inst.BO_2 & BO_DONT_CHECK_CONDITION));

   /* bcctrx doesn't decrement and/or test CTR */
   JIT_ARM64_ASSERT(inst.BO_2 & BO_DONT_DECREMENT_FLAG);

   /* BO_2 == 1z1zz -> b always */

   /* NPC = CTR & 0xfffffffc; */
   arm64_gpr_flush(gpr, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);
   arm64_fpr_flush(fpr, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);

   if (inst.LK_3)
   {
      WB = arm64_rc_get_reg(gpr);
      common_arm64_movi2r(emit, WB, js->compilerPC + 4);
      common_arm64_str(emit, ARM64_INDEX_UNSIGNED, WB, PPC_REG, PPCSTATE_OFF_SPR(SPR_LR));
   }

   WA = arm64_rc_get_reg(gpr);

   common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF_SPR(SPR_CTR));
   common_arm64_and_imm(emit, WA, WA, common_arm64_logical_imm(~0x3, ARM64_GPR_B32));

   jit_arm64_write_exit_reg(jit, WA, inst.LK_3, js->compilerPC + 4, WB);
   arm64_rc_unlock_reg(gpr, WB);
   arm64_rc_unlock_reg(gpr, WA);
}

void jit_arm64_bclrx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   bool conditional;
   ARM64Reg WA;
   ARM64Reg WB = ARM64_REG_INVALID_REG;

   JIT_ARM64_DISABLE(bJITBranchOff);

   conditional =
         (inst.BO & BO_DONT_DECREMENT_FLAG) == 0 || (inst.BO & BO_DONT_CHECK_CONDITION) == 0;

   WA = arm64_rc_get_reg(gpr);
   if (conditional || inst.LK)
      WB = arm64_rc_get_reg(gpr);

   {
      arm64_fixup_branch_t pCTRDontBranch, pConditionDontBranch;

      if ((inst.BO & BO_DONT_DECREMENT_FLAG) == 0)
      {
         /* Decrement and test CTR */
         common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF_SPR(SPR_CTR));
         common_arm64_subs_imm(emit, WA, WA, 1, false);
         common_arm64_str(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF_SPR(SPR_CTR));

         if (inst.BO & BO_BRANCH_IF_CTR_0)
            pCTRDontBranch = common_arm64_b_cc(emit, CC_NEQ);
         else
            pCTRDontBranch = common_arm64_b_cc(emit, CC_EQ);
      }

      if ((inst.BO & BO_DONT_CHECK_CONDITION) == 0)
      {
         /* Test a CR bit */
         pConditionDontBranch = jit_arm64_jump_if_cr_field_bit(
               jit, inst.BI >> 2, 3 - (inst.BI & 3), !(inst.BO_2 & BO_BRANCH_IF_TRUE));
      }

      common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF_SPR(SPR_LR));
      common_arm64_and_imm(emit, WA, WA, common_arm64_logical_imm(~0x3, ARM64_GPR_B32));

      if (inst.LK)
      {
         common_arm64_movi2r(emit, WB, js->compilerPC + 4);
         common_arm64_str(emit, ARM64_INDEX_UNSIGNED, WB, PPC_REG, PPCSTATE_OFF_SPR(SPR_LR));
      }

      arm64_gpr_flush(gpr, conditional ? ARM64_FLUSH_MAINTAIN_STATE : ARM64_FLUSH_FULL, WB);
      arm64_fpr_flush(fpr, conditional ? ARM64_FLUSH_MAINTAIN_STATE : ARM64_FLUSH_FULL,
            ARM64_REG_INVALID_REG);

      if (js->op->branchIsIdleLoop)
      {
         /* make idle loops go faster */
         ARM64Reg XA = common_arm64_encode_reg_to_64(WA);

         common_arm64_movp2r(emit, XA, (const void *)ct_global_idle);
         common_arm64_blr(emit, XA);

         jit_arm64_write_exception_exit(jit, js->op->branchTo, false, false);
      }
      else
      {
         jit_arm64_write_blr_exit(jit, WA);
      }

      if ((inst.BO & BO_DONT_CHECK_CONDITION) == 0)
         common_arm64_set_jump_target(emit, pConditionDontBranch);
      if ((inst.BO & BO_DONT_DECREMENT_FLAG) == 0)
         common_arm64_set_jump_target(emit, pCTRDontBranch);
   }

   if (!(jit->base.analyzer.options & PPC_ANALYST_CONDITIONAL_CONTINUE))
   {
      arm64_gpr_flush(gpr, ARM64_FLUSH_FULL, WA);
      arm64_fpr_flush(fpr, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);
      jit_arm64_write_exit(jit, js->compilerPC + 4, false, 0, ARM64_REG_INVALID_REG);
   }
   arm64_rc_unlock_reg(gpr, WA);
   arm64_rc_unlock_reg(gpr, WB);
}
