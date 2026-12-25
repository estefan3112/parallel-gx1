/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Additional copyrights go to Duddie and Tratax (c) 2004 */

#include "Core/DSP/Jit/x64/DSPEmitter.h"

/* CLR $acR
 * 1000 r001 xxxx xxxx
 * Clears accumulator $acR
 *
 * flags out: --10 0100 */
void dspjit_clr(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 reg = (opc >> 11) & 0x1;

   /* set_long_acc(reg, 0); */
   common_x64_xor(emit, 32, common_x64_r(EAX), common_x64_r(EAX));
   dspjit_set_long_acc(jit, reg, EAX);
   /* update_sr64(0); */
   if (dspjit_flags_needed(jit))
      dspjit_update_sr64(jit, EAX, EDX);
}

/* CLRL $acR.l
 * 1111 110r xxxx xxxx
 * Clears (and rounds!) $acR.l - low 16 bits of accumulator $acR.
 *
 * flags out: --xx xx00 */
void dspjit_clrl(dsp_emitter_t *jit, u16 opc)
{
   u8 reg = (opc >> 8) & 0x1;

   /* s64 acc = round_long_acc(get_long_acc(reg)); */
   dspjit_get_long_acc(jit, reg, EAX);
   dspjit_round_long_acc(jit, EAX);
   /* set_long_acc(reg, acc); */
   dspjit_set_long_acc(jit, reg, EAX);
   /* update_sr64(acc); */
   if (dspjit_flags_needed(jit))
      dspjit_update_sr64(jit, EAX, EDX);
}

/* ---- */

/* ANDCF $acD.m, #I
 * 0000 001d 1100 0000
 * iiii iiii iiii iiii
 * Set logic zero (LZ) flag in status register $sr if result of logic AND of
 * accumulator mid part $acD.m with immediate value I is equal to I.
 *
 * flags out: -x-- ---- */
void dspjit_andcf(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;

   if (dspjit_flags_needed(jit))
   {
      const u8 reg = (opc >> 8) & 0x1;
      const u16 imm = sdsp_read_imem(jit->dsp, jit->compile_pc + 1);
      /* const u16 val = get_acc_mid(reg); */
      X64Reg val = RAX;
      x64_oparg_t sr_reg;
      x64_fixup_branch_t notLogicZero, exit;

      dspjit_get_acc_m(jit, reg, val, true);
      /* update_sr_logic_zero((val & imm) == imm);
       * if ((val & imm) == imm)
       *   r.sr |= SR_LOGIC_ZERO;
       * else
       *   r.sr &= ~SR_LOGIC_ZERO; */
      sr_reg = dsprc_get(gpr, DSP_REG_SR, true);
      common_x64_and(emit, 16, common_x64_r(val), common_x64_imm16(imm));
      common_x64_cmp(emit, 16, common_x64_r(val), common_x64_imm16(imm));
      notLogicZero = common_x64_j_cc(emit, CC_NE, X64_JUMP_SHORT);
      common_x64_or(emit, 16, sr_reg, common_x64_imm16(SR_LOGIC_ZERO));
      exit = common_x64_j(emit, X64_JUMP_SHORT);
      common_x64_set_jump_target(emit, notLogicZero);
      common_x64_and(emit, 16, sr_reg, common_x64_imm16(~SR_LOGIC_ZERO));
      common_x64_set_jump_target(emit, exit);
      dsprc_put(gpr, DSP_REG_SR, true);
   }
}

/* ANDF $acD.m, #I
 * 0000 001d 1010 0000
 * iiii iiii iiii iiii
 * Set logic zero (LZ) flag in status register $sr if result of logical AND
 * operation of accumulator mid part $acD.m with immediate value I is equal
 * to immediate value 0.
 *
 * flags out: -x-- ---- */
void dspjit_andf(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;

   if (dspjit_flags_needed(jit))
   {
      const u8 reg = (opc >> 8) & 0x1;
      const u16 imm = sdsp_read_imem(jit->dsp, jit->compile_pc + 1);
      /* const u16 val = get_acc_mid(reg); */
      X64Reg val = RAX;
      x64_oparg_t sr_reg;
      x64_fixup_branch_t notLogicZero, exit;

      dspjit_get_acc_m(jit, reg, val, true);
      /* update_sr_logic_zero((val & imm) == 0);
       * if ((val & imm) == 0)
       *   r.sr |= SR_LOGIC_ZERO;
       * else
       *   r.sr &= ~SR_LOGIC_ZERO; */
      sr_reg = dsprc_get(gpr, DSP_REG_SR, true);
      common_x64_test(emit, 16, common_x64_r(val), common_x64_imm16(imm));
      notLogicZero = common_x64_j_cc(emit, CC_NE, X64_JUMP_SHORT);
      common_x64_or(emit, 16, sr_reg, common_x64_imm16(SR_LOGIC_ZERO));
      exit = common_x64_j(emit, X64_JUMP_SHORT);
      common_x64_set_jump_target(emit, notLogicZero);
      common_x64_and(emit, 16, sr_reg, common_x64_imm16(~SR_LOGIC_ZERO));
      common_x64_set_jump_target(emit, exit);
      dsprc_put(gpr, DSP_REG_SR, true);
   }
}

/* ---- */

/* TST
 * 1011 r001 xxxx xxxx
 * Test accumulator $acR.
 *
 * flags out: --xx xx00 */
void dspjit_tst(dsp_emitter_t *jit, u16 opc)
{
   if (dspjit_flags_needed(jit))
   {
      u8 reg = (opc >> 11) & 0x1;

      /* s64 acc = get_long_acc(reg); */
      dspjit_get_long_acc(jit, reg, EAX);
      /* update_sr64(acc); */
      dspjit_update_sr64(jit, EAX, EDX);
   }
}

/* TSTAXH $axR.h
 * 1000 011r xxxx xxxx
 * Test high part of secondary accumulator $axR.h.
 *
 * flags out: --x0 xx00 */
void dspjit_tstaxh(dsp_emitter_t *jit, u16 opc)
{
   if (dspjit_flags_needed(jit))
   {
      u8 reg = (opc >> 8) & 0x1;

      /* s16 val = get_ax_h(reg); */
      dspjit_get_ax_h(jit, reg, EAX);
      /* update_sr16(val); */
      dspjit_update_sr16(jit, EAX, EDX);
   }
}

/* ---- */

/* CMP
 * 1000 0010 xxxx xxxx
 * Compares accumulator $ac0 with accumulator $ac1.
 *
 * flags out: x-xx xxxx */
void dspjit_cmp(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;

   (void)opc;
   if (dspjit_flags_needed(jit))
   {
      /* const s64 acc0 = get_long_acc(0); */
      X64Reg acc0 = RAX;
      X64Reg acc1, res, tmp1;

      dspjit_get_long_acc(jit, 0, acc0);
      /* const s64 acc1 = get_long_acc(1); */
      acc1 = RDX;
      dspjit_get_long_acc(jit, 1, acc1);
      /* s64 res = convert_long_acc(acc0 - acc1); */
      res = RCX;
      common_x64_mov(emit, 64, common_x64_r(res), common_x64_r(acc0));
      common_x64_sub(emit, 64, common_x64_r(res), common_x64_r(acc1));
      dspjit_convert_long_acc(jit, RCX);

      /* update_sr64_sub(acc0, acc1, res); */
      tmp1 = dsprc_get_xreg(gpr);
      dspjit_update_sr64_sub(jit, acc0, acc1, res, tmp1);
      dsprc_put_xreg(gpr, tmp1);
   }
}

/* CMPAXH $acS, $axR.h
 * 110r s001 xxxx xxxx
 * Compares accumulator $acS with high part of secondary accumulator $axR.h.
 *
 * flags out: x-xx xxxx */
void dspjit_cmpaxh(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;

   if (dspjit_flags_needed(jit))
   {
      u8 rreg = ((opc >> 12) & 0x1);
      u8 sreg = (opc >> 11) & 0x1;

      /* const s64 acc = get_long_acc(sreg); */
      X64Reg acc = RAX;
      X64Reg ax, res, tmp1;

      dspjit_get_long_acc(jit, sreg, acc);
      /* s64 ax = get_ax_high(rreg); */
      ax = RDX;
      dspjit_get_ax_h(jit, rreg, ax);
      /* ax <<= 16; */
      common_x64_shl(emit, 64, common_x64_r(ax), common_x64_imm8(16));
      /* const s64 res = convert_long_acc(acc - ax); */
      res = RCX;
      common_x64_mov(emit, 64, common_x64_r(res), common_x64_r(acc));
      common_x64_sub(emit, 64, common_x64_r(res), common_x64_r(ax));
      dspjit_convert_long_acc(jit, res);
      /* update_sr64_sub(acc, ax, res); */
      tmp1 = dsprc_get_xreg(gpr);
      dspjit_update_sr64_sub(jit, acc, ax, res, tmp1);
      dsprc_put_xreg(gpr, tmp1);
   }
}

/* CMPI $acD, #I
 * 0000 001d 1000 0000
 * iiii iiii iiii iiii
 * Compares accumulator with immediate. Comparison is executed
 * by subtracting the immediate (16-bit sign extended) from mid accumulator
 * $acD.hm and computing flags based on whole accumulator $acD.
 *
 * flags out: x-xx xxxx */
