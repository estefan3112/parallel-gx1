/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Additional copyrights go to Duddie and Tratax (c) 2004 */

#include "Core/DSP/Interpreter/DSPIntUtil.h"

/* Arithmetic and accumulator control. */

/* CLR $acR
 * 1000 r001 xxxx xxxx
 * Clears accumulator $acR
 *
 * flags out: --10 0100 */
void dspint_clr(dsp_interpreter_t *in, u16 opc)
{
   const u8 reg = (opc >> 11) & 0x1;

   dspint_set_long_acc(in, reg, 0);
   dspint_update_sr64(in, 0, false, false);
   dspint_zero_write_back_log(in);
}

/* CLRL $acR.l
 * 1111 110r xxxx xxxx
 * Clears (and rounds!) $acR.l - low 16 bits of accumulator $acR.
 *
 * flags out: --xx xx00 */
void dspint_clrl(dsp_interpreter_t *in, u16 opc)
{
   const u8 reg = (opc >> 8) & 0x1;
   const s64 acc = dspint_round_long_acc(dspint_get_long_acc(in, reg));

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, reg, acc);
   dspint_update_sr64(in, acc, false, false);
}

/* ---- */

/* ANDCF $acD.m, #I
 * 0000 001d 1100 0000
 * iiii iiii iiii iiii
 * Set logic zero (LZ) flag in status register $sr if result of logic AND of
 * accumulator mid part $acD.m with immediate value I is equal to I.
 *
 * flags out: -x-- ---- */
void dspint_andcf(dsp_interpreter_t *in, u16 opc)
{
   const u8 reg = (opc >> 8) & 0x1;
   const u16 imm = sdsp_fetch(in->state);
   const u16 val = dspint_get_acc_mid(in, reg);

   dspint_update_sr_logic_zero(in, (val & imm) == imm);
}

/* ANDF $acD.m, #I
 * 0000 001d 1010 0000
 * iiii iiii iiii iiii
 * Set logic zero (LZ) flag in status register $sr if result of logical AND
 * operation of accumulator mid part $acD.m with immediate value I is equal
 * to immediate value 0.
 *
 * flags out: -x-- ---- */
void dspint_andf(dsp_interpreter_t *in, u16 opc)
{
   const u8 reg = (opc >> 8) & 0x1;
   const u16 imm = sdsp_fetch(in->state);
   const u16 val = dspint_get_acc_mid(in, reg);

   dspint_update_sr_logic_zero(in, (val & imm) == 0);
}

/* ---- */

/* TST
 * 1011 r001 xxxx xxxx
 * Test accumulator $acR.
 *
 * flags out: --xx xx00 */
void dspint_tst(dsp_interpreter_t *in, u16 opc)
{
   const u8 reg = (opc >> 11) & 0x1;
   const s64 acc = dspint_get_long_acc(in, reg);

   dspint_update_sr64(in, acc, false, false);
   dspint_zero_write_back_log(in);
}

/* TSTAXH $axR.h
 * 1000 011r xxxx xxxx
 * Test high part of secondary accumulator $axR.h.
 *
 * flags out: --x0 xx00 */
void dspint_tstaxh(dsp_interpreter_t *in, u16 opc)
{
   const u8 reg = (opc >> 8) & 0x1;
   const s16 val = dspint_get_ax_high(in, reg);

   dspint_update_sr16(in, val, false, false, false);
   dspint_zero_write_back_log(in);
}

/* ---- */

/* CMP
 * 1000 0010 xxxx xxxx
 * Compares accumulator $ac0 with accumulator $ac1.
 *
 * flags out: x-xx xxxx */
void dspint_cmp(dsp_interpreter_t *in, u16 opc)
{
   const s64 acc0 = dspint_get_long_acc(in, 0);
   const s64 acc1 = dspint_get_long_acc(in, 1);
   const s64 res = dspint_convert_long_acc(acc0 - acc1);

   (void)opc;
   dspint_update_sr64_sub(in, acc0, acc1, res);
   dspint_zero_write_back_log(in);
}

/* CMPAXH $acS, $axR.h
 * 110r s001 xxxx xxxx
 * Compares accumulator $acS with high part of secondary accumulator $axR.h.
 *
 * flags out: x-xx xxxx */
void dspint_cmpaxh(dsp_interpreter_t *in, u16 opc)
{
   const u8 rreg = (opc >> 12) & 0x1;
   const u8 sreg = (opc >> 11) & 0x1;

   const s64 acc = dspint_get_long_acc(in, sreg);
   s64 ax = dspint_get_ax_high(in, rreg);
   s64 res;

   ax = dspint_shl(ax, 16);
   res = dspint_convert_long_acc(acc - ax);

   dspint_update_sr64_sub(in, acc, ax, res);
   dspint_zero_write_back_log(in);
}

