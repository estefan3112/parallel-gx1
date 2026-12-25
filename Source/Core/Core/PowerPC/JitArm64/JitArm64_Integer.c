/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/JitArm64/Jit.h"

#include <stdlib.h>

#include "Common/MathUtil.h"
#include "Core/PowerPC/Interpreter/Interpreter.h"
#include "Core/PowerPC/JitCommon/DivUtils.h"

static u32 rotl32(u32 value, u32 amount)
{
   return (value << (amount & 31)) | (value >> (-amount & 31));
}

static void compute_rc0(jit_arm64_t *jit, ARM64Reg reg)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_gpr_bind_cr(gpr, 0, false, true);
   common_arm64_sxtw(emit, arm64_gpr_cr(gpr, 0), reg);
}

void jit_arm64_compute_rc0_imm(jit_arm64_t *jit, u32 imm)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_gpr_bind_cr(gpr, 0, false, true);
   common_arm64_movi2r(emit, arm64_gpr_cr(gpr, 0), (s64)((s32)(imm)));
}

void jit_arm64_generate_constant_overflow(jit_arm64_t *jit, bool overflow)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   ARM64Reg WA = arm64_rc_get_reg(gpr);

   if (overflow)
   {
      common_arm64_movi2r(emit, WA, XER_OV_MASK | XER_SO_MASK);
      common_arm64_strb(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_so_ov));
   }
   else
   {
      common_arm64_ldrb(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_so_ov));
      common_arm64_and_imm(emit, WA, WA, common_arm64_logical_imm(~XER_OV_MASK, ARM64_GPR_B32));
      common_arm64_strb(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_so_ov));
   }

   arm64_rc_unlock_reg(gpr, WA);
}

static void compute_carry_reg(jit_arm64_t *jit, ARM64Reg reg)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   js->carryFlag = JIT_CARRY_IN_PPC_STATE;

   if (!js->op->wantsCA)
      return;

   if (jit_base_can_merge_next_instructions(&jit->base, 1) && js->op[1].wantsCAInFlags)
   {
      common_arm64_cmp_imm(emit, reg, 1, false);
      js->carryFlag = JIT_CARRY_IN_HOST;
   }
   else
   {
      common_arm64_strb(emit, ARM64_INDEX_UNSIGNED, reg, PPC_REG, PPCSTATE_OFF(xer_ca));
   }
}

void jit_arm64_compute_carry_const(jit_arm64_t *jit, bool carry)
{
   jit_state_t *js = &jit->base.js;
   js->carryFlag = carry ? JIT_CARRY_TRUE : JIT_CARRY_FALSE;
}

static void compute_carry(jit_arm64_t *jit)
{
   jit_state_t *js = &jit->base.js;
   js->carryFlag = JIT_CARRY_IN_PPC_STATE;

   if (!js->op->wantsCA)
      return;

   js->carryFlag = JIT_CARRY_IN_HOST;
   if (jit_base_can_merge_next_instructions(&jit->base, 1)
         && js->op[1].opinfo->type == PPC_OP_INTEGER)
      return;

   jit_arm64_flush_carry(jit);
}

static void load_carry(jit_arm64_t *jit)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   switch (js->carryFlag)
   {
      case JIT_CARRY_IN_PPC_STATE:
      {
         ARM64Reg WA = arm64_rc_get_reg(gpr);

         common_arm64_ldrb(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_ca));
         common_arm64_cmp_imm(emit, WA, 1, false);
         arm64_rc_unlock_reg(gpr, WA);
         break;
      }
      case JIT_CARRY_IN_HOST:
      {
         break;
      }
      case JIT_CARRY_TRUE:
      {
         common_arm64_cmp(emit, ARM64_REG_WZR, ARM64_REG_WZR);
         break;
      }
      case JIT_CARRY_FALSE:
      {
         common_arm64_cmn(emit, ARM64_REG_WZR, ARM64_REG_WZR);
         break;
      }
   }
}

void jit_arm64_flush_carry(jit_arm64_t *jit)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   switch (js->carryFlag)
   {
      case JIT_CARRY_IN_PPC_STATE:
      {
         break;
      }
      case JIT_CARRY_IN_HOST:
      {
         ARM64Reg WA = arm64_rc_get_reg(gpr);

         common_arm64_cset(emit, WA, CC_CS);
         common_arm64_strb(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_ca));
         arm64_rc_unlock_reg(gpr, WA);
         break;
      }
      case JIT_CARRY_TRUE:
      {
         ARM64Reg WA = arm64_rc_get_reg(gpr);

         common_arm64_movi2r(emit, WA, 1);
         common_arm64_strb(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_ca));
         arm64_rc_unlock_reg(gpr, WA);
         break;
      }
      case JIT_CARRY_FALSE:
      {
         common_arm64_strb(
               emit, ARM64_INDEX_UNSIGNED, ARM64_REG_WZR, PPC_REG, PPCSTATE_OFF(xer_ca));
         break;
      }
   }

   js->carryFlag = JIT_CARRY_IN_PPC_STATE;
}

static void reg_imm(jit_arm64_t *jit, u32 d, u32 a, u32 value,
      void (*op)(arm64_emitter_t *, ARM64Reg, ARM64Reg, u64, ARM64Reg), bool Rc)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_gpr_bind(gpr, d, d == a, true);
   {
      ARM64Reg WA = arm64_rc_get_reg(gpr);

      op(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a), value, WA);
      arm64_rc_unlock_reg(gpr, WA);
   }

   if (Rc)
      compute_rc0(jit, arm64_gpr_r(gpr, d));
}

void jit_arm64_arith_imm(jit_arm64_t *jit, UGeckoInstruction inst)
{
   u32 a = inst.RA;
   u32 s = inst.RS;

   JIT_ARM64_DISABLE(bJITIntegerOff);

   switch (inst.OPCD)
   {
      case 24: /* ori */
      case 25: /* oris */
         {
            const u32 immediate = inst.OPCD == 24 ? inst.UIMM : inst.UIMM << 16;

            reg_imm(jit, a, s, immediate, common_arm64_orri2r, false);
            break;
         }
      case 28: /* andi */
         reg_imm(jit, a, s, inst.UIMM, common_arm64_andi2r, true);
         break;
      case 29: /* andis */
         reg_imm(jit, a, s, inst.UIMM << 16, common_arm64_andi2r, true);
         break;
      case 26: /* xori */
      case 27: /* xoris */
         {
            const u32 immediate = inst.OPCD == 26 ? inst.UIMM : inst.UIMM << 16;

            reg_imm(jit, a, s, immediate, common_arm64_eori2r, false);
            break;
         }
   }
}

void jit_arm64_addix(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   u32 d = inst.RD;
   u32 a = inst.RA;
   u32 imm = (u32)(s32)inst.SIMM_16;

   JIT_ARM64_DISABLE(bJITIntegerOff);

   if (inst.OPCD == 15)
   {
      imm <<= 16;
   }

   if (a)
   {
      ARM64Reg WA;

      arm64_gpr_bind(gpr, d, d == a, true);

      WA = arm64_rc_get_reg(gpr);
      common_arm64_addi2r(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a), imm, WA);
      arm64_rc_unlock_reg(gpr, WA);
   }
   else
   {
      /* a == 0, implies zero register */
      arm64_gpr_set_imm(gpr, d, imm);
   }
}