void dspjit_cmpi(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;

   if (dspjit_flags_needed(jit))
   {
      const u8 reg = (opc >> 8) & 0x1;
      /* const s64 val = get_long_acc(reg); */
      X64Reg val = RAX;
      X64Reg imm_reg;
      s64 imm;
      X64Reg res, tmp1;

      dspjit_get_long_acc(jit, reg, val);
      /* Immediate is considered to be at M level in the 40-bit accumulator.
       * s64 imm = static_cast<s16>(state.FetchInstruction());
       * imm <<= 16; */
      imm_reg = RDX;
      imm = (s16)(sdsp_read_imem(jit->dsp, jit->compile_pc + 1));
      imm *= 65536;
      common_x64_mov(emit, 64, common_x64_r(imm_reg), common_x64_imm64(imm));
      /* const s64 res = convert_long_acc(val - imm); */
      res = RCX;
      common_x64_mov(emit, 64, common_x64_r(res), common_x64_r(val));
      common_x64_sub(emit, 64, common_x64_r(res), common_x64_r(imm_reg));
      dspjit_convert_long_acc(jit, res);
      /* update_sr64_sub(val, imm, res); */
      tmp1 = dsprc_get_xreg(gpr);
      dspjit_update_sr64_sub(jit, val, imm_reg, res, tmp1);
      dsprc_put_xreg(gpr, tmp1);
   }
}

/* CMPIS $acD, #I
 * 0000 011d iiii iiii
 * Compares accumulator with short immediate. Comparison is executed
 * by subtracting the short immediate (8-bit sign extended) from mid accumulator
 * $acD.hm and computing flags based on whole accumulator $acD.
 *
 * flags out: x-xx xxxx */
void dspjit_cmpis(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;

   if (dspjit_flags_needed(jit))
   {
      u8 areg = (opc >> 8) & 0x1;
      /* const s64 acc = get_long_acc(areg); */
      X64Reg acc = RAX;
      X64Reg imm_reg;
      s64 imm = (s8)(opc);
      X64Reg res, tmp1;

      dspjit_get_long_acc(jit, areg, acc);
      /* s64 imm = static_cast<s8>(opc);
       * imm <<= 16; */
      imm_reg = RDX;
      imm *= 65536;
      common_x64_mov(emit, 64, common_x64_r(imm_reg), common_x64_imm64(imm));
      /* const s64 res = convert_long_acc(acc - imm); */
      res = RCX;
      common_x64_mov(emit, 64, common_x64_r(res), common_x64_r(acc));
      common_x64_sub(emit, 64, common_x64_r(res), common_x64_r(imm_reg));
      dspjit_convert_long_acc(jit, res);
      /* update_sr64_sub(acc, imm, res); */
      tmp1 = dsprc_get_xreg(gpr);
      dspjit_update_sr64_sub(jit, acc, imm_reg, res, tmp1);
      dsprc_put_xreg(gpr, tmp1);
   }
}

/* ---- */

/* XORR $acD.m, $axS.h
 * 0011 00sd 0xxx xxxx
 * Logic XOR (exclusive or) middle part of accumulator $acD.m with
 * high part of secondary accumulator $axS.h.
 * x = extension (7 bits!!)
 *
 * flags out: --xx xx00 */
void dspjit_xorr(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 dreg = (opc >> 8) & 0x1;
   u8 sreg = (opc >> 9) & 0x1;
   /* u16 accm = r.acm[dreg] ^ r.axh[sreg]; */
   X64Reg accm = RAX;

   dspjit_get_acc_m(jit, dreg, accm, true);
   dspjit_get_ax_h(jit, sreg, RDX);
   common_x64_xor(emit, 64, common_x64_r(accm), common_x64_r(RDX));
   /* r.acm[dreg] = accm; */
   dspjit_set_acc_m(jit, dreg, common_x64_r(accm));
   /* update_sr16((s16)accm, false, false, is_over_s32(get_long_acc(dreg))); */
   if (dspjit_flags_needed(jit))
   {
      X64Reg acc_full = RCX;

      dspjit_get_long_acc(jit, dreg, acc_full);
      dspjit_update_sr16_over_s32(jit, accm, acc_full, RDX);
   }
}

/* ANDR $acD.m, $axS.h
 * 0011 01sd 0xxx xxxx
 * Logic AND middle part of accumulator $acD.m with high part of
 * secondary accumulator $axS.h.
 * x = extension (7 bits!!)
 *
 * flags out: --xx xx00 */
void dspjit_andr(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 dreg = (opc >> 8) & 0x1;
   u8 sreg = (opc >> 9) & 0x1;
   /* u16 accm = r.acm[dreg] & r.axh[sreg]; */
   X64Reg accm = RAX;

   dspjit_get_acc_m(jit, dreg, accm, true);
   dspjit_get_ax_h(jit, sreg, RDX);
   common_x64_and(emit, 64, common_x64_r(accm), common_x64_r(RDX));
   /* r.acm[dreg] = accm; */
   dspjit_set_acc_m(jit, dreg, common_x64_r(accm));
   /* update_sr16((s16)accm, false, false, is_over_s32(get_long_acc(dreg))); */
   if (dspjit_flags_needed(jit))
   {
      X64Reg acc_full = RCX;

      dspjit_get_long_acc(jit, dreg, acc_full);
      dspjit_update_sr16_over_s32(jit, accm, acc_full, RDX);
   }
}

/* ORR $acD.m, $axS.h
 * 0011 10sd 0xxx xxxx
 * Logic OR middle part of accumulator $acD.m with high part of
 * secondary accumulator $axS.h.
 * x = extension (7 bits!!)
 *
 * flags out: --xx xx00 */
void dspjit_orr(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 dreg = (opc >> 8) & 0x1;
   u8 sreg = (opc >> 9) & 0x1;
   /* u16 accm = r.acm[dreg] | r.axh[sreg]; */
   X64Reg accm = RAX;

   dspjit_get_acc_m(jit, dreg, accm, true);
   dspjit_get_ax_h(jit, sreg, RDX);
   common_x64_or(emit, 64, common_x64_r(accm), common_x64_r(RDX));
   /* r.acm[dreg] = accm; */
   dspjit_set_acc_m(jit, dreg, common_x64_r(accm));
   /* update_sr16((s16)accm, false, false, is_over_s32(get_long_acc(dreg))); */
   if (dspjit_flags_needed(jit))
   {
      X64Reg acc_full = RCX;

      dspjit_get_long_acc(jit, dreg, acc_full);
      dspjit_update_sr16_over_s32(jit, accm, acc_full, RDX);
   }
}

/* ANDC $acD.m, $ac(1-D).m
 * 0011 110d 0xxx xxxx
 * Logic AND middle part of accumulator $acD.m with middle part of
 * accumulator $ac(1-D).m
 * x = extension (7 bits!!)
 *
 * flags out: --xx xx00 */
void dspjit_andc(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 dreg = (opc >> 8) & 0x1;
   /* u16 accm = r.acm[dreg] & r.acm[1 - dreg]; */
   X64Reg accm = RAX;

   dspjit_get_acc_m(jit, dreg, accm, true);
   dspjit_get_acc_m(jit, 1 - dreg, RDX, true);
   common_x64_and(emit, 64, common_x64_r(accm), common_x64_r(RDX));
   /* r.acm[dreg] = accm; */
   dspjit_set_acc_m(jit, dreg, common_x64_r(accm));
   /* update_sr16((s16)accm, false, false, is_over_s32(get_long_acc(dreg))); */
   if (dspjit_flags_needed(jit))
   {
      X64Reg acc_full = RCX;

      dspjit_get_long_acc(jit, dreg, acc_full);
      dspjit_update_sr16_over_s32(jit, accm, acc_full, RDX);
   }
}

/* ORC $acD.m, $ac(1-D).m
 * 0011 111d 0xxx xxxx
 * Logic OR middle part of accumulator $acD.m with middle part of
 * accumulator $ac(1-D).m.
 * x = extension (7 bits!!)
 *
 * flags out: --xx xx00 */
void dspjit_orc(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 dreg = (opc >> 8) & 0x1;
   /* u16 accm = r.acm[dreg] | r.acm[1 - dreg]; */
   X64Reg accm = RAX;

   dspjit_get_acc_m(jit, dreg, accm, true);
   dspjit_get_acc_m(jit, 1 - dreg, RDX, true);
   common_x64_or(emit, 64, common_x64_r(accm), common_x64_r(RDX));
   /* r.acm[dreg] = accm; */
   dspjit_set_acc_m(jit, dreg, common_x64_r(accm));
   /* update_sr16((s16)accm, false, false, is_over_s32(get_long_acc(dreg))); */
   if (dspjit_flags_needed(jit))
   {
      X64Reg acc_full = RCX;

      dspjit_get_long_acc(jit, dreg, acc_full);
      dspjit_update_sr16_over_s32(jit, accm, acc_full, RDX);
   }
}

