/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/Jit64/Jit.h"

#include <stdlib.h>

#include "Common/CPUDetect.h"
#include "Common/MathUtil.h"
#include "Core/PowerPC/Interpreter/ExceptionUtils.h"
#include "Core/PowerPC/JitCommon/DivUtils.h"

static void regimmop(jit64_t *jit, int d, int a, bool binary, u32 value, u32 (*doop)(u32 a, u32 b),
      enum x64_normal_op op, bool Rc, bool carry);
static bool check_merged_branch(jit64_t *jit, u32 crf);
static void do_merged_branch_condition(jit64_t *jit);
static void do_merged_branch_immediate(jit64_t *jit, s64 val);

static u32 rotl32(u32 value, u32 amount)
{
   return (value << amount) | (value >> ((32 - amount) & 31));
}

static u32 rotr32(u32 value, u32 amount)
{
   return (value >> amount) | (value << ((32 - amount) & 31));
}

void jit64_generate_constant_overflow(jit64_t *jit, bool overflow)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   if (overflow)
   {
      /* XER[OV/SO] = 1 */
      common_x64_mov(emit, 8, PPCSTATE(xer_so_ov), common_x64_imm8(XER_OV_MASK | XER_SO_MASK));
   }
   else
   {
      /* XER[OV] = 0 */
      common_x64_and(emit, 8, PPCSTATE(xer_so_ov), common_x64_imm8(~XER_OV_MASK));
   }
}

/* We could do overflow branchlessly, but unlike carry it seems to be quite a bit rarer. */
static void generate_overflow(jit64_t *jit, CCFlags cond)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   x64_fixup_branch_t jno = common_x64_j_cc(emit, cond, X64_JUMP_SHORT);
   x64_fixup_branch_t exit;
   /* XER[OV] = 0
    * We need to do this without modifying flags so as not to break stuff that assumes flags
    * aren't clobbered (carry, branch merging): speed doesn't really matter here (this is really
    * rare). */
   static const u8 ovtable[4] = {0, 0, XER_SO_MASK, XER_SO_MASK};

   /* XER[OV/SO] = 1 */
   common_x64_mov(emit, 8, PPCSTATE(xer_so_ov), common_x64_imm8(XER_OV_MASK | XER_SO_MASK));
   exit = common_x64_j(emit, X64_JUMP_SHORT);
   common_x64_set_jump_target(emit, jno);
   common_x64_movzx(emit, 32, 8, RSCRATCH, PPCSTATE(xer_so_ov));
   common_x64_lea(emit, 64, RSCRATCH2, JIT64_MCONST(e, ovtable));
   common_x64_mov(emit, 8, common_x64_r(RSCRATCH), common_x64_mreg_sum(RSCRATCH, RSCRATCH2));
   common_x64_mov(emit, 8, PPCSTATE(xer_so_ov), common_x64_r(RSCRATCH));
   common_x64_set_jump_target(emit, exit);
}

static void finalize_carry_if(jit64_t *jit, CCFlags cond)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   js->carryFlag = JIT_CARRY_IN_PPC_STATE;
   if (js->op->wantsCA)
   {
      /* Not actually merging instructions, but the effect is equivalent (we can't have
       * breakpoints/etc in between). */
      if (jit_base_can_merge_next_instructions(&jit->base, 1) && js->op[1].wantsCAInFlags)
      {
         if (cond == CC_C)
         {
            js->carryFlag = JIT_CARRY_IN_HOST;
         }
         else if (cond == CC_NC)
         {
            js->carryFlag = JIT_CARRY_IN_HOST_INVERTED;
         }
         else
         {
            /* convert the condition to a carry flag (is there a better way?) */
            common_x64_setcc(emit, cond, common_x64_r(RSCRATCH));
            common_x64_shr(emit, 8, common_x64_r(RSCRATCH), common_x64_imm8(1));
            js->carryFlag = JIT_CARRY_IN_HOST;
         }
         emit->flags_locked = true;
      }
      else
      {
         jit64_set_ca_if(e, cond);
      }
   }
}

/* Unconditional version */
void jit64_finalize_carry(jit64_t *jit, bool ca)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   js->carryFlag = JIT_CARRY_IN_PPC_STATE;
   if (js->op->wantsCA)
   {
      if (jit_base_can_merge_next_instructions(&jit->base, 1) && js->op[1].wantsCAInFlags)
      {
         if (ca)
            common_x64_stc(emit);
         else
            common_x64_clc(emit);
         emit->flags_locked = true;
         js->carryFlag = JIT_CARRY_IN_HOST;
      }
      else if (ca)
      {
         jit64_set_ca(e);
      }
      else
      {
         jit64_clear_ca(e);
      }
   }
}

static void finalize_carry_overflow(jit64_t *jit, bool oe, bool inv)
{
   if (oe)
   {
      generate_overflow(jit, CC_NO);
   }
   /* Do carry */
   finalize_carry_if(jit, inv ? CC_NC : CC_C);
}

void jit64_flush_carry(jit64_t *jit)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   switch (js->carryFlag)
   {
      case JIT_CARRY_IN_PPC_STATE:
         break;
      case JIT_CARRY_IN_HOST:
         jit64_set_ca_if(e, CC_C);
         emit->flags_locked = false;
         break;
      case JIT_CARRY_IN_HOST_INVERTED:
         jit64_set_ca_if(e, CC_NC);
         emit->flags_locked = false;
         break;
   }

   js->carryFlag = JIT_CARRY_IN_PPC_STATE;
}

/* Be careful; only set needs_test to false if we can be absolutely sure flags don't need
 * to be recalculated and haven't been clobbered. Keep in mind not all instructions set
 * sufficient flags -- for example, the flags from SHL/SHR are *not* sufficient for LT/GT
 * branches, only EQ. The flags from any instruction that may set OF (such as ADD/SUB) can not be
 * used for LT/GT either. */
static void compute_rc(jit64_t *jit, u32 preg, bool needs_test, bool needs_sext)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   reg_cache_t *gpr = &jit->gpr;
   rc_reg_t arg = rc_use(gpr, preg, RC_READ);

   rc_realize(&arg);

   if (rc_is_imm(&arg))
   {
      const s32 value = (s32)rc_imm32(&arg);

      rc_unlock(&arg);
      jit64_finalize_immediate_rc(jit, value);
      rc_unlock(&arg);
      return;
   }
   else if (needs_sext)
   {
      common_x64_movsx(emit, 64, 32, RSCRATCH, rc_arg(&arg));
      common_x64_mov(emit, 64, PPCSTATE_CR(0), common_x64_r(RSCRATCH));
   }
   else
   {
      common_x64_mov(emit, 64, PPCSTATE_CR(0), rc_arg(&arg));
   }

   if (check_merged_branch(jit, 0))
   {
      /* If the output operand to the cmp/rc op we're merging with the branch isn't used anymore,
       * it'd
       * be better to flush it here so that we don't have to flush it on both sides of the branch.
       * The flush is before the TEST so that it can macro-op fusion with the conditional branch. */
      rc_flush(gpr, ~js->op->gprWillBeWritten & js->op->regsOut, RC_FLUSH_UNDIRTY);
      if (needs_test)
         common_x64_test(emit, 32, rc_arg(&arg), rc_arg(&arg));

      rc_unlock(&arg);
      do_merged_branch_condition(jit);
   }
   rc_unlock(&arg);
}

void jit64_finalize_immediate_rc(jit64_t *jit, s32 value)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   common_x64_mov(emit, 64, PPCSTATE_CR(0), common_x64_imm32(value));

   if (check_merged_branch(jit, 0))
      do_merged_branch_immediate(jit, value);
}

/* we can't do this optimization in the emitter because MOVZX and AND have different effects on
 * flags. */
static void and_with_mask(jit64_t *jit, X64Reg reg, u32 mask)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   if (mask == 0xffffffff)
      return;

   if (mask == 0)
      common_x64_xor(emit, 32, common_x64_r(reg), common_x64_r(reg));
   else if (mask == 0xff)
      common_x64_movzx(emit, 32, 8, reg, common_x64_r(reg));
   else if (mask == 0xffff)
      common_x64_movzx(emit, 32, 16, reg, common_x64_r(reg));
   else
      common_x64_and(emit, 32, common_x64_r(reg), common_x64_imm32(mask));
}

static void rotate_left(jit64_t *jit, int bits, X64Reg regOp, x64_oparg_t arg, u8 rotate)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   const bool is_same_reg = common_x64_oparg_is_simple_reg_eq(arg, regOp);

   if (cpu_info.bBMI2 && !is_same_reg && rotate != 0)
   {
      common_x64_rorx(emit, bits, regOp, arg, bits - rotate);
      return;
   }

   if (!is_same_reg)
   {
      common_x64_mov(emit, bits, common_x64_r(regOp), arg);
   }

   if (rotate != 0)
   {
      common_x64_rol(emit, bits, common_x64_r(regOp), common_x64_imm8(rotate));
   }
}

/* Following static functions are used in conjunction with regimmop */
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

static void regimmop(jit64_t *jit, int d, int a, bool binary, u32 value, u32 (*doop)(u32 a, u32 b),
      enum x64_normal_op op, bool Rc, bool carry)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   reg_cache_t *gpr = &jit->gpr;
   bool needs_test = doop == Add;

   /* Be careful; addic treats r0 as r0, but addi treats r0 as zero. */
   if (a || binary || carry)
   {
      rc_reg_t Ra, Rd;

      carry &= js->op->wantsCA;
      Ra = rc_use(gpr, a, RC_READ);
      Rd = rc_bind(gpr, d, RC_WRITE);
      rc_realize2(&Ra, &Rd);
      if (doop == Add && rc_is_simple_reg(&Ra) && !carry && d != a)
      {
         common_x64_lea(emit, 32, rc_reg(&Rd), common_x64_mdisp(rc_reg(&Ra), value));
      }
      else
      {
         if (d != a)
            common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&Ra));
         common_x64_write_normal_op(emit, 32, op, rc_arg(&Rd),
               common_x64_imm32(value)); /* m_GPR[d] = m_GPR[_inst.RA] + _inst.SIMM_16; */
      }
      if (carry)
         finalize_carry_if(jit, CC_C);
      rc_unlock2(&Ra, &Rd);
   }
   else if (doop == Add)
   {
      /* a == 0, which for these instructions imply value = 0 */
      rc_set_imm32(gpr, d, value, true);
   }
   else
   {
      JIT64_REPORT("WTF regimmop", 0);
   }
   if (Rc)
      compute_rc(jit, d, needs_test, doop != And || (value & 0x80000000));
}

void jit64_reg_imm(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   u32 d = inst.RD;
   u32 a = inst.RA;
   u32 s = inst.RS;

   JIT64_DISABLE(bJITIntegerOff);
   switch (inst.OPCD)
   {
      case 14:
         /* addi */
         /* occasionally used as MOV */
         if (a != 0 && d != a && inst.SIMM_16 == 0)
         {
            rc_reg_t Ra = rc_use(gpr, a, RC_READ);
            rc_reg_t Rd = rc_bind(gpr, d, RC_WRITE);

            rc_realize2(&Ra, &Rd);
            common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&Ra));
            rc_unlock2(&Ra, &Rd);
         }
         else
         {
            regimmop(jit, d, a, false, (u32)(s32)inst.SIMM_16, Add, X64_NORMAL_ADD, false,
                  false); /* addi */
         }
         break;
      case 15:
         /* addis */
         regimmop(jit, d, a, false, (u32)inst.SIMM_16 << 16, Add, X64_NORMAL_ADD, false, false);
         break;
      case 24:
      /* ori */
      case 25:
         /* oris */
         {
            const u32 immediate = inst.OPCD == 24 ? inst.UIMM : (u32)inst.UIMM << 16;

            regimmop(jit, a, s, true, immediate, Or, X64_NORMAL_OR, false, false);
            break;
         }
      case 28:
         /* andi */
         regimmop(jit, a, s, true, inst.UIMM, And, X64_NORMAL_AND, true, false);
         break;
      case 29:
         /* andis */
         regimmop(jit, a, s, true, (u32)inst.UIMM << 16, And, X64_NORMAL_AND, true, false);
         break;
      case 26:
      /* xori */
      case 27:
         /* xoris */
         {
            const u32 immediate = inst.OPCD == 26 ? inst.UIMM : (u32)inst.UIMM << 16;

            regimmop(jit, a, s, true, immediate, Xor, X64_NORMAL_XOR, false, false);
            break;
         }
      case 12:
         /* addic */
         regimmop(jit, d, a, false, (u32)(s32)inst.SIMM_16, Add, X64_NORMAL_ADD, false, true);
         break;
      case 13:
         /* addic_rc */
         regimmop(jit, d, a, true, (u32)(s32)inst.SIMM_16, Add, X64_NORMAL_ADD, true, true);
         break;
      default:
         JIT64_FALLBACK_IF(true);
   }
}