/* CMPI $acD, #I
 * 0000 001d 1000 0000
 * iiii iiii iiii iiii
 * Compares accumulator with immediate. Comparison is executed
 * by subtracting the immediate (16-bit sign extended) from mid accumulator
 * $acD.hm and computing flags based on whole accumulator $acD.
 *
 * flags out: x-xx xxxx */
void dspint_cmpi(dsp_interpreter_t *in, u16 opc)
{
   const u8 reg = (opc >> 8) & 0x1;
   sdsp_t *state = in->state;

   const s64 val = dspint_get_long_acc(in, reg);
   /* Immediate is considered to be at M level in the 40-bit accumulator. */
   s64 imm = (s16)(sdsp_fetch(state));
   s64 res;

   imm = dspint_shl(imm, 16);
   res = dspint_convert_long_acc(val - imm);

   dspint_update_sr64_sub(in, val, imm, res);
}

/* CMPIS $acD, #I
 * 0000 011d iiii iiii
 * Compares accumulator with short immediate. Comparison is executed
 * by subtracting the short immediate (8-bit sign extended) from mid accumulator
 * $acD.hm and computing flags based on whole accumulator $acD.
 *
 * flags out: x-xx xxxx */
void dspint_cmpis(dsp_interpreter_t *in, u16 opc)
{
   const u8 areg = (opc >> 8) & 0x1;

   const s64 acc = dspint_get_long_acc(in, areg);
   s64 imm = (s8)opc;
   s64 res;

   imm = dspint_shl(imm, 16);
   res = dspint_convert_long_acc(acc - imm);

   dspint_update_sr64_sub(in, acc, imm, res);
}

/* ---- */

/* XORR $acD.m, $axS.h
 * 0011 00sd 0xxx xxxx
 * Logic XOR (exclusive or) middle part of accumulator $acD.m with
 * high part of secondary accumulator $axS.h.
 * x = extension (7 bits!!)
 *
 * flags out: --xx xx00 */
void dspint_xorr(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 8) & 0x1;
   const u8 sreg = (opc >> 9) & 0x1;
   sdsp_t *state = in->state;

   const u16 accm = state->r.ac[dreg].part.m ^ state->r.ax[sreg].part.h;

   dspint_zero_write_back_log_preserve_acc(in, dreg);

   state->r.ac[dreg].part.m = accm;
   dspint_update_sr16(
         in, (s16)accm, false, false, dspint_is_over_s32(dspint_get_long_acc(in, dreg)));
}

/* ANDR $acD.m, $axS.h
 * 0011 01sd 0xxx xxxx
 * Logic AND middle part of accumulator $acD.m with high part of
 * secondary accumulator $axS.h.
 * x = extension (7 bits!!)
 *
 * flags out: --xx xx00 */
void dspint_andr(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 8) & 0x1;
   const u8 sreg = (opc >> 9) & 0x1;
   sdsp_t *state = in->state;

   const u16 accm = state->r.ac[dreg].part.m & state->r.ax[sreg].part.h;

   dspint_zero_write_back_log_preserve_acc(in, dreg);

   state->r.ac[dreg].part.m = accm;
   dspint_update_sr16(
         in, (s16)accm, false, false, dspint_is_over_s32(dspint_get_long_acc(in, dreg)));
}

/* ORR $acD.m, $axS.h
 * 0011 10sd 0xxx xxxx
 * Logic OR middle part of accumulator $acD.m with high part of
 * secondary accumulator $axS.h.
 * x = extension (7 bits!!)
 *
 * flags out: --xx xx00 */
void dspint_orr(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 8) & 0x1;
   const u8 sreg = (opc >> 9) & 0x1;
   sdsp_t *state = in->state;

   const u16 accm = state->r.ac[dreg].part.m | state->r.ax[sreg].part.h;

   dspint_zero_write_back_log_preserve_acc(in, dreg);

   state->r.ac[dreg].part.m = accm;
   dspint_update_sr16(
         in, (s16)accm, false, false, dspint_is_over_s32(dspint_get_long_acc(in, dreg)));
}

/* ANDC $acD.m, $ac(1-D).m
 * 0011 110d 0xxx xxxx
 * Logic AND middle part of accumulator $acD.m with middle part of
 * accumulator $ac(1-D).m
 * x = extension (7 bits!!)
 *
 * flags out: --xx xx00 */