/* XORC $acD.m
 * 0011 000d 1xxx xxxx
 * Logic XOR (exclusive or) middle part of accumulator $acD.m with $ac(1-D).m
 * x = extension (7 bits!!)
 *
 * flags out: --xx xx00 */
void dspjit_xorc(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 dreg = (opc >> 8) & 0x1;
   /* u16 accm = r.acm[dreg] ^ r.acm[1 - dreg]; */
   X64Reg accm = RAX;

   dspjit_get_acc_m(jit, dreg, accm, true);
   dspjit_get_acc_m(jit, 1 - dreg, RDX, true);
   common_x64_xor(emit, 64, common_x64_r(accm), common_x64_r(RDX));
   /* r.acm[dreg] = accm; */
   dspjit_set_acc_m(jit, dreg, common_x64_r(accm));
   /* update_sr16((s16)accm, false, false, is_over_s32(get_long_acc(dreg))); */
   if (dspjit_flags_needed(jit))
   {
      X64Reg acc_full = RCX;

      dspjit_get_long_acc(jit, dreg, acc_full);
      dspjit_update_sr16_over_s32(jit, accm, acc_full, RDX);
   }
}

/* NOT $acD.m
 * 0011 001d 1xxx xxxx
 * Invert all bits in dest reg, aka xor with 0xffff
 * x = extension (7 bits!!)
 *
 * flags out: --xx xx00 */
void dspjit_notc(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 dreg = (opc >> 8) & 0x1;
   /* u16 accm = r.acm[dreg] ^ 0xffff; */
   X64Reg accm = RAX;

   dspjit_get_acc_m(jit, dreg, accm, true);
   common_x64_not(emit, 16, common_x64_r(accm));
   /* r.acm[dreg] = accm; */
   dspjit_set_acc_m(jit, dreg, common_x64_r(accm));
   /* update_sr16((s16)accm, false, false, is_over_s32(get_long_acc(dreg))); */
   if (dspjit_flags_needed(jit))
   {
      X64Reg acc_full = RCX;

      dspjit_get_long_acc(jit, dreg, acc_full);
      dspjit_update_sr16_over_s32(jit, accm, acc_full, RDX);
   }
}

/* XORI $acD.m, #I
 * 0000 001d 0010 0000
 * iiii iiii iiii iiii
 * Logic exclusive or (XOR) of accumulator mid part $acD.m with
 * immediate value I.
 *
 * flags out: --xx xx00 */
void dspjit_xori(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   const u8 reg = (opc >> 8) & 0x1;
   /* u16 imm = dsp_fetch_code(); */
   const u16 imm = sdsp_read_imem(jit->dsp, jit->compile_pc + 1);
   /* r.acm[reg] ^= imm; */
   X64Reg accm = RAX;

   dspjit_get_acc_m(jit, reg, accm, true);
   common_x64_xor(emit, 16, common_x64_r(accm), common_x64_imm16(imm));
   dspjit_set_acc_m(jit, reg, common_x64_r(accm));
   /* update_sr16((s16)r.acm[reg], false, false,
    * is_over_s32(get_long_acc(reg))); */
   if (dspjit_flags_needed(jit))
   {
      X64Reg acc_full = RCX;

      dspjit_get_long_acc(jit, reg, acc_full);
      dspjit_update_sr16_over_s32(jit, accm, acc_full, RDX);
   }
}

/* ANDI $acD.m, #I
 * 0000 001d 0100 0000
 * iiii iiii iiii iiii
 * Logic AND of accumulator mid part $acD.m with immediate value I.
 *
 * flags out: --xx xx00 */
void dspjit_andi(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   const u8 reg = (opc >> 8) & 0x1;
   /* u16 imm = dsp_fetch_code(); */
   const u16 imm = sdsp_read_imem(jit->dsp, jit->compile_pc + 1);
   /* r.acm[reg] &= imm; */
   X64Reg accm = RAX;

   dspjit_get_acc_m(jit, reg, accm, true);
   common_x64_and(emit, 16, common_x64_r(accm), common_x64_imm16(imm));
   dspjit_set_acc_m(jit, reg, common_x64_r(accm));
   /* update_sr16((s16)r.acm[reg], false, false,
    * is_over_s32(get_long_acc(reg))); */
   if (dspjit_flags_needed(jit))
   {
      X64Reg acc_full = RCX;

      dspjit_get_long_acc(jit, reg, acc_full);
      dspjit_update_sr16_over_s32(jit, accm, acc_full, RDX);
   }
}

/* ORI $acD.m, #I
 * 0000 001d 0110 0000
 * iiii iiii iiii iiii
 * Logic OR of accumulator mid part $acD.m with immediate value I.
 *
 * flags out: --xx xx00 */
void dspjit_ori(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   const u8 reg = (opc >> 8) & 0x1;
   /* u16 imm = dsp_fetch_code(); */
   const u16 imm = sdsp_read_imem(jit->dsp, jit->compile_pc + 1);
   /* r.acm[reg] |= imm; */
   X64Reg accm = RAX;

   dspjit_get_acc_m(jit, reg, accm, true);
   common_x64_or(emit, 16, common_x64_r(accm), common_x64_imm16(imm));
   dspjit_set_acc_m(jit, reg, common_x64_r(accm));
   /* update_sr16((s16)r.acm[reg], false, false,
    * is_over_s32(get_long_acc(reg))); */
   if (dspjit_flags_needed(jit))
   {
      X64Reg acc_full = RCX;

      dspjit_get_long_acc(jit, reg, acc_full);
      dspjit_update_sr16_over_s32(jit, accm, acc_full, RDX);
   }
}

/* ---- */

/* ADDR $acD.M, $axS.L
 * 0100 0ssd xxxx xxxx
 * Adds register $axS.L to accumulator $acD.M register.
 *
 * flags out: x-xx xxxx */
void dspjit_addr(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   u8 dreg = (opc >> 8) & 0x1;
   u8 sreg = ((opc >> 9) & 0x3) + DSP_REG_AXL0;

   /* const s64 acc = get_long_acc(dreg); */
   X64Reg acc = RAX;
   X64Reg ax, res;

   dspjit_get_long_acc(jit, dreg, acc);
   /* s64 ax = ...; */
   ax = RDX;
   dspjit_op_read_reg(jit, sreg, ax, DSPRC_EXTEND_SIGN);
   /* ax <<= 16; */
   common_x64_shl(emit, 64, common_x64_r(ax), common_x64_imm8(16));
   /* const s64 res = acc + ax; */
   res = RCX;
   common_x64_lea(emit, 64, res, common_x64_mreg_sum(acc, ax));
   /* set_long_acc(dreg, res); */
   dspjit_set_long_acc(jit, dreg, res);
   if (dspjit_flags_needed(jit))
   {
      X64Reg tmp1;

      /* update_sr64_add(acc, ax, get_long_acc(dreg)); */
      dspjit_get_long_acc(jit, dreg, res);
      tmp1 = dsprc_get_xreg(gpr);
      dspjit_update_sr64_add(jit, acc, ax, res, tmp1);
      dsprc_put_xreg(gpr, tmp1);
   }
}

/* ADDAX $acD, $axS
 * 0100 10sd xxxx xxxx
 * Adds secondary accumulator $axS to accumulator register $acD.
 *
 * flags out: x-xx xxxx */
void dspjit_addax(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   u8 dreg = (opc >> 8) & 0x1;
   u8 sreg = (opc >> 9) & 0x1;

   /* const s64 acc = get_long_acc(dreg); */
   X64Reg acc = RAX;
   X64Reg ax, res;

   dspjit_get_long_acc(jit, dreg, acc);
   /* const s64 ax = get_long_acx(sreg); */
   ax = RDX;
   dspjit_get_long_acx(jit, sreg, ax);
   /* const s64 res = acc + ax; */
   res = RCX;
   common_x64_lea(emit, 64, res, common_x64_mreg_sum(acc, ax));
   /* set_long_acc(dreg, res); */
   dspjit_set_long_acc(jit, dreg, res);
   if (dspjit_flags_needed(jit))
   {
      X64Reg tmp1;

      /* update_sr64_add(acc, ax, get_long_acc(dreg)); */
      dspjit_get_long_acc(jit, dreg, res);
      tmp1 = dsprc_get_xreg(gpr);
      dspjit_update_sr64_add(jit, acc, ax, res, tmp1);
      dsprc_put_xreg(gpr, tmp1);
   }
}

/* ADD $acD, $ac(1-D)
 * 0100 110d xxxx xxxx
 * Adds accumulator $ac(1-D) to accumulator register $acD.
 *
 * flags out: x-xx xxxx */
void dspjit_add(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   u8 dreg = (opc >> 8) & 0x1;

   /* const s64 acc0 = get_long_acc(dreg); */
   X64Reg acc0 = RAX;
   X64Reg acc1, res;

   dspjit_get_long_acc(jit, dreg, acc0);
   /* const s64 acc1 = get_long_acc(1 - dreg); */
   acc1 = RDX;
   dspjit_get_long_acc(jit, 1 - dreg, acc1);
   /* const s64 res = acc0 + acc1; */
   res = RCX;
   common_x64_lea(emit, 64, res, common_x64_mreg_sum(acc0, acc1));
   /* set_long_acc(dreg, res); */
   dspjit_set_long_acc(jit, dreg, res);
   if (dspjit_flags_needed(jit))
   {
      X64Reg tmp1;

      /* update_sr64_add(acc0, acc1, get_long_acc(dreg)); */
      dspjit_get_long_acc(jit, dreg, res);
      tmp1 = dsprc_get_xreg(gpr);
      dspjit_update_sr64_add(jit, acc0, acc1, res, tmp1);
      dsprc_put_xreg(gpr, tmp1);
   }
}

