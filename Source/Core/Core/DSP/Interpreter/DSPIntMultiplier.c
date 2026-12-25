/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Additional copyrights go to Duddie and Tratax (c) 2004 */

#include "Core/DSP/Interpreter/DSPIntUtil.h"

/* CLRP
 * 1000 0100 xxxx xxxx
 * Clears product register $prod.
 * Magic numbers taken from duddie's doc
 *
 * 00ff_(fff0 + 0010)_0000 = 0100_0000_0000, conveniently, lower 40bits = 0
 *
 * It's not ok, to just zero all of them, correct values should be set because of
 * direct use of prod regs by AX/AXWII (look @that part of ucode). */
void dspint_clrp(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state;

   (void)opc;
   dspint_zero_write_back_log(in);

   state = in->state;
   state->r.prod.part.l = 0x0000;
   state->r.prod.part.m = 0xfff0;
   state->r.prod.part.h = 0x00ff;
   state->r.prod.part.m2 = 0x0010;
}

/* TSTPROD
 * 1000 0101 xxxx xxxx
 * Test prod regs value.
 *
 * flags out: --xx xx0x */
void dspint_tstprod(dsp_interpreter_t *in, u16 opc)
{
   const s64 prod = dspint_get_long_product(in);

   (void)opc;
   dspint_update_sr64(in, prod, false, false);
   dspint_zero_write_back_log(in);
}

/* ---- */

/* MOVP $acD
 * 0110 111d xxxx xxxx
 * Moves multiply product from $prod register to accumulator $acD register.
 *
 * flags out: --xx xx0x */
void dspint_movp(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 8) & 0x1;
   const s64 acc = dspint_get_long_product(in);

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, dreg, acc);
   dspint_update_sr64(in, acc, false, false);
}

/* MOVNP $acD
 * 0111 111d xxxx xxxx
 * Moves negative of multiply product from $prod register to accumulator
 * $acD register.
 *
 * flags out: --xx xx0x */
void dspint_movnp(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 8) & 0x1;
   const s64 acc = -dspint_get_long_product(in);

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, dreg, acc);
   dspint_update_sr64(in, acc, false, false);
}

/* MOVPZ $acD
 * 1111 111d xxxx xxxx
 * Moves multiply product from $prod register to accumulator $acD
 * register and sets (rounds) $acD.l to 0
 *
 * flags out: --xx xx0x */
void dspint_movpz(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 8) & 0x01;
   const s64 acc = dspint_get_long_product_rounded(in);

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, dreg, acc);
   dspint_update_sr64(in, acc, false, false);
}

/* ADDPAXZ $acD, $axS
 * 1111 10sd xxxx xxxx
 * Adds secondary accumulator $axS to product register and stores result
 * in accumulator register. Low 16-bits of $acD ($acD.l) are set (round) to 0.
 *
 * TODO: ugly code and still small error here (+/- 1 in .m - randomly)
 * flags out: --xx xx0x */
void dspint_addpaxz(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 8) & 0x1;
   const u8 sreg = (opc >> 9) & 0x1;

   const s64 oldprod = dspint_get_long_product(in);
   const s64 prod = dspint_get_long_product_rounded(in);
   const s64 ax = dspint_get_long_acx(in, sreg);
   s64 res = prod + (ax & ~0xffff);

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, dreg, res);
   res = dspint_get_long_acc(in, dreg);
   dspint_update_sr64(in, res, dspint_is_carry_add(oldprod, res),
         false); /* TODO: Why doesn't this set the overflow bit? */
}

/* ---- */

/* MULAXH
 * 1000 0011 xxxx xxxx
 * Multiply $ax0.h by $ax0.h */
void dspint_mulaxh(dsp_interpreter_t *in, u16 opc)
{
   const s16 value = dspint_get_ax_high(in, 0);
   const s64 prod = dspint_multiply(in, value, value, 0);

   (void)opc;
   dspint_zero_write_back_log(in);

   dspint_set_long_product(in, prod);
}

/* ---- */

/* MUL $axS.l, $axS.h
 * 1001 s000 xxxx xxxx
 * Multiply low part $axS.l of secondary accumulator $axS by high part
 * $axS.h of secondary accumulator $axS (treat them both as signed). */