void dspint_andc(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state = in->state;
   const u8 dreg = (opc >> 8) & 0x1;
   const u16 accm = state->r.ac[dreg].part.m & state->r.ac[1 - dreg].part.m;

   dspint_zero_write_back_log_preserve_acc(in, dreg);

   state->r.ac[dreg].part.m = accm;
   dspint_update_sr16(
         in, (s16)accm, false, false, dspint_is_over_s32(dspint_get_long_acc(in, dreg)));
}

/* ORC $acD.m, $ac(1-D).m
 * 0011 111d 0xxx xxxx
 * Logic OR middle part of accumulator $acD.m with middle part of
 * accumulator $ac(1-D).m.
 * x = extension (7 bits!!)
 *
 * flags out: --xx xx00 */
void dspint_orc(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state = in->state;
   const u8 dreg = (opc >> 8) & 0x1;
   const u16 accm = state->r.ac[dreg].part.m | state->r.ac[1 - dreg].part.m;

   dspint_zero_write_back_log_preserve_acc(in, dreg);

   state->r.ac[dreg].part.m = accm;
   dspint_update_sr16(
         in, (s16)accm, false, false, dspint_is_over_s32(dspint_get_long_acc(in, dreg)));
}

/* XORC $acD.m
 * 0011 000d 1xxx xxxx
 * Logic XOR (exclusive or) middle part of accumulator $acD.m with $ac(1-D).m
 * x = extension (7 bits!!)
 *
 * flags out: --xx xx00 */
void dspint_xorc(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state = in->state;
   const u8 dreg = (opc >> 8) & 0x1;
   const u16 accm = state->r.ac[dreg].part.m ^ state->r.ac[1 - dreg].part.m;

   dspint_zero_write_back_log_preserve_acc(in, dreg);

   state->r.ac[dreg].part.m = accm;
   dspint_update_sr16(
         in, (s16)accm, false, false, dspint_is_over_s32(dspint_get_long_acc(in, dreg)));
}

/* NOT $acD.m
 * 0011 001d 1xxx xxxx
 * Invert all bits in dest reg, aka xor with 0xffff
 * x = extension (7 bits!!)
 *
 * flags out: --xx xx00 */
void dspint_notc(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state = in->state;
   const u8 dreg = (opc >> 8) & 0x1;
   const u16 accm = state->r.ac[dreg].part.m ^ 0xffff;

   dspint_zero_write_back_log_preserve_acc(in, dreg);

   state->r.ac[dreg].part.m = accm;
   dspint_update_sr16(
         in, (s16)accm, false, false, dspint_is_over_s32(dspint_get_long_acc(in, dreg)));
}

/* XORI $acD.m, #I
 * 0000 001d 0010 0000
 * iiii iiii iiii iiii
 * Logic exclusive or (XOR) of accumulator mid part $acD.m with
 * immediate value I.
 *
 * flags out: --xx xx00 */
void dspint_xori(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state = in->state;
   const u8 reg = (opc >> 8) & 0x1;
   const u16 imm = sdsp_fetch(state);

   state->r.ac[reg].part.m ^= imm;

   dspint_update_sr16(in, (s16)state->r.ac[reg].part.m, false, false,
         dspint_is_over_s32(dspint_get_long_acc(in, reg)));
}

/* ANDI $acD.m, #I
 * 0000 001d 0100 0000
 * iiii iiii iiii iiii
 * Logic AND of accumulator mid part $acD.m with immediate value I.
 *
 * flags out: --xx xx00 */
void dspint_andi(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state = in->state;
   const u8 reg = (opc >> 8) & 0x1;
   const u16 imm = sdsp_fetch(state);

   state->r.ac[reg].part.m &= imm;

   dspint_update_sr16(in, (s16)state->r.ac[reg].part.m, false, false,
         dspint_is_over_s32(dspint_get_long_acc(in, reg)));
}

/* ORI $acD.m, #I
 * 0000 001d 0110 0000
 * iiii iiii iiii iiii
 * Logic OR of accumulator mid part $acD.m with immediate value I.
 *
 * flags out: --xx xx00 */
void dspint_ori(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state = in->state;
   const u8 reg = (opc >> 8) & 0x1;
   const u16 imm = sdsp_fetch(state);

   state->r.ac[reg].part.m |= imm;

   dspint_update_sr16(in, (s16)state->r.ac[reg].part.m, false, false,
         dspint_is_over_s32(dspint_get_long_acc(in, reg)));
}