void jit_arm64_boolx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int s = inst.RS;
   int b = inst.RB;

   JIT_ARM64_DISABLE(bJITIntegerOff);

   if (s == b)
   {
      if ((inst.SUBOP10 == 28 /* andx */) || (inst.SUBOP10 == 444 /* orx */))
      {
         if (a != s)
         {
            arm64_gpr_bind(gpr, a, false, true);
            common_arm64_mov(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s));
         }
         if (inst.Rc)
            compute_rc0(jit, arm64_gpr_r(gpr, a));
      }
      else if ((inst.SUBOP10 == 476 /* nandx */) || (inst.SUBOP10 == 124 /* norx */))
      {
         arm64_gpr_bind(gpr, a, a == s, true);
         common_arm64_mvn(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s));
         if (inst.Rc)
            compute_rc0(jit, arm64_gpr_r(gpr, a));
      }
      else if ((inst.SUBOP10 == 412 /* orcx */) || (inst.SUBOP10 == 284 /* eqvx */))
      {
         arm64_gpr_set_imm(gpr, a, 0xFFFFFFFF);
         if (inst.Rc)
            jit_arm64_compute_rc0_imm(jit, arm64_gpr_imm(gpr, a));
      }
      else if ((inst.SUBOP10 == 60 /* andcx */) || (inst.SUBOP10 == 316 /* xorx */))
      {
         arm64_gpr_set_imm(gpr, a, 0);
         if (inst.Rc)
            jit_arm64_compute_rc0_imm(jit, arm64_gpr_imm(gpr, a));
      }
      else
      {
         JIT_ARM64_REPORT("WTF!", inst.hex);
      }
   }
   else if ((arm64_gpr_is_imm(gpr, s)
                  && (arm64_gpr_imm(gpr, s) == 0 || arm64_gpr_imm(gpr, s) == 0xFFFFFFFF
                        || common_arm64_logical_imm(arm64_gpr_imm(gpr, s), ARM64_GPR_B32).valid))
         || (arm64_gpr_is_imm(gpr, b)
               && (arm64_gpr_imm(gpr, b) == 0 || arm64_gpr_imm(gpr, b) == 0xFFFFFFFF
                     || common_arm64_logical_imm(arm64_gpr_imm(gpr, b), ARM64_GPR_B32).valid)))
   {
      int i, j;
      bool complement_b = (inst.SUBOP10 == 60 /* andcx */) || (inst.SUBOP10 == 412 /* orcx */);
      const bool final_not = (inst.SUBOP10 == 476 /* nandx */) || (inst.SUBOP10 == 124 /* norx */);
      const bool is_and = (inst.SUBOP10 == 28 /* andx */) || (inst.SUBOP10 == 60 /* andcx */)
            || (inst.SUBOP10 == 476 /* nandx */);
      const bool is_or = (inst.SUBOP10 == 444 /* orx */) || (inst.SUBOP10 == 412 /* orcx */)
            || (inst.SUBOP10 == 124 /* norx */);
      const bool is_xor = (inst.SUBOP10 == 316 /* xorx */) || (inst.SUBOP10 == 284 /* eqvx */);
      u32 imm;
      bool is_zero, is_ones;
      arm64_logical_imm_t log_imm;

      if (arm64_gpr_is_imm(gpr, s))
      {
         i = s;
         j = b;
      }
      else
      {
         i = b;
         j = s;
      }

      imm = arm64_gpr_imm(gpr, i);
      if ((complement_b && i == b) || (inst.SUBOP10 == 284 /* eqvx */))
      {
         imm = ~imm;
         complement_b = false;
      }

      is_zero = imm == 0;
      is_ones = imm == 0xFFFFFFFF;
      /* If imm can be represented as arm64_logical_imm_t, so can ~imm. */
      log_imm = common_arm64_logical_imm(imm, ARM64_GPR_B32);

      if (is_xor)
      {
         if (is_zero)
         {
            if (a != j)
            {
               arm64_gpr_bind(gpr, a, false, true);
               common_arm64_mov(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, j));
            }
         }
         else
         {
            arm64_gpr_bind(gpr, a, a == j, true);
            if (is_ones)
            {
               common_arm64_mvn(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, j));
            }
            else
            {
               common_arm64_eor_imm(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, j), log_imm);
            }
         }
         if (inst.Rc)
            compute_rc0(jit, arm64_gpr_r(gpr, a));
      }
      else if (is_and)
      {
         if (is_zero)
         {
            arm64_gpr_set_imm(gpr, a, final_not ? 0xFFFFFFFF : 0);
            if (inst.Rc)
               jit_arm64_compute_rc0_imm(jit, arm64_gpr_imm(gpr, a));
         }
         else if (is_ones)
         {
            if (final_not || complement_b)
            {
               arm64_gpr_bind(gpr, a, a == j, true);
               common_arm64_mvn(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, j));
            }
            else if (a != j)
            {
               arm64_gpr_bind(gpr, a, false, true);
               common_arm64_mov(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, j));
            }
            if (inst.Rc)
               compute_rc0(jit, arm64_gpr_r(gpr, a));
         }
         else
         {
            if (!complement_b)
            {
               arm64_gpr_bind(gpr, a, a == j, true);
               common_arm64_and_imm(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, j), log_imm);
               if (final_not)
                  common_arm64_mvn(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, a));
            }
            else
            {
               /* No shorter instruction sequence is possible. Just materialize the
                * immediate in a register as usual, so subsequent uses can leech off
                * of it. */
               arm64_gpr_bind(gpr, a, (a == i) || (a == j), true);
               common_arm64_bic(
                     emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, i), arm64_gpr_r(gpr, j));
            }
            if (inst.Rc)
               compute_rc0(jit, arm64_gpr_r(gpr, a));
         }
      }
      else if (is_or)
      {
         if (is_ones)
         {
            arm64_gpr_set_imm(gpr, a, final_not ? 0 : 0xFFFFFFFF);
            if (inst.Rc)
               jit_arm64_compute_rc0_imm(jit, arm64_gpr_imm(gpr, a));
         }
         else if (is_zero)
         {
            if (final_not || complement_b)
            {
               arm64_gpr_bind(gpr, a, a == j, true);
               common_arm64_mvn(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, j));
            }
            else if (a != j)
            {
               arm64_gpr_bind(gpr, a, false, true);
               common_arm64_mov(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, j));
            }
            if (inst.Rc)
               compute_rc0(jit, arm64_gpr_r(gpr, a));
         }
         else
         {
            if (!complement_b)
            {
               arm64_gpr_bind(gpr, a, a == j, true);
               common_arm64_orr_imm(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, j), log_imm);
               if (final_not)
                  common_arm64_mvn(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, a));
            }
            else
            {
               /* No shorter instruction sequence is possible. Just materialize the
                * immediate in a register as usual, so subsequent uses can leech off
                * of it. */
               arm64_gpr_bind(gpr, a, (a == i) || (a == j), true);
               common_arm64_orn(
                     emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, i), arm64_gpr_r(gpr, j));
            }
            if (inst.Rc)
               compute_rc0(jit, arm64_gpr_r(gpr, a));
         }
      }
      else
      {
         JIT_ARM64_REPORT("WTF!", inst.hex);
      }
   }
   else
   {
      arm64_gpr_bind(gpr, a, (a == s) || (a == b), true);
      if (inst.SUBOP10 == 28)
      {
         /* andx */
         common_arm64_and(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s), arm64_gpr_r(gpr, b));
      }
      else if (inst.SUBOP10 == 476)
      {
         /* nandx */
         common_arm64_and(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s), arm64_gpr_r(gpr, b));
         common_arm64_mvn(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, a));
      }
      else if (inst.SUBOP10 == 60)
      {
         /* andcx */
         common_arm64_bic(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s), arm64_gpr_r(gpr, b));
      }
      else if (inst.SUBOP10 == 444)
      {
         /* orx */
         common_arm64_orr(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s), arm64_gpr_r(gpr, b));
      }
      else if (inst.SUBOP10 == 124)
      {
         /* norx */
         common_arm64_orr(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s), arm64_gpr_r(gpr, b));
         common_arm64_mvn(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, a));
      }
      else if (inst.SUBOP10 == 412)
      {
         /* orcx */
         common_arm64_orn(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s), arm64_gpr_r(gpr, b));
      }
      else if (inst.SUBOP10 == 316)
      {
         /* xorx */
         common_arm64_eor(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s), arm64_gpr_r(gpr, b));
      }
      else if (inst.SUBOP10 == 284)
      {
         /* eqvx */
         common_arm64_eon(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, b), arm64_gpr_r(gpr, s));
      }
      else
      {
         JIT_ARM64_REPORT("WTF!", inst.hex);
      }
      if (inst.Rc)
         compute_rc0(jit, arm64_gpr_r(gpr, a));
   }
}

void jit_arm64_addx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int b = inst.RB;
   int d = inst.RD;

   JIT_ARM64_DISABLE(bJITIntegerOff);
   JIT_ARM64_FALLBACK_IF(inst.OE);

   if (arm64_gpr_is_imm(gpr, a) || arm64_gpr_is_imm(gpr, b))
   {
      int imm_reg = arm64_gpr_is_imm(gpr, a) ? a : b;
      int in_reg = arm64_gpr_is_imm(gpr, a) ? b : a;
      int imm_value = arm64_gpr_imm(gpr, imm_reg);

      arm64_gpr_bind(gpr, d, d == in_reg, true);
      {
         ARM64Reg WA = arm64_rc_get_reg(gpr);

         common_arm64_addi2r(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, in_reg), imm_value, WA);
         arm64_rc_unlock_reg(gpr, WA);
      }
      if (inst.Rc)
         compute_rc0(jit, arm64_gpr_r(gpr, d));
   }
   else
   {
      arm64_gpr_bind(gpr, d, d == a || d == b, true);
      common_arm64_add(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, b));
      if (inst.Rc)
         compute_rc0(jit, arm64_gpr_r(gpr, d));
   }
}

void jit_arm64_extsxx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int s = inst.RS;
   int size = inst.SUBOP10 == 922 ? 16 : 8;

   JIT_ARM64_DISABLE(bJITIntegerOff);

   arm64_gpr_bind(gpr, a, a == s, true);
   common_arm64_sbfm(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s), 0, size - 1);
   if (inst.Rc)
      compute_rc0(jit, arm64_gpr_r(gpr, a));
}

void jit_arm64_cntlzwx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int s = inst.RS;

   JIT_ARM64_DISABLE(bJITIntegerOff);

   arm64_gpr_bind(gpr, a, a == s, true);
   common_arm64_clz(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s));
   if (inst.Rc)
      compute_rc0(jit, arm64_gpr_r(gpr, a));
}

void jit_arm64_negx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int d = inst.RD;

   JIT_ARM64_DISABLE(bJITIntegerOff);

   JIT_ARM64_FALLBACK_IF(inst.OE);

   arm64_gpr_bind(gpr, d, d == a, true);
   common_arm64_sub(emit, arm64_gpr_r(gpr, d), ARM64_REG_WSP, arm64_gpr_r(gpr, a));
   if (inst.Rc)
      compute_rc0(jit, arm64_gpr_r(gpr, d));
}