void dspint_mul(dsp_interpreter_t *in, u16 opc)
{
   const u8 sreg = (opc >> 11) & 0x1;
   const u16 axl = dspint_get_ax_low(in, sreg);
   const u16 axh = dspint_get_ax_high(in, sreg);
   const s64 prod = dspint_multiply(in, axh, axl, 0);

   dspint_zero_write_back_log(in);

   dspint_set_long_product(in, prod);
}

/* MULAC $axS.l, $axS.h, $acR
 * 1001 s10r xxxx xxxx
 * Add product register to accumulator register $acR. Multiply low part
 * $axS.l of secondary accumulator $axS by high part $axS.h of secondary
 * accumulator $axS (treat them both as signed).
 *
 * flags out: --xx xx0x */
void dspint_mulac(dsp_interpreter_t *in, u16 opc)
{
   const u8 rreg = (opc >> 8) & 0x1;
   const u8 sreg = (opc >> 11) & 0x1;

   const s64 acc = dspint_get_long_acc(in, rreg) + dspint_get_long_product(in);
   const u16 axl = dspint_get_ax_low(in, sreg);
   const u16 axh = dspint_get_ax_high(in, sreg);
   const s64 prod = dspint_multiply(in, axl, axh, 0);

   dspint_zero_write_back_log(in);

   dspint_set_long_product(in, prod);
   dspint_set_long_acc(in, rreg, acc);
   dspint_update_sr64(in, dspint_get_long_acc(in, rreg), false, false);
}

/* MULMV $axS.l, $axS.h, $acR
 * 1001 s11r xxxx xxxx
 * Move product register to accumulator register $acR. Multiply low part
 * $axS.l of secondary accumulator $axS by high part $axS.h of secondary
 * accumulator $axS (treat them both as signed).
 *
 * flags out: --xx xx0x */
void dspint_mulmv(dsp_interpreter_t *in, u16 opc)
{
   const u8 rreg = (opc >> 8) & 0x1;
   const u8 sreg = ((opc >> 11) & 0x1);

   const s64 acc = dspint_get_long_product(in);
   const u16 axl = dspint_get_ax_low(in, sreg);
   const u16 axh = dspint_get_ax_high(in, sreg);
   const s64 prod = dspint_multiply(in, axl, axh, 0);

   dspint_zero_write_back_log(in);

   dspint_set_long_product(in, prod);
   dspint_set_long_acc(in, rreg, acc);
   dspint_update_sr64(in, dspint_get_long_acc(in, rreg), false, false);
}

/* MULMVZ $axS.l, $axS.h, $acR
 * 1001 s01r xxxx xxxx
 * Move product register to accumulator register $acR and clear (round) low part
 * of accumulator register $acR.l. Multiply low part $axS.l of secondary
 * accumulator $axS by high part $axS.h of secondary accumulator $axS (treat
 * them both as signed).
 *
 * flags out: --xx xx0x */
void dspint_mulmvz(dsp_interpreter_t *in, u16 opc)
{
   const u8 rreg = (opc >> 8) & 0x1;
   const u8 sreg = (opc >> 11) & 0x1;

   const s64 acc = dspint_get_long_product_rounded(in);
   const u16 axl = dspint_get_ax_low(in, sreg);
   const u16 axh = dspint_get_ax_high(in, sreg);
   const s64 prod = dspint_multiply(in, axl, axh, 0);

   dspint_zero_write_back_log(in);

   dspint_set_long_product(in, prod);
   dspint_set_long_acc(in, rreg, acc);
   dspint_update_sr64(in, dspint_get_long_acc(in, rreg), false, false);
}

/* ---- */

/* MULX $ax0.S, $ax1.T
 * 101s t000 xxxx xxxx
 * Multiply one part $ax0 by one part $ax1.
 * Part is selected by S and T bits. Zero selects low part, one selects high part. */
void dspint_mulx(dsp_interpreter_t *in, u16 opc)
{
   const u8 treg = ((opc >> 11) & 0x1);
   const u8 sreg = ((opc >> 12) & 0x1);

   const u16 val1 = (sreg == 0) ? dspint_get_ax_low(in, 0) : dspint_get_ax_high(in, 0);
   const u16 val2 = (treg == 0) ? dspint_get_ax_low(in, 1) : dspint_get_ax_high(in, 1);
   const s64 prod = dspint_multiply_mul_x(in, sreg, treg, val1, val2);

   dspint_zero_write_back_log(in);

   dspint_set_long_product(in, prod);
}