static bool check_merged_branch(jit64_t *jit, u32 crf)
{
   jit_state_t *js = &jit->base.js;
   UGeckoInstruction next;

   if (!(jit->base.analyzer.options & PPC_ANALYST_BRANCH_MERGE))
      return false;

   if (!jit_base_can_merge_next_instructions(&jit->base, 1))
      return false;

   next = js->op[1].inst;
   return (((next.OPCD == 16 /* bcx */) || ((next.OPCD == 19) && (next.SUBOP10 == 528) /* bcctrx */)
                 || ((next.OPCD == 19) && (next.SUBOP10 == 16) /* bclrx */))
           && (next.BO & BO_DONT_DECREMENT_FLAG) && !(next.BO & BO_DONT_CHECK_CONDITION)
           && (u32)(next.BI >> 2) == crf);
}

static void do_merged_branch(jit64_t *jit)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   /* Code that handles successful PPC branching. */
   const UGeckoInstruction next = js->op[1].inst;
   const u32 nextPC = js->op[1].address;

   if (js->op[1].branchIsIdleLoop)
   {
      u32 destination;

      if (next.LK)
         common_x64_mov(emit, 32, PPCSTATE_SPR(SPR_LR), common_x64_imm32(nextPC + 4));

      destination = js->op[1].branchTo;
      jit64_write_idle_exit(jit, destination);
   }
   else if (next.OPCD == 16)
   {
      u32 destination;

      /* bcx */
      if (next.LK)
         common_x64_mov(emit, 32, PPCSTATE_SPR(SPR_LR), common_x64_imm32(nextPC + 4));

      destination = js->op[1].branchTo;
      jit64_write_exit(jit, destination, next.LK, nextPC + 4);
   }
   else if ((next.OPCD == 19) && (next.SUBOP10 == 528))
   {
      /* bcctrx */
      if (next.LK)
         common_x64_mov(emit, 32, PPCSTATE_SPR(SPR_LR), common_x64_imm32(nextPC + 4));
      common_x64_mov(emit, 32, common_x64_r(RSCRATCH), PPCSTATE_SPR(SPR_CTR));
      common_x64_and(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(0xFFFFFFFC));
      jit64_write_exit_dest_in_rscratch(jit, next.LK, nextPC + 4);
   }
   else if ((next.OPCD == 19) && (next.SUBOP10 == 16))
   {
      /* bclrx */
      common_x64_mov(emit, 32, common_x64_r(RSCRATCH), PPCSTATE_SPR(SPR_LR));
      if (!jit->base.m_enable_blr_optimization)
         common_x64_and(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(0xFFFFFFFC));
      if (next.LK)
         common_x64_mov(emit, 32, PPCSTATE_SPR(SPR_LR), common_x64_imm32(nextPC + 4));
      jit64_write_blr_exit(jit);
   }
   else
   {
      JIT64_REPORT("WTF invalid branch", 0);
   }
}

static void do_merged_branch_condition(jit64_t *jit)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   reg_cache_t *gpr = &jit->gpr;
   reg_cache_t *fpr = &jit->fpr;
   UGeckoInstruction next;
   int test_bit;
   bool condition;
   u32 nextPC;
   x64_fixup_branch_t pDontBranch;

   js->downcountAmount++;
   js->skipInstructions = 1;
   next = js->op[1].inst;
   test_bit = 3 - (next.BI & 3);
   condition = !!(next.BO & BO_BRANCH_IF_TRUE);
   nextPC = js->op[1].address;

   JIT64_DEBUG_ASSERT(rc_is_all_unlocked(gpr));

   switch (test_bit)
   {
      case PPC_CR_LT_BIT:
         /* Test < 0, so jump over if >= 0. */
         pDontBranch = common_x64_j_cc(emit, condition ? CC_GE : CC_L, X64_JUMP_NEAR);
         break;
      case PPC_CR_GT_BIT:
         /* Test > 0, so jump over if <= 0. */
         pDontBranch = common_x64_j_cc(emit, condition ? CC_LE : CC_G, X64_JUMP_NEAR);
         break;
      case PPC_CR_EQ_BIT:
         /* Test = 0, so jump over if != 0. */
         pDontBranch = common_x64_j_cc(emit, condition ? CC_NE : CC_E, X64_JUMP_NEAR);
         break;
      case PPC_CR_SO_BIT:
         /* SO bit, do not branch (we don't emulate SO for cmp). */
         pDontBranch = common_x64_j(emit, X64_JUMP_NEAR);
         break;
   }

   {
      rc_fork_t gpr_guard, fpr_guard;

      rc_fork(gpr, &gpr_guard);
      rc_fork(fpr, &fpr_guard);

      rc_flush(gpr, RC_ALL_PREGS, RC_FLUSH_FULL);
      rc_flush(fpr, RC_ALL_PREGS, RC_FLUSH_FULL);

      do_merged_branch(jit);
      rc_end_fork(&fpr_guard);
      rc_end_fork(&gpr_guard);
   }

   common_x64_set_jump_target(emit, pDontBranch);

   if (!(jit->base.analyzer.options & PPC_ANALYST_CONDITIONAL_CONTINUE))
   {
      rc_flush(gpr, RC_ALL_PREGS, RC_FLUSH_FULL);
      rc_flush(fpr, RC_ALL_PREGS, RC_FLUSH_FULL);
      jit64_write_exit(jit, nextPC + 4, false, 0);
   }
}

static void do_merged_branch_immediate(jit64_t *jit, s64 val)
{
   jit_state_t *js = &jit->base.js;
   reg_cache_t *gpr = &jit->gpr;
   reg_cache_t *fpr = &jit->fpr;
   UGeckoInstruction next;
   int test_bit;
   bool condition;
   u32 nextPC;
   bool branch = false;

   js->downcountAmount++;
   js->skipInstructions = 1;
   next = js->op[1].inst;
   test_bit = 3 - (next.BI & 3);
   condition = !!(next.BO & BO_BRANCH_IF_TRUE);
   nextPC = js->op[1].address;

   JIT64_DEBUG_ASSERT(rc_is_all_unlocked(gpr));

   switch (test_bit)
   {
      case PPC_CR_LT_BIT:
         branch = condition ? val < 0 : val >= 0;
         break;
      case PPC_CR_GT_BIT:
         branch = condition ? val > 0 : val <= 0;
         break;
      case PPC_CR_EQ_BIT:
         branch = condition ? val == 0 : val != 0;
         break;
      case PPC_CR_SO_BIT:
         /* SO bit, do not branch (we don't emulate SO for cmp). */
         break;
   }

   if (branch)
   {
      rc_flush(gpr, RC_ALL_PREGS, RC_FLUSH_FULL);
      rc_flush(fpr, RC_ALL_PREGS, RC_FLUSH_FULL);
      do_merged_branch(jit);
   }
   else if (!(jit->base.analyzer.options & PPC_ANALYST_CONDITIONAL_CONTINUE))
   {
      rc_flush(gpr, RC_ALL_PREGS, RC_FLUSH_FULL);
      rc_flush(fpr, RC_ALL_PREGS, RC_FLUSH_FULL);
      jit64_write_exit(jit, nextPC + 4, false, 0);
   }
}

void jit64_cmpxx(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int b = inst.RB;
   u32 crf = inst.CRFD;
   bool merge_branch;
   bool signedCompare = false;
   /* the comparand, when it is known now */
   bool has_imm_comparand = false;
   u32 imm_comparand = 0;
   bool comparand_needs_reg;
   rc_reg_t Rb;
   x64_oparg_t comparand;
   X64Reg input;

   /* USES_CR */
   JIT64_DISABLE(bJITIntegerOff);
   merge_branch = check_merged_branch(jit, crf);

   switch (inst.OPCD)
   {
      /* cmp / cmpl */
      case 31:
         signedCompare = (inst.SUBOP10 == 0);
         if (rc_preg_is_imm(gpr, b))
         {
            has_imm_comparand = true;
            imm_comparand = rc_preg_imm32(gpr, b);
         }
         break;

      /* cmpli */
      case 10:
         signedCompare = false;
         has_imm_comparand = true;
         imm_comparand = (u32)(inst.UIMM);
         break;

      /* cmpi */
      case 11:
         signedCompare = true;
         has_imm_comparand = true;
         imm_comparand = (u32)((s32)((s16)(inst.UIMM)));
         break;

      default:
         JIT64_REPORT("cmpXX", inst.hex);
   }

   if (rc_preg_is_imm(gpr, a) && has_imm_comparand)
   {
      /* Both registers contain immediate values, so we can pre-compile the compare result */
      s64 compareResult = signedCompare
                                ? (s64)((s32)rc_preg_imm32(gpr, a)) - (s64)((s32)(imm_comparand))
                                : (s64)(rc_preg_imm32(gpr, a)) - (s64)(imm_comparand);

      if (compareResult == (s32)compareResult)
      {
         common_x64_mov(emit, 64, PPCSTATE_CR(crf), common_x64_imm32((u32)compareResult));
      }
      else
      {
         common_x64_mov(emit, 64, common_x64_r(RSCRATCH), common_x64_imm64(compareResult));
         common_x64_mov(emit, 64, PPCSTATE_CR(crf), common_x64_r(RSCRATCH));
      }

      if (merge_branch)
         do_merged_branch_immediate(jit, compareResult);

      return;
   }

   if (!rc_preg_is_imm(gpr, a) && !signedCompare && has_imm_comparand && imm_comparand == 0)
   {
      rc_reg_t Ra = rc_bind(gpr, a, RC_READ);

      rc_realize(&Ra);

      common_x64_mov(emit, 64, PPCSTATE_CR(crf), rc_arg(&Ra));
      if (merge_branch)
      {
         common_x64_test(emit, 64, rc_arg(&Ra), rc_arg(&Ra));
         rc_unlock(&Ra);
         do_merged_branch_condition(jit);
      }
      rc_unlock(&Ra);
      return;
   }

   comparand_needs_reg = !signedCompare && has_imm_comparand && (imm_comparand & 0x80000000U) != 0;

   Rb = rc_none();
   comparand = common_x64_imm32(0);
   if (inst.OPCD != 31)
   {
      /* The comparand is from the instruction encoding, so we can't get it from the register
       * cache. */
      comparand = common_x64_imm32(imm_comparand);
   }
   else if (signedCompare && has_imm_comparand)
   {
      /* Asking the register cache for the comparand might give us a register, but we prefer an
       * imm. */
      comparand = common_x64_imm32(imm_comparand);
   }
   else if (!has_imm_comparand || imm_comparand != 0)
   {
      /* Ask the register cache for the comparand. We prefer getting a register,
       * but may also accept imm or memory depending on the circumstances. */
      Rb = signedCompare ? rc_use(gpr, b, RC_READ)
                         : (comparand_needs_reg ? rc_bind(gpr, b, RC_READ)
                                                : rc_bind_or_imm(gpr, b, RC_READ));
      rc_realize(&Rb);
      comparand = rc_arg(&Rb);
   }

   input = RSCRATCH;
   if (rc_preg_is_imm(gpr, a))
   {
      if (signedCompare)
         common_x64_mov(
               emit, 64, common_x64_r(input), common_x64_imm32((s32)rc_preg_imm32(gpr, a)));
      else
         common_x64_mov(emit, 32, common_x64_r(input), common_x64_imm32(rc_preg_imm32(gpr, a)));
   }
   else
   {
      rc_reg_t Ra = rc_use(gpr, a, RC_READ);

      rc_realize(&Ra);
      if (signedCompare)
         common_x64_movsx(emit, 64, 32, input, rc_arg(&Ra));
      else
         common_x64_movzx(emit, 64, 32, input, rc_arg(&Ra));
      rc_unlock(&Ra);
   }

   if (has_imm_comparand && imm_comparand == 0)
   {
      common_x64_mov(emit, 64, PPCSTATE_CR(crf), common_x64_r(input));
      /* Place the comparison next to the branch for macro-op fusion */
      if (merge_branch)
         common_x64_test(emit, 64, common_x64_r(input), common_x64_r(input));
   }
   else
   {
      if (common_x64_oparg_is_imm(comparand))
      {
         if (comparand_needs_reg)
         {
            /* sign extension will ruin this, so store it in a register */
            common_x64_mov(emit, 32, common_x64_r(RSCRATCH2), comparand);
            comparand = common_x64_r(RSCRATCH2);
         }
      }
      else
      {
         if (signedCompare)
         {
            common_x64_movsx(emit, 64, 32, RSCRATCH2, comparand);
            comparand = common_x64_r(RSCRATCH2);
         }
      }

      common_x64_sub(emit, 64, common_x64_r(input), comparand);
      common_x64_mov(emit, 64, PPCSTATE_CR(crf), common_x64_r(input));
   }

   if (merge_branch)
   {
      rc_unlock(&Rb);
      do_merged_branch_condition(jit);
   }
   rc_unlock(&Rb);
}