/* ADDP $acD
 * 0100 111d xxxx xxxx
 * Adds product register to accumulator register.
 *
 * flags out: x-xx xxxx */
void dspjit_addp(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   u8 dreg = (opc >> 8) & 0x1;

   /* const s64 acc = get_long_acc(dreg); */
   X64Reg acc = RAX;
   X64Reg prod, res;

   dspjit_get_long_acc(jit, dreg, acc);
   /* const s64 prod = get_long_product(); */
   prod = RDX;
   dspjit_get_long_prod(jit, prod);
   /* const s64 res = acc + prod; */
   res = RCX;
   common_x64_lea(emit, 64, res, common_x64_mreg_sum(acc, prod));
   /* set_long_acc(dreg, res); */
   dspjit_set_long_acc(jit, dreg, res);
   if (dspjit_flags_needed(jit))
   {
      X64Reg tmp1;

      /* update_sr64_add(acc, prod, get_long_acc(dreg)); */
      dspjit_get_long_acc(jit, dreg, res);
      tmp1 = dsprc_get_xreg(gpr);
      dspjit_update_sr64_add(jit, acc, prod, res, tmp1);
      dsprc_put_xreg(gpr, tmp1);
   }
}

/* ADDAXL $acD, $axS.l
 * 0111 00sd xxxx xxxx
 * Adds secondary accumulator $axS.l to accumulator register $acD.
 * should be unsigned values!!
 *
 * flags out: x-xx xxxx */
void dspjit_addaxl(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   u8 sreg = (opc >> 9) & 0x1;
   u8 dreg = (opc >> 8) & 0x1;

   /* const u64 acc = get_long_acc(dreg); */
   X64Reg acc = RAX;
   X64Reg acx, res;

   dspjit_get_long_acc(jit, dreg, acc);
   /* const u16 acx = static_cast<u16>(get_ax_low(sreg)); */
   acx = RDX;
   dspjit_get_ax_l(jit, sreg, acx);
   common_x64_movzx(emit, 64, 16, acx, common_x64_r(acx));
   /* const u64 res = acc + acx; */
   res = RCX;
   common_x64_lea(emit, 64, res, common_x64_mreg_sum(acc, acx));
   /* set_long_acc(dreg, static_cast<s64>(res)); */
   dspjit_set_long_acc(jit, dreg, res);
   if (dspjit_flags_needed(jit))
   {
      X64Reg tmp1;

      /* update_sr64_add(acc, acx, get_long_acc(dreg)); */
      dspjit_get_long_acc(jit, dreg, res);
      tmp1 = dsprc_get_xreg(gpr);
      dspjit_update_sr64_add(jit, acc, acx, res, tmp1);
      dsprc_put_xreg(gpr, tmp1);
   }
}

/* ADDI $acD, #I
 * 0000 001d 0000 0000
 * iiii iiii iiii iiii
 * Adds immediate (16-bit sign extended) to mid accumulator $acD.hm.
 *
 * flags out: x-xx xxxx */
void dspjit_addi(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   u8 areg = (opc >> 8) & 0x1;
   /* const s64 acc = get_long_acc(areg); */
   X64Reg acc = RAX;
   s64 imm;
   X64Reg res;

   dspjit_get_long_acc(jit, areg, acc);
   /* s64 imm = static_cast<s16>(state.FetchInstruction());
    * imm <<= 16; */
   imm = (s16)(sdsp_read_imem(jit->dsp, jit->compile_pc + 1));
   imm *= 65536;
   /* const s64 res = acc + imm; */
   res = RCX;
   /* Can safely use LEA as we are using a 16-bit sign-extended immediate shifted left by 16, which
    * fits in a signed 32-bit immediate */
   common_x64_lea(emit, 64, res, common_x64_mdisp(acc, (s32)(imm)));
   /* set_long_acc(areg, res); */
   dspjit_set_long_acc(jit, areg, res);
   if (dspjit_flags_needed(jit))
   {
      X64Reg imm_reg, tmp1;

      /* update_sr64_add(acc, imm, get_long_acc(areg)); */
      dspjit_get_long_acc(jit, areg, res);
      imm_reg = RDX;
      common_x64_mov(emit, 64, common_x64_r(imm_reg), common_x64_imm64(imm));
      tmp1 = dsprc_get_xreg(gpr);
      dspjit_update_sr64_add(jit, acc, imm_reg, res, tmp1);
      dsprc_put_xreg(gpr, tmp1);
   }
}

/* ADDIS $acD, #I
 * 0000 010d iiii iiii
 * Adds short immediate (8-bit sign extended) to mid accumulator $acD.hm.
 *
 * flags out: x-xx xxxx */
void dspjit_addis(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   u8 dreg = (opc >> 8) & 0x1;

   /* const s64 acc = get_long_acc(dreg); */
   X64Reg acc = RAX;
   /* s64 imm = static_cast<s8>(opc);
    * imm <<= 16; */
   s64 imm = (s8)(opc);
   X64Reg res;

   dspjit_get_long_acc(jit, dreg, acc);
   imm *= 65536;
   /* const s64 res = acc + imm; */
   res = RCX;
   common_x64_lea(emit, 64, res, common_x64_mdisp(acc, (s32)(imm)));
   /* set_long_acc(dreg, res); */
   dspjit_set_long_acc(jit, dreg, res);
   if (dspjit_flags_needed(jit))
   {
      X64Reg imm_reg, tmp1;

      /* update_sr64_add(acc, imm, get_long_acc(dreg)); */
      dspjit_get_long_acc(jit, dreg, res);
      imm_reg = RDX;
      common_x64_mov(emit, 64, common_x64_r(imm_reg), common_x64_imm64(imm));
      tmp1 = dsprc_get_xreg(gpr);
      dspjit_update_sr64_add(jit, acc, imm_reg, res, tmp1);
      dsprc_put_xreg(gpr, tmp1);
   }
}

/* INCM $acsD
 * 0111 010d xxxx xxxx
 * Increment 24-bit mid-accumulator $acsD.
 *
 * flags out: x-xx xxxx */
void dspjit_incm(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   u8 dreg = (opc >> 8) & 0x1;
   s64 subtract = 0x10000;
   /* const s64 acc = get_long_acc(dreg); */
   X64Reg acc = RAX;
   X64Reg res;

   dspjit_get_long_acc(jit, dreg, acc);
   /* const s64 res = acc + sub; */
   res = RCX;
   common_x64_lea(emit, 64, res, common_x64_mdisp(acc, (s32)(subtract)));
   /* set_long_acc(dreg, res); */
   dspjit_set_long_acc(jit, dreg, res);
   if (dspjit_flags_needed(jit))
   {
      X64Reg imm_reg, tmp1;

      /* update_sr64_add(acc, sub, get_long_acc(dreg)); */
      dspjit_get_long_acc(jit, dreg, res);
      imm_reg = RDX;
      common_x64_mov(emit, 64, common_x64_r(imm_reg), common_x64_imm64(subtract));
      tmp1 = dsprc_get_xreg(gpr);
      dspjit_update_sr64_add(jit, acc, imm_reg, res, tmp1);
      dsprc_put_xreg(gpr, tmp1);
   }
}

/* INC $acD
 * 0111 011d xxxx xxxx
 * Increment accumulator $acD.
 *
 * flags out: x-xx xxxx */
void dspjit_inc(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   u8 dreg = (opc >> 8) & 0x1;
   /* const s64 acc = get_long_acc(dreg); */
   X64Reg acc = RAX;
   X64Reg res;

   dspjit_get_long_acc(jit, dreg, acc);
   /* const s64 res = acc + 1; */
   res = RCX;
   common_x64_lea(emit, 64, res, common_x64_mdisp(acc, 1));
   /* set_long_acc(dreg, res); */
   dspjit_set_long_acc(jit, dreg, res);
   if (dspjit_flags_needed(jit))
   {
      X64Reg imm_reg, tmp1;

      /* update_sr64_add(acc, 1, get_long_acc(dreg)); */
      dspjit_get_long_acc(jit, dreg, res);
      imm_reg = RDX;
      common_x64_mov(emit, 64, common_x64_r(imm_reg), common_x64_imm64(1));
      tmp1 = dsprc_get_xreg(gpr);
      dspjit_update_sr64_add(jit, acc, imm_reg, res, tmp1);
      dsprc_put_xreg(gpr, tmp1);
   }
}

/* ---- */

/* SUBR $acD.M, $axS.L
 * 0101 0ssd xxxx xxxx
 * Subtracts register $axS.L from accumulator $acD.M register.
 *
 * flags out: x-xx xxxx */