/* MULXAC $ax0.S, $ax1.T, $acR
 * 101s t10r xxxx xxxx
 * Add product register to accumulator register $acR. Multiply one part
 * $ax0 by one part $ax1. Part is selected by S and
 * T bits. Zero selects low part, one selects high part.
 *
 * flags out: --xx xx0x */
void dspint_mulxac(dsp_interpreter_t *in, u16 opc)
{
   const u8 rreg = (opc >> 8) & 0x1;
   const u8 treg = (opc >> 11) & 0x1;
   const u8 sreg = (opc >> 12) & 0x1;

   const s64 acc = dspint_get_long_acc(in, rreg) + dspint_get_long_product(in);
   const u16 val1 = (sreg == 0) ? dspint_get_ax_low(in, 0) : dspint_get_ax_high(in, 0);
   const u16 val2 = (treg == 0) ? dspint_get_ax_low(in, 1) : dspint_get_ax_high(in, 1);
   const s64 prod = dspint_multiply_mul_x(in, sreg, treg, val1, val2);

   dspint_zero_write_back_log(in);

   dspint_set_long_product(in, prod);
   dspint_set_long_acc(in, rreg, acc);
   dspint_update_sr64(in, dspint_get_long_acc(in, rreg), false, false);
}

/* MULXMV $ax0.S, $ax1.T, $acR
 * 101s t11r xxxx xxxx
 * Move product register to accumulator register $acR. Multiply one part
 * $ax0 by one part $ax1. Part is selected by S and
 * T bits. Zero selects low part, one selects high part.
 *
 * flags out: --xx xx0x */
void dspint_mulxmv(dsp_interpreter_t *in, u16 opc)
{
   const u8 rreg = ((opc >> 8) & 0x1);
   const u8 treg = (opc >> 11) & 0x1;
   const u8 sreg = (opc >> 12) & 0x1;

   const s64 acc = dspint_get_long_product(in);
   const u16 val1 = (sreg == 0) ? dspint_get_ax_low(in, 0) : dspint_get_ax_high(in, 0);
   const u16 val2 = (treg == 0) ? dspint_get_ax_low(in, 1) : dspint_get_ax_high(in, 1);
   const s64 prod = dspint_multiply_mul_x(in, sreg, treg, val1, val2);

   dspint_zero_write_back_log(in);

   dspint_set_long_product(in, prod);
   dspint_set_long_acc(in, rreg, acc);
   dspint_update_sr64(in, dspint_get_long_acc(in, rreg), false, false);
}

/* MULXMVZ $ax0.S, $ax1.T, $acR
 * 101s t01r xxxx xxxx
 * Move product register to accumulator register $acR and clear (round) low part
 * of accumulator register $acR.l. Multiply one part $ax0 by one part $ax1
 * Part is selected by S and T bits. Zero selects low part,
 * one selects high part.
 *
 * flags out: --xx xx0x */
void dspint_mulxmvz(dsp_interpreter_t *in, u16 opc)
{
   const u8 rreg = (opc >> 8) & 0x1;
   const u8 treg = (opc >> 11) & 0x1;
   const u8 sreg = (opc >> 12) & 0x1;

   const s64 acc = dspint_get_long_product_rounded(in);
   const u16 val1 = (sreg == 0) ? dspint_get_ax_low(in, 0) : dspint_get_ax_high(in, 0);
   const u16 val2 = (treg == 0) ? dspint_get_ax_low(in, 1) : dspint_get_ax_high(in, 1);
   const s64 prod = dspint_multiply_mul_x(in, sreg, treg, val1, val2);

   dspint_zero_write_back_log(in);

   dspint_set_long_product(in, prod);
   dspint_set_long_acc(in, rreg, acc);
   dspint_update_sr64(in, dspint_get_long_acc(in, rreg), false, false);
}

/* ---- */

/* MULC $acS.m, $axT.h
 * 110s t000 xxxx xxxx
 * Multiply mid part of accumulator register $acS.m by high part $axS.h of
 * secondary accumulator $axS (treat them both as signed). */