void jit_arm64_cmp(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   int crf = inst.CRFD;
   u32 a = inst.RA;
   u32 b = inst.RB;
   ARM64Reg CR;

   JIT_ARM64_DISABLE(bJITIntegerOff);

   arm64_gpr_bind_cr(gpr, crf, false, true);
   CR = arm64_gpr_cr(gpr, crf);

   if (arm64_gpr_is_imm(gpr, a) && arm64_gpr_is_imm(gpr, b))
   {
      s64 A = (s32)(arm64_gpr_imm(gpr, a));
      s64 B = (s32)(arm64_gpr_imm(gpr, b));

      common_arm64_movi2r(emit, CR, A - B);
   }
   else if (arm64_gpr_is_imm(gpr, a) && !arm64_gpr_imm(gpr, a))
   {
      common_arm64_sxtw(emit, CR, arm64_gpr_r(gpr, b));
      common_arm64_neg(emit, CR, CR);
   }
   else if (arm64_gpr_is_imm_value(gpr, a, 0xFFFFFFFF))
   {
      common_arm64_sxtw(emit, CR, arm64_gpr_r(gpr, b));
      common_arm64_mvn(emit, CR, CR);
   }
   else if (arm64_gpr_is_imm(gpr, b) && (arm64_gpr_imm(gpr, b) & 0xFFF) == arm64_gpr_imm(gpr, b))
   {
      common_arm64_sxtw(emit, CR, arm64_gpr_r(gpr, a));
      if (arm64_gpr_imm(gpr, b) != 0)
         common_arm64_sub_imm(emit, CR, CR, arm64_gpr_imm(gpr, b), false);
   }
   else if (arm64_gpr_is_imm(gpr, b) && (arm64_gpr_imm(gpr, b) & 0xFFF000) == arm64_gpr_imm(gpr, b))
   {
      common_arm64_sxtw(emit, CR, arm64_gpr_r(gpr, a));
      common_arm64_sub_imm(emit, CR, CR, arm64_gpr_imm(gpr, b) >> 12, true);
   }
   else if (arm64_gpr_is_imm(gpr, b)
         && (((~arm64_gpr_imm(gpr, b) + 1) & 0xFFF) == (~arm64_gpr_imm(gpr, b) + 1)))
   {
      common_arm64_sxtw(emit, CR, arm64_gpr_r(gpr, a));
      common_arm64_add_imm(emit, CR, CR, ~arm64_gpr_imm(gpr, b) + 1, false);
   }
   else if (arm64_gpr_is_imm(gpr, b)
         && (((~arm64_gpr_imm(gpr, b) + 1) & 0xFFF000) == (~arm64_gpr_imm(gpr, b) + 1)))
   {
      common_arm64_sxtw(emit, CR, arm64_gpr_r(gpr, a));
      common_arm64_add_imm(emit, CR, CR, (~arm64_gpr_imm(gpr, b) + 1) >> 12, true);
   }
   else
   {
      /* If we're dealing with immediates, check their most significant bit to
       * see if we can skip sign extension. */
      bool sign_extend_a = !arm64_gpr_is_imm(gpr, a) || (arm64_gpr_imm(gpr, a) & 0x80000000);
      bool sign_extend_b = !arm64_gpr_is_imm(gpr, b) || (arm64_gpr_imm(gpr, b) & 0x80000000);

      ARM64Reg RA = arm64_gpr_r(gpr, a);
      ARM64Reg RB = arm64_gpr_r(gpr, b);

      arm64_arith_option_t opt;

      if (sign_extend_a)
      {
         common_arm64_sxtw(emit, CR, RA);
         RA = CR;
      }
      else
      {
         RA = common_arm64_encode_reg_to_64(RA);
      }

      opt = common_arm64_arith_option_extend(RB, ARM64_EXTEND_SXTW, 0);
      if (!sign_extend_b)
      {
         opt = common_arm64_arith_option_shift(CR, ARM64_SHIFT_LSL, 0);
         RB = common_arm64_encode_reg_to_64(RB);
      }

      common_arm64_sub_opt(emit, CR, RA, RB, opt);
   }
}

void jit_arm64_cmpl(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   int crf = inst.CRFD;
   u32 a = inst.RA;
   u32 b = inst.RB;
   ARM64Reg CR;

   JIT_ARM64_DISABLE(bJITIntegerOff);

   arm64_gpr_bind_cr(gpr, crf, false, true);
   CR = arm64_gpr_cr(gpr, crf);

   if (arm64_gpr_is_imm(gpr, a) && arm64_gpr_is_imm(gpr, b))
   {
      u64 A = arm64_gpr_imm(gpr, a);
      u64 B = arm64_gpr_imm(gpr, b);

      common_arm64_movi2r(emit, CR, A - B);
   }
   else if (arm64_gpr_is_imm(gpr, a) && !arm64_gpr_imm(gpr, a))
   {
      common_arm64_neg(emit, CR, common_arm64_encode_reg_to_64(arm64_gpr_r(gpr, b)));
   }
   else if (arm64_gpr_is_imm(gpr, b) && (arm64_gpr_imm(gpr, b) & 0xFFF) == arm64_gpr_imm(gpr, b))
   {
      const u32 imm = arm64_gpr_imm(gpr, b);

      if (imm == 0)
         common_arm64_mov(emit, common_arm64_encode_reg_to_32(CR), arm64_gpr_r(gpr, a));
      else
         common_arm64_sub_imm(
               emit, CR, common_arm64_encode_reg_to_64(arm64_gpr_r(gpr, a)), imm, false);
   }
   else if (arm64_gpr_is_imm(gpr, b) && (arm64_gpr_imm(gpr, b) & 0xFFF000) == arm64_gpr_imm(gpr, b))
   {
      common_arm64_sub_imm(emit, CR, common_arm64_encode_reg_to_64(arm64_gpr_r(gpr, a)),
            arm64_gpr_imm(gpr, b) >> 12, true);
   }
   else
   {
      common_arm64_sub(emit, CR, common_arm64_encode_reg_to_64(arm64_gpr_r(gpr, a)),
            common_arm64_encode_reg_to_64(arm64_gpr_r(gpr, b)));
   }
}

void jit_arm64_cmpi(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   u32 a = inst.RA;
   s64 B = inst.SIMM_16;
   int crf = inst.CRFD;
   ARM64Reg CR;

   JIT_ARM64_DISABLE(bJITIntegerOff);

   arm64_gpr_bind_cr(gpr, crf, false, true);
   CR = arm64_gpr_cr(gpr, crf);

   if (arm64_gpr_is_imm(gpr, a))
   {
      s64 A = (s32)(arm64_gpr_imm(gpr, a));

      common_arm64_movi2r(emit, CR, A - B);
      return;
   }

   common_arm64_sxtw(emit, CR, arm64_gpr_r(gpr, a));

   if (B != 0)
   {
      ARM64Reg WA = arm64_rc_get_reg(gpr);

      common_arm64_subi2r(emit, CR, CR, B, common_arm64_encode_reg_to_64(WA));
      arm64_rc_unlock_reg(gpr, WA);
   }
}

void jit_arm64_cmpli(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   u32 a = inst.RA;
   u64 B = inst.UIMM;
   int crf = inst.CRFD;
   ARM64Reg CR;

   JIT_ARM64_DISABLE(bJITIntegerOff);

   arm64_gpr_bind_cr(gpr, crf, false, true);
   CR = arm64_gpr_cr(gpr, crf);

   if (arm64_gpr_is_imm(gpr, a))
   {
      u64 A = arm64_gpr_imm(gpr, a);

      common_arm64_movi2r(emit, CR, A - B);
      return;
   }

   if (!B)
   {
      common_arm64_mov(emit, common_arm64_encode_reg_to_32(CR), arm64_gpr_r(gpr, a));
      return;
   }

   common_arm64_subi2r(emit, CR, common_arm64_encode_reg_to_64(arm64_gpr_r(gpr, a)), B, CR);
}

static void rlwinmx_internal(jit_arm64_t *jit, UGeckoInstruction inst, u32 sh)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   u32 a = inst.RA;
   u32 s = inst.RS;
   const u32 mask = MakeRotationMask(inst.MB, inst.ME);

   if (mask == 0)
   {
      arm64_gpr_set_imm(gpr, a, 0);
      if (inst.Rc)
         jit_arm64_compute_rc0_imm(jit, 0);
      return;
   }

   arm64_gpr_bind(gpr, a, a == s, true);

   if (sh == 0 && mask == 0xFFFFFFFF)
   {
      if (a != s)
         common_arm64_mov(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s));
   }
   else if (sh == 0)
   {
      /* Immediate mask */
      common_arm64_and_imm(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s),
            common_arm64_logical_imm(mask, ARM64_GPR_B32));
   }
   else if (mask == 0xFFFFFFFF)
   {
      common_arm64_ror(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s), 32 - sh);
   }
   else if (inst.ME == 31 && 31 < sh + inst.MB)
   {
      /* Bit select of the upper part */
      common_arm64_ubfx(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s), 32 - sh, 32 - inst.MB);
   }
   else if (inst.ME == 31 - sh && 32 > sh + inst.MB)
   {
      /* Bit select of the lower part */
      common_arm64_ubfiz(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s), sh, 32 - sh - inst.MB);
   }
   else
   {
      ARM64Reg WA = arm64_rc_get_reg(gpr);

      common_arm64_movi2r(emit, WA, mask);
      common_arm64_and_opt(emit, arm64_gpr_r(gpr, a), WA, arm64_gpr_r(gpr, s),
            common_arm64_arith_option_shift(arm64_gpr_r(gpr, s), ARM64_SHIFT_ROR, 32 - sh));
      arm64_rc_unlock_reg(gpr, WA);
   }

   if (inst.Rc)
      compute_rc0(jit, arm64_gpr_r(gpr, a));
}

void jit_arm64_rlwinmx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   JIT_ARM64_DISABLE(bJITIntegerOff);

   rlwinmx_internal(jit, inst, inst.SH);
}

