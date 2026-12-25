/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Additional copyrights go to Duddie and Tratax (c) 2004 */

#include "Core/DSP/Jit/x64/DSPEmitter.h"

/* Returns s64 in RAX
 * In: RCX = s16 a, RAX = s16 b */
void dspjit_multiply(dsp_emitter_t *jit)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   x64_oparg_t sr_reg;
   x64_fixup_branch_t noMult2;

   /* prod = (s16)a * (s16)b; //signed */
   common_x64_imul(emit, 64, common_x64_r(ECX));

   /* Conditionally multiply by 2.
    * if ((r.sr & SR_MUL_MODIFY) == 0) */
   sr_reg = dsprc_get(gpr, DSP_REG_SR, true);
   common_x64_test(emit, 16, sr_reg, common_x64_imm16(SR_MUL_MODIFY));
   noMult2 = common_x64_j_cc(emit, CC_NZ, X64_JUMP_SHORT);
   /* prod <<= 1; */
   common_x64_add(emit, 64, common_x64_r(RAX), common_x64_r(RAX));
   common_x64_set_jump_target(emit, noMult2);
   dsprc_put(gpr, DSP_REG_SR, false);
   /* return prod; */
}

/* Returns s64 in RAX
 * Clobbers RDX */
void dspjit_multiply_add(dsp_emitter_t *jit)
{
   x64_emitter_t *emit = &jit->code.emit;
   /* s64 prod = get_long_prod() + get_multiply_prod(a, b, sign); */
   dspjit_multiply(jit);
   common_x64_mov(emit, 64, common_x64_r(RDX), common_x64_r(RAX));
   dspjit_get_long_prod(jit, RAX);
   common_x64_add(emit, 64, common_x64_r(RAX), common_x64_r(RDX));
   /* return prod; */
}

/* Returns s64 in RAX
 * Clobbers RDX */
void dspjit_multiply_sub(dsp_emitter_t *jit)
{
   x64_emitter_t *emit = &jit->code.emit;
   /* s64 prod = get_long_prod() - get_multiply_prod(a, b, sign); */
   dspjit_multiply(jit);
   common_x64_mov(emit, 64, common_x64_r(RDX), common_x64_r(RAX));
   dspjit_get_long_prod(jit, RAX);
   common_x64_sub(emit, 64, common_x64_r(RAX), common_x64_r(RDX));
   /* return prod; */
}

/* Only MULX family instructions have unsigned/mixed support.
 * Returns s64 in EAX
 * In: RCX = s16 a, RAX = s16 b
 * Returns s64 in RAX */
void dspjit_multiply_mulx(dsp_emitter_t *jit, u8 axh0, u8 axh1)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   /* s64 result; */

   /* if ((axh0==0) && (axh1==0))
    * result = dsp_multiply(val1, val2, 1); // unsigned support ON if both ax?.l regs are used
    * else if ((axh0==0) && (axh1==1))
    * result = dsp_multiply(val1, val2, 2); // mixed support ON (u16)axl.0  * (s16)axh.1
    * else if ((axh0==1) && (axh1==0))
    * result = dsp_multiply(val2, val1, 2); // mixed support ON (u16)axl.1  * (s16)axh.0
    * else
    * result = dsp_multiply(val1, val2, 0); // unsigned support OFF if both ax?.h regs are used */

   /* if ((sign == 1) && (r.sr & SR_MUL_UNSIGNED)) //unsigned */
   const x64_oparg_t sr_reg = dsprc_get(gpr, DSP_REG_SR, true);
   x64_fixup_branch_t unsignedMul, signedMul;
   dsp_reg_cache_t c;
   x64_fixup_branch_t noMult2;

   common_x64_test(emit, 16, sr_reg, common_x64_imm16(SR_MUL_UNSIGNED));
   unsignedMul = common_x64_j_cc(emit, CC_NZ, X64_JUMP_SHORT);
   /* prod = (s16)a * (s16)b; //signed */
   common_x64_movsx(emit, 64, 16, RAX, common_x64_r(RAX));
   common_x64_imul(emit, 64, common_x64_r(RCX));
   signedMul = common_x64_j(emit, X64_JUMP_NEAR);

   common_x64_set_jump_target(emit, unsignedMul);
   c = *gpr;
   dsprc_put(gpr, DSP_REG_SR, false);
   if ((axh0 == 0) && (axh1 == 0))
   {
      /* unsigned support ON if both ax?.l regs are used
       * prod = (u32)(a * b); */
      common_x64_movzx(emit, 64, 16, RCX, common_x64_r(RCX));
      common_x64_movzx(emit, 64, 16, RAX, common_x64_r(RAX));
      common_x64_mul(emit, 64, common_x64_r(RCX));
   }
   else if ((axh0 == 0) && (axh1 == 1))
   {
      /* mixed support ON (u16)axl.0  * (s16)axh.1
       * prod = a * (s16)b; */
      X64Reg tmp = dsprc_get_xreg(gpr);

      common_x64_mov(emit, 64, common_x64_r(tmp), common_x64_r(RAX));
      common_x64_movzx(emit, 64, 16, RAX, common_x64_r(RCX));
      common_x64_imul(emit, 64, common_x64_r(tmp));
      dsprc_put_xreg(gpr, tmp);
   }
   else if ((axh0 == 1) && (axh1 == 0))
   {
      /* mixed support ON (u16)axl.1  * (s16)axh.0
       * prod = (s16)a * b; */
      common_x64_movzx(emit, 64, 16, RAX, common_x64_r(RAX));
      common_x64_imul(emit, 64, common_x64_r(RCX));
   }
   else
   {
      /* unsigned support OFF if both ax?.h regs are used
       * prod = (s16)a * (s16)b; //signed */
      common_x64_movsx(emit, 64, 16, RAX, common_x64_r(RAX));
      common_x64_imul(emit, 64, common_x64_r(RCX));
   }

   dsprc_merge(gpr, &c, true);
   common_x64_set_jump_target(emit, signedMul);

   /* Conditionally multiply by 2.
    * if ((r.sr & SR_MUL_MODIFY) == 0) */
   common_x64_test(emit, 16, sr_reg, common_x64_imm16(SR_MUL_MODIFY));
   noMult2 = common_x64_j_cc(emit, CC_NZ, X64_JUMP_SHORT);
   /* prod <<= 1; */
   common_x64_add(emit, 64, common_x64_r(RAX), common_x64_r(RAX));
   common_x64_set_jump_target(emit, noMult2);
   dsprc_put(gpr, DSP_REG_SR, false);
   /* return prod; */
}