/* ---- */

/* ADDR $acD.M, $axS.L
 * 0100 0ssd xxxx xxxx
 * Adds register $axS.L to accumulator $acD.M register.
 *
 * flags out: x-xx xxxx */
void dspint_addr(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state = in->state;
   const u8 dreg = (opc >> 8) & 0x1;
   const u8 sreg = ((opc >> 9) & 0x3) + DSP_REG_AXL0;

   const s64 acc = dspint_get_long_acc(in, dreg);
   s64 ax = 0;

   s64 res;

   switch (sreg)
   {
      case DSP_REG_AXL0:
      case DSP_REG_AXL1:
         ax = (s16)(state->r.ax[sreg - DSP_REG_AXL0].part.l);
         break;
      case DSP_REG_AXH0:
      case DSP_REG_AXH1:
         ax = (s16)(state->r.ax[sreg - DSP_REG_AXH0].part.h);
         break;
      default:
         ax = 0;
         break;
   }

   ax = dspint_shl(ax, 16);
   res = acc + ax;

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, dreg, res);
   dspint_update_sr64_add(in, acc, ax, dspint_get_long_acc(in, dreg));
}

/* ADDAX $acD, $axS
 * 0100 10sd xxxx xxxx
 * Adds secondary accumulator $axS to accumulator register $acD.
 *
 * flags out: x-xx xxxx */
void dspint_addax(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 8) & 0x1;
   const u8 sreg = (opc >> 9) & 0x1;

   const s64 acc = dspint_get_long_acc(in, dreg);
   const s64 ax = dspint_get_long_acx(in, sreg);
   const s64 res = acc + ax;

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, dreg, res);
   dspint_update_sr64_add(in, acc, ax, dspint_get_long_acc(in, dreg));
}

/* ADD $acD, $ac(1-D)
 * 0100 110d xxxx xxxx
 * Adds accumulator $ac(1-D) to accumulator register $acD.
 *
 * flags out: x-xx xxxx */
void dspint_add(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 8) & 0x1;

   const s64 acc0 = dspint_get_long_acc(in, dreg);
   const s64 acc1 = dspint_get_long_acc(in, 1 - dreg);
   const s64 res = acc0 + acc1;

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, dreg, res);
   dspint_update_sr64_add(in, acc0, acc1, dspint_get_long_acc(in, dreg));
}

/* ADDP $acD
 * 0100 111d xxxx xxxx
 * Adds product register to accumulator register.
 *
 * flags out: x-xx xxxx */
void dspint_addp(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 8) & 0x1;

   const s64 acc = dspint_get_long_acc(in, dreg);
   const s64 prod = dspint_get_long_product(in);
   const s64 res = acc + prod;

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, dreg, res);
   dspint_update_sr64_add(in, acc, prod, dspint_get_long_acc(in, dreg));
}

/* ADDAXL $acD, $axS.l
 * 0111 00sd xxxx xxxx
 * Adds secondary accumulator $axS.l to accumulator register $acD.
 * should be unsigned values!!
 *
 * flags out: x-xx xxxx */
void dspint_addaxl(dsp_interpreter_t *in, u16 opc)
{
   const u8 sreg = (opc >> 9) & 0x1;
   const u8 dreg = (opc >> 8) & 0x1;

   const u64 acc = dspint_get_long_acc(in, dreg);
   const u16 acx = (u16)(dspint_get_ax_low(in, sreg));
   const u64 res = acc + acx;

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, dreg, (s64)res);
   dspint_update_sr64_add(in, acc, acx, dspint_get_long_acc(in, dreg));
}

/* ADDI $acD, #I
 * 0000 001d 0000 0000
 * iiii iiii iiii iiii
 * Adds immediate (16-bit sign extended) to mid accumulator $acD.hm.
 *
 * flags out: x-xx xxxx */
void dspint_addi(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state = in->state;
   const u8 areg = (opc >> 8) & 0x1;

   const s64 acc = dspint_get_long_acc(in, areg);
   s64 imm = (s16)(sdsp_fetch(state));
   s64 res;

   imm = dspint_shl(imm, 16);
   res = acc + imm;

   dspint_set_long_acc(in, areg, res);
   dspint_update_sr64_add(in, acc, imm, dspint_get_long_acc(in, areg));
}

/* ADDIS $acD, #I
 * 0000 010d iiii iiii
 * Adds short immediate (8-bit sign extended) to mid accumulator $acD.hm.
 *
 * flags out: x-xx xxxx */