void dspjit_subr(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   u8 dreg = (opc >> 8) & 0x1;
   u8 sreg = ((opc >> 9) & 0x3) + DSP_REG_AXL0;

   /* const s64 acc = get_long_acc(dreg); */
   X64Reg acc = RAX;
   X64Reg ax, res;

   dspjit_get_long_acc(jit, dreg, acc);
   /* s64 ax = ...; */
   ax = RDX;
   dspjit_op_read_reg(jit, sreg, ax, DSPRC_EXTEND_SIGN);
   /* ax <<= 16; */
   common_x64_shl(emit, 64, common_x64_r(ax), common_x64_imm8(16));
   /* const s64 res = acc - ax; */
   res = RCX;
   common_x64_mov(emit, 64, common_x64_r(res), common_x64_r(acc));
   common_x64_sub(emit, 64, common_x64_r(res), common_x64_r(ax));
   /* set_long_acc(dreg, res); */
   dspjit_set_long_acc(jit, dreg, res);
   if (dspjit_flags_needed(jit))
   {
      X64Reg tmp1;

      /* update_sr64_sub(acc, ax, get_long_acc(dreg)); */
      dspjit_get_long_acc(jit, dreg, res);
      tmp1 = dsprc_get_xreg(gpr);
      dspjit_update_sr64_sub(jit, acc, ax, res, tmp1);
      dsprc_put_xreg(gpr, tmp1);
   }
}

/* SUBAX $acD, $axS
 * 0101 10sd xxxx xxxx
 * Subtracts secondary accumulator $axS from accumulator register $acD.
 *
 * flags out: x-xx xxxx */
void dspjit_subax(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   u8 dreg = (opc >> 8) & 0x1;
   u8 sreg = (opc >> 9) & 0x1;

   /* const s64 acc = get_long_acc(dreg); */
   X64Reg acc = RAX;
   X64Reg acx, res;

   dspjit_get_long_acc(jit, dreg, acc);
   /* const s64 acx = get_long_acx(sreg); */
   acx = RDX;
   dspjit_get_long_acx(jit, sreg, acx);
   /* const s64 res = acc - acx; */
   res = RCX;
   common_x64_mov(emit, 64, common_x64_r(res), common_x64_r(acc));
   common_x64_sub(emit, 64, common_x64_r(res), common_x64_r(acx));
   /* set_long_acc(dreg, res); */
   dspjit_set_long_acc(jit, dreg, res);
   if (dspjit_flags_needed(jit))
   {
      X64Reg tmp1;

      /* update_sr64_sub(acc, acx, get_long_acc(dreg)); */
      dspjit_get_long_acc(jit, dreg, res);
      tmp1 = dsprc_get_xreg(gpr);
      dspjit_update_sr64_sub(jit, acc, acx, res, tmp1);
      dsprc_put_xreg(gpr, tmp1);
   }
}

/* SUB $acD, $ac(1-D)
 * 0101 110d xxxx xxxx
 * Subtracts accumulator $ac(1-D) from accumulator register $acD.
 *
 * flags out: x-xx xxxx */
void dspjit_sub(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   u8 dreg = (opc >> 8) & 0x1;
   /* const s64 acc1 = get_long_acc(dreg); */
   X64Reg acc1 = RAX;
   X64Reg acc2, res;

   dspjit_get_long_acc(jit, dreg, acc1);
   /* const s64 acc2 = get_long_acc(1 - dreg); */
   acc2 = RDX;
   dspjit_get_long_acc(jit, 1 - dreg, acc2);
   /* const s64 res = acc1 - acc2; */
   res = RCX;
   common_x64_mov(emit, 64, common_x64_r(res), common_x64_r(acc1));
   common_x64_sub(emit, 64, common_x64_r(res), common_x64_r(acc2));
   /* set_long_acc(dreg, res); */
   dspjit_set_long_acc(jit, dreg, res);
   if (dspjit_flags_needed(jit))
   {
      X64Reg tmp1;

      /* update_sr64_sub(acc1, acc2, get_long_acc(dreg)); */
      dspjit_get_long_acc(jit, dreg, res);
      tmp1 = dsprc_get_xreg(gpr);
      dspjit_update_sr64_sub(jit, acc1, acc2, res, tmp1);
      dsprc_put_xreg(gpr, tmp1);
   }
}

/* SUBP $acD
 * 0101 111d xxxx xxxx
 * Subtracts product register from accumulator register.
 *
 * flags out: x-xx xxxx */
void dspjit_subp(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   u8 dreg = (opc >> 8) & 0x1;
   /* const s64 acc = get_long_acc(dreg); */
   X64Reg acc = RAX;
   X64Reg prod, res;

   dspjit_get_long_acc(jit, dreg, acc);
   /* const s64 prod = get_long_product(); */
   prod = RDX;
   dspjit_get_long_prod(jit, prod);
   /* const s64 res = acc - prod; */
   res = RCX;
   common_x64_mov(emit, 64, common_x64_r(res), common_x64_r(acc));
   common_x64_sub(emit, 64, common_x64_r(res), common_x64_r(prod));
   /* set_long_acc(dreg, res); */
   dspjit_set_long_acc(jit, dreg, res);
   if (dspjit_flags_needed(jit))
   {
      X64Reg tmp1;

      /* update_sr64_sub(acc, prod, get_long_acc(dreg)); */
      dspjit_get_long_acc(jit, dreg, res);
      tmp1 = dsprc_get_xreg(gpr);
      dspjit_update_sr64_sub(jit, acc, prod, res, tmp1);
      dsprc_put_xreg(gpr, tmp1);
   }
}

/* DECM $acsD
 * 0111 100d xxxx xxxx
 * Decrement 24-bit mid-accumulator $acsD.
 *
 * flags out: x-xx xxxx */
void dspjit_decm(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   u8 dreg = (opc >> 8) & 0x01;
   s64 subtract = 0x10000;
   /* const s64 acc = get_long_acc(dreg); */
   X64Reg acc = RAX;
   X64Reg res;

   dspjit_get_long_acc(jit, dreg, acc);
   /* const s64 res = acc - sub; */
   res = RCX;
   common_x64_lea(emit, 64, res, common_x64_mdisp(acc, -subtract));
   /* set_long_acc(dreg, res); */
   dspjit_set_long_acc(jit, dreg, res);
   if (dspjit_flags_needed(jit))
   {
      X64Reg imm_reg, tmp1;

      /* update_sr64_sub(acc, sub, get_long_acc(dreg)); */
      dspjit_get_long_acc(jit, dreg, res);
      imm_reg = RDX;
      common_x64_mov(emit, 64, common_x64_r(imm_reg), common_x64_imm64(subtract));
      tmp1 = dsprc_get_xreg(gpr);
      dspjit_update_sr64_sub(jit, acc, imm_reg, res, tmp1);
      dsprc_put_xreg(gpr, tmp1);
   }
}

/* DEC $acD
 * 0111 101d xxxx xxxx
 * Decrement accumulator $acD.
 *
 * flags out: x-xx xxxx */