void jit64_boolx(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int s = inst.RS;
   int b = inst.RB;
   bool needs_test = false;

   JIT64_DISABLE(bJITIntegerOff);
   JIT64_DEBUG_ASSERT(inst.OPCD == 31);

   if (rc_preg_is_imm(gpr, s) || rc_preg_is_imm(gpr, b))
   {
      const int i = rc_preg_is_imm(gpr, s) ? s : b;
      const int j = rc_preg_is_imm(gpr, s) ? b : s;
      u32 imm = rc_preg_imm32(gpr, i);

      bool complement_b = (inst.SUBOP10 == 60 /* andcx */) || (inst.SUBOP10 == 412 /* orcx */);
      const bool final_not = (inst.SUBOP10 == 476 /* nandx */) || (inst.SUBOP10 == 124 /* norx */);
      const bool is_and = (inst.SUBOP10 == 28 /* andx */) || (inst.SUBOP10 == 60 /* andcx */)
                          || (inst.SUBOP10 == 476 /* nandx */);
      const bool is_or = (inst.SUBOP10 == 444 /* orx */) || (inst.SUBOP10 == 412 /* orcx */)
                         || (inst.SUBOP10 == 124 /* norx */);
      const bool is_xor = (inst.SUBOP10 == 316 /* xorx */) || (inst.SUBOP10 == 284 /* eqvx */);

      /* Precompute complement when possible */
      if ((complement_b && rc_preg_is_imm(gpr, b)) || (inst.SUBOP10 == 284 /* eqvx */))
      {
         imm = ~imm;
         complement_b = false;
      }

      if (is_xor)
      {
         rc_reg_t Rj = rc_use(gpr, j, RC_READ);
         rc_reg_t Ra = rc_bind(gpr, a, RC_WRITE);

         rc_realize2(&Rj, &Ra);
         if (imm == 0)
         {
            if (a != j)
               common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rj));
            needs_test = true;
         }
         else if (imm == 0xFFFFFFFF && !inst.Rc)
         {
            if (a != j)
               common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rj));
            common_x64_not(emit, 32, rc_arg(&Ra));
         }
         else if (a == j)
         {
            common_x64_xor(emit, 32, rc_arg(&Ra), common_x64_imm32(imm));
         }
         else if ((s32)(imm) >= -128 && (s32)(imm) <= 127)
         {
            common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rj));
            common_x64_xor(emit, 32, rc_arg(&Ra), common_x64_imm32(imm));
         }
         else
         {
            common_x64_mov(emit, 32, rc_arg(&Ra), common_x64_imm32(imm));
            common_x64_xor(emit, 32, rc_arg(&Ra), rc_arg(&Rj));
         }
         rc_unlock2(&Rj, &Ra);
      }
      else if (is_and)
      {
         rc_reg_t Rj = rc_use(gpr, j, RC_READ);
         rc_reg_t Ra = rc_bind(gpr, a, RC_WRITE);

         rc_realize2(&Rj, &Ra);

         if (imm == 0xFFFFFFFF)
         {
            if (a != j)
               common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rj));
            if (final_not || complement_b)
               common_x64_not(emit, 32, rc_arg(&Ra));
            needs_test = true;
         }
         else if (complement_b)
         {
            if (a != j)
               common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rj));
            common_x64_not(emit, 32, rc_arg(&Ra));
            common_x64_and(emit, 32, rc_arg(&Ra), common_x64_imm32(imm));
         }
         else
         {
            if (a == j)
            {
               common_x64_and(emit, 32, rc_arg(&Ra), common_x64_imm32(imm));
            }
            else if ((s32)(imm) >= -128 && (s32)(imm) <= 127)
            {
               common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rj));
               common_x64_and(emit, 32, rc_arg(&Ra), common_x64_imm32(imm));
            }
            else
            {
               common_x64_mov(emit, 32, rc_arg(&Ra), common_x64_imm32(imm));
               common_x64_and(emit, 32, rc_arg(&Ra), rc_arg(&Rj));
            }

            if (final_not)
            {
               common_x64_not(emit, 32, rc_arg(&Ra));
               needs_test = true;
            }
         }
         rc_unlock2(&Rj, &Ra);
      }
      else if (is_or)
      {
         rc_reg_t Rj = rc_use(gpr, j, RC_READ);
         rc_reg_t Ra = rc_bind(gpr, a, RC_WRITE);

         rc_realize2(&Rj, &Ra);

         if (imm == 0)
         {
            if (a != j)
               common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rj));
            if (final_not || complement_b)
               common_x64_not(emit, 32, rc_arg(&Ra));
            needs_test = true;
         }
         else if (complement_b)
         {
            if (a != j)
               common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rj));
            common_x64_not(emit, 32, rc_arg(&Ra));
            common_x64_or(emit, 32, rc_arg(&Ra), common_x64_imm32(imm));
         }
         else
         {
            if (a == j)
            {
               common_x64_or(emit, 32, rc_arg(&Ra), common_x64_imm32(imm));
            }
            else if ((s32)(imm) >= -128 && (s32)(imm) <= 127)
            {
               common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rj));
               common_x64_or(emit, 32, rc_arg(&Ra), common_x64_imm32(imm));
            }
            else
            {
               common_x64_mov(emit, 32, rc_arg(&Ra), common_x64_imm32(imm));
               common_x64_or(emit, 32, rc_arg(&Ra), rc_arg(&Rj));
            }

            if (final_not)
            {
               common_x64_not(emit, 32, rc_arg(&Ra));
               needs_test = true;
            }
         }
         rc_unlock2(&Rj, &Ra);
      }
      else
      {
         JIT64_REPORT("WTF!", inst.hex);
      }
   }
   else if (s == b)
   {
      if ((inst.SUBOP10 == 28 /* andx */) || (inst.SUBOP10 == 444 /* orx */))
      {
         if (a != s)
         {
            rc_reg_t Rs = rc_use(gpr, s, RC_READ);
            rc_reg_t Ra = rc_bind(gpr, a, RC_WRITE);

            rc_realize2(&Rs, &Ra);
            common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rs));
            rc_unlock2(&Rs, &Ra);
         }
         else if (inst.Rc)
         {
            {
               rc_reg_t Ra = rc_bind(gpr, a, RC_READ);

               rc_realize(&Ra);
               rc_unlock(&Ra);
            }
         }
         needs_test = true;
      }
      else if ((inst.SUBOP10 == 476 /* nandx */) || (inst.SUBOP10 == 124 /* norx */))
      {
         if (a == s && !inst.Rc)
         {
            rc_reg_t Ra = rc_use_no_imm(gpr, a, RC_READWRITE);

            rc_realize(&Ra);
            common_x64_not(emit, 32, rc_arg(&Ra));
            rc_unlock(&Ra);
         }
         else
         {
            rc_reg_t Rs = rc_use(gpr, s, RC_READ);
            rc_reg_t Ra = rc_bind(gpr, a, RC_WRITE);

            rc_realize2(&Rs, &Ra);
            common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rs));
            common_x64_not(emit, 32, rc_arg(&Ra));
            rc_unlock2(&Rs, &Ra);
         }
         needs_test = true;
      }
      else if ((inst.SUBOP10 == 412 /* orcx */) || (inst.SUBOP10 == 284 /* eqvx */))
      {
         rc_set_imm32(gpr, a, 0xFFFFFFFF, true);
      }
      else if ((inst.SUBOP10 == 60 /* andcx */) || (inst.SUBOP10 == 316 /* xorx */))
      {
         rc_set_imm32(gpr, a, 0, true);
      }
      else
      {
         JIT64_REPORT("WTF!", inst.hex);
      }
   }
   else if ((a == s) || (a == b))
   {
      rc_reg_t Rb = rc_use(gpr, b, RC_READ);
      rc_reg_t Rs = rc_use(gpr, s, RC_READ);
      rc_reg_t operand = rc_use(gpr, a == s ? b : s, RC_READ);
      rc_reg_t Ra = rc_bind(gpr, a, RC_READWRITE);

      rc_realize4(&Rb, &Rs, &operand, &Ra);

      if (inst.SUBOP10 == 28)
      {
         /* andx */
         common_x64_and(emit, 32, rc_arg(&Ra), rc_arg(&operand));
      }
      else if (inst.SUBOP10 == 476)
      {
         /* nandx */
         common_x64_and(emit, 32, rc_arg(&Ra), rc_arg(&operand));
         common_x64_not(emit, 32, rc_arg(&Ra));
         needs_test = true;
      }
      else if (inst.SUBOP10 == 60)
      {
         /* andcx */
         if (cpu_info.bBMI1 && rc_is_simple_reg(&Rb))
         {
            common_x64_andn(emit, 32, rc_reg(&Ra), rc_reg(&Rb), rc_arg(&Rs));
         }
         else if (a == b)
         {
            common_x64_not(emit, 32, rc_arg(&Ra));
            common_x64_and(emit, 32, rc_arg(&Ra), rc_arg(&operand));
         }
         else
         {
            common_x64_mov(emit, 32, common_x64_r(RSCRATCH), rc_arg(&operand));
            common_x64_not(emit, 32, common_x64_r(RSCRATCH));
            common_x64_and(emit, 32, rc_arg(&Ra), common_x64_r(RSCRATCH));
         }
      }
      else if (inst.SUBOP10 == 444)
      {
         /* orx */
         common_x64_or(emit, 32, rc_arg(&Ra), rc_arg(&operand));
      }
      else if (inst.SUBOP10 == 124)
      {
         /* norx */
         common_x64_or(emit, 32, rc_arg(&Ra), rc_arg(&operand));
         common_x64_not(emit, 32, rc_arg(&Ra));
         needs_test = true;
      }
      else if (inst.SUBOP10 == 412)
      {
         /* orcx */
         if (a == b)
         {
            common_x64_not(emit, 32, rc_arg(&Ra));
            common_x64_or(emit, 32, rc_arg(&Ra), rc_arg(&operand));
         }
         else
         {
            common_x64_mov(emit, 32, common_x64_r(RSCRATCH), rc_arg(&operand));
            common_x64_not(emit, 32, common_x64_r(RSCRATCH));
            common_x64_or(emit, 32, rc_arg(&Ra), common_x64_r(RSCRATCH));
         }
      }
      else if (inst.SUBOP10 == 316)
      {
         /* xorx */
         common_x64_xor(emit, 32, rc_arg(&Ra), rc_arg(&operand));
      }
      else if (inst.SUBOP10 == 284)
      {
         /* eqvx */
         common_x64_not(emit, 32, rc_arg(&Ra));
         common_x64_xor(emit, 32, rc_arg(&Ra), rc_arg(&operand));
      }
      else
      {
         JIT64_REPORT("WTF", inst.hex);
      }
      rc_unlock4(&Rb, &Rs, &operand, &Ra);
   }
   else
   {
      rc_reg_t Rb = rc_use(gpr, b, RC_READ);
      rc_reg_t Rs = rc_use(gpr, s, RC_READ);
      rc_reg_t Ra = rc_bind(gpr, a, RC_WRITE);

      rc_realize3(&Rb, &Rs, &Ra);

      if (inst.SUBOP10 == 28)
      {
         /* andx */
         common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rs));
         common_x64_and(emit, 32, rc_arg(&Ra), rc_arg(&Rb));
      }
      else if (inst.SUBOP10 == 476)
      {
         /* nandx */
         common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rs));
         common_x64_and(emit, 32, rc_arg(&Ra), rc_arg(&Rb));
         common_x64_not(emit, 32, rc_arg(&Ra));
         needs_test = true;
      }
      else if (inst.SUBOP10 == 60)
      {
         /* andcx */
         if (cpu_info.bBMI1 && rc_is_simple_reg(&Rb))
         {
            common_x64_andn(emit, 32, rc_reg(&Ra), rc_reg(&Rb), rc_arg(&Rs));
         }
         else
         {
            common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rb));
            common_x64_not(emit, 32, rc_arg(&Ra));
            common_x64_and(emit, 32, rc_arg(&Ra), rc_arg(&Rs));
         }
      }
      else if (inst.SUBOP10 == 444)
      {
         /* orx */
         common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rs));
         common_x64_or(emit, 32, rc_arg(&Ra), rc_arg(&Rb));
      }
      else if (inst.SUBOP10 == 124)
      {
         /* norx */
         common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rs));
         common_x64_or(emit, 32, rc_arg(&Ra), rc_arg(&Rb));
         common_x64_not(emit, 32, rc_arg(&Ra));
         needs_test = true;
      }
      else if (inst.SUBOP10 == 412)
      {
         /* orcx */
         common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rb));
         common_x64_not(emit, 32, rc_arg(&Ra));
         common_x64_or(emit, 32, rc_arg(&Ra), rc_arg(&Rs));
      }
      else if (inst.SUBOP10 == 316)
      {
         /* xorx */
         common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rs));
         common_x64_xor(emit, 32, rc_arg(&Ra), rc_arg(&Rb));
      }
      else if (inst.SUBOP10 == 284)
      {
         /* eqvx */
         common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rs));
         common_x64_not(emit, 32, rc_arg(&Ra));
         common_x64_xor(emit, 32, rc_arg(&Ra), rc_arg(&Rb));
      }
      else
      {
         JIT64_REPORT("WTF!", inst.hex);
      }
      rc_unlock3(&Rb, &Rs, &Ra);
   }
   if (inst.Rc)
      compute_rc(jit, a, needs_test, true);
}