/* ---- */

/* CLRP
 * 1000 0100 xxxx xxxx
 * Clears product register $prod.
 * Magic numbers taken from duddie's doc */

/* 00ff_(fff0 + 0010)_0000 = 0100_0000_0000, conveniently, lower 40bits = 0 */

/* It's not ok, to just zero all of them, correct values should be set because of
 * direct use of prod regs by AX/AXWII (look @that part of ucode). */
void dspjit_clrp(dsp_emitter_t *jit, u16 opc)
{
   const x64_oparg_t prod = dsprc_get(&jit->gpr, DSP_REG_PROD_64, false);

   (void)opc;
   common_x64_mov(&jit->code.emit, 64, prod, common_x64_imm64(UINT64_C(0x001000fffff00000)));
   dsprc_put(&jit->gpr, DSP_REG_PROD_64, true);
}

/* TSTPROD
 * 1000 0101 xxxx xxxx
 * Test prod regs value. */

/* flags out: --xx xx0x */
void dspjit_tstprod(dsp_emitter_t *jit, u16 opc)
{
   (void)opc;
   if (dspjit_flags_needed(jit))
   {
      /* s64 prod = get_long_prod(); */
      dspjit_get_long_prod(jit, RAX);
      /* update_sr64(prod); */
      dspjit_update_sr64(jit, EAX, EDX);
   }
}

/* ---- */

/* MOVP $acD
 * 0110 111d xxxx xxxx
 * Moves multiply product from $prod register to accumulator $acD register. */

/* flags out: --xx xx0x */
void dspjit_movp(dsp_emitter_t *jit, u16 opc)
{
   u8 dreg = (opc >> 8) & 0x1;

   /* s64 acc = get_long_prod(); */
   dspjit_get_long_prod(jit, RAX);
   /* set_long_acc(dreg, acc); */
   dspjit_set_long_acc(jit, dreg, EAX);
   /* update_sr64(acc); */
   if (dspjit_flags_needed(jit))
      dspjit_update_sr64(jit, EAX, EDX);
}

/* MOVNP $acD
 * 0111 111d xxxx xxxx
 * Moves negative of multiply product from $prod register to accumulator
 * $acD register. */

/* flags out: --xx xx0x */
void dspjit_movnp(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 dreg = (opc >> 8) & 0x1;

   /* s64 acc = -get_long_prod(); */
   dspjit_get_long_prod(jit, RAX);
   common_x64_neg(emit, 64, common_x64_r(EAX));
   /* set_long_acc(dreg, acc); */
   dspjit_set_long_acc(jit, dreg, EAX);
   /* update_sr64(acc); */
   if (dspjit_flags_needed(jit))
      dspjit_update_sr64(jit, EAX, EDX);
}