void jit_arm64_rlwnmx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   const u32 a = inst.RA;
   const u32 b = inst.RB;
   const u32 s = inst.RS;
   u32 mask;

   JIT_ARM64_DISABLE(bJITIntegerOff);

   if (arm64_gpr_is_imm(gpr, b))
   {
      rlwinmx_internal(jit, inst, arm64_gpr_imm(gpr, b) & 0x1F);
      return;
   }

   mask = MakeRotationMask(inst.MB, inst.ME);

   arm64_gpr_bind(gpr, a, a == s || a == b, true);
   {
      ARM64Reg WA = arm64_rc_get_reg(gpr);

      common_arm64_neg(emit, WA, arm64_gpr_r(gpr, b));
      common_arm64_rorv(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s), WA);
      common_arm64_andi2r(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, a), mask, WA);
      arm64_rc_unlock_reg(gpr, WA);
   }

   if (inst.Rc)
      compute_rc0(jit, arm64_gpr_r(gpr, a));
}

void jit_arm64_srawix(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int s = inst.RS;
   int amount = inst.SH;
   bool inplace_carry;

   JIT_ARM64_DISABLE(bJITIntegerOff);

   inplace_carry = jit_base_can_merge_next_instructions(&jit->base, 1) && js->op[1].wantsCAInFlags;

   if (amount == 0)
   {
      ARM64Reg RA, RS;

      arm64_gpr_bind(gpr, a, a == s, true);
      RA = arm64_gpr_r(gpr, a);
      RS = arm64_gpr_r(gpr, s);
      common_arm64_mov(emit, RA, RS);
      jit_arm64_compute_carry_const(jit, false);

      if (inst.Rc)
         compute_rc0(jit, RA);
   }
   else
   {
      ARM64Reg RA, RS;

      arm64_gpr_bind(gpr, a, a == s, true);
      RA = arm64_gpr_r(gpr, a);
      RS = arm64_gpr_r(gpr, s);

      if (js->op->wantsCA)
      {
         ARM64Reg WA = arm64_rc_get_reg(gpr);
         ARM64Reg dest = inplace_carry ? WA : ARM64_REG_WSP;

         if (a != s)
         {
            common_arm64_asr(emit, RA, RS, amount);
            common_arm64_ands_opt(emit, dest, RA, RS,
                  common_arm64_arith_option_shift(RS, ARM64_SHIFT_LSL, 32 - amount));
         }
         else
         {
            common_arm64_lsl(emit, WA, RS, 32 - amount);
            common_arm64_asr(emit, RA, RS, amount);
            common_arm64_ands(emit, dest, WA, RA);
         }
         if (inplace_carry)
         {
            common_arm64_cmp_imm(emit, dest, 1, false);
            compute_carry(jit);
         }
         else
         {
            common_arm64_csinc(emit, WA, ARM64_REG_WSP, ARM64_REG_WSP, CC_EQ);
            compute_carry_reg(jit, WA);
         }
         arm64_rc_unlock_reg(gpr, WA);
      }
      else
      {
         common_arm64_asr(emit, RA, RS, amount);
      }

      if (inst.Rc)
         compute_rc0(jit, RA);
   }
}

void jit_arm64_addic(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int d = inst.RD;
   bool rc = inst.OPCD == 13;
   s32 simm = inst.SIMM_16;

   JIT_ARM64_DISABLE(bJITIntegerOff);

   arm64_gpr_bind(gpr, d, d == a, true);
   {
      ARM64Reg WA = arm64_rc_get_reg(gpr);

      if (js->op->wantsCA)
         common_arm64_addsi2r(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a), simm, WA);
      else
         common_arm64_addi2r(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a), simm, WA);
      arm64_rc_unlock_reg(gpr, WA);
   }

   compute_carry(jit);
   if (rc)
      compute_rc0(jit, arm64_gpr_r(gpr, d));
}

static bool multiply_immediate(jit_arm64_t *jit, u32 imm, int a, int d, bool rc)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   if (imm == 1)
   {
      /* Multiplication by one (1). */
      if (d != a)
      {
         arm64_gpr_bind(gpr, d, false, true);
         common_arm64_mov(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a));
      }
      if (rc)
         compute_rc0(jit, arm64_gpr_r(gpr, d));
   }
   else if (common_is_pow2(imm))
   {
      /* Multiplication by a power of two (2^n). */
      const int shift = common_int_log2(imm);

      arm64_gpr_bind(gpr, d, d == a, true);
      common_arm64_lsl(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a), shift);
      if (rc)
         compute_rc0(jit, arm64_gpr_r(gpr, d));
   }
   else if (common_is_pow2(imm - 1))
   {
      /* Multiplication by a power of two plus one (2^n + 1). */
      const int shift = common_int_log2(imm - 1);

      arm64_gpr_bind(gpr, d, d == a, true);
      common_arm64_add_opt(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, a),
            common_arm64_arith_option_shift(arm64_gpr_r(gpr, a), ARM64_SHIFT_LSL, shift));
      if (rc)
         compute_rc0(jit, arm64_gpr_r(gpr, d));
   }
   else if (common_is_pow2(~imm + 1))
   {
      /* Multiplication by a negative power of two (-(2^n)). */
      const int shift = common_int_log2(~imm + 1);

      arm64_gpr_bind(gpr, d, d == a, true);
      common_arm64_neg_opt(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a),
            common_arm64_arith_option_shift(arm64_gpr_r(gpr, a), ARM64_SHIFT_LSL, shift));
      if (rc)
         compute_rc0(jit, arm64_gpr_r(gpr, d));
   }
   else if (common_is_pow2(~imm + 2))
   {
      /* Multiplication by a negative power of two plus one (-(2^n) + 1). */
      const int shift = common_int_log2(~imm + 2);

      arm64_gpr_bind(gpr, d, d == a, true);
      common_arm64_sub_opt(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, a),
            common_arm64_arith_option_shift(arm64_gpr_r(gpr, a), ARM64_SHIFT_LSL, shift));
      if (rc)
         compute_rc0(jit, arm64_gpr_r(gpr, d));
   }
   else
   {
      /* Immediate did not match any known special cases. */
      return false;
   }

   return true;
}

void jit_arm64_mulli(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int d = inst.RD;

   JIT_ARM64_DISABLE(bJITIntegerOff);

   if (multiply_immediate(jit, (u32)(s32)inst.SIMM_16, a, d, false))
   {
      /* Code is generated inside MultiplyImmediate, nothing to be done here. */
   }
   else
   {
      const bool allocate_reg = d == a;
      ARM64Reg WA;

      arm64_gpr_bind(gpr, d, allocate_reg, true);

      /* Reuse d to hold the immediate if possible, allocate a register otherwise. */
      WA = allocate_reg ? arm64_rc_get_reg(gpr) : arm64_gpr_r(gpr, d);

      common_arm64_movi2r(emit, WA, (u32)(s32)inst.SIMM_16);
      common_arm64_mul(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a), WA);
      if (allocate_reg)
         arm64_rc_unlock_reg(gpr, WA);
   }
}

void jit_arm64_mullwx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int b = inst.RB;
   int d = inst.RD;

   JIT_ARM64_DISABLE(bJITIntegerOff);
   JIT_ARM64_FALLBACK_IF(inst.OE);

   if ((arm64_gpr_is_imm(gpr, a) && multiply_immediate(jit, arm64_gpr_imm(gpr, a), b, d, inst.Rc))
         || (arm64_gpr_is_imm(gpr, b)
               && multiply_immediate(jit, arm64_gpr_imm(gpr, b), a, d, inst.Rc)))
   {
      /* Code is generated inside MultiplyImmediate, nothing to be done here. */
   }
   else
   {
      arm64_gpr_bind(gpr, d, d == a || d == b, true);
      common_arm64_mul(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, b));
      if (inst.Rc)
         compute_rc0(jit, arm64_gpr_r(gpr, d));
   }
}

void jit_arm64_mulhwx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int b = inst.RB;
   int d = inst.RD;

   JIT_ARM64_DISABLE(bJITIntegerOff);

   arm64_gpr_bind(gpr, d, d == a || d == b, true);
   common_arm64_smull(emit, common_arm64_encode_reg_to_64(arm64_gpr_r(gpr, d)), arm64_gpr_r(gpr, a),
         arm64_gpr_r(gpr, b));
   common_arm64_lsr(emit, common_arm64_encode_reg_to_64(arm64_gpr_r(gpr, d)),
         common_arm64_encode_reg_to_64(arm64_gpr_r(gpr, d)), 32);

   if (inst.Rc)
      compute_rc0(jit, arm64_gpr_r(gpr, d));
}

void jit_arm64_mulhwux(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int b = inst.RB;
   int d = inst.RD;

   JIT_ARM64_DISABLE(bJITIntegerOff);

   arm64_gpr_bind(gpr, d, d == a || d == b, true);
   common_arm64_umull(emit, common_arm64_encode_reg_to_64(arm64_gpr_r(gpr, d)), arm64_gpr_r(gpr, a),
         arm64_gpr_r(gpr, b));
   common_arm64_lsr(emit, common_arm64_encode_reg_to_64(arm64_gpr_r(gpr, d)),
         common_arm64_encode_reg_to_64(arm64_gpr_r(gpr, d)), 32);

   if (inst.Rc)
      compute_rc0(jit, arm64_gpr_r(gpr, d));
}