void dspint_addis(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 8) & 0x1;

   const s64 acc = dspint_get_long_acc(in, dreg);
   s64 imm = (s8)opc;
   s64 res;

   imm = dspint_shl(imm, 16);
   res = acc + imm;

   dspint_set_long_acc(in, dreg, res);
   dspint_update_sr64_add(in, acc, imm, dspint_get_long_acc(in, dreg));
}

/* INCM $acsD
 * 0111 010d xxxx xxxx
 * Increment 24-bit mid-accumulator $acsD.
 *
 * flags out: x-xx xxxx */
void dspint_incm(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 8) & 0x1;

   const s64 sub = 0x10000;
   const s64 acc = dspint_get_long_acc(in, dreg);
   const s64 res = acc + sub;

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, dreg, res);
   dspint_update_sr64_add(in, acc, sub, dspint_get_long_acc(in, dreg));
}

/* INC $acD
 * 0111 011d xxxx xxxx
 * Increment accumulator $acD.
 *
 * flags out: x-xx xxxx */
void dspint_inc(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 8) & 0x1;

   const s64 acc = dspint_get_long_acc(in, dreg);
   const s64 res = acc + 1;

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, dreg, res);
   dspint_update_sr64_add(in, acc, 1, dspint_get_long_acc(in, dreg));
}

/* ---- */

/* SUBR $acD.M, $axS.L
 * 0101 0ssd xxxx xxxx
 * Subtracts register $axS.L from accumulator $acD.M register.
 *
 * flags out: x-xx xxxx */
void dspint_subr(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state = in->state;
   const u8 dreg = (opc >> 8) & 0x1;
   const u8 sreg = ((opc >> 9) & 0x3) + DSP_REG_AXL0;

   const s64 acc = dspint_get_long_acc(in, dreg);
   s64 ax = 0;

   s64 res;

   switch (sreg)
   {
      case DSP_REG_AXL0:
      case DSP_REG_AXL1:
         ax = (s16)(state->r.ax[sreg - DSP_REG_AXL0].part.l);
         break;
      case DSP_REG_AXH0:
      case DSP_REG_AXH1:
         ax = (s16)(state->r.ax[sreg - DSP_REG_AXH0].part.h);
         break;
      default:
         ax = 0;
         break;
   }

   ax = dspint_shl(ax, 16);
   res = acc - ax;

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, dreg, res);
   dspint_update_sr64_sub(in, acc, ax, dspint_get_long_acc(in, dreg));
}

/* SUBAX $acD, $axS
 * 0101 10sd xxxx xxxx
 * Subtracts secondary accumulator $axS from accumulator register $acD.
 *
 * flags out: x-xx xxxx */
void dspint_subax(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 8) & 0x1;
   const u8 sreg = (opc >> 9) & 0x1;

   const s64 acc = dspint_get_long_acc(in, dreg);
   const s64 acx = dspint_get_long_acx(in, sreg);
   const s64 res = acc - acx;

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, dreg, res);
   dspint_update_sr64_sub(in, acc, acx, dspint_get_long_acc(in, dreg));
}

/* SUB $acD, $ac(1-D)
 * 0101 110d xxxx xxxx
 * Subtracts accumulator $ac(1-D) from accumulator register $acD.
 *
 * flags out: x-xx xxxx */
void dspint_sub(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 8) & 0x1;

   const s64 acc1 = dspint_get_long_acc(in, dreg);
   const s64 acc2 = dspint_get_long_acc(in, 1 - dreg);
   const s64 res = acc1 - acc2;

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, dreg, res);
   dspint_update_sr64_sub(in, acc1, acc2, dspint_get_long_acc(in, dreg));
}

/* SUBP $acD
 * 0101 111d xxxx xxxx
 * Subtracts product register from accumulator register.
 *
 * flags out: x-xx xxxx */
void dspint_subp(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 8) & 0x1;

   const s64 acc = dspint_get_long_acc(in, dreg);
   const s64 prod = dspint_get_long_product(in);
   const s64 res = acc - prod;

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, dreg, res);
   dspint_update_sr64_sub(in, acc, prod, dspint_get_long_acc(in, dreg));
}

/* DECM $acsD
 * 0111 100d xxxx xxxx
 * Decrement 24-bit mid-accumulator $acsD.
 *
 * flags out: x-xx xxxx */
void dspint_decm(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 8) & 0x01;

   const s64 sub = 0x10000;
   const s64 acc = dspint_get_long_acc(in, dreg);
   const s64 res = acc - sub;

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, dreg, res);
   dspint_update_sr64_sub(in, acc, sub, dspint_get_long_acc(in, dreg));
}