/* MOVPZ $acD
 * 1111 111d xxxx xxxx
 * Moves multiply product from $prod register to accumulator $acD
 * register and sets (rounds) $acD.l to 0 */

/* flags out: --xx xx0x */
void dspjit_movpz(dsp_emitter_t *jit, u16 opc)
{
   u8 dreg = (opc >> 8) & 0x01;

   /* s64 acc = get_long_prod_round_prodl(); */
   dspjit_get_long_prod_round_prodl(jit, RAX);
   /* set_long_acc(dreg, acc); */
   dspjit_set_long_acc(jit, dreg, EAX);
   /* update_sr64(acc); */
   if (dspjit_flags_needed(jit))
      dspjit_update_sr64(jit, EAX, EDX);
}

/* ADDPAXZ $acD, $axS
 * 1111 10sd xxxx xxxx
 * Adds secondary accumulator $axS to product register and stores result
 * in accumulator register. Low 16-bits of $acD ($acD.l) are set (round) to 0. */

/* flags out: --xx xx0x */
void dspjit_addpaxz(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   u8 dreg = (opc >> 8) & 0x1;
   u8 sreg = (opc >> 9) & 0x1;

   /* s64 ax = get_long_acx(sreg); */
   X64Reg tmp1 = dsprc_get_xreg(gpr);

   dspjit_get_long_acx(jit, sreg, tmp1);
   common_x64_mov(emit, 64, common_x64_r(RDX), common_x64_r(tmp1));
   /* s64 res = prod + (ax & ~0xffff); */
   common_x64_and(emit, 64, common_x64_r(RDX), common_x64_imm32(~0xffff));
   /* s64 prod = get_long_prod_round_prodl(); */
   dspjit_get_long_prod_round_prodl(jit, RAX);
   common_x64_add(emit, 64, common_x64_r(RAX), common_x64_r(RDX));

   /* s64 oldprod = get_long_prod();
    * set_long_acc(dreg, res);
    * res = get_long_acc(dreg);
    * update_sr64(res, is_carry_add(oldprod, res), false); */
   dspjit_set_long_acc(jit, dreg, RAX);
   if (dspjit_flags_needed(jit))
   {
      dspjit_get_long_prod(jit, RDX);
      dspjit_get_long_acc(jit, dreg, RAX);
      /* TODO: Why does this not set the overflow bit?  (And thus, why can't it use
       * dspjit_update_sr64_add?) */
      dspjit_update_sr64_carry(jit, RAX, RDX, false, tmp1);
   }
   dsprc_put_xreg(gpr, tmp1);
}

/* ---- */

/* MULAXH
 * 1000 0011 xxxx xxxx
 * Multiply $ax0.h by $ax0.h */
void dspjit_mulaxh(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;

   (void)opc;
   /* s64 prod = dsp_multiply(get_ax_h(0), get_ax_h(0)); */
   dspjit_op_read_reg(jit, DSP_REG_AXH0, RCX, DSPRC_EXTEND_SIGN);
   common_x64_mov(emit, 64, common_x64_r(RAX), common_x64_r(RCX));
   dspjit_multiply(jit);
   /* set_long_prod(prod); */
   dspjit_set_long_prod(jit);
}

/* ---- */

/* MUL $axS.l, $axS.h
 * 1001 s000 xxxx xxxx
 * Multiply low part $axS.l of secondary accumulator $axS by high part
 * $axS.h of secondary accumulator $axS (treat them both as signed). */
void dspjit_mul(dsp_emitter_t *jit, u16 opc)
{
   u8 sreg = (opc >> 11) & 0x1;

   /* u16 axl = get_ax_l(sreg); */
   dspjit_op_read_reg(jit, DSP_REG_AXL0 + sreg, RCX, DSPRC_EXTEND_SIGN);
   /* u16 axh = get_ax_h(sreg); */
   dspjit_op_read_reg(jit, DSP_REG_AXH0 + sreg, RAX, DSPRC_EXTEND_SIGN);
   /* s64 prod = dsp_multiply(axh, axl); */
   dspjit_multiply(jit);
   /* set_long_prod(prod); */
   dspjit_set_long_prod(jit);
}

/* MULAC $axS.l, $axS.h, $acR
 * 1001 s10r xxxx xxxx
 * Add product register to accumulator register $acR. Multiply low part
 * $axS.l of secondary accumulator $axS by high part $axS.h of secondary
 * accumulator $axS (treat them both as signed). */