void jit_arm64_addzex(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int d = inst.RD;

   JIT_ARM64_DISABLE(bJITIntegerOff);
   JIT_ARM64_FALLBACK_IF(inst.OE);

   if (arm64_gpr_is_imm(gpr, a)
         && (arm64_gpr_imm(gpr, a) == 0
               || (js->carryFlag == JIT_CARRY_TRUE || js->carryFlag == JIT_CARRY_FALSE)))
   {
      const u32 imm = arm64_gpr_imm(gpr, a);
      const bool is_all_ones = imm == 0xFFFFFFFF;

      switch (js->carryFlag)
      {
         case JIT_CARRY_IN_PPC_STATE:
         {
            arm64_gpr_bind(gpr, d, false, true);
            common_arm64_ldrb(
                  emit, ARM64_INDEX_UNSIGNED, arm64_gpr_r(gpr, d), PPC_REG, PPCSTATE_OFF(xer_ca));
            jit_arm64_compute_carry_const(jit, false);
            break;
         }
         case JIT_CARRY_IN_HOST:
         {
            arm64_gpr_bind(gpr, d, false, true);
            common_arm64_cset(emit, arm64_gpr_r(gpr, d), CC_CS);
            jit_arm64_compute_carry_const(jit, false);
            break;
         }
         case JIT_CARRY_TRUE:
         {
            arm64_gpr_set_imm(gpr, d, imm + 1);
            jit_arm64_compute_carry_const(jit, is_all_ones);
            break;
         }
         case JIT_CARRY_FALSE:
         {
            arm64_gpr_set_imm(gpr, d, imm);
            jit_arm64_compute_carry_const(jit, false);
            break;
         }
      }
   }
   else
   {
      switch (js->carryFlag)
      {
         case JIT_CARRY_IN_PPC_STATE:
         {
            const bool allocate_reg = d == a;

            arm64_gpr_bind(gpr, d, allocate_reg, true);

            {
               ARM64Reg WA = allocate_reg ? arm64_rc_get_reg(gpr) : arm64_gpr_r(gpr, d);

               common_arm64_ldrb(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_ca));
               if (js->op->wantsCA)
                  common_arm64_adds(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a), WA);
               else
                  common_arm64_add(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a), WA);
               if (allocate_reg)
                  arm64_rc_unlock_reg(gpr, WA);
            }

            compute_carry(jit);
            break;
         }
         case JIT_CARRY_IN_HOST:
         {
            arm64_gpr_bind(gpr, d, d == a, true);
            if (js->op->wantsCA)
               common_arm64_adcs(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a), ARM64_REG_WZR);
            else
               common_arm64_adc(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a), ARM64_REG_WZR);
            compute_carry(jit);
            break;
         }
         case JIT_CARRY_TRUE:
         {
            arm64_gpr_bind(gpr, d, d == a, true);
            if (js->op->wantsCA)
               common_arm64_adds_imm(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a), 1, false);
            else
               common_arm64_add_imm(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a), 1, false);
            compute_carry(jit);
            break;
         }
         case JIT_CARRY_FALSE:
         {
            if (d != a)
            {
               arm64_gpr_bind(gpr, d, false, true);
               common_arm64_mov(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a));
            }

            jit_arm64_compute_carry_const(jit, false);
            break;
         }
      }
   }

   if (inst.Rc)
      compute_rc0(jit, arm64_gpr_r(gpr, d));
}

/* d = ~i + j + carry */
static void subfex_imm(jit_arm64_t *jit, int d, u32 i, u32 j)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   const u32 imm = ~i + j;
   const bool is_zero = imm == 0;
   const bool is_all_ones = imm == 0xFFFFFFFF;

   bool must_have_carry;
   const bool might_have_carry = is_all_ones;

   switch (js->carryFlag)
   {
      case JIT_CARRY_IN_PPC_STATE:
      {
         ARM64Reg RD;

         arm64_gpr_bind(gpr, d, false, true);
         RD = arm64_gpr_r(gpr, d);
         if (is_zero)
         {
            common_arm64_ldrb(emit, ARM64_INDEX_UNSIGNED, RD, PPC_REG, PPCSTATE_OFF(xer_ca));
         }
         else
         {
            ARM64Reg WA = arm64_rc_get_reg(gpr);

            common_arm64_ldrb(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_ca));
            common_arm64_addi2r(emit, RD, WA, imm, RD);
            arm64_rc_unlock_reg(gpr, WA);
         }
         break;
      }
      case JIT_CARRY_IN_HOST:
      {
         ARM64Reg RD;

         arm64_gpr_bind(gpr, d, false, true);
         RD = arm64_gpr_r(gpr, d);
         if (is_zero)
         {
            /* RD = 0 + carry */
            common_arm64_cset(emit, RD, CC_CS);
         }
         else if (is_all_ones)
         {
            /* RD = -1 + carry = carry ? 0 : -1
             * CSETM sets the destination to -1 if the condition is true, 0
             * otherwise. Hence, the condition must be carry clear. */
            common_arm64_csetm(emit, RD, CC_CC);
         }
         else
         {
            common_arm64_movi2r(emit, RD, imm);
            common_arm64_adc(emit, RD, RD, ARM64_REG_WZR);
         }
         break;
      }
      case JIT_CARRY_TRUE:
      {
         arm64_gpr_set_imm(gpr, d, imm + 1);
         break;
      }
      case JIT_CARRY_FALSE:
      {
         arm64_gpr_set_imm(gpr, d, imm);
         break;
      }
   }

   must_have_carry = interp_helper_carry(~i, j);

   if (must_have_carry)
   {
      jit_arm64_compute_carry_const(jit, true);
   }
   else if (might_have_carry)
   {
      /* carry stays as it is */
   }
   else
   {
      jit_arm64_compute_carry_const(jit, false);
   }
}

void jit_arm64_subfex(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   const bool mex = inst.SUBOP10 & 32;
   const int a = inst.RA;
   const int b = inst.RB;
   const int d = inst.RD;

   JIT_ARM64_DISABLE(bJITIntegerOff);
   JIT_ARM64_FALLBACK_IF(inst.OE);

   if (!mex && a == b)
   {
      /* Special case: subfe A, B, B is a common compiler idiom to copy the carry
       * flag to a register.
       * We handle this as-if we're dealing with two identical immediate values.
       * The exact values used here don't matter. We use zeroes. */
      subfex_imm(jit, d, 0, 0);
   }
   else if (arm64_gpr_is_imm(gpr, a) && (mex || arm64_gpr_is_imm(gpr, b)))
   {
      const u32 i = arm64_gpr_imm(gpr, a);
      const u32 j = mex ? 0xFFFFFFFF : arm64_gpr_imm(gpr, b);

      subfex_imm(jit, d, i, j);
   }
   else
   {
      arm64_gpr_bind(gpr, d, d == a || (!mex && d == b), true);
      {
         ARM64Reg RB;

         if (mex)
         {
            RB = arm64_rc_get_reg(gpr);
            common_arm64_movi2r(emit, RB, -1);
         }
         else
         {
            RB = arm64_gpr_r(gpr, b);
         }

         if (js->carryFlag == JIT_CARRY_TRUE)
         {
            if (js->op->wantsCA)
               common_arm64_subs(emit, arm64_gpr_r(gpr, d), RB, arm64_gpr_r(gpr, a));
            else
               common_arm64_sub(emit, arm64_gpr_r(gpr, d), RB, arm64_gpr_r(gpr, a));
         }
         else
         {
            load_carry(jit);
            if (js->op->wantsCA)
               common_arm64_sbcs(emit, arm64_gpr_r(gpr, d), RB, arm64_gpr_r(gpr, a));
            else
               common_arm64_sbc(emit, arm64_gpr_r(gpr, d), RB, arm64_gpr_r(gpr, a));
         }

         if (mex)
            arm64_rc_unlock_reg(gpr, RB);
      }

      compute_carry(jit);
   }

   if (inst.Rc)
      compute_rc0(jit, arm64_gpr_r(gpr, d));
}

void jit_arm64_subfx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   const int a = inst.RA;
   const int b = inst.RB;
   const int d = inst.RD;
   const bool carry = !(inst.SUBOP10 & (1 << 5));

   JIT_ARM64_DISABLE(bJITIntegerOff);
   JIT_ARM64_FALLBACK_IF(inst.OE);

   if (arm64_gpr_is_imm(gpr, a))
   {
      const u32 imm = arm64_gpr_imm(gpr, a);

      bool low_12, high_12;

      if (imm == 0)
      {
         if (d != b)
         {
            arm64_gpr_bind(gpr, d, false, true);
            common_arm64_mov(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, b));
         }
         if (carry)
            jit_arm64_compute_carry_const(jit, true);
         if (inst.Rc)
            compute_rc0(jit, arm64_gpr_r(gpr, d));
         return;
      }

      low_12 = (imm & 0xFFF) == imm;
      high_12 = (imm & 0xFFF000) == imm;
      if (low_12 || high_12)
      {
         arm64_gpr_bind(gpr, d, d == b, true);
         if (carry && js->op->wantsCA)
            common_arm64_subs_imm(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, b),
                  high_12 ? imm >> 12 : imm, high_12);
         else
            common_arm64_sub_imm(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, b),
                  high_12 ? imm >> 12 : imm, high_12);
         if (carry)
            compute_carry(jit);
         if (inst.Rc)
            compute_rc0(jit, arm64_gpr_r(gpr, d));
         return;
      }
   }

   if (arm64_gpr_is_imm_value(gpr, b, 0))
   {
      arm64_gpr_bind(gpr, d, d == a, true);
      if (carry && js->op->wantsCA)
         common_arm64_negs(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a));
      else
         common_arm64_neg(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a));
      if (carry)
         compute_carry(jit);
      if (inst.Rc)
         compute_rc0(jit, arm64_gpr_r(gpr, d));
      return;
   }

   arm64_gpr_bind(gpr, d, d == a || d == b, true);

   /* d = b - a */
   if (carry && js->op->wantsCA)
      common_arm64_subs(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, b), arm64_gpr_r(gpr, a));
   else
      common_arm64_sub(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, b), arm64_gpr_r(gpr, a));
   if (carry)
      compute_carry(jit);
   if (inst.Rc)
      compute_rc0(jit, arm64_gpr_r(gpr, d));
}