void jit64_extsxx(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int s = inst.RS;
   int size = inst.SUBOP10 == 922 ? 16 : 8;

   JIT64_DISABLE(bJITIntegerOff);

   {
      rc_reg_t Rs = rc_use_no_imm(gpr, s, RC_READ);
      rc_reg_t Ra = rc_bind(gpr, a, RC_WRITE);

      rc_realize2(&Rs, &Ra);
      common_x64_movsx(emit, 32, size, rc_reg(&Ra), rc_arg(&Rs));
      rc_unlock2(&Rs, &Ra);
   }
   if (inst.Rc)
      compute_rc(jit, a, true, true);
}

void jit64_subfic(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int d = inst.RD;
   int imm = inst.SIMM_16;
   rc_reg_t Ra, Rd;

   JIT64_DISABLE(bJITIntegerOff);

   Ra = rc_use(gpr, a, RC_READ);
   Rd = rc_bind(gpr, d, RC_WRITE);
   rc_realize2(&Ra, &Rd);

   if (imm == 0)
   {
      if (d != a)
         common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&Ra));

      /* Flags act exactly like subtracting from 0 */
      common_x64_neg(emit, 32, rc_arg(&Rd));
      /* Output carry is inverted */
      finalize_carry_if(jit, CC_NC);
   }
   else if (imm == -1)
   {
      if (d != a)
         common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&Ra));

      common_x64_not(emit, 32, rc_arg(&Rd));
      /* CA is always set in this case */
      jit64_finalize_carry(jit, true);
   }
   else if (d == a)
   {
      common_x64_not(emit, 32, rc_arg(&Rd));
      common_x64_add(emit, 32, rc_arg(&Rd), common_x64_imm32(imm + 1));
      /* Output carry is normal */
      finalize_carry_if(jit, CC_C);
   }
   else
   {
      common_x64_mov(emit, 32, rc_arg(&Rd), common_x64_imm32(imm));
      common_x64_sub(emit, 32, rc_arg(&Rd), rc_arg(&Ra));
      /* Output carry is inverted */
      finalize_carry_if(jit, CC_NC);
   }
   /* This instruction has no RC flag */
   rc_unlock2(&Ra, &Rd);
}

void jit64_subfx(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int b = inst.RB;
   int d = inst.RD;
   const bool carry = !(inst.SUBOP10 & (1 << 5));

   JIT64_DISABLE(bJITIntegerOff);

   if (rc_preg_is_imm(gpr, a))
   {
      s32 j = (s32)rc_preg_imm32(gpr, a);
      rc_reg_t Rb = rc_use(gpr, b, RC_READ);
      rc_reg_t Rd = rc_bind(gpr, d, RC_WRITE);

      rc_realize2(&Rb, &Rd);

      if (j == 0)
      {
         if (d != b)
            common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&Rb));
         if (carry)
            jit64_finalize_carry(jit, true);
         if (inst.OE)
            jit64_generate_constant_overflow(jit, false);
      }
      else if (d == b)
      {
         common_x64_sub(emit, 32, rc_arg(&Rd), common_x64_imm32(j));
         if (carry)
            finalize_carry_if(jit, CC_NC);
         if (inst.OE)
            generate_overflow(jit, CC_NO);
      }
      else if (rc_is_simple_reg(&Rb) && !carry && !inst.OE)
      {
         common_x64_lea(emit, 32, rc_reg(&Rd), common_x64_mdisp(rc_reg(&Rb), -j));
      }
      else
      {
         common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&Rb));
         common_x64_sub(emit, 32, rc_arg(&Rd), common_x64_imm32(j));
         if (carry)
            finalize_carry_if(jit, CC_NC);
         if (inst.OE)
            generate_overflow(jit, CC_NO);
      }
      rc_unlock2(&Rb, &Rd);
   }
   else if (rc_preg_is_imm(gpr, b) && rc_preg_imm32(gpr, b) == 0)
   {
      rc_reg_t Ra = rc_use(gpr, a, RC_READ);
      rc_reg_t Rd = rc_bind(gpr, d, RC_WRITE);

      rc_realize2(&Ra, &Rd);

      if (d != a)
         common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&Ra));
      common_x64_neg(emit, 32, rc_arg(&Rd));
      if (carry)
         finalize_carry_if(jit, CC_NC);
      if (inst.OE)
         generate_overflow(jit, CC_NO);
      rc_unlock2(&Ra, &Rd);
   }
   else
   {
      rc_reg_t Ra = rc_use(gpr, a, RC_READ);
      rc_reg_t Rb = rc_use(gpr, b, RC_READ);
      rc_reg_t Rd = rc_bind(gpr, d, RC_WRITE);

      rc_realize3(&Ra, &Rb, &Rd);

      if (d == a && d != b)
      {
         /* special case, because sub isn't reversible */
         common_x64_mov(emit, 32, common_x64_r(RSCRATCH), rc_arg(&Ra));
         common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&Rb));
         common_x64_sub(emit, 32, rc_arg(&Rd), common_x64_r(RSCRATCH));
      }
      else
      {
         if (d != b)
            common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&Rb));
         common_x64_sub(emit, 32, rc_arg(&Rd), rc_arg(&Ra));
      }
      if (carry)
         finalize_carry_if(jit, CC_NC);
      if (inst.OE)
         generate_overflow(jit, CC_NO);
      rc_unlock3(&Ra, &Rb, &Rd);
   }
   if (inst.Rc)
      compute_rc(jit, d, true, true);
}

static void multiply_immediate(jit64_t *jit, u32 imm, int a, int d, bool overflow)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   rc_reg_t Ra = rc_use_no_imm(gpr, a, RC_READ);
   rc_reg_t Rd = rc_bind(gpr, d, RC_WRITE);

   rc_realize2(&Ra, &Rd);

   if (imm == (u32)-1)
   {
      if (d != a)
         common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&Ra));
      common_x64_neg(emit, 32, rc_arg(&Rd));
      rc_unlock2(&Ra, &Rd);
      return;
   }

   /* skip these if we need to check overflow flag */
   if (!overflow)
   {
      /* We could handle factors of 2^N*3, 2^N*5, and 2^N*9 using lea+shl, but testing shows
       * it seems to be slower overall. */
      static const u8 lea_scales[3] = {3, 5, 9};
      size_t i;

      /* power of 2; just a shift */
      if (common_is_pow2(imm))
      {
         u32 shift = common_int_log2(imm);

         /* use LEA if it saves an op */
         if (d != a && shift <= 3 && shift >= 1 && rc_is_simple_reg(&Ra))
         {
            common_x64_lea(
                  emit, 32, rc_reg(&Rd), common_x64_mscaled(rc_reg(&Ra), SCALE_1 << shift, 0));
         }
         else
         {
            if (d != a)
               common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&Ra));
            if (shift)
               common_x64_shl(emit, 32, rc_arg(&Rd), common_x64_imm8(shift));
         }
         rc_unlock2(&Ra, &Rd);
         return;
      }

      for (i = 0; i < 3; i++)
      {
         if (imm == lea_scales[i] && rc_is_simple_reg(&Ra))
         {
            common_x64_lea(emit, 32, rc_reg(&Rd),
                  common_x64_mcomplex(rc_reg(&Ra), rc_reg(&Ra), SCALE_2 << i, 0));
            rc_unlock2(&Ra, &Rd);
            return;
         }
      }
   }

   /* if we didn't find any better options */
   common_x64_imul_ri(emit, 32, rc_reg(&Rd), rc_arg(&Ra), common_x64_imm32(imm));
   rc_unlock2(&Ra, &Rd);
}

void jit64_mulli(jit64_t *jit, UGeckoInstruction inst)
{
   int a = inst.RA;
   int d = inst.RD;
   u32 imm = inst.SIMM_16;

   JIT64_DISABLE(bJITIntegerOff);

   multiply_immediate(jit, imm, a, d, false);
}

void jit64_mullwx(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int b = inst.RB;
   int d = inst.RD;

   JIT64_DISABLE(bJITIntegerOff);

   if (rc_preg_is_imm(gpr, a) || rc_preg_is_imm(gpr, b))
   {
      u32 imm = rc_preg_is_imm(gpr, a) ? rc_preg_imm32(gpr, a) : rc_preg_imm32(gpr, b);
      int src = rc_preg_is_imm(gpr, a) ? b : a;

      multiply_immediate(jit, imm, src, d, inst.OE);
      if (inst.OE)
         generate_overflow(jit, CC_NO);
   }
   else
   {
      rc_reg_t Ra = rc_use(gpr, a, RC_READ);
      rc_reg_t Rb = rc_use(gpr, b, RC_READ);
      rc_reg_t Rd = rc_bind(gpr, d, RC_WRITE);

      rc_realize3(&Ra, &Rb, &Rd);

      if (d == a)
      {
         common_x64_imul_r(emit, 32, rc_reg(&Rd), rc_arg(&Rb));
      }
      else if (d == b)
      {
         common_x64_imul_r(emit, 32, rc_reg(&Rd), rc_arg(&Ra));
      }
      else
      {
         common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&Rb));
         common_x64_imul_r(emit, 32, rc_reg(&Rd), rc_arg(&Ra));
      }
      if (inst.OE)
         generate_overflow(jit, CC_NO);
      rc_unlock3(&Ra, &Rb, &Rd);
   }
   if (inst.Rc)
      compute_rc(jit, d, true, true);
}

void jit64_mulhwxx(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int b = inst.RB;
   int d = inst.RD;
   bool sign = inst.SUBOP10 == 75;

   JIT64_DISABLE(bJITIntegerOff);

   if (sign)
   {
      rc_reg_t Ra = rc_use(gpr, a, RC_READ);
      rc_reg_t Rb = rc_use_no_imm(gpr, b, RC_READ);
      rc_reg_t Rd = rc_bind(gpr, d, RC_WRITE);
      rc_reg_t eax = rc_scratch_xreg(gpr, EAX);
      rc_reg_t edx = rc_scratch_xreg(gpr, EDX);

      rc_realize5(&Ra, &Rb, &Rd, &eax, &edx);

      common_x64_mov(emit, 32, rc_arg(&eax), rc_arg(&Ra));
      common_x64_imul(emit, 32, rc_arg(&Rb));
      common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&edx));
      rc_unlock5(&Ra, &Rb, &Rd, &eax, &edx);
   }
   else
   {
      /* Not faster for signed because we'd need two movsx.
       * We need to bind everything to registers since the top 32 bits need to be zero. */
      int src = d == b ? a : b;
      int other = src == b ? a : b;

      rc_reg_t Rd = rc_bind(gpr, d, RC_WRITE);
      rc_reg_t Rsrc = rc_bind(gpr, src, RC_READ);
      rc_reg_t Rother = rc_use(gpr, other, RC_READ);

      rc_realize3(&Rd, &Rsrc, &Rother);

      if (other != d)
         common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&Rother));
      common_x64_imul_r(emit, 64, rc_reg(&Rd), rc_arg(&Rsrc));
      common_x64_shr(emit, 64, rc_arg(&Rd), common_x64_imm8(32));
      rc_unlock3(&Rd, &Rsrc, &Rother);
   }
   if (inst.Rc)
      compute_rc(jit, d, true, true);
}