/* flags out: --xx xx0x */
void dspjit_mulac(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 rreg = (opc >> 8) & 0x1;
   u8 sreg = (opc >> 11) & 0x1;

   /* s64 acc = get_long_acc(rreg) + get_long_prod(); */
   dspjit_get_long_acc(jit, rreg, EAX);
   common_x64_mov(emit, 64, common_x64_r(RDX), common_x64_r(RAX));
   dspjit_get_long_prod(jit, RAX);
   common_x64_add(emit, 64, common_x64_r(RAX), common_x64_r(RDX));
   common_x64_push(emit, 64, common_x64_r(RAX));
   /* u16 axl = get_ax_l(sreg); */
   dspjit_op_read_reg(jit, DSP_REG_AXL0 + sreg, RCX, DSPRC_EXTEND_SIGN);
   /* u16 axh = get_ax_h(sreg); */
   dspjit_op_read_reg(jit, DSP_REG_AXH0 + sreg, RAX, DSPRC_EXTEND_SIGN);
   /* s64 prod = dsp_multiply(axl, axh); */
   dspjit_multiply(jit);
   /* set_long_prod(prod); */
   dspjit_set_long_prod(jit);
   /* set_long_acc(rreg, acc); */
   common_x64_pop(emit, 64, common_x64_r(RAX));
   dspjit_set_long_acc(jit, rreg, EAX);
   /* update_sr64(get_long_acc(rreg)); */
   if (dspjit_flags_needed(jit))
   {
      dspjit_get_long_acc(jit, rreg, EAX);
      dspjit_update_sr64(jit, EAX, EDX);
   }
}

/* MULMV $axS.l, $axS.h, $acR
 * 1001 s11r xxxx xxxx
 * Move product register to accumulator register $acR. Multiply low part
 * $axS.l of secondary accumulator $axS by high part $axS.h of secondary
 * accumulator $axS (treat them both as signed). */

/* flags out: --xx xx0x */
void dspjit_mulmv(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 rreg = (opc >> 8) & 0x1;

   /* s64 acc = get_long_prod(); */
   dspjit_get_long_prod(jit, RAX);
   common_x64_push(emit, 64, common_x64_r(RAX));
   dspjit_mul(jit, opc);
   /* set_long_acc(rreg, acc); */
   common_x64_pop(emit, 64, common_x64_r(RAX));
   dspjit_set_long_acc(jit, rreg, EAX);
   /* update_sr64(get_long_acc(rreg)); */
   if (dspjit_flags_needed(jit))
   {
      dspjit_get_long_acc(jit, rreg, EAX);
      dspjit_update_sr64(jit, EAX, EDX);
   }
}

/* MULMVZ $axS.l, $axS.h, $acR
 * 1001 s01r xxxx xxxx
 * Move product register to accumulator register $acR and clear (round) low part
 * of accumulator register $acR.l. Multiply low part $axS.l of secondary
 * accumulator $axS by high part $axS.h of secondary accumulator $axS (treat
 * them both as signed). */

/* flags out: --xx xx0x */
void dspjit_mulmvz(dsp_emitter_t *jit, u16 opc)
{
   u8 rreg = (opc >> 8) & 0x1;

   /* s64 acc = get_long_prod_round_prodl(); */
   dspjit_get_long_prod_round_prodl(jit, RDX);
   /* set_long_acc(rreg, acc); */
   dspjit_set_long_acc(jit, rreg, RDX);
   dspjit_mul(jit, opc);
   /* update_sr64(get_long_acc(rreg)); */
   if (dspjit_flags_needed(jit))
   {
      dspjit_get_long_acc(jit, rreg, RDX);
      dspjit_update_sr64(jit, RDX, RCX);
   }
}

/* ---- */

/* MULX $ax0.S, $ax1.T
 * 101s t000 xxxx xxxx
 * Multiply one part $ax0 by one part $ax1.
 * Part is selected by S and T bits. Zero selects low part, one selects high part. */
void dspjit_mulx(dsp_emitter_t *jit, u16 opc)
{
   u8 treg = ((opc >> 11) & 0x1);
   u8 sreg = ((opc >> 12) & 0x1);

   /* u16 val1 = (sreg == 0) ? get_ax_l(0) : get_ax_h(0); */
   dspjit_op_read_reg(jit, DSP_REG_AXL0 + sreg * 2, RCX, DSPRC_EXTEND_SIGN);
   /* u16 val2 = (treg == 0) ? get_ax_l(1) : get_ax_h(1); */
   dspjit_op_read_reg(jit, DSP_REG_AXL1 + treg * 2, RAX, DSPRC_EXTEND_SIGN);
   /* s64 prod = multiply_mulx(sreg, treg, val1, val2); */
   dspjit_multiply_mulx(jit, sreg, treg);
   /* set_long_prod(prod); */
   dspjit_set_long_prod(jit);
}