void jit_arm64_subfzex(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int d = inst.RD;

   JIT_ARM64_DISABLE(bJITIntegerOff);
   JIT_ARM64_FALLBACK_IF(inst.OE);

   if (arm64_gpr_is_imm(gpr, a)
         && (js->carryFlag == JIT_CARRY_TRUE || js->carryFlag == JIT_CARRY_FALSE))
   {
      const u32 imm = ~arm64_gpr_imm(gpr, a);
      const u32 carry = js->carryFlag == JIT_CARRY_TRUE;

      arm64_gpr_set_imm(gpr, d, imm + carry);
      jit_arm64_compute_carry_const(jit, interp_helper_carry(imm, carry));
   }
   else if (arm64_gpr_is_imm_value(gpr, a, 0) && js->carryFlag == JIT_CARRY_IN_HOST)
   {
      arm64_gpr_bind(gpr, d, false, true);
      /* RD = ~0 + carry = -1 + carry = carry ? 0 : -1
       * Note that CSETM sets the destination to -1 if the condition is true,
       * and 0 otherwise. Hence, the condition must be carry clear. */
      common_arm64_csetm(emit, arm64_gpr_r(gpr, d), CC_CC);
      /* Carry remains unchanged. */
   }
   else if (arm64_gpr_is_imm_value(gpr, a, 0xFFFFFFFF) && js->carryFlag == JIT_CARRY_IN_HOST)
   {
      arm64_gpr_bind(gpr, d, false, true);
      /* RD = ~(-1) + carry = 0 + carry = carry ? 1 : 0 */
      common_arm64_cset(emit, arm64_gpr_r(gpr, d), CC_CS);
      jit_arm64_compute_carry_const(jit, false);
   }
   else
   {
      arm64_gpr_bind(gpr, d, d == a, true);

      switch (js->carryFlag)
      {
         case JIT_CARRY_IN_PPC_STATE:
         {
            {
               ARM64Reg WA = arm64_rc_get_reg(gpr);

               common_arm64_ldrb(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_ca));
               common_arm64_mvn(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a));
               if (js->op->wantsCA)
                  common_arm64_adds(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, d), WA);
               else
                  common_arm64_add(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, d), WA);
               arm64_rc_unlock_reg(gpr, WA);
            }
            compute_carry(jit);
            break;
         }
         case JIT_CARRY_IN_HOST:
         {
            if (js->op->wantsCA)
               common_arm64_sbcs(emit, arm64_gpr_r(gpr, d), ARM64_REG_WZR, arm64_gpr_r(gpr, a));
            else
               common_arm64_sbc(emit, arm64_gpr_r(gpr, d), ARM64_REG_WZR, arm64_gpr_r(gpr, a));
            compute_carry(jit);
            break;
         }
         case JIT_CARRY_TRUE:
         {
            if (js->op->wantsCA)
               common_arm64_negs(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a));
            else
               common_arm64_neg(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a));
            compute_carry(jit);
            break;
         }
         case JIT_CARRY_FALSE:
         {
            common_arm64_mvn(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a));
            jit_arm64_compute_carry_const(jit, false);
            break;
         }
      }
   }

   if (inst.Rc)
      compute_rc0(jit, arm64_gpr_r(gpr, d));
}

void jit_arm64_subfic(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int d = inst.RD;
   s32 imm = inst.SIMM_16;
   const bool will_read = d == a;
   ARM64Reg RD;

   JIT_ARM64_DISABLE(bJITIntegerOff);

   arm64_gpr_bind(gpr, d, will_read, true);
   RD = arm64_gpr_r(gpr, d);

   if (imm == -1)
   {
      /* d = -1 - a = ~a */
      common_arm64_mvn(emit, RD, arm64_gpr_r(gpr, a));
      /* CA is always set in this case */
      jit_arm64_compute_carry_const(jit, true);
   }
   else
   {
      const bool is_zero = imm == 0;

      /* d = imm - a */
      {
         ARM64Reg WA = ARM64_REG_WZR;

         if (!is_zero)
         {
            WA = will_read ? arm64_rc_get_reg(gpr) : RD;
            common_arm64_movi2r(emit, WA, imm);
         }

         if (js->op->wantsCA)
            common_arm64_subs(emit, RD, WA, arm64_gpr_r(gpr, a));
         else
            common_arm64_sub(emit, RD, WA, arm64_gpr_r(gpr, a));

         if (!is_zero && will_read)
            arm64_rc_unlock_reg(gpr, WA);
      }

      compute_carry(jit);
   }
}

void jit_arm64_addex(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   bool mex = inst.SUBOP10 & 32;
   int a = inst.RA;
   int b = inst.RB;
   int d = inst.RD;

   JIT_ARM64_DISABLE(bJITIntegerOff);
   JIT_ARM64_FALLBACK_IF(inst.OE);

   if (arm64_gpr_is_imm(gpr, a) && (mex || arm64_gpr_is_imm(gpr, b)))
   {
      const u32 i = arm64_gpr_imm(gpr, a);
      const u32 j = mex ? 0xFFFFFFFF : arm64_gpr_imm(gpr, b);
      const u32 imm = i + j;
      const bool is_zero = imm == 0;
      const bool is_all_ones = imm == 0xFFFFFFFF;

      bool must_have_carry, might_have_carry;

      switch (js->carryFlag)
      {
         case JIT_CARRY_IN_PPC_STATE:
         {
            ARM64Reg RD;

            arm64_gpr_bind(gpr, d, false, true);
            RD = arm64_gpr_r(gpr, d);
            if (is_zero)
            {
               common_arm64_ldrb(emit, ARM64_INDEX_UNSIGNED, RD, PPC_REG, PPCSTATE_OFF(xer_ca));
            }
            else
            {
               ARM64Reg WA = arm64_rc_get_reg(gpr);

               common_arm64_ldrb(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_ca));
               common_arm64_addi2r(emit, RD, WA, imm, RD);
               arm64_rc_unlock_reg(gpr, WA);
            }
            break;
         }
         case JIT_CARRY_IN_HOST:
         {
            ARM64Reg RD;

            arm64_gpr_bind(gpr, d, false, true);
            RD = arm64_gpr_r(gpr, d);
            if (is_zero)
            {
               /* RD = 0 + carry = carry ? 1 : 0 */
               common_arm64_cset(emit, RD, CC_CS);
            }
            else if (is_all_ones)
            {
               /* RD = -1 + carry = carry ? 0 : -1
                * Note that CSETM sets the destination to -1 if the condition is true,
                * and 0 otherwise. Hence, the condition must be carry clear. */
               common_arm64_csetm(emit, RD, CC_CC);
            }
            else
            {
               common_arm64_movi2r(emit, RD, imm);
               common_arm64_adc(emit, RD, RD, ARM64_REG_WZR);
            }
            break;
         }
         case JIT_CARRY_TRUE:
         {
            arm64_gpr_set_imm(gpr, d, imm + 1);
            break;
         }
         case JIT_CARRY_FALSE:
         {
            arm64_gpr_set_imm(gpr, d, imm);
            break;
         }
      }

      must_have_carry = interp_helper_carry(i, j);
      might_have_carry = is_all_ones;

      if (must_have_carry)
      {
         jit_arm64_compute_carry_const(jit, true);
      }
      else if (might_have_carry)
      {
         /* carry stays as it is */
      }
      else
      {
         jit_arm64_compute_carry_const(jit, false);
      }
   }
   else
   {
      arm64_gpr_bind(gpr, d, d == a || (!mex && d == b), true);
      {
         ARM64Reg RB;

         if (mex)
         {
            RB = arm64_rc_get_reg(gpr);
            common_arm64_movi2r(emit, RB, -1);
         }
         else
         {
            RB = arm64_gpr_r(gpr, b);
         }

         if (js->carryFlag == JIT_CARRY_FALSE)
         {
            if (js->op->wantsCA)
               common_arm64_adds(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a), RB);
            else
               common_arm64_add(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a), RB);
         }
         else
         {
            load_carry(jit);
            if (js->op->wantsCA)
               common_arm64_adcs(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a), RB);
            else
               common_arm64_adc(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a), RB);
         }

         if (mex)
            arm64_rc_unlock_reg(gpr, RB);
      }

      compute_carry(jit);
   }

   if (inst.Rc)
      compute_rc0(jit, arm64_gpr_r(gpr, d));
}

void jit_arm64_addcx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int b = inst.RB;
   int d = inst.RD;

   JIT_ARM64_DISABLE(bJITIntegerOff);
   JIT_ARM64_FALLBACK_IF(inst.OE);

   arm64_gpr_bind(gpr, d, d == a || d == b, true);
   if (js->op->wantsCA)
      common_arm64_adds(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, b));
   else
      common_arm64_add(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, b));

   compute_carry(jit);
   if (inst.Rc)
      compute_rc0(jit, arm64_gpr_r(gpr, d));
}