void jit64_divwux(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int b = inst.RB;
   int d = inst.RD;

   JIT64_DISABLE(bJITIntegerOff);

   if (rc_preg_is_imm(gpr, b))
   {
      u32 divisor = rc_preg_imm32(gpr, b);

      if (divisor == 0)
      {
         rc_set_imm32(gpr, d, 0, true);
         if (inst.OE)
            jit64_generate_constant_overflow(jit, true);
      }
      else
      {
         if (common_is_pow2(divisor))
         {
            u32 shift = common_int_log2(divisor);

            rc_reg_t Ra = rc_use(gpr, a, RC_READ);
            rc_reg_t Rd = rc_bind(gpr, d, RC_WRITE);

            rc_realize2(&Ra, &Rd);

            if (d != a)
               common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&Ra));
            if (shift)
               common_x64_shr(emit, 32, rc_arg(&Rd), common_x64_imm8(shift));
            rc_unlock2(&Ra, &Rd);
         }
         else
         {
            const unsigned_magic_t m = unsigned_division_constants(divisor);

            /* Test for failure in round-up method */
            if (!m.fast)
            {
               /* If failed, use slower round-down method */
               rc_reg_t Ra = rc_use(gpr, a, RC_READ);
               rc_reg_t Rd = rc_bind(gpr, d, RC_WRITE);

               rc_realize2(&Ra, &Rd);

               common_x64_mov(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(m.multiplier));
               if (d != a)
                  common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&Ra));
               common_x64_imul_r(emit, 64, rc_reg(&Rd), common_x64_r(RSCRATCH));
               common_x64_add(emit, 64, rc_arg(&Rd), common_x64_r(RSCRATCH));
               common_x64_shr(emit, 64, rc_arg(&Rd), common_x64_imm8(m.shift + 32));
               rc_unlock2(&Ra, &Rd);
            }
            else
            {
               /* If success, use faster round-up method */
               rc_reg_t Ra = rc_bind(gpr, a, RC_READ);
               rc_reg_t Rd = rc_bind(gpr, d, RC_WRITE);

               rc_realize2(&Ra, &Rd);

               /* Three-operand IMUL sign extends the immediate to 64 bits, so we may only
                * use it when the magic number has its most significant bit set to 0 */
               if ((m.multiplier & 0x80000000) == 0)
               {
                  common_x64_imul_ri(
                        emit, 64, rc_reg(&Rd), rc_arg(&Ra), common_x64_imm32(m.multiplier));
               }
               else if (d == a)
               {
                  common_x64_mov(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(m.multiplier));
                  common_x64_imul_r(emit, 64, rc_reg(&Rd), common_x64_r(RSCRATCH));
               }
               else
               {
                  common_x64_mov(emit, 32, rc_arg(&Rd), common_x64_imm32(m.multiplier));
                  common_x64_imul_r(emit, 64, rc_reg(&Rd), rc_arg(&Ra));
               }
               common_x64_shr(emit, 64, rc_arg(&Rd), common_x64_imm8(m.shift + 32));
               rc_unlock2(&Ra, &Rd);
            }
         }
         if (inst.OE)
            jit64_generate_constant_overflow(jit, false);
      }
   }
   else
   {
      rc_reg_t Ra = rc_use(gpr, a, RC_READ);
      rc_reg_t Rb = rc_bind(gpr, b, RC_READ);
      rc_reg_t Rd = rc_bind(gpr, d, RC_WRITE);
      /* no register choice (do we need to do this?) */
      rc_reg_t eax = rc_scratch_xreg(gpr, EAX);
      rc_reg_t edx = rc_scratch_xreg(gpr, EDX);
      x64_fixup_branch_t not_div_by_zero, end;

      rc_realize5(&Ra, &Rb, &Rd, &eax, &edx);

      common_x64_mov(emit, 32, rc_arg(&eax), rc_arg(&Ra));
      common_x64_xor(emit, 32, rc_arg(&edx), rc_arg(&edx));
      common_x64_test(emit, 32, rc_arg(&Rb), rc_arg(&Rb));
      not_div_by_zero = common_x64_j_cc(emit, CC_NZ, X64_JUMP_SHORT);
      common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&edx));
      if (inst.OE)
      {
         jit64_generate_constant_overflow(jit, true);
      }
      end = common_x64_j(emit, X64_JUMP_SHORT);
      common_x64_set_jump_target(emit, not_div_by_zero);
      common_x64_div(emit, 32, rc_arg(&Rb));
      common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&eax));
      if (inst.OE)
      {
         jit64_generate_constant_overflow(jit, false);
      }
      common_x64_set_jump_target(emit, end);
      rc_unlock5(&Ra, &Rb, &Rd, &eax, &edx);
   }
   if (inst.Rc)
      compute_rc(jit, d, true, true);
}

void jit64_divwx(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int b = inst.RB;
   int d = inst.RD;

   JIT64_DISABLE(bJITIntegerOff);

   if (rc_preg_is_imm(gpr, a))
   {
      /* Constant dividend */
      const u32 dividend = rc_preg_imm32(gpr, a);

      if (dividend == 0)
      {
         if (inst.OE)
         {
            rc_reg_t Rb = rc_use(gpr, b, RC_READ);

            rc_realize(&Rb);

            common_x64_cmp_or_test(emit, 32, rc_arg(&Rb), common_x64_imm32(0));
            generate_overflow(jit, CC_NZ);
            rc_unlock(&Rb);
         }

         /* Zero divided by anything is always zero */
         rc_set_imm32(gpr, d, 0, true);
      }
      else
      {
         rc_reg_t Rb = rc_bind(gpr, b, RC_READ);
         rc_reg_t Rd = rc_bind(gpr, d, RC_WRITE);
         /* no register choice */
         rc_reg_t eax = rc_scratch_xreg(gpr, EAX);
         rc_reg_t edx = rc_scratch_xreg(gpr, EDX);
         x64_fixup_branch_t done;

         rc_realize4(&Rb, &Rd, &eax, &edx);

         /* Check for divisor == 0 */
         common_x64_test(emit, 32, rc_arg(&Rb), rc_arg(&Rb));

         if (d == b && (dividend & 0x80000000) == 0 && !inst.OE)
         {
            /* Divisor is 0, skip to the end
             * No need to explicitly set destination to 0 due to overlapping registers */
            done = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);
            /* Otherwise, proceed to normal path */
         }
         else
         {
            x64_fixup_branch_t normal_path;

            if (dividend == 0x80000000)
            {
               /* Divisor is 0, proceed to overflow case */
               const x64_fixup_branch_t overflow = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);

               /* Otherwise, check for divisor == -1 */
               common_x64_cmp(emit, 32, rc_arg(&Rb), common_x64_imm32(0xFFFFFFFF));
               normal_path = common_x64_j_cc(emit, CC_NE, X64_JUMP_SHORT);

               common_x64_set_jump_target(emit, overflow);
            }
            else
            {
               /* Divisor is not 0, take normal path */
               normal_path = common_x64_j_cc(emit, CC_NZ, X64_JUMP_SHORT);
               /* Otherwise, proceed to overflow case */
            }

            /* Set Rd to all ones or all zeroes */
            if (dividend & 0x80000000)
               common_x64_mov(emit, 32, rc_arg(&Rd), common_x64_imm32(0xFFFFFFFF));
            else if (d != b)
               common_x64_xor(emit, 32, rc_arg(&Rd), rc_arg(&Rd));

            if (inst.OE)
               jit64_generate_constant_overflow(jit, true);

            done = common_x64_j(emit, X64_JUMP_SHORT);

            common_x64_set_jump_target(emit, normal_path);
         }

         common_x64_mov(emit, 32, rc_arg(&eax), common_x64_imm32(dividend));
         common_x64_cdq(emit);
         common_x64_idiv(emit, 32, rc_arg(&Rb));
         common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&eax));

         if (inst.OE)
            jit64_generate_constant_overflow(jit, false);

         common_x64_set_jump_target(emit, done);
         rc_unlock4(&Rb, &Rd, &eax, &edx);
      }
   }
   else if (rc_preg_is_imm(gpr, b))
   {
      /* Constant divisor */
      const s32 divisor = (s32)rc_preg_imm32(gpr, b);
      rc_reg_t Ra = rc_use(gpr, a, RC_READ);
      rc_reg_t Rd = rc_bind(gpr, d, RC_WRITE);

      rc_realize2(&Ra, &Rd);

      /* Handle 0, 1, and -1 explicitly */
      if (divisor == 0)
      {
         if (d != a)
            common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&Ra));
         common_x64_sar(emit, 32, rc_arg(&Rd), common_x64_imm8(31));
         if (inst.OE)
            jit64_generate_constant_overflow(jit, true);
      }
      else if (divisor == 1)
      {
         if (d != a)
            common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&Ra));
         if (inst.OE)
            jit64_generate_constant_overflow(jit, false);
      }
      else if (divisor == -1)
      {
         x64_fixup_branch_t normal, done;

         if (d != a)
            common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&Ra));

         common_x64_neg(emit, 32, rc_arg(&Rd));
         normal = common_x64_j_cc(emit, CC_NO, X64_JUMP_SHORT);

         common_x64_mov(emit, 32, rc_arg(&Rd), common_x64_imm32(0xFFFFFFFF));
         if (inst.OE)
            jit64_generate_constant_overflow(jit, true);
         done = common_x64_j(emit, X64_JUMP_SHORT);

         common_x64_set_jump_target(emit, normal);
         if (inst.OE)
            jit64_generate_constant_overflow(jit, false);

         common_x64_set_jump_target(emit, done);
      }
      else if (divisor == 2 || divisor == -2)
      {
         X64Reg tmp = RSCRATCH;
         X64Reg sign = tmp;

         if (!rc_is_simple_reg(&Ra))
         {
            /* Load dividend from memory */
            common_x64_mov(emit, 32, common_x64_r(tmp), rc_arg(&Ra));
            common_x64_mov(emit, 32, rc_arg(&Rd), common_x64_r(tmp));
         }
         else if (d == a)
         {
            /* Make a copy of the dividend */
            common_x64_mov(emit, 32, common_x64_r(tmp), rc_arg(&Ra));
         }
         else
         {
            /* Copy dividend directly into destination */
            common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&Ra));
            tmp = rc_reg(&Ra);
            sign = rc_reg(&Rd);
         }

         common_x64_shr(emit, 32, common_x64_r(sign), common_x64_imm8(31));
         common_x64_add(emit, 32, rc_arg(&Rd), common_x64_r(tmp));
         common_x64_sar(emit, 32, rc_arg(&Rd), common_x64_imm8(1));

         if (divisor < 0)
            common_x64_neg(emit, 32, rc_arg(&Rd));

         if (inst.OE)
            jit64_generate_constant_overflow(jit, false);
      }
      else if (common_is_pow2(divisor) || common_is_pow2(-(s64)(divisor)))
      {
         const u32 abs_val = (u32)(llabs((s64)(divisor)));
         X64Reg dividend, sum, src;
         CCFlags cond = CC_NS;

         if (!rc_is_simple_reg(&Ra))
         {
            dividend = RSCRATCH;
            sum = rc_reg(&Rd);
            src = RSCRATCH;

            /* Load dividend from memory */
            common_x64_mov(emit, 32, common_x64_r(dividend), rc_arg(&Ra));
         }
         else if (d == a)
         {
            /* Rd holds the dividend, while RSCRATCH holds the sum
             * This is the reverse of the other cases */
            dividend = rc_reg(&Rd);
            sum = RSCRATCH;
            src = RSCRATCH;
            /* Negate condition to compensate for the swapped values */
            cond = CC_S;
         }
         else
         {
            /* Use dividend from register directly */
            dividend = rc_reg(&Ra);
            sum = rc_reg(&Rd);
            src = dividend;
         }

         common_x64_test(emit, 32, common_x64_r(dividend), common_x64_r(dividend));
         common_x64_lea(emit, 32, sum, common_x64_mdisp(dividend, abs_val - 1));
         common_x64_cmovcc(emit, 32, rc_reg(&Rd), common_x64_r(src), cond);
         common_x64_sar(emit, 32, rc_arg(&Rd), common_x64_imm8(common_int_log2(abs_val)));

         if (divisor < 0)
            common_x64_neg(emit, 32, rc_arg(&Rd));

         if (inst.OE)
            jit64_generate_constant_overflow(jit, false);
      }
      else
      {
         /* Optimize signed 32-bit integer division by a constant */
         const signed_magic_t m = signed_division_constants(divisor);

         common_x64_movsx(emit, 64, 32, RSCRATCH, rc_arg(&Ra));

         if (divisor > 0 && m.multiplier < 0)
         {
            common_x64_imul_ri(
                  emit, 64, rc_reg(&Rd), common_x64_r(RSCRATCH), common_x64_imm32(m.multiplier));
            common_x64_shr(emit, 64, rc_arg(&Rd), common_x64_imm8(32));
            common_x64_add(emit, 32, rc_arg(&Rd), common_x64_r(RSCRATCH));
            common_x64_shr(emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(31));
            common_x64_sar(emit, 32, rc_arg(&Rd), common_x64_imm8(m.shift));
         }
         else if (divisor < 0 && m.multiplier > 0)
         {
            common_x64_imul_ri(
                  emit, 64, rc_reg(&Rd), common_x64_r(RSCRATCH), common_x64_imm32(m.multiplier));
            common_x64_shr(emit, 64, rc_arg(&Rd), common_x64_imm8(32));
            common_x64_sub(emit, 32, rc_arg(&Rd), common_x64_r(RSCRATCH));
            common_x64_mov(emit, 32, common_x64_r(RSCRATCH), rc_arg(&Rd));
            common_x64_shr(emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(31));
            common_x64_sar(emit, 32, rc_arg(&Rd), common_x64_imm8(m.shift));
         }
         else if (m.multiplier > 0)
         {
            common_x64_imul_ri(
                  emit, 64, rc_reg(&Rd), common_x64_r(RSCRATCH), common_x64_imm32(m.multiplier));
            common_x64_shr(emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(31));
            common_x64_sar(emit, 64, common_x64_r(rc_reg(&Rd)), common_x64_imm8(32 + m.shift));
         }
         else
         {
            common_x64_imul_ri(
                  emit, 64, RSCRATCH, common_x64_r(RSCRATCH), common_x64_imm32(m.multiplier));
            common_x64_mov(emit, 64, rc_arg(&Rd), common_x64_r(RSCRATCH));
            common_x64_shr(emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(63));
            common_x64_sar(emit, 64, common_x64_r(rc_reg(&Rd)), common_x64_imm8(32 + m.shift));
         }

         common_x64_add(emit, 32, rc_arg(&Rd), common_x64_r(RSCRATCH));

         if (inst.OE)
            jit64_generate_constant_overflow(jit, false);
      }
      rc_unlock2(&Ra, &Rd);
   }
   else
   {
      rc_reg_t Ra = rc_use(gpr, a, RC_READ);
      rc_reg_t Rb = rc_bind(gpr, b, RC_READ);
      rc_reg_t Rd = rc_bind(gpr, d, RC_WRITE);
      /* no register choice */
      rc_reg_t eax = rc_scratch_xreg(gpr, EAX);
      rc_reg_t edx = rc_scratch_xreg(gpr, EDX);
      x64_fixup_branch_t overflow, normal_path1, normal_path2, done;

      rc_realize5(&Ra, &Rb, &Rd, &eax, &edx);

      common_x64_mov(emit, 32, rc_arg(&eax), rc_arg(&Ra));
      common_x64_test(emit, 32, rc_arg(&Rb), rc_arg(&Rb));
      overflow = common_x64_j_cc(emit, CC_E, X64_JUMP_SHORT);

      common_x64_cmp(emit, 32, rc_arg(&eax), common_x64_imm32(0x80000000));
      normal_path1 = common_x64_j_cc(emit, CC_NE, X64_JUMP_SHORT);

      common_x64_cmp(emit, 32, rc_arg(&Rb), common_x64_imm32(0xFFFFFFFF));
      normal_path2 = common_x64_j_cc(emit, CC_NE, X64_JUMP_SHORT);

      common_x64_set_jump_target(emit, overflow);
      common_x64_sar(emit, 32, rc_arg(&eax), common_x64_imm8(31));
      if (inst.OE)
      {
         jit64_generate_constant_overflow(jit, true);
      }
      done = common_x64_j(emit, X64_JUMP_SHORT);

      common_x64_set_jump_target(emit, normal_path1);
      common_x64_set_jump_target(emit, normal_path2);

      common_x64_cdq(emit);
      common_x64_idiv(emit, 32, rc_arg(&Rb));
      if (inst.OE)
      {
         jit64_generate_constant_overflow(jit, false);
      }

      common_x64_set_jump_target(emit, done);
      common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&eax));
      rc_unlock5(&Ra, &Rb, &Rd, &eax, &edx);
   }
   if (inst.Rc)
      compute_rc(jit, d, true, true);
}