/* MULXAC $ax0.S, $ax1.T, $acR
 * 101s t10r xxxx xxxx
 * Add product register to accumulator register $acR. Multiply one part
 * $ax0 by one part $ax1. Part is selected by S and
 * T bits. Zero selects low part, one selects high part. */

/* flags out: --xx xx0x */
void dspjit_mulxac(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   u8 rreg = (opc >> 8) & 0x1;
   u8 treg = (opc >> 11) & 0x1;
   u8 sreg = (opc >> 12) & 0x1;

   /* s64 acc = get_long_acc(rreg) + get_long_prod(); */
   X64Reg tmp1 = dsprc_get_xreg(gpr);

   dspjit_get_long_acc(jit, rreg, tmp1);
   dspjit_get_long_prod(jit, RAX);
   common_x64_add(emit, 64, common_x64_r(tmp1), common_x64_r(RAX));
   /* u16 val1 = (sreg == 0) ? get_ax_l(0) : get_ax_h(0); */
   dspjit_op_read_reg(jit, DSP_REG_AXL0 + sreg * 2, RCX, DSPRC_EXTEND_SIGN);
   /* u16 val2 = (treg == 0) ? get_ax_l(1) : get_ax_h(1); */
   dspjit_op_read_reg(jit, DSP_REG_AXL1 + treg * 2, RAX, DSPRC_EXTEND_SIGN);
   /* s64 prod = multiply_mulx(sreg, treg, val1, val2); */
   dspjit_multiply_mulx(jit, sreg, treg);

   /* set_long_prod(prod); */
   dspjit_set_long_prod(jit);
   /* set_long_acc(rreg, acc); */
   dspjit_set_long_acc(jit, rreg, tmp1);
   /* update_sr64(get_long_acc(rreg)); */
   if (dspjit_flags_needed(jit))
   {
      dspjit_get_long_acc(jit, rreg, tmp1);
      dspjit_update_sr64(jit, tmp1, EDX);
   }
   dsprc_put_xreg(gpr, tmp1);
}

/* MULXMV $ax0.S, $ax1.T, $acR
 * 101s t11r xxxx xxxx
 * Move product register to accumulator register $acR. Multiply one part
 * $ax0 by one part $ax1. Part is selected by S and
 * T bits. Zero selects low part, one selects high part. */

/* flags out: --xx xx0x */
void dspjit_mulxmv(dsp_emitter_t *jit, u16 opc)
{
   dsp_reg_cache_t *gpr = &jit->gpr;
   u8 rreg = ((opc >> 8) & 0x1);
   u8 treg = (opc >> 11) & 0x1;
   u8 sreg = (opc >> 12) & 0x1;

   /* s64 acc = get_long_prod(); */
   X64Reg tmp1 = dsprc_get_xreg(gpr);

   dspjit_get_long_prod(jit, tmp1);
   /* u16 val1 = (sreg == 0) ? get_ax_l(0) : get_ax_h(0); */
   dspjit_op_read_reg(jit, DSP_REG_AXL0 + sreg * 2, RCX, DSPRC_EXTEND_SIGN);
   /* u16 val2 = (treg == 0) ? get_ax_l(1) : get_ax_h(1); */
   dspjit_op_read_reg(jit, DSP_REG_AXL1 + treg * 2, RAX, DSPRC_EXTEND_SIGN);
   /* s64 prod = multiply_mulx(sreg, treg, val1, val2); */
   dspjit_multiply_mulx(jit, sreg, treg);

   /* set_long_prod(prod); */
   dspjit_set_long_prod(jit);
   /* set_long_acc(rreg, acc); */
   dspjit_set_long_acc(jit, rreg, tmp1);
   /* update_sr64(get_long_acc(rreg)); */
   if (dspjit_flags_needed(jit))
   {
      dspjit_get_long_acc(jit, rreg, tmp1);
      dspjit_update_sr64(jit, tmp1, EDX);
   }
   dsprc_put_xreg(gpr, tmp1);
}

/* MULXMVZ $ax0.S, $ax1.T, $acR
 * 101s t01r xxxx xxxx
 * Move product register to accumulator register $acR and clear (round) low part
 * of accumulator register $acR.l. Multiply one part $ax0 by one part $ax1
 * Part is selected by S and T bits. Zero selects low part,
 * one selects high part. */

