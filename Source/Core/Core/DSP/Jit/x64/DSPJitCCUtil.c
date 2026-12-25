/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Additional copyrights go to Duddie and Tratax (c) 2004 */

#include "Core/DSP/Jit/x64/DSPEmitter.h"

/* The flags are put together without a branch: what the sound is decides them, so that the
 * processor would guess them wrong as often as not. sr_reg is the status register, which has none
 * of the flags of SR_CMP_MASK yet. */

/* Sets bit 1 << shift by the processor's flag, for what was just compared */
static void dspjit_set_sr_flag(
      dsp_emitter_t *jit, x64_oparg_t sr_reg, CCFlags flag, int shift, X64Reg scratch)
{
   x64_emitter_t *emit = &jit->code.emit;

   common_x64_setcc(emit, flag, common_x64_r(scratch));
   common_x64_movzx(emit, 32, 8, scratch, common_x64_r(scratch));
   if (shift)
      common_x64_shl(emit, 32, common_x64_r(scratch), common_x64_imm8((u8)shift));
   common_x64_or(emit, 16, sr_reg, common_x64_r(scratch));
}

/* Sets SR_TOP2BITS if bits top and top - 1 of val are equal */
static void dspjit_set_sr_top2(
      dsp_emitter_t *jit, x64_oparg_t sr_reg, X64Reg val, int top, X64Reg scratch)
{
   x64_emitter_t *emit = &jit->code.emit;

   common_x64_lea(emit, 32, scratch, common_x64_mreg_sum(val, val));
   common_x64_xor(emit, 32, common_x64_r(scratch), common_x64_r(val));
   common_x64_not(emit, 32, common_x64_r(scratch));
   common_x64_shr(emit, 32, common_x64_r(scratch), common_x64_imm8((u8)(top - 5)));
   common_x64_and(emit, 32, common_x64_r(scratch), common_x64_imm8(SR_TOP2BITS));
   common_x64_or(emit, 16, sr_reg, common_x64_r(scratch));
}

/* if (val != (s32)val)
 *    sr |= SR_OVER_S32; */
static void dspjit_set_sr_over_s32(
      dsp_emitter_t *jit, x64_oparg_t sr_reg, X64Reg val, X64Reg scratch)
{
   x64_emitter_t *emit = &jit->code.emit;

   common_x64_movsx(emit, 64, 32, scratch, common_x64_r(val));
   common_x64_cmp(emit, 64, common_x64_r(scratch), common_x64_r(val));
   dspjit_set_sr_flag(jit, sr_reg, CC_NE, 4, scratch);
}

/* The flags of a value of bits bits, 64 or 16, whose upper word's top bit is top */
static void dspjit_set_sr_value(
      dsp_emitter_t *jit, x64_oparg_t sr_reg, X64Reg val, int bits, int top, X64Reg scratch)
{
   x64_emitter_t *emit = &jit->code.emit;

   /* if (val == 0)
    *    sr |= SR_ARITH_ZERO; */
   common_x64_test(emit, bits, common_x64_r(val), common_x64_r(val));
   dspjit_set_sr_flag(jit, sr_reg, CC_Z, 2, scratch);
   /* if (val < 0)
    *    sr |= SR_SIGN; */
   common_x64_test(emit, bits, common_x64_r(val), common_x64_r(val));
   dspjit_set_sr_flag(jit, sr_reg, CC_S, 3, scratch);
   dspjit_set_sr_top2(jit, sr_reg, val, top, scratch);
}

/* In: val: s64
 * Clobbers scratch */
void dspjit_update_sr64(dsp_emitter_t *jit, X64Reg val, X64Reg scratch)
{
   const x64_oparg_t sr_reg = dsprc_get(&jit->gpr, DSP_REG_SR, true);

   common_x64_and(&jit->code.emit, 16, sr_reg, common_x64_imm16((u16)~SR_CMP_MASK));
   dspjit_set_sr_value(jit, sr_reg, val, 64, 31, scratch);
   dspjit_set_sr_over_s32(jit, sr_reg, val, scratch);
   dsprc_put(&jit->gpr, DSP_REG_SR, true);
}