void jit64_addx(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int b = inst.RB;
   int d = inst.RD;
   bool carry = !(inst.SUBOP10 & (1 << 8));

   JIT64_DISABLE(bJITIntegerOff);

   if (rc_preg_is_imm(gpr, a) || rc_preg_is_imm(gpr, b))
   {
      const int i = rc_preg_is_imm(gpr, a) ? a : b;
      const int j = rc_preg_is_imm(gpr, a) ? b : a;
      const s32 imm = (s32)rc_preg_imm32(gpr, i);
      rc_reg_t Rj = rc_use(gpr, j, RC_READ);
      rc_reg_t Rd = rc_bind(gpr, d, RC_WRITE);

      rc_realize2(&Rj, &Rd);

      if (imm == 0)
      {
         if (d != j)
            common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&Rj));
         if (carry)
            jit64_finalize_carry(jit, false);
         if (inst.OE)
            jit64_generate_constant_overflow(jit, false);
      }
      else if (d == j)
      {
         common_x64_add(emit, 32, rc_arg(&Rd), common_x64_imm32(imm));
         if (carry)
            finalize_carry_if(jit, CC_C);
         if (inst.OE)
            generate_overflow(jit, CC_NO);
      }
      else if (rc_is_simple_reg(&Rj) && !carry && !inst.OE)
      {
         common_x64_lea(emit, 32, rc_reg(&Rd), common_x64_mdisp(rc_reg(&Rj), imm));
      }
      else if (imm >= -128 && imm <= 127)
      {
         common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&Rj));
         common_x64_add(emit, 32, rc_arg(&Rd), common_x64_imm32(imm));
         if (carry)
            finalize_carry_if(jit, CC_C);
         if (inst.OE)
            generate_overflow(jit, CC_NO);
      }
      else
      {
         common_x64_mov(emit, 32, rc_arg(&Rd), common_x64_imm32(imm));
         common_x64_add(emit, 32, rc_arg(&Rd), rc_arg(&Rj));
         if (carry)
            finalize_carry_if(jit, CC_C);
         if (inst.OE)
            generate_overflow(jit, CC_NO);
      }
      rc_unlock2(&Rj, &Rd);
   }
   else
   {
      rc_reg_t Ra = rc_use(gpr, a, RC_READ);
      rc_reg_t Rb = rc_use(gpr, b, RC_READ);
      rc_reg_t Rd = rc_bind(gpr, d, RC_WRITE);

      rc_realize3(&Ra, &Rb, &Rd);

      if (d == a || d == b)
      {
         common_x64_add(emit, 32, rc_arg(&Rd), d == a ? rc_arg(&Rb) : rc_arg(&Ra));
      }
      else if (rc_is_simple_reg(&Ra) && rc_is_simple_reg(&Rb) && !carry && !inst.OE)
      {
         common_x64_lea(emit, 32, rc_reg(&Rd), common_x64_mreg_sum(rc_reg(&Ra), rc_reg(&Rb)));
      }
      else
      {
         common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&Ra));
         common_x64_add(emit, 32, rc_arg(&Rd), rc_arg(&Rb));
      }
      if (carry)
         finalize_carry_if(jit, CC_C);
      if (inst.OE)
         generate_overflow(jit, CC_NO);
      rc_unlock3(&Ra, &Rb, &Rd);
   }
   if (inst.Rc)
      compute_rc(jit, d, true, true);
}

void jit64_arithxex(jit64_t *jit, UGeckoInstruction inst)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   reg_cache_t *gpr = &jit->gpr;
   bool regsource = !(inst.SUBOP10 & 64); /* addex or subfex */
   bool mex = !!(inst.SUBOP10 & 32);      /* addmex/subfmex or addzex/subfzex */
   bool add = !!(inst.SUBOP10 & 2);       /* add or sub */
   int a = inst.RA;
   int b = regsource ? inst.RB : a;
   int d = inst.RD;
   bool same_input_sub = !add && regsource && a == b;
   bool invertedCarry = false;

   JIT64_DISABLE(bJITIntegerOff);

   if (js->carryFlag == JIT_CARRY_IN_PPC_STATE)
      jit64_get_and_clear_ca_ov(e, inst.OE);
   else
      emit->flags_locked = false;

   /* Special case: subfe A, B, B is a common compiler idiom */
   if (same_input_sub)
   {
      rc_reg_t Rd = rc_bind(gpr, d, RC_WRITE);

      rc_realize(&Rd);

      /* Convert carry to borrow */
      if (js->carryFlag != JIT_CARRY_IN_HOST_INVERTED)
         common_x64_cmc(emit);
      common_x64_sbb(emit, 32, rc_arg(&Rd), rc_arg(&Rd));
      invertedCarry = true;
      rc_unlock(&Rd);
   }
   else if (!add && regsource && d == b)
   {
      rc_reg_t Ra = rc_use(gpr, a, RC_READ);
      rc_reg_t Rd = rc_bind(gpr, d, RC_READWRITE);

      rc_realize2(&Ra, &Rd);

      if (js->carryFlag != JIT_CARRY_IN_HOST_INVERTED)
         common_x64_cmc(emit);
      common_x64_sbb(emit, 32, rc_arg(&Rd), rc_arg(&Ra));
      invertedCarry = true;
      rc_unlock2(&Ra, &Rd);
   }
   else
   {
      rc_reg_t Ra = rc_use(gpr, a, RC_READ);
      rc_reg_t Rb = rc_use(gpr, b, RC_READ);
      rc_reg_t Rd = rc_bind(gpr, d, RC_WRITE);
      rc_reg_t source =
            regsource ? rc_use(gpr, d == b ? a : b, RC_READ) : rc_imm(mex ? 0xFFFFFFFF : 0);

      rc_realize4(&Ra, &Rb, &Rd, &source);

      if (d != a && d != b)
         common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&Ra));
      if (!add)
         common_x64_not(emit, 32, rc_arg(&Rd));
      /* if the source is an immediate, we can invert carry by going from add -> sub and doing src =
       * -1 - src */
      if (js->carryFlag == JIT_CARRY_IN_HOST_INVERTED && rc_is_imm(&source))
      {
         common_x64_sbb(emit, 32, rc_arg(&Rd), common_x64_imm32(-1 - (s32)rc_imm32(&source)));
         invertedCarry = true;
      }
      else
      {
         if (js->carryFlag == JIT_CARRY_IN_HOST_INVERTED)
            common_x64_cmc(emit);
         common_x64_adc(emit, 32, rc_arg(&Rd), rc_arg(&source));
      }
      rc_unlock4(&Ra, &Rb, &Rd, &source);
   }
   finalize_carry_overflow(jit, inst.OE, invertedCarry);
   if (inst.Rc)
      compute_rc(jit, d, true, true);
}

void jit64_rlwinmx(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int s = inst.RS;
   const bool left_shift = inst.SH && inst.MB == 0 && inst.ME == 31 - inst.SH;
   const bool right_shift = inst.SH && inst.ME == 31 && inst.MB == 32 - inst.SH;
   const bool field_extract = inst.SH && inst.ME == 31 && inst.MB > 32 - inst.SH;
   u32 mask, prerotate_mask;
   bool simple_mask, simple_prerotate_mask;
   /* In case of a merged branch, track whether or not we've set flags.
    * If not, we need to do a test later to get them. */
   bool needs_test = true;
   /* If we know the high bit can't be set, we can avoid doing a sign extend for flag storage. */
   bool needs_sext = true;
   int mask_size = inst.ME - inst.MB + 1;

   JIT64_DISABLE(bJITIntegerOff);

   mask = MakeRotationMask(inst.MB, inst.ME);
   prerotate_mask = rotr32(mask, inst.SH);
   simple_mask = mask == 0xff || mask == 0xffff;
   simple_prerotate_mask = prerotate_mask == 0xff || prerotate_mask == 0xffff;

   if (simple_mask && !(inst.SH & (mask_size - 1)) && !rc_is_bound(gpr, s)
         && !rc_preg_is_imm(gpr, s))
   {
      /* optimized case: byte/word extract from m_ppc_state */

      /* Note: If a == s, calling Realize(Ra) will allocate a host register for Rs,
       * so we have to get mem_source from Rs before calling Realize(Ra) */

      rc_reg_t Rs = rc_use(gpr, s, RC_READ);
      x64_oparg_t mem_source;
      rc_reg_t Ra;

      rc_realize(&Rs);
      mem_source = rc_arg(&Rs);
      if (inst.SH)
         common_x64_oparg_add_mem_offset(&mem_source, (32 - inst.SH) >> 3);
      rc_unlock(&Rs);

      Ra = rc_bind(gpr, a, RC_WRITE);
      rc_realize(&Ra);
      common_x64_movzx(emit, 32, mask_size, rc_reg(&Ra), mem_source);

      needs_sext = false;
      rc_unlock(&Ra);
   }
   else
   {
      rc_reg_t Rs = rc_use_no_imm(gpr, s, RC_READ);
      rc_reg_t Ra = rc_bind(gpr, a, RC_WRITE);

      rc_realize2(&Rs, &Ra);

      if (a != s && left_shift && rc_is_simple_reg(&Rs) && inst.SH <= 3)
      {
         common_x64_lea(
               emit, 32, rc_reg(&Ra), common_x64_mscaled(rc_reg(&Rs), SCALE_1 << inst.SH, 0));
      }
      /* optimized case: byte/word extract plus rotate */
      else if (simple_prerotate_mask && !left_shift)
      {
         common_x64_movzx(emit, 32, prerotate_mask == 0xff ? 8 : 16, rc_reg(&Ra), rc_arg(&Rs));
         if (inst.SH)
            common_x64_rol(emit, 32, rc_arg(&Ra), common_x64_imm8(inst.SH));
         needs_sext = (mask & 0x80000000) != 0;
      }
      /* Use BEXTR where possible: Only AMD implements this in one uop */
      else if (field_extract && cpu_info.bBMI1 && cpu_info.vendor == CPU_VENDOR_AMD)
      {
         common_x64_mov(emit, 32, common_x64_r(RSCRATCH),
               common_x64_imm32((mask_size << 8) | (32 - inst.SH)));
         common_x64_bextr(emit, 32, rc_reg(&Ra), rc_arg(&Rs), RSCRATCH);
         needs_sext = false;
      }
      else if (left_shift)
      {
         if (a != s)
            common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rs));

         common_x64_shl(emit, 32, rc_arg(&Ra), common_x64_imm8(inst.SH));
      }
      else if (right_shift)
      {
         if (a != s)
            common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rs));

         common_x64_shr(emit, 32, rc_arg(&Ra), common_x64_imm8(inst.MB));
         needs_sext = false;
      }
      else
      {
         rotate_left(jit, 32, rc_reg(&Ra), rc_arg(&Rs), inst.SH);

         if (!(inst.MB == 0 && inst.ME == 31))
         {
            /* we need flags if we're merging the branch */
            if (inst.Rc && check_merged_branch(jit, 0))
               common_x64_and(emit, 32, rc_arg(&Ra), common_x64_imm32(mask));
            else
               and_with_mask(jit, rc_reg(&Ra), mask);
            needs_sext = (mask & 0x80000000) != 0;
            needs_test = false;
         }
      }
      rc_unlock2(&Rs, &Ra);
   }

   if (inst.Rc)
      compute_rc(jit, a, needs_test, needs_sext);
}