/* flags out: --xx xx0x */
void dspjit_mulxmvz(dsp_emitter_t *jit, u16 opc)
{
   dsp_reg_cache_t *gpr = &jit->gpr;
   u8 rreg = (opc >> 8) & 0x1;
   u8 treg = (opc >> 11) & 0x1;
   u8 sreg = (opc >> 12) & 0x1;

   /* s64 acc = get_long_prod_round_prodl(); */
   X64Reg tmp1 = dsprc_get_xreg(gpr);

   dspjit_get_long_prod_round_prodl(jit, tmp1);
   /* u16 val1 = (sreg == 0) ? get_ax_l(0) : get_ax_h(0); */
   dspjit_op_read_reg(jit, DSP_REG_AXL0 + sreg * 2, RCX, DSPRC_EXTEND_SIGN);
   /* u16 val2 = (treg == 0) ? get_ax_l(1) : get_ax_h(1); */
   dspjit_op_read_reg(jit, DSP_REG_AXL1 + treg * 2, RAX, DSPRC_EXTEND_SIGN);
   /* s64 prod = multiply_mulx(sreg, treg, val1, val2); */
   dspjit_multiply_mulx(jit, sreg, treg);

   /* set_long_prod(prod); */
   dspjit_set_long_prod(jit);
   /* set_long_acc(rreg, acc); */
   dspjit_set_long_acc(jit, rreg, tmp1);
   /* update_sr64(get_long_acc(rreg)); */
   if (dspjit_flags_needed(jit))
   {
      dspjit_get_long_acc(jit, rreg, tmp1);
      dspjit_update_sr64(jit, tmp1, EDX);
   }
   dsprc_put_xreg(gpr, tmp1);
}

/* ---- */

/* MULC $acS.m, $axT.h
 * 110s t000 xxxx xxxx
 * Multiply mid part of accumulator register $acS.m by high part $axS.h of
 * secondary accumulator $axS (treat them both as signed). */
void dspjit_mulc(dsp_emitter_t *jit, u16 opc)
{
   u8 treg = (opc >> 11) & 0x1;
   u8 sreg = (opc >> 12) & 0x1;

   /* u16 accm = get_acc_m(sreg); */
   dspjit_get_acc_m(jit, sreg, ECX, true);
   /* u16 axh = get_ax_h(treg); */
   dspjit_op_read_reg(jit, DSP_REG_AXH0 + treg, RAX, DSPRC_EXTEND_SIGN);
   /* s64 prod = dsp_multiply(accm, axh); */
   dspjit_multiply(jit);
   /* set_long_prod(prod); */
   dspjit_set_long_prod(jit);
}

/* MULCAC $acS.m, $axT.h, $acR
 * 110s t10r xxxx xxxx
 * Multiply mid part of accumulator register $acS.m by high part $axS.h of
 * secondary accumulator $axS  (treat them both as signed). Add product
 * register before multiplication to accumulator $acR. */

/* flags out: --xx xx0x */
void dspjit_mulcac(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 rreg = (opc >> 8) & 0x1;
   u8 treg = (opc >> 11) & 0x1;
   u8 sreg = (opc >> 12) & 0x1;

   /* s64 acc = get_long_acc(rreg) + get_long_prod(); */
   dspjit_get_long_acc(jit, rreg, EAX);
   common_x64_mov(emit, 64, common_x64_r(RDX), common_x64_r(RAX));
   dspjit_get_long_prod(jit, RAX);
   common_x64_add(emit, 64, common_x64_r(RAX), common_x64_r(RDX));
   common_x64_push(emit, 64, common_x64_r(RAX));
   /* u16 accm = get_acc_m(sreg); */
   dspjit_get_acc_m(jit, sreg, ECX, true);
   /* u16 axh = get_ax_h(treg); */
   dspjit_op_read_reg(jit, DSP_REG_AXH0 + treg, RAX, DSPRC_EXTEND_SIGN);
   /* s64 prod = dsp_multiply(accm, axh); */
   dspjit_multiply(jit);
   /* set_long_prod(prod); */
   dspjit_set_long_prod(jit);
   /* set_long_acc(rreg, acc); */
   common_x64_pop(emit, 64, common_x64_r(RAX));
   dspjit_set_long_acc(jit, rreg, EAX);
   /* update_sr64(get_long_acc(rreg)); */
   if (dspjit_flags_needed(jit))
   {
      dspjit_get_long_acc(jit, rreg, EAX);
      dspjit_update_sr64(jit, EAX, EDX);
   }
}

/* MULCMV $acS.m, $axT.h, $acR
 * 110s t11r xxxx xxxx
 * Multiply mid part of accumulator register $acS.m by high part $axT.h of
 * secondary accumulator $axT  (treat them both as signed). Move product
 * register before multiplication to accumulator $acR. */