void dspint_mulc(dsp_interpreter_t *in, u16 opc)
{
   const u8 treg = (opc >> 11) & 0x1;
   const u8 sreg = (opc >> 12) & 0x1;

   const u16 accm = dspint_get_acc_mid(in, sreg);
   const u16 axh = dspint_get_ax_high(in, treg);
   const s64 prod = dspint_multiply(in, accm, axh, 0);

   dspint_zero_write_back_log(in);

   dspint_set_long_product(in, prod);
}

/* MULCAC $acS.m, $axT.h, $acR
 * 110s t10r xxxx xxxx
 * Multiply mid part of accumulator register $acS.m by high part $axS.h of
 * secondary accumulator $axS  (treat them both as signed). Add product
 * register before multiplication to accumulator $acR.
 *
 * flags out: --xx xx0x */
void dspint_mulcac(dsp_interpreter_t *in, u16 opc)
{
   const u8 rreg = (opc >> 8) & 0x1;
   const u8 treg = (opc >> 11) & 0x1;
   const u8 sreg = (opc >> 12) & 0x1;

   const s64 acc = dspint_get_long_acc(in, rreg) + dspint_get_long_product(in);
   const u16 accm = dspint_get_acc_mid(in, sreg);
   const u16 axh = dspint_get_ax_high(in, treg);
   const s64 prod = dspint_multiply(in, accm, axh, 0);

   dspint_zero_write_back_log(in);

   dspint_set_long_product(in, prod);
   dspint_set_long_acc(in, rreg, acc);
   dspint_update_sr64(in, dspint_get_long_acc(in, rreg), false, false);
}

/* MULCMV $acS.m, $axT.h, $acR
 * 110s t11r xxxx xxxx
 * Multiply mid part of accumulator register $acS.m by high part $axT.h of
 * secondary accumulator $axT  (treat them both as signed). Move product
 * register before multiplication to accumulator $acR.
 *
 * flags out: --xx xx0x */
void dspint_mulcmv(dsp_interpreter_t *in, u16 opc)
{
   const u8 rreg = (opc >> 8) & 0x1;
   const u8 treg = (opc >> 11) & 0x1;
   const u8 sreg = (opc >> 12) & 0x1;

   const s64 acc = dspint_get_long_product(in);
   const u16 accm = dspint_get_acc_mid(in, sreg);
   const u16 axh = dspint_get_ax_high(in, treg);
   const s64 prod = dspint_multiply(in, accm, axh, 0);

   dspint_zero_write_back_log(in);

   dspint_set_long_product(in, prod);
   dspint_set_long_acc(in, rreg, acc);
   dspint_update_sr64(in, dspint_get_long_acc(in, rreg), false, false);
}

/* MULCMVZ $acS.m, $axT.h, $acR
 * 110s t01r xxxx xxxx
 * Multiply mid part of accumulator register $acS.m by high part $axT.h of
 * secondary accumulator $axT  (treat them both as signed). Move product
 * register before multiplication to accumulator $acR, set (round) low part of
 * accumulator $acR.l to zero.
 *
 * flags out: --xx xx0x */
void dspint_mulcmvz(dsp_interpreter_t *in, u16 opc)
{
   const u8 rreg = (opc >> 8) & 0x1;
   const u8 treg = (opc >> 11) & 0x1;
   const u8 sreg = (opc >> 12) & 0x1;

   const s64 acc = dspint_get_long_product_rounded(in);
   const u16 accm = dspint_get_acc_mid(in, sreg);
   const u16 axh = dspint_get_ax_high(in, treg);
   const s64 prod = dspint_multiply(in, accm, axh, 0);

   dspint_zero_write_back_log(in);

   dspint_set_long_product(in, prod);
   dspint_set_long_acc(in, rreg, acc);
   dspint_update_sr64(in, dspint_get_long_acc(in, rreg), false, false);
}

/* ---- */

/* MADDX ax0.S ax1.T
 * 1110 00st xxxx xxxx
 * Multiply one part of secondary accumulator $ax0 (selected by S) by
 * one part of secondary accumulator $ax1 (selected by T) (treat them both as
 * signed) and add result to product register. */