void dspjit_dec(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   u8 dreg = (opc >> 8) & 0x01;
   /* const s64 acc = get_long_acc(dreg); */
   X64Reg acc = RAX;
   X64Reg res;

   dspjit_get_long_acc(jit, dreg, acc);
   /* const s64 res = acc - 1; */
   res = RCX;
   common_x64_lea(emit, 64, res, common_x64_mdisp(acc, -1));
   /* set_long_acc(dreg, res); */
   dspjit_set_long_acc(jit, dreg, res);
   if (dspjit_flags_needed(jit))
   {
      X64Reg imm_reg, tmp1;

      /* update_sr64_sub(acc, 1, get_long_acc(dreg)); */
      dspjit_get_long_acc(jit, dreg, res);
      imm_reg = RDX;
      common_x64_mov(emit, 64, common_x64_r(RDX), common_x64_imm64(1));
      tmp1 = dsprc_get_xreg(gpr);
      dspjit_update_sr64_sub(jit, acc, imm_reg, res, tmp1);
      dsprc_put_xreg(gpr, tmp1);
   }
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
void dspjit_neg(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   u8 dreg = (opc >> 8) & 0x1;
   /* const s64 acc = get_long_acc(dreg); */
   X64Reg acc = RAX;
   X64Reg res;

   dspjit_get_long_acc(jit, dreg, acc);
   /* const s64 res = 0 - acc; */
   res = RCX;
   common_x64_mov(emit, 64, common_x64_r(res), common_x64_r(acc));
   common_x64_neg(emit, 64, common_x64_r(res));
   /* set_long_acc(dreg, res); */
   dspjit_set_long_acc(jit, dreg, res);
   if (dspjit_flags_needed(jit))
   {
      X64Reg imm_reg, tmp1;

      /* update_sr64_sub(0, acc, get_long_acc(dreg)); */
      dspjit_get_long_acc(jit, dreg, res);
      imm_reg = RDX;
      common_x64_xor(emit, 64, common_x64_r(imm_reg), common_x64_r(imm_reg));
      tmp1 = dsprc_get_xreg(gpr);
      dspjit_update_sr64_sub(jit, imm_reg, acc, res, tmp1);
      dsprc_put_xreg(gpr, tmp1);
   }
}

/* ABS  $acD
 * 1010 d001 xxxx xxxx
 * absolute value of $acD
 *
 * flags out: --xx xx00 */
void dspjit_abs(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 dreg = (opc >> 11) & 0x1;

   x64_fixup_branch_t GreaterThanOrEqual;

   /* s64 acc = get_long_acc(dreg); */
   dspjit_get_long_acc(jit, dreg, EAX);
   /* if (acc < 0) acc = 0 - acc; */
   common_x64_test(emit, 64, common_x64_r(RAX), common_x64_r(RAX));
   GreaterThanOrEqual = common_x64_j_cc(emit, CC_GE, X64_JUMP_SHORT);
   common_x64_neg(emit, 64, common_x64_r(RAX));
   dspjit_set_long_acc(jit, dreg, EAX);
   common_x64_set_jump_target(emit, GreaterThanOrEqual);
   /* update_sr64(get_long_acc(dreg)); */
   if (dspjit_flags_needed(jit))
   {
      dspjit_get_long_acc(jit, dreg, EAX);
      dspjit_update_sr64(jit, EAX, EDX);
   }
}
/* ---- */

/* MOVR $acD, $axS.R
 * 0110 0srd xxxx xxxx
 * Moves register $axS.R (sign extended) to middle accumulator $acD.hm.
 * Sets $acD.l to 0.
 * TODO: Check what happens to acD.h.
 *
 * flags out: --xx xx00 */
void dspjit_movr(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 areg = (opc >> 8) & 0x1;
   u8 sreg = ((opc >> 9) & 0x3) + DSP_REG_AXL0;

   /* s64 acc = (s16)r[sreg]; */
   dspjit_op_read_reg(jit, sreg, RAX, DSPRC_EXTEND_SIGN);
   /* acc <<= 16; */
   common_x64_shl(emit, 64, common_x64_r(RAX), common_x64_imm8(16));
   /* acc &= ~0xffff;
    * set_long_acc(areg, acc); */
   dspjit_set_long_acc(jit, areg, EAX);
   if (dspjit_flags_needed(jit))
      dspjit_update_sr64(jit, EAX, EDX);
}

/* MOVAX $acD, $axS
 * 0110 10sd xxxx xxxx
 * Moves secondary accumulator $axS to accumulator $acD.
 *
 * flags out: --xx xx00 */
void dspjit_movax(dsp_emitter_t *jit, u16 opc)
{
   u8 dreg = (opc >> 8) & 0x1;
   u8 sreg = (opc >> 9) & 0x1;

   /* s64 acx = get_long_acx(sreg); */
   dspjit_get_long_acx(jit, sreg, EAX);
   /* set_long_acc(dreg, acx); */
   dspjit_set_long_acc(jit, dreg, EAX);
   /* update_sr64(acx); */
   if (dspjit_flags_needed(jit))
      dspjit_update_sr64(jit, EAX, EDX);
}

/* MOV $acD, $ac(1-D)
 * 0110 110d xxxx xxxx
 * Moves accumulator $ac(1-D) to accumulator $acD.
 *
 * flags out: --x0 xx00 */
void dspjit_mov(dsp_emitter_t *jit, u16 opc)
{
   u8 dreg = (opc >> 8) & 0x1;

   /* u64 acc = get_long_acc(1 - dreg); */
   dspjit_get_long_acc(jit, 1 - dreg, EAX);
   /* set_long_acc(dreg, acc); */
   dspjit_set_long_acc(jit, dreg, EAX);
   /* update_sr64(acc); */
   if (dspjit_flags_needed(jit))
      dspjit_update_sr64(jit, EAX, EDX);
}

/* ---- */

/* LSL16 $acR
 * 1111 000r xxxx xxxx
 * Logically shifts left accumulator $acR by 16.
 *
 * flags out: --xx xx00 */
void dspjit_lsl16(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 areg = (opc >> 8) & 0x1;

   /* s64 acc = get_long_acc(areg); */
   dspjit_get_long_acc(jit, areg, EAX);
   /* acc <<= 16; */
   common_x64_shl(emit, 64, common_x64_r(RAX), common_x64_imm8(16));
   /* set_long_acc(areg, acc); */
   dspjit_set_long_acc(jit, areg, EAX);
   /* update_sr64(get_long_acc(areg)); */
   if (dspjit_flags_needed(jit))
   {
      dspjit_get_long_acc(jit, areg, EAX);
      dspjit_update_sr64(jit, EAX, EDX);
   }
}

/* LSR16 $acR
 * 1111 010r xxxx xxxx
 * Logically shifts right accumulator $acR by 16.
 *
 * flags out: --xx xx00 */
void dspjit_lsr16(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 areg = (opc >> 8) & 0x1;

   /* u64 acc = get_long_acc(areg); */
   dspjit_get_long_acc(jit, areg, EAX);
   /* acc &= 0x000000FFFFFFFFFFULL; 	// Lop off the extraneous sign extension our 64-bit fake accum
    * causes
    * acc >>= 16; */
   common_x64_shr(emit, 64, common_x64_r(RAX), common_x64_imm8(16));
   common_x64_and(emit, 32, common_x64_r(EAX), common_x64_imm32(0xffffff));
   /* set_long_acc(areg, (s64)acc); */
   dspjit_set_long_acc(jit, areg, EAX);
   /* update_sr64(get_long_acc(areg)); */
   if (dspjit_flags_needed(jit))
   {
      dspjit_get_long_acc(jit, areg, EAX);
      dspjit_update_sr64(jit, EAX, EDX);
   }
}

/* ASR16 $acR
 * 1001 r001 xxxx xxxx
 * Arithmetically shifts right accumulator $acR by 16.
 *
 * flags out: --xx xx00 */
void dspjit_asr16(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 areg = (opc >> 11) & 0x1;

   /* s64 acc = get_long_acc(areg); */
   dspjit_get_long_acc(jit, areg, EAX);
   /* acc >>= 16; */
   common_x64_sar(emit, 64, common_x64_r(RAX), common_x64_imm8(16));
   /* set_long_acc(areg, acc); */
   dspjit_set_long_acc(jit, areg, EAX);
   /* update_sr64(get_long_acc(areg)); */
   if (dspjit_flags_needed(jit))
   {
      dspjit_get_long_acc(jit, areg, EAX);
      dspjit_update_sr64(jit, EAX, EDX);
   }
}

/* LSL $acR, #I
 * 0001 010r 00ii iiii
 * Logically shifts left accumulator $acR by number specified by value I.
 *
 * flags out: --xx xx00 */
void dspjit_lsl(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 rreg = (opc >> 8) & 0x01;
   u16 shift = opc & 0x3f;

   /* u64 acc = get_long_acc(rreg); */
   dspjit_get_long_acc(jit, rreg, EAX);

   /* acc <<= shift; */
   common_x64_shl(emit, 64, common_x64_r(RAX), common_x64_imm8((u8)shift));

   /* set_long_acc(rreg, acc); */
   dspjit_set_long_acc(jit, rreg, EAX);
   /* update_sr64(get_long_acc(rreg)); */
   if (dspjit_flags_needed(jit))
   {
      dspjit_get_long_acc(jit, rreg, EAX);
      dspjit_update_sr64(jit, EAX, EDX);
   }
}

/* LSR $acR, #I
 * 0001 010r 01ii iiii
 * Logically shifts right accumulator $acR by number specified by value
 * calculated by negating sign extended bits 0-6.
 *
 * flags out: --xx xx00 */
void dspjit_lsr(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 rreg = (opc >> 8) & 0x01;
   u16 shift;

   /* u64 acc = get_long_acc(rreg); */
   dspjit_get_long_acc(jit, rreg, EAX);

   if ((opc & 0x3f) == 0)
      shift = 0;
   else
      shift = 0x40 - (opc & 0x3f);

   /* a shift of 64 and more would be one of less */
   if (shift >= 40)
      common_x64_xor(emit, 32, common_x64_r(EAX), common_x64_r(EAX));
   else if (shift)
   {
      /* acc &= 0x000000FFFFFFFFFFULL;
       * Lop off the extraneous sign extension our 64-bit fake accum causes */
      common_x64_shl(emit, 64, common_x64_r(RAX), common_x64_imm8(24));
      /* acc >>= shift; */
      common_x64_shr(emit, 64, common_x64_r(RAX), common_x64_imm8(shift + 24));
   }

   /* set_long_acc(rreg, (s64)acc); */
   dspjit_set_long_acc(jit, rreg, EAX);
   /* update_sr64(get_long_acc(rreg)); */
   if (dspjit_flags_needed(jit))
   {
      dspjit_get_long_acc(jit, rreg, EAX);
      dspjit_update_sr64(jit, EAX, EDX);
   }
}

/* ASL $acR, #I
 * 0001 010r 10ii iiii
 * Logically shifts left accumulator $acR by number specified by value I.
 *
 * flags out: --xx xx00 */
void dspjit_asl(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 rreg = (opc >> 8) & 0x01;
   u16 shift = opc & 0x3f;

   /* u64 acc = get_long_acc(rreg); */
   dspjit_get_long_acc(jit, rreg, EAX);
   /* acc <<= shift; */
   common_x64_shl(emit, 64, common_x64_r(RAX), common_x64_imm8((u8)shift));
   /* set_long_acc(rreg, acc); */
   dspjit_set_long_acc(jit, rreg, EAX);
   /* update_sr64(get_long_acc(rreg)); */
   if (dspjit_flags_needed(jit))
   {
      dspjit_get_long_acc(jit, rreg, EAX);
      dspjit_update_sr64(jit, EAX, EDX);
   }
}

/* ASR $acR, #I
 * 0001 010r 11ii iiii
 * Arithmetically shifts right accumulator $acR by number specified by
 * value calculated by negating sign extended bits 0-6.
 *
 * flags out: --xx xx00 */
void dspjit_asr(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 dreg = (opc >> 8) & 0x01;
   u16 shift;

   if ((opc & 0x3f) == 0)
      shift = 0;
   else
      shift = 0x40 - (opc & 0x3f);

   /* arithmetic shift
    * s64 acc = get_long_acc(dreg); */
   dspjit_get_long_acc(jit, dreg, EAX);
   /* acc >>= shift; */
   common_x64_sar(emit, 64, common_x64_r(RAX), common_x64_imm8((u8)shift));

   /* set_long_acc(dreg, acc); */
   dspjit_set_long_acc(jit, dreg, EAX);
   /* update_sr64(get_long_acc(dreg)); */
   if (dspjit_flags_needed(jit))
   {
      dspjit_get_long_acc(jit, dreg, EAX);
      dspjit_update_sr64(jit, EAX, EDX);
   }
}

/* LSRN  (fixed parameters)
 * 0000 0010 1100 1010
 * Logically shifts right accumulator $ACC0 by lower 7-bit (signed) value in $AC1.M
 * (if value negative, becomes left shift).
 *
 * flags out: --xx xx00 */
void dspjit_lsrn(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   x64_fixup_branch_t zero, noShift, shiftLeft, exit;

   (void)opc;
   /* s16 shift;
    * u16 accm = (u16)get_acc_m(1); */
   dspjit_get_acc_m(jit, 1, EAX, true);
   /* u64 acc = get_long_acc(0); */
   dspjit_get_long_acc(jit, 0, RDX);
   /* acc &= 0x000000FFFFFFFFFFULL; */
   common_x64_shl(emit, 64, common_x64_r(RDX), common_x64_imm8(24));
   common_x64_shr(emit, 64, common_x64_r(RDX), common_x64_imm8(24));

   /* if ((accm & 0x3f) == 0)
    * shift = 0;
    * else if (accm & 0x40)
    * shift = -0x40 + (accm & 0x3f);
    * else
    * shift = accm & 0x3f; */

   /* if (shift > 0)
    * {
    * acc >>= shift;
    * }
    * else if (shift < 0)
    * {
    * acc <<= -shift;
    * } */

   common_x64_test(emit, 64, common_x64_r(RDX),
         common_x64_r(RDX)); /* is this actually worth the branch cost? */
   zero = common_x64_j_cc(emit, CC_E, X64_JUMP_SHORT);
   common_x64_test(emit, 16, common_x64_r(RAX),
         common_x64_imm16(0x3f)); /* is this actually worth the branch cost? */
   noShift = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);
   /* CL gets automatically masked with 0x3f on IA32/AMD64
    * MOVZX(64, 16, RCX, R(RAX)); */
   common_x64_mov(emit, 64, common_x64_r(RCX), common_x64_r(RAX));
   /* AND(16, R(RCX), Imm16(0x3f)); */
   common_x64_test(emit, 16, common_x64_r(RAX), common_x64_imm16(0x40));
   shiftLeft = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);
   common_x64_neg(emit, 16, common_x64_r(RCX));
   /* ADD(16, R(RCX), Imm16(0x40)); */
   common_x64_shl(emit, 64, common_x64_r(RDX), common_x64_r(RCX));
   exit = common_x64_j(emit, X64_JUMP_SHORT);
   common_x64_set_jump_target(emit, shiftLeft);
   common_x64_shr(emit, 64, common_x64_r(RDX), common_x64_r(RCX));
   common_x64_set_jump_target(emit, noShift);
   common_x64_set_jump_target(emit, exit);

   /* set_long_acc(0, (s64)acc); */
   dspjit_set_long_acc(jit, 0, RDX);
   common_x64_set_jump_target(emit, zero);
   /* update_sr64(get_long_acc(0)); */
   if (dspjit_flags_needed(jit))
   {
      dspjit_get_long_acc(jit, 0, RDX);
      dspjit_update_sr64(jit, RDX, RCX);
   }
}