/* flags out: --xx xx0x */
void dspjit_mulcmv(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 rreg = (opc >> 8) & 0x1;
   u8 treg = (opc >> 11) & 0x1;
   u8 sreg = (opc >> 12) & 0x1;

   /* s64 acc = get_long_prod(); */
   dspjit_get_long_prod(jit, RAX);
   common_x64_push(emit, 64, common_x64_r(RAX));
   /* u16 accm = get_acc_m(sreg); */
   dspjit_get_acc_m(jit, sreg, ECX, true);
   /* u16 axh = get_ax_h(treg); */
   dspjit_op_read_reg(jit, DSP_REG_AXH0 + treg, RAX, DSPRC_EXTEND_SIGN);
   /* s64 prod = dsp_multiply(accm, axh); */
   dspjit_multiply(jit);
   /* set_long_prod(prod); */
   dspjit_set_long_prod(jit);
   /* set_long_acc(rreg, acc); */
   common_x64_pop(emit, 64, common_x64_r(RAX));
   dspjit_set_long_acc(jit, rreg, EAX);
   /* update_sr64(get_long_acc(rreg)); */
   if (dspjit_flags_needed(jit))
   {
      dspjit_get_long_acc(jit, rreg, EAX);
      dspjit_update_sr64(jit, EAX, EDX);
   }
}

/* MULCMVZ $acS.m, $axT.h, $acR
 * 110s t01r xxxx xxxx
 * Multiply mid part of accumulator register $acS.m by high part $axT.h of
 * secondary accumulator $axT  (treat them both as signed). Move product
 * register before multiplication to accumulator $acR, set (round) low part of
 * accumulator $acR.l to zero. */

/* flags out: --xx xx0x */
void dspjit_mulcmvz(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 rreg = (opc >> 8) & 0x1;
   u8 treg = (opc >> 11) & 0x1;
   u8 sreg = (opc >> 12) & 0x1;

   /* s64 acc = get_long_prod_round_prodl(); */
   dspjit_get_long_prod_round_prodl(jit, RAX);
   common_x64_push(emit, 64, common_x64_r(RAX));
   /* u16 accm = get_acc_m(sreg); */
   dspjit_get_acc_m(jit, sreg, ECX, true);
   /* u16 axh = get_ax_h(treg); */
   dspjit_op_read_reg(jit, DSP_REG_AXH0 + treg, RAX, DSPRC_EXTEND_SIGN);
   /* s64 prod = dsp_multiply(accm, axh); */
   dspjit_multiply(jit);
   /* set_long_prod(prod); */
   dspjit_set_long_prod(jit);
   /* set_long_acc(rreg, acc); */
   common_x64_pop(emit, 64, common_x64_r(RAX));
   dspjit_set_long_acc(jit, rreg, EAX);
   /* update_sr64(get_long_acc(rreg)); */
   if (dspjit_flags_needed(jit))
   {
      dspjit_get_long_acc(jit, rreg, EAX);
      dspjit_update_sr64(jit, EAX, EDX);
   }
}

/* ---- */

/* MADDX ax0.S ax1.T
 * 1110 00st xxxx xxxx
 * Multiply one part of secondary accumulator $ax0 (selected by S) by
 * one part of secondary accumulator $ax1 (selected by T) (treat them both as
 * signed) and add result to product register. */
void dspjit_maddx(dsp_emitter_t *jit, u16 opc)
{
   u8 treg = (opc >> 8) & 0x1;
   u8 sreg = (opc >> 9) & 0x1;

   /* u16 val1 = (sreg == 0) ? get_ax_l(0) : get_ax_h(0); */
   dspjit_op_read_reg(jit, DSP_REG_AXL0 + sreg * 2, RCX, DSPRC_EXTEND_SIGN);
   /* u16 val2 = (treg == 0) ? get_ax_l(1) : get_ax_h(1); */
   dspjit_op_read_reg(jit, DSP_REG_AXL1 + treg * 2, RAX, DSPRC_EXTEND_SIGN);
   /* s64 prod = multiply_add(val1, val2); */
   dspjit_multiply_add(jit);
   /* set_long_prod(prod); */
   dspjit_set_long_prod(jit);
}

/* MSUBX $(0x18+S*2), $(0x19+T*2)
 * 1110 01st xxxx xxxx
 * Multiply one part of secondary accumulator $ax0 (selected by S) by
 * one part of secondary accumulator $ax1 (selected by T) (treat them both as
 * signed) and subtract result from product register. */