void jit64_rlwimix(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int s = inst.RS;
   u32 mask;
   bool left_shift, right_shift;
   bool needs_test = false;

   JIT64_DISABLE(bJITIntegerOff);

   mask = MakeRotationMask(inst.MB, inst.ME);
   left_shift = mask == 0U - (1U << inst.SH);
   right_shift = mask == (1U << inst.SH) - 1;

   if (mask == 0 || (a == s && inst.SH == 0))
   {
      needs_test = true;
   }
   else if (mask == 0xFFFFFFFF)
   {
      rc_reg_t Rs = rc_use(gpr, s, RC_READ);
      rc_reg_t Ra = rc_bind(gpr, a, RC_WRITE);

      rc_realize2(&Rs, &Ra);
      rotate_left(jit, 32, rc_reg(&Ra), rc_arg(&Rs), inst.SH);
      needs_test = true;
      rc_unlock2(&Rs, &Ra);
   }
   else if (rc_preg_is_imm(gpr, s))
   {
      rc_reg_t Ra = rc_bind(gpr, a, RC_READWRITE);

      rc_realize(&Ra);
      and_with_mask(jit, rc_reg(&Ra), ~mask);
      common_x64_or(
            emit, 32, rc_arg(&Ra), common_x64_imm32(rotl32(rc_preg_imm32(gpr, s), inst.SH) & mask));
      rc_unlock(&Ra);
   }
   else if (rc_preg_is_imm(gpr, a))
   {
      const u32 maskA = rc_preg_imm32(gpr, a) & ~mask;

      rc_reg_t Rs = rc_use(gpr, s, RC_READ);
      rc_reg_t Ra = rc_bind(gpr, a, RC_WRITE);

      rc_realize2(&Rs, &Ra);

      if (inst.SH == 0)
      {
         common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rs));
         and_with_mask(jit, rc_reg(&Ra), mask);
      }
      else if (left_shift)
      {
         common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rs));
         common_x64_shl(emit, 32, rc_arg(&Ra), common_x64_imm8(inst.SH));
      }
      else if (right_shift)
      {
         common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rs));
         common_x64_shr(emit, 32, rc_arg(&Ra), common_x64_imm8(32 - inst.SH));
      }
      else
      {
         rotate_left(jit, 32, rc_reg(&Ra), rc_arg(&Rs), inst.SH);
         and_with_mask(jit, rc_reg(&Ra), mask);
      }

      if (maskA)
         common_x64_or(emit, 32, rc_arg(&Ra), common_x64_imm32(maskA));
      else
         needs_test = true;
      rc_unlock2(&Rs, &Ra);
   }
   else if (inst.SH)
   {
      /* TODO: perhaps consider pinsrb or abuse of AH */
      rc_reg_t Rs = rc_use(gpr, s, RC_READ);
      rc_reg_t Ra = rc_bind(gpr, a, RC_READWRITE);

      rc_realize2(&Rs, &Ra);

      if (left_shift)
      {
         common_x64_mov(emit, 32, common_x64_r(RSCRATCH), rc_arg(&Rs));
         common_x64_shl(emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(inst.SH));
      }
      else if (right_shift)
      {
         common_x64_mov(emit, 32, common_x64_r(RSCRATCH), rc_arg(&Rs));
         common_x64_shr(emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(32 - inst.SH));
      }
      else
      {
         rotate_left(jit, 32, RSCRATCH, rc_arg(&Rs), inst.SH);
      }

      if (mask == 0xFF || mask == 0xFFFF)
      {
         common_x64_mov(emit, mask == 0xFF ? 8 : 16, rc_arg(&Ra), common_x64_r(RSCRATCH));
         needs_test = true;
      }
      else
      {
         if (!left_shift && !right_shift)
            and_with_mask(jit, RSCRATCH, mask);
         and_with_mask(jit, rc_reg(&Ra), ~mask);
         common_x64_or(emit, 32, rc_arg(&Ra), common_x64_r(RSCRATCH));
      }
      rc_unlock2(&Rs, &Ra);
   }
   else
   {
      rc_reg_t Rs = rc_bind(gpr, s, RC_READ);
      rc_reg_t Ra = rc_bind(gpr, a, RC_READWRITE);

      rc_realize2(&Rs, &Ra);

      if (mask == 0xFF || mask == 0xFFFF)
      {
         common_x64_mov(emit, mask == 0xFF ? 8 : 16, rc_arg(&Ra), rc_arg(&Rs));
         needs_test = true;
      }
      else
      {
         common_x64_xor(emit, 32, rc_arg(&Ra), rc_arg(&Rs));
         and_with_mask(jit, rc_reg(&Ra), ~mask);
         common_x64_xor(emit, 32, rc_arg(&Ra), rc_arg(&Rs));
      }
      rc_unlock2(&Rs, &Ra);
   }
   if (inst.Rc)
      compute_rc(jit, a, needs_test, true);
}

void jit64_rlwnmx(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int b = inst.RB;
   int s = inst.RS;
   u32 mask;

   JIT64_DISABLE(bJITIntegerOff);

   mask = MakeRotationMask(inst.MB, inst.ME);
   if (rc_preg_is_imm(gpr, b))
   {
      u32 amount = rc_preg_imm32(gpr, b) & 0x1f;
      rc_reg_t Ra = rc_bind(gpr, a, RC_WRITE);
      rc_reg_t Rs = rc_use(gpr, s, RC_READ);

      rc_realize2(&Ra, &Rs);

      rotate_left(jit, 32, rc_reg(&Ra), rc_arg(&Rs), amount);

      /* we need flags if we're merging the branch */
      if (inst.Rc && check_merged_branch(jit, 0))
         common_x64_and(emit, 32, rc_arg(&Ra), common_x64_imm32(mask));
      else
         and_with_mask(jit, rc_reg(&Ra), mask);
      rc_unlock2(&Ra, &Rs);
   }
   else
   {
      rc_reg_t ecx = rc_scratch_xreg(gpr, ECX); /* no register choice */
      rc_reg_t Ra = rc_bind(gpr, a, RC_WRITE);
      rc_reg_t Rb = rc_use(gpr, b, RC_READ);
      rc_reg_t Rs = rc_use(gpr, s, RC_READ);

      rc_realize4(&ecx, &Ra, &Rb, &Rs);

      common_x64_mov(emit, 32, rc_arg(&ecx), rc_arg(&Rb));
      if (a != s)
      {
         common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rs));
      }
      common_x64_rol(emit, 32, rc_arg(&Ra), rc_arg(&ecx));
      /* we need flags if we're merging the branch */
      if (inst.Rc && check_merged_branch(jit, 0))
         common_x64_and(emit, 32, rc_arg(&Ra), common_x64_imm32(mask));
      else
         and_with_mask(jit, rc_reg(&Ra), mask);
      rc_unlock4(&ecx, &Ra, &Rb, &Rs);
   }
   if (inst.Rc)
      compute_rc(jit, a, false, true);
}

void jit64_negx(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int d = inst.RD;

   JIT64_DISABLE(bJITIntegerOff);

   {
      rc_reg_t Ra = rc_use_no_imm(gpr, a, RC_READ);
      rc_reg_t Rd = rc_bind(gpr, d, RC_WRITE);

      rc_realize2(&Ra, &Rd);

      if (a != d)
         common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&Ra));
      common_x64_neg(emit, 32, rc_arg(&Rd));
      if (inst.OE)
         generate_overflow(jit, CC_NO);
      rc_unlock2(&Ra, &Rd);
   }
   if (inst.Rc)
      compute_rc(jit, d, true, true);
   /* the flags of NEG are no good for 0x80000000, whose negation overflows */
}

void jit64_srwx(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int b = inst.RB;
   int s = inst.RS;

   JIT64_DISABLE(bJITIntegerOff);

   if (rc_preg_is_imm(gpr, b))
   {
      u32 amount = rc_preg_imm32(gpr, b);

      if (amount & 0x20)
      {
         rc_set_imm32(gpr, a, 0, true);
      }
      else
      {
         rc_reg_t Ra = rc_bind(gpr, a, RC_WRITE);
         rc_reg_t Rs = rc_use(gpr, s, RC_READ);

         rc_realize2(&Ra, &Rs);

         if (a != s)
            common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rs));

         amount &= 0x1f;
         if (amount != 0)
            common_x64_shr(emit, 32, rc_arg(&Ra), common_x64_imm8(amount));
         rc_unlock2(&Ra, &Rs);
      }
   }
   else if (cpu_info.bBMI2)
   {
      rc_reg_t Ra = rc_bind(gpr, a, RC_WRITE);
      rc_reg_t Rb = rc_bind(gpr, b, RC_READ);
      rc_reg_t Rs = rc_bind(gpr, s, RC_READ);

      rc_realize3(&Ra, &Rb, &Rs);

      /* Rs must be in register: This is a 64-bit operation, using an x64_oparg_t will have invalid
       * results */
      common_x64_shrx(emit, 64, rc_reg(&Ra), rc_arg(&Rs), rc_reg(&Rb));
      rc_unlock3(&Ra, &Rb, &Rs);
   }
   else
   {
      rc_reg_t ecx = rc_scratch_xreg(gpr, ECX); /* no register choice */
      rc_reg_t Ra = rc_bind(gpr, a, RC_WRITE);
      rc_reg_t Rb = rc_use(gpr, b, RC_READ);
      rc_reg_t Rs = rc_use(gpr, s, RC_READ);

      rc_realize4(&ecx, &Ra, &Rb, &Rs);

      common_x64_mov(emit, 32, rc_arg(&ecx), rc_arg(&Rb));
      if (a != s)
         common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rs));
      common_x64_shr(emit, 64, rc_arg(&Ra), rc_arg(&ecx));
      rc_unlock4(&ecx, &Ra, &Rb, &Rs);
   }
   /* Shift of 0 doesn't update flags, so we need to test just in case */
   if (inst.Rc)
      compute_rc(jit, a, true, true);
}