void dspint_maddx(dsp_interpreter_t *in, u16 opc)
{
   const u8 treg = (opc >> 8) & 0x1;
   const u8 sreg = (opc >> 9) & 0x1;

   const u16 val1 = (sreg == 0) ? dspint_get_ax_low(in, 0) : dspint_get_ax_high(in, 0);
   const u16 val2 = (treg == 0) ? dspint_get_ax_low(in, 1) : dspint_get_ax_high(in, 1);
   const s64 prod = dspint_multiply_add(in, val1, val2, 0);

   dspint_zero_write_back_log(in);

   dspint_set_long_product(in, prod);
}

/* MSUBX $(0x18+S*2), $(0x19+T*2)
 * 1110 01st xxxx xxxx
 * Multiply one part of secondary accumulator $ax0 (selected by S) by
 * one part of secondary accumulator $ax1 (selected by T) (treat them both as
 * signed) and subtract result from product register. */
void dspint_msubx(dsp_interpreter_t *in, u16 opc)
{
   const u8 treg = (opc >> 8) & 0x1;
   const u8 sreg = (opc >> 9) & 0x1;

   const u16 val1 = (sreg == 0) ? dspint_get_ax_low(in, 0) : dspint_get_ax_high(in, 0);
   const u16 val2 = (treg == 0) ? dspint_get_ax_low(in, 1) : dspint_get_ax_high(in, 1);
   const s64 prod = dspint_multiply_sub(in, val1, val2, 0);

   dspint_zero_write_back_log(in);

   dspint_set_long_product(in, prod);
}

/* MADDC $acS.m, $axT.h
 * 1110 10st xxxx xxxx
 * Multiply middle part of accumulator $acS.m by high part of secondary
 * accumulator $axT.h (treat them both as signed) and add result to product
 * register. */
void dspint_maddc(dsp_interpreter_t *in, u16 opc)
{
   const u8 treg = (opc >> 8) & 0x1;
   const u8 sreg = (opc >> 9) & 0x1;

   const u16 accm = dspint_get_acc_mid(in, sreg);
   const u16 axh = dspint_get_ax_high(in, treg);
   const s64 prod = dspint_multiply_add(in, accm, axh, 0);

   dspint_zero_write_back_log(in);

   dspint_set_long_product(in, prod);
}

/* MSUBC $acS.m, $axT.h
 * 1110 11st xxxx xxxx
 * Multiply middle part of accumulator $acS.m by high part of secondary
 * accumulator $axT.h (treat them both as signed) and subtract result from
 * product register. */
void dspint_msubc(dsp_interpreter_t *in, u16 opc)
{
   const u8 treg = (opc >> 8) & 0x1;
   const u8 sreg = (opc >> 9) & 0x1;

   const u16 accm = dspint_get_acc_mid(in, sreg);
   const u16 axh = dspint_get_ax_high(in, treg);
   const s64 prod = dspint_multiply_sub(in, accm, axh, 0);

   dspint_zero_write_back_log(in);

   dspint_set_long_product(in, prod);
}

/* MADD $axS.l, $axS.h
 * 1111 001s xxxx xxxx
 * Multiply low part $axS.l of secondary accumulator $axS by high part
 * $axS.h of secondary accumulator $axS (treat them both as signed) and add
 * result to product register. */
void dspint_madd(dsp_interpreter_t *in, u16 opc)
{
   const u8 sreg = (opc >> 8) & 0x1;
   const u16 axl = dspint_get_ax_low(in, sreg);
   const u16 axh = dspint_get_ax_high(in, sreg);
   const s64 prod = dspint_multiply_add(in, axl, axh, 0);

   dspint_zero_write_back_log(in);

   dspint_set_long_product(in, prod);
}

/* MSUB $axS.l, $axS.h
 * 1111 011s xxxx xxxx
 * Multiply low part $axS.l of secondary accumulator $axS by high part
 * $axS.h of secondary accumulator $axS (treat them both as signed) and
 * subtract result from product register. */
void dspint_msub(dsp_interpreter_t *in, u16 opc)
{
   const u8 sreg = (opc >> 8) & 0x1;
   const u16 axl = dspint_get_ax_low(in, sreg);
   const u16 axh = dspint_get_ax_high(in, sreg);
   const s64 prod = dspint_multiply_sub(in, axl, axh, 0);

   dspint_zero_write_back_log(in);

   dspint_set_long_product(in, prod);
}