void dspjit_msubx(dsp_emitter_t *jit, u16 opc)
{
   u8 treg = (opc >> 8) & 0x1;
   u8 sreg = (opc >> 9) & 0x1;

   /* u16 val1 = (sreg == 0) ? get_ax_l(0) : get_ax_h(0); */
   dspjit_op_read_reg(jit, DSP_REG_AXL0 + sreg * 2, RCX, DSPRC_EXTEND_SIGN);
   /* u16 val2 = (treg == 0) ? get_ax_l(1) : get_ax_h(1); */
   dspjit_op_read_reg(jit, DSP_REG_AXL1 + treg * 2, RAX, DSPRC_EXTEND_SIGN);
   /* s64 prod = multiply_sub(val1, val2); */
   dspjit_multiply_sub(jit);
   /* set_long_prod(prod); */
   dspjit_set_long_prod(jit);
}

/* MADDC $acS.m, $axT.h
 * 1110 10st xxxx xxxx
 * Multiply middle part of accumulator $acS.m by high part of secondary
 * accumulator $axT.h (treat them both as signed) and add result to product
 * register. */
void dspjit_maddc(dsp_emitter_t *jit, u16 opc)
{
   u8 treg = (opc >> 8) & 0x1;
   u8 sreg = (opc >> 9) & 0x1;

   /* u16 accm = get_acc_m(sreg); */
   dspjit_get_acc_m(jit, sreg, ECX, true);
   /* u16 axh = get_ax_h(treg); */
   dspjit_op_read_reg(jit, DSP_REG_AXH0 + treg, RAX, DSPRC_EXTEND_SIGN);
   /* s64 prod = multiply_add(accm, axh); */
   dspjit_multiply_add(jit);
   /* set_long_prod(prod); */
   dspjit_set_long_prod(jit);
}

/* MSUBC $acS.m, $axT.h
 * 1110 11st xxxx xxxx
 * Multiply middle part of accumulator $acS.m by high part of secondary
 * accumulator $axT.h (treat them both as signed) and subtract result from
 * product register. */
void dspjit_msubc(dsp_emitter_t *jit, u16 opc)
{
   u8 treg = (opc >> 8) & 0x1;
   u8 sreg = (opc >> 9) & 0x1;

   /* u16 accm = get_acc_m(sreg); */
   dspjit_get_acc_m(jit, sreg, ECX, true);
   /* u16 axh = get_ax_h(treg); */
   dspjit_op_read_reg(jit, DSP_REG_AXH0 + treg, RAX, DSPRC_EXTEND_SIGN);
   /* s64 prod = multiply_sub(accm, axh); */
   dspjit_multiply_sub(jit);
   /* set_long_prod(prod); */
   dspjit_set_long_prod(jit);
}

/* MADD $axS.l, $axS.h
 * 1111 001s xxxx xxxx
 * Multiply low part $axS.l of secondary accumulator $axS by high part
 * $axS.h of secondary accumulator $axS (treat them both as signed) and add
 * result to product register. */
void dspjit_madd(dsp_emitter_t *jit, u16 opc)
{
   u8 sreg = (opc >> 8) & 0x1;

   /* u16 axl = get_ax_l(sreg); */
   dspjit_op_read_reg(jit, DSP_REG_AXL0 + sreg, RCX, DSPRC_EXTEND_SIGN);
   /* u16 axh = get_ax_h(sreg); */
   dspjit_op_read_reg(jit, DSP_REG_AXH0 + sreg, RAX, DSPRC_EXTEND_SIGN);
   /* s64 prod = multiply_add(axl, axh); */
   dspjit_multiply_add(jit);
   /* set_long_prod(prod); */
   dspjit_set_long_prod(jit);
}

/* MSUB $axS.l, $axS.h
 * 1111 011s xxxx xxxx
 * Multiply low part $axS.l of secondary accumulator $axS by high part
 * $axS.h of secondary accumulator $axS (treat them both as signed) and
 * subtract result from product register. */
void dspjit_msub(dsp_emitter_t *jit, u16 opc)
{
   u8 sreg = (opc >> 8) & 0x1;

   /* u16 axl = get_ax_l(sreg); */
   dspjit_op_read_reg(jit, DSP_REG_AXL0 + sreg, RCX, DSPRC_EXTEND_SIGN);
   /* u16 axh = get_ax_h(sreg); */
   dspjit_op_read_reg(jit, DSP_REG_AXH0 + sreg, RAX, DSPRC_EXTEND_SIGN);
   /* s64 prod = multiply_sub(axl, axh); */
   dspjit_multiply_sub(jit);
   /* set_long_prod(prod); */
   dspjit_set_long_prod(jit);
}