void jit64_slwx(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int b = inst.RB;
   int s = inst.RS;

   JIT64_DISABLE(bJITIntegerOff);

   if (rc_preg_is_imm(gpr, b))
   {
      u32 amount = rc_preg_imm32(gpr, b);

      if (amount & 0x20)
      {
         rc_set_imm32(gpr, a, 0, true);
      }
      else
      {
         rc_reg_t Ra = rc_bind(gpr, a, RC_WRITE);
         rc_reg_t Rs = rc_use(gpr, s, RC_READ);

         rc_realize2(&Ra, &Rs);

         if (a != s)
            common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rs));

         amount &= 0x1f;
         if (amount != 0)
            common_x64_shl(emit, 32, rc_arg(&Ra), common_x64_imm8(amount));
         rc_unlock2(&Ra, &Rs);
      }

      if (inst.Rc)
         compute_rc(jit, a, true, true);
   }
   else if (cpu_info.bBMI2)
   {
      rc_reg_t Ra = rc_bind(gpr, a, RC_WRITE);
      rc_reg_t Rb = rc_bind(gpr, b, RC_READ);
      rc_reg_t Rs = rc_use_no_imm(gpr, s, RC_READ);

      rc_realize3(&Ra, &Rb, &Rs);

      common_x64_shlx(emit, 64, rc_reg(&Ra), rc_arg(&Rs), rc_reg(&Rb));
      if (inst.Rc)
      {
         common_x64_and(emit, 32, rc_arg(&Ra), rc_arg(&Ra));
         rc_unlock3(&Ra, &Rb, &Rs);
         compute_rc(jit, a, false, true);
      }
      else
      {
         common_x64_movzx(emit, 64, 32, rc_reg(&Ra), rc_arg(&Ra));
      }
      rc_unlock3(&Ra, &Rb, &Rs);
   }
   else
   {
      rc_reg_t ecx = rc_scratch_xreg(gpr, ECX); /* no register choice */
      rc_reg_t Ra = rc_bind(gpr, a, RC_WRITE);
      rc_reg_t Rb = rc_use(gpr, b, RC_READ);
      rc_reg_t Rs = rc_use(gpr, s, RC_READ);

      rc_realize4(&ecx, &Ra, &Rb, &Rs);

      common_x64_mov(emit, 32, rc_arg(&ecx), rc_arg(&Rb));
      if (a != s)
         common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rs));
      common_x64_shl(emit, 64, rc_arg(&Ra), rc_arg(&ecx));
      if (inst.Rc)
      {
         common_x64_and(emit, 32, rc_arg(&Ra), rc_arg(&Ra));
         rc_unlock4(&ecx, &Ra, &Rb, &Rs);
         compute_rc(jit, a, false, true);
      }
      else
      {
         common_x64_movzx(emit, 64, 32, rc_reg(&Ra), rc_arg(&Ra));
      }
      rc_unlock4(&ecx, &Ra, &Rb, &Rs);
   }
}

void jit64_srawx(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int b = inst.RB;
   int s = inst.RS;

   /* USES_XER */
   JIT64_DISABLE(bJITIntegerOff);

   if (rc_preg_is_imm(gpr, b))
   {
      u32 amount = rc_preg_imm32(gpr, b);
      rc_reg_t Ra = rc_bind(gpr, a, RC_WRITE);
      rc_reg_t Rs = rc_use(gpr, s, RC_READ);
      bool special;

      rc_realize2(&Ra, &Rs);

      if (a != s)
         common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rs));

      special = amount & 0x20;
      amount &= 0x1f;

      if (special)
      {
         common_x64_sar(emit, 32, rc_arg(&Ra), common_x64_imm8(31));
         finalize_carry_if(jit, CC_NZ);
      }
      else if (amount == 0)
      {
         jit64_finalize_carry(jit, false);
      }
      else if (!js->op->wantsCA)
      {
         common_x64_sar(emit, 32, rc_arg(&Ra), common_x64_imm8(amount));
         finalize_carry_if(jit, CC_NZ);
      }
      else
      {
         common_x64_mov(emit, 32, common_x64_r(RSCRATCH), rc_arg(&Ra));
         common_x64_sar(emit, 32, rc_arg(&Ra), common_x64_imm8(amount));
         common_x64_shl(emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(32 - amount));
         common_x64_test(emit, 32, rc_arg(&Ra), common_x64_r(RSCRATCH));
         finalize_carry_if(jit, CC_NZ);
      }
      rc_unlock2(&Ra, &Rs);
   }
   else if (cpu_info.bBMI2)
   {
      rc_reg_t Ra = rc_bind(gpr, a, RC_WRITE);
      rc_reg_t Rb = rc_bind(gpr, b, RC_READ);
      rc_reg_t Rs = rc_use(gpr, s, RC_READ);
      X64Reg tmp;

      rc_realize3(&Ra, &Rb, &Rs);

      tmp = RSCRATCH;
      if (a == s && a != b)
         tmp = rc_reg(&Ra);
      else
         common_x64_mov(emit, 32, common_x64_r(tmp), rc_arg(&Rs));

      common_x64_shl(emit, 64, common_x64_r(tmp), common_x64_imm8(32));
      common_x64_sarx(emit, 64, rc_reg(&Ra), common_x64_r(tmp), rc_reg(&Rb));
      if (js->op->wantsCA)
      {
         common_x64_mov(emit, 32, common_x64_r(RSCRATCH), rc_arg(&Ra));
         common_x64_shr(emit, 64, rc_arg(&Ra), common_x64_imm8(32));
         common_x64_test(emit, 32, rc_arg(&Ra), common_x64_r(RSCRATCH));
      }
      else
      {
         common_x64_shr(emit, 64, rc_arg(&Ra), common_x64_imm8(32));
      }
      finalize_carry_if(jit, CC_NZ);
      rc_unlock3(&Ra, &Rb, &Rs);
   }
   else
   {
      rc_reg_t ecx = rc_scratch_xreg(gpr, ECX); /* no register choice */
      rc_reg_t Ra = rc_bind(gpr, a, RC_WRITE);
      rc_reg_t Rb = rc_use(gpr, b, RC_READ);
      rc_reg_t Rs = rc_use(gpr, s, RC_READ);

      rc_realize4(&ecx, &Ra, &Rb, &Rs);

      common_x64_mov(emit, 32, rc_arg(&ecx), rc_arg(&Rb));
      if (a != s)
         common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rs));
      common_x64_shl(emit, 64, rc_arg(&Ra), common_x64_imm8(32));
      common_x64_sar(emit, 64, rc_arg(&Ra), rc_arg(&ecx));
      if (js->op->wantsCA)
      {
         common_x64_mov(emit, 32, common_x64_r(RSCRATCH), rc_arg(&Ra));
         common_x64_shr(emit, 64, rc_arg(&Ra), common_x64_imm8(32));
         common_x64_test(emit, 32, rc_arg(&Ra), common_x64_r(RSCRATCH));
      }
      else
      {
         common_x64_shr(emit, 64, rc_arg(&Ra), common_x64_imm8(32));
      }
      finalize_carry_if(jit, CC_NZ);
      rc_unlock4(&ecx, &Ra, &Rb, &Rs);
   }
   if (inst.Rc)
      compute_rc(jit, a, true, true);
}

void jit64_srawix(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int s = inst.RS;
   int amount = inst.SH;

   JIT64_DISABLE(bJITIntegerOff);

   if (amount != 0)
   {
      rc_reg_t Ra = rc_bind(gpr, a, RC_WRITE);
      rc_reg_t Rs = rc_use(gpr, s, RC_READ);

      rc_realize2(&Ra, &Rs);

      if (!js->op->wantsCA)
      {
         if (a != s)
            common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rs));
         common_x64_sar(emit, 32, rc_arg(&Ra), common_x64_imm8(amount));
      }
      else
      {
         common_x64_mov(emit, 32, common_x64_r(RSCRATCH), rc_arg(&Rs));
         if (a != s)
            common_x64_mov(emit, 32, rc_arg(&Ra), common_x64_r(RSCRATCH));
         /* some optimized common cases that can be done in slightly fewer ops */
         if (amount == 1)
         {
            common_x64_shr(emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(31)); /* sign */
            common_x64_and(emit, 32, common_x64_r(RSCRATCH), rc_arg(&Ra)); /* (sign && carry) */
            common_x64_sar(emit, 32, rc_arg(&Ra), common_x64_imm8(1));
            common_x64_mov(emit, 8, PPCSTATE(xer_ca),
                  common_x64_r(
                        /* XER.CA = sign && carry, aka (input&0x80000001) == 0x80000001 */
                        RSCRATCH));
         }
         else
         {
            common_x64_sar(emit, 32, rc_arg(&Ra), common_x64_imm8(amount));
            common_x64_shl(emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(32 - amount));
            common_x64_test(emit, 32, common_x64_r(RSCRATCH), rc_arg(&Ra));
            finalize_carry_if(jit, CC_NZ);
         }
      }
      rc_unlock2(&Ra, &Rs);
   }
   else
   {
      rc_reg_t Ra, Rs;

      jit64_finalize_carry(jit, false);
      Ra = rc_bind(gpr, a, RC_WRITE);
      Rs = rc_use(gpr, s, RC_READ);
      rc_realize2(&Ra, &Rs);

      if (a != s)
         common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&Rs));
      rc_unlock2(&Ra, &Rs);
   }
   if (inst.Rc)
      compute_rc(jit, a, true, true);
}

/* count leading zeroes */
void jit64_cntlzwx(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int s = inst.RS;
   bool needs_test = false;

   JIT64_DISABLE(bJITIntegerOff);

   {
      rc_reg_t Ra = rc_bind(gpr, a, RC_WRITE);
      rc_reg_t Rs = rc_use_no_imm(gpr, s, RC_READ);

      rc_realize2(&Ra, &Rs);

      if (cpu_info.bLZCNT)
      {
         common_x64_lzcnt(emit, 32, rc_reg(&Ra), rc_arg(&Rs));
         needs_test = true;
      }
      else
      {
         x64_fixup_branch_t gotone;

         common_x64_bsr(emit, 32, rc_reg(&Ra), rc_arg(&Rs));
         gotone = common_x64_j_cc(emit, CC_NZ, X64_JUMP_SHORT);
         common_x64_mov(emit, 32, rc_arg(&Ra), common_x64_imm32(63));
         common_x64_set_jump_target(emit, gotone);
         common_x64_xor(emit, 32, rc_arg(&Ra), common_x64_imm8(0x1f)); /* flip order */
      }
      rc_unlock2(&Ra, &Rs);
   }

   if (inst.Rc)
      compute_rc(jit, a, needs_test, false);
}

void jit64_twx(jit64_t *jit, UGeckoInstruction inst)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   reg_cache_t *gpr = &jit->gpr;
   reg_cache_t *fpr = &jit->fpr;
   s32 a = inst.RA;
   static const u8 conditions[5] = {CC_A, CC_B, CC_E, CC_G, CC_L};
   x64_fixup_branch_t fixups[5];
   u32 num_fixups = 0;
   u32 i;

   JIT64_DISABLE(bJITIntegerOff);

   if (inst.OPCD == 3)
   {
      /* twi */
      rc_reg_t Ra = rc_use_no_imm(gpr, a, RC_READ);

      rc_realize(&Ra);
      common_x64_cmp(emit, 32, rc_arg(&Ra), common_x64_imm32((s32)(s16)inst.SIMM_16));
      rc_unlock(&Ra);
   }
   else
   /* tw */
   {
      s32 b = inst.RB;
      rc_reg_t Ra = rc_bind(gpr, a, RC_READ);
      rc_reg_t Rb = rc_use(gpr, b, RC_READ);

      rc_realize2(&Ra, &Rb);
      common_x64_cmp(emit, 32, rc_arg(&Ra), rc_arg(&Rb));
      rc_unlock2(&Ra, &Rb);
   }

   for (i = 0; i < 5; i++)
   {
      if (inst.TO & (1 << i))
         fixups[num_fixups++] = common_x64_j_cc(emit, (CCFlags)conditions[i], X64_JUMP_NEAR);
   }

   if (num_fixups)
   {
      rc_fork_t gpr_guard, fpr_guard;

      jit64_switch_to_far_code(e);

      rc_fork(gpr, &gpr_guard);
      rc_fork(fpr, &fpr_guard);

      for (i = 0; i < num_fixups; i++)
         common_x64_set_jump_target(emit, fixups[i]);
      common_x64_lock(emit);
      common_x64_or(emit, 32, PPCSTATE(Exceptions), common_x64_imm32(EXCEPTION_PROGRAM));
      common_x64_mov(emit, 32, PPCSTATE_SRR1, common_x64_imm32(PROGRAM_EXCEPTION_TRAP));

      rc_flush(gpr, RC_ALL_PREGS, RC_FLUSH_FULL);
      rc_flush(fpr, RC_ALL_PREGS, RC_FLUSH_FULL);

      common_x64_mov(emit, 32, PPCSTATE(pc), common_x64_imm32(js->compilerPC));
      jit64_write_exception_exit(jit);

      jit64_switch_to_near_code(e);
      rc_end_fork(&fpr_guard);
      rc_end_fork(&gpr_guard);
   }

   if (!(jit->base.analyzer.options & PPC_ANALYST_CONDITIONAL_CONTINUE))
   {
      rc_flush(gpr, RC_ALL_PREGS, RC_FLUSH_FULL);
      rc_flush(fpr, RC_ALL_PREGS, RC_FLUSH_FULL);
      jit64_write_exit(jit, js->compilerPC + 4, false, 0);
   }
}