/* The same, with SR_CARRY set if carry_from is greater, unsigned, or with or_equal the same */
void dspjit_update_sr64_carry(
      dsp_emitter_t *jit, X64Reg val, X64Reg carry_from, bool or_equal, X64Reg scratch)
{
   const x64_oparg_t sr_reg = dsprc_get(&jit->gpr, DSP_REG_SR, true);

   common_x64_and(&jit->code.emit, 16, sr_reg, common_x64_imm16((u16)~SR_CMP_MASK));
   common_x64_cmp(&jit->code.emit, 64, common_x64_r(carry_from), common_x64_r(val));
   dspjit_set_sr_flag(jit, sr_reg, or_equal ? CC_AE : CC_A, 0, scratch);
   dspjit_set_sr_value(jit, sr_reg, val, 64, 31, scratch);
   dspjit_set_sr_over_s32(jit, sr_reg, val, scratch);
   dsprc_put(&jit->gpr, DSP_REG_SR, true);
}

/* Updates SR based on a 64-bit value computed by result = val1 + val2 or result = val1 - val2
 * Clobbers val1, val2 and scratch */
void dspjit_update_sr64_add_sub(
      dsp_emitter_t *jit, X64Reg val1, X64Reg val2, X64Reg result, X64Reg scratch, bool subtract)
{
   x64_emitter_t *emit = &jit->code.emit;
   x64_oparg_t sr_reg;

   /* Note that x86 uses a different definition of carry than the DSP: it is set if val1 > result
    * for a sum, val1 >= result for a difference */
   dspjit_update_sr64_carry(jit, result, val1, subtract, scratch);

   /* Overflow (add) = ((val1 ^ res) & (val2 ^ res)) < 0
    * Overflow (sub) = ((val1 ^ res) & (-val2 ^ res)) < 0 */
   if (subtract)
      common_x64_neg(emit, 64, common_x64_r(val2));
   common_x64_xor(emit, 64, common_x64_r(val1), common_x64_r(result));
   common_x64_xor(emit, 64, common_x64_r(val2), common_x64_r(result));
   common_x64_and(emit, 64, common_x64_r(val1), common_x64_r(val2));
   common_x64_sar(emit, 64, common_x64_r(val1), common_x64_imm8(63));
   common_x64_and(
         emit, 32, common_x64_r(val1), common_x64_imm32(SR_OVERFLOW | SR_OVERFLOW_STICKY));

   sr_reg = dsprc_get(&jit->gpr, DSP_REG_SR, true);
   common_x64_or(emit, 16, sr_reg, common_x64_r(val1));
   dsprc_put(&jit->gpr, DSP_REG_SR, true);
}

/* In: val: s16 (middle)
 * Clobbers scratch */
void dspjit_update_sr16(dsp_emitter_t *jit, X64Reg val, X64Reg scratch)
{
   const x64_oparg_t sr_reg = dsprc_get(&jit->gpr, DSP_REG_SR, true);

   common_x64_and(&jit->code.emit, 16, sr_reg, common_x64_imm16((u16)~SR_CMP_MASK));
   dspjit_set_sr_value(jit, sr_reg, val, 16, 15, scratch);
   dsprc_put(&jit->gpr, DSP_REG_SR, true);
}

/* In: val: s16 (middle)
 * In: full_val: s64
 * Clobbers scratch */
void dspjit_update_sr16_over_s32(
      dsp_emitter_t *jit, X64Reg val, X64Reg full_val, X64Reg scratch)
{
   const x64_oparg_t sr_reg = dsprc_get(&jit->gpr, DSP_REG_SR, true);

   common_x64_and(&jit->code.emit, 16, sr_reg, common_x64_imm16((u16)~SR_CMP_MASK));
   dspjit_set_sr_value(jit, sr_reg, val, 16, 15, scratch);
   dspjit_set_sr_over_s32(jit, sr_reg, full_val, scratch);
   dsprc_put(&jit->gpr, DSP_REG_SR, true);
}