void jit_arm64_divwux(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int b = inst.RB;
   int d = inst.RD;

   JIT_ARM64_DISABLE(bJITIntegerOff);
   JIT_ARM64_FALLBACK_IF(inst.OE);

   if (arm64_gpr_is_imm(gpr, b))
   {
      const u32 divisor = arm64_gpr_imm(gpr, b);

      if (divisor == 0)
      {
         arm64_gpr_set_imm(gpr, d, 0);
         if (inst.Rc)
            jit_arm64_compute_rc0_imm(jit, 0);
      }
      else
      {
         const bool allocate_reg = d == a;
         ARM64Reg RD, RA;

         arm64_gpr_bind(gpr, d, allocate_reg, true);

         RD = arm64_gpr_r(gpr, d);
         RA = arm64_gpr_r(gpr, a);

         if (common_is_pow2(divisor))
         {
            int shift = common_int_log2(divisor);

            if (shift)
               common_arm64_lsr(emit, RD, RA, shift);
            else if (d != a)
               common_arm64_mov(emit, RD, RA);
         }
         else
         {
            const unsigned_magic_t m = unsigned_division_constants(divisor);

            ARM64Reg WI = allocate_reg ? arm64_rc_get_reg(gpr) : RD;
            ARM64Reg XD = common_arm64_encode_reg_to_64(RD);

            common_arm64_movi2r(emit, WI, m.multiplier);

            if (m.fast)
            {
               common_arm64_umull(emit, XD, RA, WI);
            }
            else
            {
               common_arm64_umaddl(emit, XD, RA, WI, common_arm64_encode_reg_to_64(WI));
            }

            common_arm64_lsr(emit, XD, XD, 32 + m.shift);
            if (allocate_reg)
               arm64_rc_unlock_reg(gpr, WI);
         }

         if (inst.Rc)
            compute_rc0(jit, arm64_gpr_r(gpr, d));
      }
   }
   else
   {
      arm64_gpr_bind(gpr, d, d == a || d == b, true);

      /* d = a / b */
      common_arm64_udiv(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, b));

      if (inst.Rc)
         compute_rc0(jit, arm64_gpr_r(gpr, d));
   }
}

void jit_arm64_divwx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int b = inst.RB;
   int d = inst.RD;

   JIT_ARM64_DISABLE(bJITIntegerOff);
   JIT_ARM64_FALLBACK_IF(inst.OE);

   if (arm64_gpr_is_imm_value(gpr, a, 0))
   {
      /* Zero divided by anything is always zero */
      arm64_gpr_set_imm(gpr, d, 0);
      if (inst.Rc)
         jit_arm64_compute_rc0_imm(jit, 0);
   }
   else if (arm64_gpr_is_imm(gpr, a))
   {
      const u32 dividend = arm64_gpr_imm(gpr, a);

      ARM64Reg RB, RD;
      arm64_fixup_branch_t overflow1, overflow2, done;

      arm64_gpr_bind(gpr, d, d == a || d == b, true);

      RB = arm64_gpr_r(gpr, b);
      RD = arm64_gpr_r(gpr, d);

      overflow1 = common_arm64_cbz(emit, RB);
      if (dividend == 0x80000000)
      {
         common_arm64_cmn_imm(emit, RB, 1, false);
         overflow2 = common_arm64_b_cc(emit, CC_EQ);
      }
      common_arm64_sdiv(emit, RD, arm64_gpr_r(gpr, a), RB);
      done = common_arm64_b(emit);

      common_arm64_set_jump_target(emit, overflow1);
      if (dividend == 0x80000000)
         common_arm64_set_jump_target(emit, overflow2);

      common_arm64_movi2r(emit, RD, dividend & 0x80000000 ? 0xFFFFFFFF : 0);

      common_arm64_set_jump_target(emit, done);

      if (inst.Rc)
         compute_rc0(jit, RD);
   }
   else if (arm64_gpr_is_imm(gpr, b))
   {
      const s32 divisor = (s32)(arm64_gpr_imm(gpr, b));

      const bool allocate_reg = a == d;

      arm64_gpr_bind(gpr, d, allocate_reg, true);

      /* Handle 0, 1, and -1 explicitly */
      if (divisor == 0)
      {
         common_arm64_asr(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a), 31);
      }
      else if (divisor == 1)
      {
         if (d != a)
            common_arm64_mov(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a));
      }
      else if (divisor == -1)
      {
         /* Rd = (Ra == 0x80000000) ? 0xFFFFFFFF : -Ra */
         common_arm64_negs(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, a));
         common_arm64_csinv(emit, arm64_gpr_r(gpr, d), arm64_gpr_r(gpr, d), ARM64_REG_WZR, CC_VC);
      }
      else if (divisor == 2 || divisor == -2)
      {
         ARM64Reg RA = arm64_gpr_r(gpr, a);
         ARM64Reg RD = arm64_gpr_r(gpr, d);

         common_arm64_add_opt(
               emit, RD, RA, RA, common_arm64_arith_option_shift(RA, ARM64_SHIFT_LSR, 31));

         if (divisor < 0)
            common_arm64_neg_opt(
                  emit, RD, RD, common_arm64_arith_option_shift(RD, ARM64_SHIFT_ASR, 1));
         else
            common_arm64_asr(emit, RD, RD, 1);
      }
      else if (common_is_pow2(divisor) || common_is_pow2(-(s64)(divisor)))
      {
         const u32 abs_val = (u32)(llabs((s64)(divisor)));

         ARM64Reg RA = arm64_gpr_r(gpr, a);
         ARM64Reg RD = arm64_gpr_r(gpr, d);

         ARM64Reg WA = allocate_reg ? arm64_rc_get_reg(gpr) : RD;

         common_arm64_tst(emit, RA, RA);
         common_arm64_addi2r(emit, WA, RA, abs_val - 1, WA);
         common_arm64_csel(emit, WA, RA, WA, CC_PL);

         if (divisor < 0)
            common_arm64_neg_opt(emit, RD, WA,
                  common_arm64_arith_option_shift(WA, ARM64_SHIFT_ASR, common_int_log2(abs_val)));
         else
            common_arm64_asr(emit, RD, WA, common_int_log2(abs_val));

         if (allocate_reg)
            arm64_rc_unlock_reg(gpr, WA);
      }
      else
      {
         /* Optimize signed 32-bit integer division by a constant */
         const signed_magic_t m = signed_division_constants(divisor);

         ARM64Reg RD = arm64_gpr_r(gpr, d);
         ARM64Reg WA = arm64_rc_get_reg(gpr);
         ARM64Reg WB = allocate_reg ? arm64_rc_get_reg(gpr) : RD;

         ARM64Reg XD = common_arm64_encode_reg_to_64(RD);
         ARM64Reg XA = common_arm64_encode_reg_to_64(WA);
         ARM64Reg XB = common_arm64_encode_reg_to_64(WB);

         common_arm64_sxtw(emit, XA, arm64_gpr_r(gpr, a));
         /* The magic number of a negative divisor is below zero: where 32 bits do not hold it, 64
          * do */
         if (divisor < 0 && m.multiplier > 0)
            common_arm64_movi2r(emit, XB, (u64)((s64)(m.multiplier) - 0x100000000LL));
         else
            common_arm64_movi2r(emit, XB, (s64)(m.multiplier));

         if (divisor > 0 && m.multiplier < 0)
         {
            common_arm64_mul(emit, XD, XA, XB);
            common_arm64_add_opt(
                  emit, XD, XA, XD, common_arm64_arith_option_shift(XD, ARM64_SHIFT_LSR, 32));
            common_arm64_lsr(emit, WA, WA, 31);
            common_arm64_add_opt(
                  emit, RD, WA, RD, common_arm64_arith_option_shift(RD, ARM64_SHIFT_ASR, m.shift));
         }
         else if (divisor > 0)
         {
            common_arm64_mul(emit, XD, XA, XB);
            common_arm64_asr(emit, XD, XD, 32 + m.shift);
            common_arm64_add_opt(
                  emit, RD, RD, WA, common_arm64_arith_option_shift(WA, ARM64_SHIFT_LSR, 31));
         }
         else
         {
            common_arm64_mul(emit, XD, XA, XB);
            common_arm64_lsr(emit, XA, XD, 63);
            common_arm64_asr(emit, XD, XD, 32 + m.shift);
            common_arm64_add(emit, RD, WA, RD);
         }

         if (allocate_reg)
            arm64_rc_unlock_reg(gpr, WB);
         arm64_rc_unlock_reg(gpr, WA);
      }

      if (inst.Rc)
         compute_rc0(jit, arm64_gpr_r(gpr, d));
   }
   else
   {
      ARM64Reg RA, RB, RD;
      arm64_fixup_branch_t overflow1, overflow2, done;

      jit_arm64_flush_carry(jit);

      arm64_gpr_bind(gpr, d, d == a || d == b, true);

      RA = arm64_gpr_r(gpr, a);
      RB = arm64_gpr_r(gpr, b);
      RD = arm64_gpr_r(gpr, d);

      overflow1 = common_arm64_cbz(emit, RB);
      common_arm64_negs(emit, ARM64_REG_WZR, RA);   /* Is RA 0x80000000? */
      common_arm64_ccmn_imm(emit, RB, 1, 0, CC_VS); /* Is RB -1? */
      overflow2 = common_arm64_b_cc(emit, CC_EQ);
      common_arm64_sdiv(emit, RD, RA, RB);
      done = common_arm64_b(emit);

      common_arm64_set_jump_target(emit, overflow1);
      common_arm64_set_jump_target(emit, overflow2);

      common_arm64_asr(emit, RD, RA, 31);

      common_arm64_set_jump_target(emit, done);

      if (inst.Rc)
         compute_rc0(jit, RD);
   }
}