/* DEC $acD
 * 0111 101d xxxx xxxx
 * Decrement accumulator $acD.
 *
 * flags out: x-xx xxxx */
void dspint_dec(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 8) & 0x01;

   const s64 acc = dspint_get_long_acc(in, dreg);
   const s64 res = acc - 1;

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, dreg, res);
   dspint_update_sr64_sub(in, acc, 1, dspint_get_long_acc(in, dreg));
}

/* ---- */

/* NEG $acD
 * 0111 110d xxxx xxxx
 * Negate accumulator $acD.
 *
 * flags out: x-xx xxxx
 *
 * The carry flag is set only if $acD was zero.
 * The overflow flag is set only if $acD was 0x8000000000 (the minimum value),
 * as -INT_MIN is INT_MIN in two's complement. In both of these cases,
 * the value of $acD after the operation is the same as it was before. */
void dspint_neg(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 8) & 0x1;

   const s64 acc = dspint_get_long_acc(in, dreg);
   const s64 res = 0 - acc;

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, dreg, res);
   dspint_update_sr64_sub(in, 0, acc, dspint_get_long_acc(in, dreg));
}

/* ABS  $acD
 * 1010 d001 xxxx xxxx
 * absolute value of $acD
 *
 * flags out: --xx xx00 */
void dspint_abs(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 11) & 0x1;

   s64 acc = dspint_get_long_acc(in, dreg);

   if (acc < 0)
      acc = 0 - acc;

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, dreg, acc);
   dspint_update_sr64(in, dspint_get_long_acc(in, dreg), false, false); /* TODO: Is this right? */
}
/* ---- */

/* MOVR $acD, $axS.R
 * 0110 0srd xxxx xxxx
 * Moves register $axS.R (sign extended) to middle accumulator $acD.hm.
 * Sets $acD.l to 0.
 *
 * flags out: --xx xx00 */
void dspint_movr(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state = in->state;
   const u8 areg = (opc >> 8) & 0x1;
   const u8 sreg = ((opc >> 9) & 0x3) + DSP_REG_AXL0;

   s64 ax = 0;

   switch (sreg)
   {
      case DSP_REG_AXL0:
      case DSP_REG_AXL1:
         ax = (s16)(state->r.ax[sreg - DSP_REG_AXL0].part.l);
         break;
      case DSP_REG_AXH0:
      case DSP_REG_AXH1:
         ax = (s16)(state->r.ax[sreg - DSP_REG_AXH0].part.h);
         break;
      default:
         ax = 0;
         break;
   }
   ax = dspint_shl(ax, 16);

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, areg, ax);
   dspint_update_sr64(in, ax, false, false);
}

/* MOVAX $acD, $axS
 * 0110 10sd xxxx xxxx
 * Moves secondary accumulator $axS to accumulator $acD.
 *
 * flags out: --xx xx00 */
void dspint_movax(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 8) & 0x1;
   const u8 sreg = (opc >> 9) & 0x1;

   const s64 acx = dspint_get_long_acx(in, sreg);

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, dreg, acx);
   dspint_update_sr64(in, acx, false, false);
}

/* MOV $acD, $ac(1-D)
 * 0110 110d xxxx xxxx
 * Moves accumulator $ac(1-D) to accumulator $acD.
 *
 * flags out: --x0 xx00 */
void dspint_mov(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 8) & 0x1;
   const u64 acc = dspint_get_long_acc(in, 1 - dreg);

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, dreg, acc);
   dspint_update_sr64(in, acc, false, false);
}

/* ---- */

/* LSL16 $acR
 * 1111 000r xxxx xxxx
 * Logically shifts left accumulator $acR by 16.
 *
 * flags out: --xx xx00 */
void dspint_lsl16(dsp_interpreter_t *in, u16 opc)
{
   const u8 areg = (opc >> 8) & 0x1;

   s64 acc = dspint_get_long_acc(in, areg);

   acc = dspint_shl(acc, 16);

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, areg, acc);
   dspint_update_sr64(in, dspint_get_long_acc(in, areg), false, false);
}

/* LSR16 $acR
 * 1111 010r xxxx xxxx
 * Logically shifts right accumulator $acR by 16.
 *
 * flags out: --xx xx00 */