/* ASRN  (fixed parameters)
 * 0000 0010 1100 1011
 * Arithmetically shifts right accumulator $ACC0 by lower 7-bit (signed) value in $AC1.M
 * (if value negative, becomes left shift).
 *
 * flags out: --xx xx00 */
void dspjit_asrn(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   x64_fixup_branch_t zero, noShift, shiftLeft, exit;

   (void)opc;
   /* s16 shift;
    * u16 accm = (u16)get_acc_m(1); */
   dspjit_get_acc_m(jit, 1, EAX, true);
   /* s64 acc = get_long_acc(0); */
   dspjit_get_long_acc(jit, 0, RDX);

   /* if ((accm & 0x3f) == 0)
    * shift = 0;
    * else if (accm & 0x40)
    * shift = -0x40 + (accm & 0x3f);
    * else
    * shift = accm & 0x3f; */

   /* if (shift > 0)
    * {
    * acc >>= shift;
    * }
    * else if (shift < 0)
    * {
    * acc <<= -shift;
    * } */

   common_x64_test(emit, 64, common_x64_r(RDX), common_x64_r(RDX));
   zero = common_x64_j_cc(emit, CC_E, X64_JUMP_SHORT);
   common_x64_test(emit, 16, common_x64_r(RAX), common_x64_imm16(0x3f));
   noShift = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);
   common_x64_movzx(emit, 64, 16, RCX, common_x64_r(RAX));
   common_x64_and(emit, 16, common_x64_r(RCX), common_x64_imm16(0x3f));
   common_x64_test(emit, 16, common_x64_r(RAX), common_x64_imm16(0x40));
   shiftLeft = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);
   common_x64_neg(emit, 16, common_x64_r(RCX));
   common_x64_add(emit, 16, common_x64_r(RCX), common_x64_imm16(0x40));
   common_x64_shl(emit, 64, common_x64_r(RDX), common_x64_r(RCX));
   exit = common_x64_j(emit, X64_JUMP_SHORT);
   common_x64_set_jump_target(emit, shiftLeft);
   common_x64_sar(emit, 64, common_x64_r(RDX), common_x64_r(RCX));
   common_x64_set_jump_target(emit, noShift);
   common_x64_set_jump_target(emit, exit);

   /* set_long_acc(0, acc);
    * update_sr64(get_long_acc(0)); */
   dspjit_set_long_acc(jit, 0, RDX);
   common_x64_set_jump_target(emit, zero);
   if (dspjit_flags_needed(jit))
   {
      dspjit_get_long_acc(jit, 0, RDX);
      dspjit_update_sr64(jit, RDX, RCX);
   }
}

/* LSRNRX $acD, $axS.h
 * 0011 01sd 1xxx xxxx
 * Logically shifts left/right accumulator $ACC[D] by lower 7-bit (signed) value in $AX[S].H
 * x = extension (7 bits!!)
 *
 * flags out: --xx xx00 */
void dspjit_lsrnrx(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 dreg = (opc >> 8) & 0x1;
   u8 sreg = (opc >> 9) & 0x1;

   x64_fixup_branch_t zero, noShift, shiftLeft, exit;

   /* s16 shift;
    * u16 axh = r.axh[sreg]; */
   dspjit_get_ax_h(jit, sreg, EAX);
   /* u64 acc = get_long_acc(dreg); */
   dspjit_get_long_acc(jit, dreg, RDX);
   /* acc &= 0x000000FFFFFFFFFFULL; */
   common_x64_shl(emit, 64, common_x64_r(RDX), common_x64_imm8(24));
   common_x64_shr(emit, 64, common_x64_r(RDX), common_x64_imm8(24));

   /* if ((axh & 0x3f) == 0)
    * shift = 0;
    * else if (axh & 0x40)
    * shift = -0x40 + (axh & 0x3f);
    * else
    * shift = axh & 0x3f; */

   /* if (shift > 0)
    * {
    * acc <<= shift;
    * }
    * else if (shift < 0)
    * {
    * acc >>= -shift;
    * } */

   common_x64_test(emit, 64, common_x64_r(RDX), common_x64_r(RDX));
   zero = common_x64_j_cc(emit, CC_E, X64_JUMP_SHORT);
   common_x64_test(emit, 16, common_x64_r(RAX), common_x64_imm16(0x3f));
   noShift = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);
   common_x64_movzx(emit, 64, 16, RCX, common_x64_r(RAX));
   common_x64_and(emit, 16, common_x64_r(RCX), common_x64_imm16(0x3f));
   common_x64_test(emit, 16, common_x64_r(RAX), common_x64_imm16(0x40));
   shiftLeft = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);
   common_x64_neg(emit, 16, common_x64_r(RCX));
   common_x64_add(emit, 16, common_x64_r(RCX), common_x64_imm16(0x40));
   common_x64_shr(emit, 64, common_x64_r(RDX), common_x64_r(RCX));
   exit = common_x64_j(emit, X64_JUMP_SHORT);
   common_x64_set_jump_target(emit, shiftLeft);
   common_x64_shl(emit, 64, common_x64_r(RDX), common_x64_r(RCX));
   common_x64_set_jump_target(emit, noShift);
   common_x64_set_jump_target(emit, exit);

   /* set_long_acc(dreg, (s64)acc);
    * update_sr64(get_long_acc(dreg)); */
   dspjit_set_long_acc(jit, dreg, RDX);
   common_x64_set_jump_target(emit, zero);
   if (dspjit_flags_needed(jit))
   {
      dspjit_get_long_acc(jit, dreg, RDX);
      dspjit_update_sr64(jit, RDX, RCX);
   }
}