void jit_arm64_slwx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int b = inst.RB;
   int s = inst.RS;

   JIT_ARM64_DISABLE(bJITIntegerOff);

   if (arm64_gpr_is_imm(gpr, b))
   {
      u32 i = arm64_gpr_imm(gpr, b);

      if (i & 0x20)
      {
         arm64_gpr_set_imm(gpr, a, 0);
         if (inst.Rc)
            jit_arm64_compute_rc0_imm(jit, 0);
      }
      else
      {
         arm64_gpr_bind(gpr, a, a == s, true);
         common_arm64_lsl(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s), i & 0x1F);
         if (inst.Rc)
            compute_rc0(jit, arm64_gpr_r(gpr, a));
      }
   }
   else
   {
      arm64_gpr_bind(gpr, a, a == b || a == s, true);

      /* On PowerPC, shifting a 32-bit register by an amount from 32 to 63 results in 0.
       * We emulate this by using a 64-bit operation and then discarding the top 32 bits. */
      common_arm64_lslv(emit, common_arm64_encode_reg_to_64(arm64_gpr_r(gpr, a)),
            common_arm64_encode_reg_to_64(arm64_gpr_r(gpr, s)),
            common_arm64_encode_reg_to_64(arm64_gpr_r(gpr, b)));
      if (inst.Rc)
         compute_rc0(jit, arm64_gpr_r(gpr, a));
      common_arm64_mov(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, a));
   }
}

void jit_arm64_srwx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int b = inst.RB;
   int s = inst.RS;

   JIT_ARM64_DISABLE(bJITIntegerOff);

   if (arm64_gpr_is_imm(gpr, b))
   {
      u32 amount = arm64_gpr_imm(gpr, b);

      if (amount & 0x20)
      {
         arm64_gpr_set_imm(gpr, a, 0);
         if (inst.Rc)
            jit_arm64_compute_rc0_imm(jit, 0);
      }
      else
      {
         arm64_gpr_bind(gpr, a, a == s, true);
         common_arm64_lsr(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s), amount & 0x1F);
         if (inst.Rc)
            compute_rc0(jit, arm64_gpr_r(gpr, a));
      }
   }
   else
   {
      arm64_gpr_bind(gpr, a, a == b || a == s, true);

      common_arm64_lsrv(emit, common_arm64_encode_reg_to_64(arm64_gpr_r(gpr, a)),
            common_arm64_encode_reg_to_64(arm64_gpr_r(gpr, s)),
            common_arm64_encode_reg_to_64(arm64_gpr_r(gpr, b)));

      if (inst.Rc)
         compute_rc0(jit, arm64_gpr_r(gpr, a));
   }
}

void jit_arm64_srawx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   int a = inst.RA;
   int b = inst.RB;
   int s = inst.RS;

   JIT_ARM64_DISABLE(bJITIntegerOff);

   if (arm64_gpr_is_imm(gpr, b))
   {
      int amount = arm64_gpr_imm(gpr, b);

      bool special = amount & 0x20;

      amount &= 0x1f;

      if (special)
      {
         arm64_gpr_bind(gpr, a, a == s, true);

         if (js->op->wantsCA)
         {
            /* Set the carry flag to the sign bit of s */
            common_arm64_cmn(emit, arm64_gpr_r(gpr, s), arm64_gpr_r(gpr, s));
            compute_carry(jit);
         }

         common_arm64_asr(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s), 31);
      }
      else if (amount == 0)
      {
         if (a != s)
         {
            arm64_gpr_bind(gpr, a, false, true);

            common_arm64_mov(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s));
         }

         jit_arm64_compute_carry_const(jit, false);
      }
      else if (!js->op->wantsCA)
      {
         arm64_gpr_bind(gpr, a, a == s, true);

         common_arm64_asr(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s), amount);
      }
      else
      {
         ARM64Reg WA;

         arm64_gpr_bind(gpr, a, a == s, true);
         WA = arm64_rc_get_reg(gpr);

         if (a != s)
         {
            common_arm64_asr(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s), amount);

            /* To compute the PPC carry flag, we do the following:
             * 1. Take the bits which were shifted out, and create a temporary where they are in the
             *    most significant positions (followed by zeroes).
             * 2. Bitwise AND this temporary with the result of ASR. (Each bit which was shifted out
             *    gets ANDed with a copy of the sign bit.)
             * 3. Set the carry to the inverse of the Z flag. (The carry is set iff the sign bit
             * was 1
             *    and at least one of the bits which were shifted out were 1.) */
            common_arm64_tst_opt(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s),
                  common_arm64_arith_option_shift(
                        arm64_gpr_r(gpr, s), ARM64_SHIFT_LSL, 32 - amount));
         }
         else
         {
            /* TODO: If we implement register renaming, we can use the above approach for a == s
             * too */

            common_arm64_lsl(emit, WA, arm64_gpr_r(gpr, s), 32 - amount);
            common_arm64_asr(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s), amount);
            common_arm64_tst(emit, WA, arm64_gpr_r(gpr, a));
         }

         common_arm64_cset(emit, WA, CC_NEQ);
         compute_carry_reg(jit, WA);
         arm64_rc_unlock_reg(gpr, WA);
      }
   }
   else
   {
      const bool will_read = a == b || a == s;
      bool allocate_reg;
      ARM64Reg WA;

      arm64_gpr_bind(gpr, a, will_read, true);

      allocate_reg = will_read || js->op->wantsCA;
      WA = allocate_reg ? arm64_rc_get_reg(gpr) : arm64_gpr_r(gpr, a);

      common_arm64_lsl(emit, common_arm64_encode_reg_to_64(WA),
            common_arm64_encode_reg_to_64(arm64_gpr_r(gpr, s)), 32);
      common_arm64_asrv(emit, common_arm64_encode_reg_to_64(WA), common_arm64_encode_reg_to_64(WA),
            common_arm64_encode_reg_to_64(arm64_gpr_r(gpr, b)));
      common_arm64_lsr(emit, common_arm64_encode_reg_to_64(arm64_gpr_r(gpr, a)),
            common_arm64_encode_reg_to_64(WA), 32);

      if (js->op->wantsCA)
      {
         common_arm64_tst(emit, arm64_gpr_r(gpr, a), WA);
         common_arm64_cset(emit, WA, CC_NEQ);
         compute_carry_reg(jit, WA);
      }
      if (allocate_reg)
         arm64_rc_unlock_reg(gpr, WA);
   }

   if (inst.Rc)
      compute_rc0(jit, arm64_gpr_r(gpr, a));
}

void jit_arm64_rlwimix(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   const int a = inst.RA;
   const int s = inst.RS;
   u32 mask;
   const u32 lsb = 31 - inst.ME;
   const u32 width = inst.ME - inst.MB + 1;
   const u32 rot_dist = inst.SH ? 32 - inst.SH : 0;

   JIT_ARM64_DISABLE(bJITIntegerOff);

   mask = MakeRotationMask(inst.MB, inst.ME);

   if (mask == 0 || (a == s && inst.SH == 0))
   {
      /* Do Nothing */
   }
   else if (mask == 0xFFFFFFFF)
   {
      if (inst.SH || a != s)
         arm64_gpr_bind(gpr, a, a == s, true);

      if (inst.SH)
         common_arm64_ror(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s), rot_dist);
      else if (a != s)
         common_arm64_mov(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s));
   }
   else if (lsb == 0 && inst.MB <= inst.ME && rot_dist + width <= 32)
   {
      /* Destination is in least significant position
       * No mask inversion
       * Source field pre-rotation is contiguous */
      arm64_gpr_bind(gpr, a, true, true);
      common_arm64_bfxil(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s), rot_dist, width);
   }
   else if (inst.SH == 0 && inst.MB <= inst.ME)
   {
      ARM64Reg WA;

      /* No rotation
       * No mask inversion */
      arm64_gpr_bind(gpr, a, true, true);
      WA = arm64_rc_get_reg(gpr);
      common_arm64_ubfx(emit, WA, arm64_gpr_r(gpr, s), lsb, width);
      common_arm64_bfi(emit, arm64_gpr_r(gpr, a), WA, lsb, width);
      arm64_rc_unlock_reg(gpr, WA);
   }
   else if (inst.SH && inst.MB <= inst.ME)
   {
      /* No mask inversion */
      arm64_gpr_bind(gpr, a, true, true);
      if ((rot_dist + lsb) % 32 == 0)
      {
         common_arm64_bfi(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, s), lsb, width);
      }
      else
      {
         ARM64Reg WA = arm64_rc_get_reg(gpr);

         common_arm64_ror(emit, WA, arm64_gpr_r(gpr, s), (rot_dist + lsb) % 32);
         common_arm64_bfi(emit, arm64_gpr_r(gpr, a), WA, lsb, width);
         arm64_rc_unlock_reg(gpr, WA);
      }
   }
   else
   {
      ARM64Reg RA, WA;
      u32 inverted_mask;

      arm64_gpr_bind(gpr, a, true, true);
      RA = arm64_gpr_r(gpr, a);
      WA = arm64_rc_get_reg(gpr);
      inverted_mask = ~mask;

      common_arm64_and_imm(emit, WA, arm64_gpr_r(gpr, s),
            common_arm64_logical_imm(rotl32(mask, rot_dist), ARM64_GPR_B32));
      common_arm64_and_imm(emit, RA, RA, common_arm64_logical_imm(inverted_mask, ARM64_GPR_B32));
      common_arm64_orr_opt(
            emit, RA, RA, WA, common_arm64_arith_option_shift(WA, ARM64_SHIFT_ROR, rot_dist));
      arm64_rc_unlock_reg(gpr, WA);
   }

   if (inst.Rc)
      compute_rc0(jit, arm64_gpr_r(gpr, a));
}