void dspint_lsr16(dsp_interpreter_t *in, u16 opc)
{
   const u8 areg = (opc >> 8) & 0x1;

   u64 acc = dspint_get_long_acc(in, areg);

   /* Lop off the extraneous sign extension our 64-bit fake accum causes */
   acc &= UINT64_C(0x000000FFFFFFFFFF);
   acc >>= 16;

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, areg, (s64)acc);
   dspint_update_sr64(in, dspint_get_long_acc(in, areg), false, false);
}

/* ASR16 $acR
 * 1001 r001 xxxx xxxx
 * Arithmetically shifts right accumulator $acR by 16.
 *
 * flags out: --xx xx00 */
void dspint_asr16(dsp_interpreter_t *in, u16 opc)
{
   const u8 areg = (opc >> 11) & 0x1;

   s64 acc = dspint_get_long_acc(in, areg);

   acc >>= 16;

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, areg, acc);
   dspint_update_sr64(in, dspint_get_long_acc(in, areg), false, false);
}

/* LSL $acR, #I
 * 0001 010r 00ii iiii
 * Logically shifts left accumulator $acR by number specified by value I.
 *
 * flags out: --xx xx00 */
void dspint_lsl(dsp_interpreter_t *in, u16 opc)
{
   const u8 rreg = (opc >> 8) & 0x01;
   const u16 shift = opc & 0x3f;
   u64 acc = dspint_get_long_acc(in, rreg);

   acc = dspint_shl(acc, shift);

   dspint_set_long_acc(in, rreg, acc);
   dspint_update_sr64(in, dspint_get_long_acc(in, rreg), false, false);
}

/* LSR $acR, #I
 * 0001 010r 01ii iiii
 * Logically shifts right accumulator $acR by number specified by value
 * calculated by negating sign extended bits 0-6.
 *
 * flags out: --xx xx00 */
void dspint_lsr(dsp_interpreter_t *in, u16 opc)
{
   const u8 rreg = (opc >> 8) & 0x01;
   u16 shift;
   u64 acc = dspint_get_long_acc(in, rreg);

   /* Lop off the extraneous sign extension our 64-bit fake accum causes */
   acc &= UINT64_C(0x000000FFFFFFFFFF);

   if ((opc & 0x3f) == 0)
      shift = 0;
   else
      shift = 0x40 - (opc & 0x3f);

   acc >>= shift;

   dspint_set_long_acc(in, rreg, (s64)acc);
   dspint_update_sr64(in, dspint_get_long_acc(in, rreg), false, false);
}

/* ASL $acR, #I
 * 0001 010r 10ii iiii
 * Logically shifts left accumulator $acR by number specified by value I.
 *
 * flags out: --xx xx00 */
void dspint_asl(dsp_interpreter_t *in, u16 opc)
{
   const u8 rreg = (opc >> 8) & 0x01;
   const u16 shift = opc & 0x3f;
   u64 acc = dspint_get_long_acc(in, rreg);

   acc = dspint_shl(acc, shift);

   dspint_set_long_acc(in, rreg, acc);
   dspint_update_sr64(in, dspint_get_long_acc(in, rreg), false, false);
}

/* ASR $acR, #I
 * 0001 010r 11ii iiii
 * Arithmetically shifts right accumulator $acR by number specified by
 * value calculated by negating sign extended bits 0-6.
 *
 * flags out: --xx xx00 */
void dspint_asr(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 8) & 0x01;
   u16 shift;

   s64 acc;

   if ((opc & 0x3f) == 0)
      shift = 0;
   else
      shift = 0x40 - (opc & 0x3f);

   /* arithmetic shift */
   acc = dspint_get_long_acc(in, dreg);
   acc >>= shift;

   dspint_set_long_acc(in, dreg, acc);
   dspint_update_sr64(in, dspint_get_long_acc(in, dreg), false, false);
}

/* LSRN  (fixed parameters)
 * 0000 0010 1100 1010
 * Logically shifts right accumulator $ACC0 by lower 7-bit (signed) value in $AC1.M
 * (if value negative, becomes left shift).
 *
 * flags out: --xx xx00 */
void dspint_lsrn(dsp_interpreter_t *in, u16 opc)
{
   s16 shift;
   const u16 accm = (u16)(dspint_get_acc_mid(in, 1));
   u64 acc = dspint_get_long_acc(in, 0);

   (void)opc;
   acc &= UINT64_C(0x000000FFFFFFFFFF);

   shift = dspint_shift_count(accm);

   if (shift > 0)
   {
      acc >>= shift;
   }
   else if (shift < 0)
      acc = dspint_shl(acc, -shift);

   dspint_set_long_acc(in, 0, (s64)acc);
   dspint_update_sr64(in, dspint_get_long_acc(in, 0), false, false);
}