/* ASRNRX $acD, $axS.h
 * 0011 10sd 1xxx xxxx
 * Arithmetically shifts left/right accumulator $ACC[D] by lower 7-bit (signed) value in $AX[S].H
 * x = extension (7 bits!!)
 *
 * flags out: --xx xx00 */
void dspjit_asrnrx(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 dreg = (opc >> 8) & 0x1;
   u8 sreg = (opc >> 9) & 0x1;

   x64_fixup_branch_t zero, noShift, shiftLeft, exit;

   /* s16 shift;
    * u16 axh = r.axh[sreg]; */
   dspjit_get_ax_h(jit, sreg, EAX);
   /* s64 acc = get_long_acc(dreg); */
   dspjit_get_long_acc(jit, dreg, RDX);

   /* if ((axh & 0x3f) == 0)
    * shift = 0;
    * else if (axh & 0x40)
    * shift = -0x40 + (axh & 0x3f);
    * else
    * shift = axh & 0x3f; */

   /* if (shift > 0) {
    * acc <<= shift;
    * } else if (shift < 0) {
    * acc >>= -shift;
    * } */

   common_x64_test(emit, 64, common_x64_r(RDX), common_x64_r(RDX));
   zero = common_x64_j_cc(emit, CC_E, X64_JUMP_SHORT);
   common_x64_test(emit, 16, common_x64_r(RAX), common_x64_imm16(0x3f));
   noShift = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);
   common_x64_movzx(emit, 64, 16, RCX, common_x64_r(RAX));
   common_x64_and(emit, 16, common_x64_r(RCX), common_x64_imm16(0x3f));
   common_x64_test(emit, 16, common_x64_r(RAX), common_x64_imm16(0x40));
   shiftLeft = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);
   common_x64_neg(emit, 16, common_x64_r(RCX));
   common_x64_add(emit, 16, common_x64_r(RCX), common_x64_imm16(0x40));
   common_x64_sar(emit, 64, common_x64_r(RDX), common_x64_r(RCX));
   exit = common_x64_j(emit, X64_JUMP_SHORT);
   common_x64_set_jump_target(emit, shiftLeft);
   common_x64_shl(emit, 64, common_x64_r(RDX), common_x64_r(RCX));
   common_x64_set_jump_target(emit, noShift);
   common_x64_set_jump_target(emit, exit);

   /* set_long_acc(dreg, acc); */
   dspjit_set_long_acc(jit, dreg, RDX);
   common_x64_set_jump_target(emit, zero);
   /* update_sr64(get_long_acc(dreg)); */
   if (dspjit_flags_needed(jit))
   {
      dspjit_get_long_acc(jit, dreg, RDX);
      dspjit_update_sr64(jit, RDX, RCX);
   }
}

/* LSRNR  $acD
 * 0011 110d 1xxx xxxx
 * Logically shifts left/right accumulator $ACC[D] by lower 7-bit (signed) value in $AC[1-D].M
 * x = extension (7 bits!!)
 *
 * flags out: --xx xx00 */
void dspjit_lsrnr(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 dreg = (opc >> 8) & 0x1;

   x64_fixup_branch_t zero, noShift, shiftLeft, exit;

   /* s16 shift;
    * u16 accm = (u16)get_acc_m(1 - dreg); */
   dspjit_get_acc_m(jit, 1 - dreg, EAX, true);
   /* u64 acc = get_long_acc(dreg); */
   dspjit_get_long_acc(jit, dreg, RDX);
   /* acc &= 0x000000FFFFFFFFFFULL; */
   common_x64_shl(emit, 64, common_x64_r(RDX), common_x64_imm8(24));
   common_x64_shr(emit, 64, common_x64_r(RDX), common_x64_imm8(24));

   /* if ((accm & 0x3f) == 0)
    * shift = 0;
    * else if (accm & 0x40)
    * shift = -0x40 + (accm & 0x3f);
    * else
    * shift = accm & 0x3f; */

   /* if (shift > 0)
    * acc <<= shift;
    * else if (shift < 0)
    * acc >>= -shift; */

   common_x64_test(emit, 64, common_x64_r(RDX), common_x64_r(RDX));
   zero = common_x64_j_cc(emit, CC_E, X64_JUMP_SHORT);
   common_x64_test(emit, 16, common_x64_r(RAX), common_x64_imm16(0x3f));
   noShift = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);
   common_x64_movzx(emit, 64, 16, RCX, common_x64_r(RAX));
   common_x64_and(emit, 16, common_x64_r(RCX), common_x64_imm16(0x3f));
   common_x64_test(emit, 16, common_x64_r(RAX), common_x64_imm16(0x40));
   shiftLeft = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);
   common_x64_neg(emit, 16, common_x64_r(RCX));
   common_x64_add(emit, 16, common_x64_r(RCX), common_x64_imm16(0x40));
   common_x64_shr(emit, 64, common_x64_r(RDX), common_x64_r(RCX));
   exit = common_x64_j(emit, X64_JUMP_SHORT);
   common_x64_set_jump_target(emit, shiftLeft);
   common_x64_shl(emit, 64, common_x64_r(RDX), common_x64_r(RCX));
   common_x64_set_jump_target(emit, noShift);
   common_x64_set_jump_target(emit, exit);

   /* set_long_acc(dreg, (s64)acc); */
   dspjit_set_long_acc(jit, dreg, RDX);
   common_x64_set_jump_target(emit, zero);
   /* update_sr64(get_long_acc(dreg)); */
   if (dspjit_flags_needed(jit))
   {
      dspjit_get_long_acc(jit, dreg, RDX);
      dspjit_update_sr64(jit, RDX, RCX);
   }
}

/* ASRNR  $acD
 * 0011 111d 1xxx xxxx
 * Arithmetically shift left/right accumulator $ACC[D] by lower 7-bit (signed) value in $AC[1-D].M
 * x = extension (7 bits!!)
 *
 * flags out: --xx xx00 */
void dspjit_asrnr(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 dreg = (opc >> 8) & 0x1;

   x64_fixup_branch_t zero, noShift, shiftLeft, exit;

   /* s16 shift;
    * u16 accm = (u16)get_acc_m(1 - dreg); */
   dspjit_get_acc_m(jit, 1 - dreg, EAX, true);
   /* s64 acc = get_long_acc(dreg); */
   dspjit_get_long_acc(jit, dreg, RDX);

   /* if ((accm & 0x3f) == 0)
    * shift = 0;
    * else if (accm & 0x40)
    * shift = -0x40 + (accm & 0x3f);
    * else
    * shift = accm & 0x3f; */

   /* if (shift > 0)
    * acc <<= shift;
    * else if (shift < 0)
    * acc >>= -shift; */

   common_x64_test(emit, 64, common_x64_r(RDX), common_x64_r(RDX));
   zero = common_x64_j_cc(emit, CC_E, X64_JUMP_SHORT);
   common_x64_test(emit, 16, common_x64_r(RAX), common_x64_imm16(0x3f));
   noShift = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);
   common_x64_movzx(emit, 64, 16, RCX, common_x64_r(RAX));
   common_x64_and(emit, 16, common_x64_r(RCX), common_x64_imm16(0x3f));
   common_x64_test(emit, 16, common_x64_r(RAX), common_x64_imm16(0x40));
   shiftLeft = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);
   common_x64_neg(emit, 16, common_x64_r(RCX));
   common_x64_add(emit, 16, common_x64_r(RCX), common_x64_imm16(0x40));
   common_x64_sar(emit, 64, common_x64_r(RDX), common_x64_r(RCX));
   exit = common_x64_j(emit, X64_JUMP_SHORT);
   common_x64_set_jump_target(emit, shiftLeft);
   common_x64_shl(emit, 64, common_x64_r(RDX), common_x64_r(RCX));
   common_x64_set_jump_target(emit, noShift);
   common_x64_set_jump_target(emit, exit);

   /* set_long_acc(dreg, acc); */
   dspjit_set_long_acc(jit, dreg, RDX);
   common_x64_set_jump_target(emit, zero);
   /* update_sr64(get_long_acc(dreg)); */
   if (dspjit_flags_needed(jit))
   {
      dspjit_get_long_acc(jit, dreg, RDX);
      dspjit_update_sr64(jit, RDX, RCX);
   }
}