/* ASRN  (fixed parameters)
 * 0000 0010 1100 1011
 * Arithmetically shifts right accumulator $ACC0 by lower 7-bit (signed) value in $AC1.M
 * (if value negative, becomes left shift).
 *
 * flags out: --xx xx00 */
void dspint_asrn(dsp_interpreter_t *in, u16 opc)
{
   s16 shift;
   const u16 accm = (u16)(dspint_get_acc_mid(in, 1));
   s64 acc = dspint_get_long_acc(in, 0);

   (void)opc;
   shift = dspint_shift_count(accm);

   if (shift > 0)
   {
      acc >>= shift;
   }
   else if (shift < 0)
      acc = dspint_shl(acc, -shift);

   dspint_set_long_acc(in, 0, acc);
   dspint_update_sr64(in, dspint_get_long_acc(in, 0), false, false);
}

/* LSRNRX $acD, $axS.h
 * 0011 01sd 1xxx xxxx
 * Logically shifts left/right accumulator $ACC[D] by lower 7-bit (signed) value in $AX[S].H
 * x = extension (7 bits!!)
 *
 * flags out: --xx xx00 */
void dspint_lsrnrx(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state = in->state;
   const u8 dreg = (opc >> 8) & 0x1;
   const u8 sreg = (opc >> 9) & 0x1;

   s16 shift;
   const u16 axh = state->r.ax[sreg].part.h;
   u64 acc = dspint_get_long_acc(in, dreg);

   acc &= UINT64_C(0x000000FFFFFFFFFF);

   shift = dspint_shift_count(axh);

   if (shift > 0)
   {
      acc = dspint_shl(acc, shift);
   }
   else if (shift < 0)
      acc >>= -shift;

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, dreg, (s64)acc);
   dspint_update_sr64(in, dspint_get_long_acc(in, dreg), false, false);
}

/* ASRNRX $acD, $axS.h
 * 0011 10sd 1xxx xxxx
 * Arithmetically shifts left/right accumulator $ACC[D] by lower 7-bit (signed) value in $AX[S].H
 * x = extension (7 bits!!)
 *
 * flags out: --xx xx00 */
void dspint_asrnrx(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state = in->state;
   const u8 dreg = (opc >> 8) & 0x1;
   const u8 sreg = (opc >> 9) & 0x1;

   s16 shift;
   const u16 axh = state->r.ax[sreg].part.h;
   s64 acc = dspint_get_long_acc(in, dreg);

   shift = dspint_shift_count(axh);

   if (shift > 0)
   {
      acc = dspint_shl(acc, shift);
   }
   else if (shift < 0)
      acc >>= -shift;

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, dreg, acc);
   dspint_update_sr64(in, dspint_get_long_acc(in, dreg), false, false);
}

/* LSRNR  $acD
 * 0011 110d 1xxx xxxx
 * Logically shifts left/right accumulator $ACC[D] by lower 7-bit (signed) value in $AC[1-D].M
 * x = extension (7 bits!!)
 *
 * flags out: --xx xx00 */
void dspint_lsrnr(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 8) & 0x1;

   s16 shift;
   const u16 accm = (u16)(dspint_get_acc_mid(in, 1 - dreg));
   u64 acc = dspint_get_long_acc(in, dreg);

   acc &= UINT64_C(0x000000FFFFFFFFFF);

   shift = dspint_shift_count(accm);

   if (shift > 0)
      acc = dspint_shl(acc, shift);
   else if (shift < 0)
      acc >>= -shift;

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, dreg, (s64)acc);
   dspint_update_sr64(in, dspint_get_long_acc(in, dreg), false, false);
}

/* ASRNR  $acD
 * 0011 111d 1xxx xxxx
 * Arithmetically shift left/right accumulator $ACC[D] by lower 7-bit (signed) value in $AC[1-D].M
 * x = extension (7 bits!!)
 *
 * flags out: --xx xx00 */
void dspint_asrnr(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 8) & 0x1;

   s16 shift;
   const u16 accm = (u16)(dspint_get_acc_mid(in, 1 - dreg));
   s64 acc = dspint_get_long_acc(in, dreg);

   shift = dspint_shift_count(accm);

   if (shift > 0)
      acc = dspint_shl(acc, shift);
   else if (shift < 0)
      acc >>= -shift;

   dspint_zero_write_back_log(in);

   dspint_set_long_acc(in, dreg, acc);
   dspint_update_sr64(in, dspint_get_long_acc(in, dreg), false, false);
}
