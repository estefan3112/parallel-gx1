/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Additional copyrights go to Duddie and Tratax (c) 2004 */

#include "Core/DSP/Interpreter/DSPIntUtil.h"

/* SRSH @M, $acS.h
 * 0010 10ss mmmm mmmm
 * Move value from register $acS.h to data memory pointed by address
 * CR[0-7] | M. That is, the upper 8 bits of the address are the
 * bottom 8 bits from CR, and the lower 8 bits are from the 8-bit immediate. */
void dspint_srsh(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state = in->state;
   const u8 reg = (u8)(((opc >> 8) & 0x1) + DSP_REG_ACH0);
   const u16 addr = (u16)((state->r.cr << 8) | (opc & 0xFF));

   sdsp_write_dmem(state, addr, dspint_op_read_register(in, reg));
}

/* SRS @M, $(0x1C+S)
 * 0010 11ss mmmm mmmm
 * Move value from register $(0x1C+S) to data memory pointed by address
 * CR[0-7] | M. That is, the upper 8 bits of the address are the
 * bottom 8 bits from CR, and the lower 8 bits are from the 8-bit immediate. */
void dspint_srs(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state = in->state;
   const u8 reg = (u8)(((opc >> 8) & 0x3) + DSP_REG_ACL0);
   const u16 addr = (u16)((state->r.cr << 8) | (opc & 0xFF));

   sdsp_write_dmem(state, addr, dspint_op_read_register(in, reg));
}

/* LRS $(0x18+D), @M
 * 0010 0ddd mmmm mmmm
 * Move value from data memory pointed by address CR[0-7] | M to register
 * $(0x18+D).  That is, the upper 8 bits of the address are the bottom 8 bits
 * from CR, and the lower 8 bits are from the 8-bit immediate. */
void dspint_lrs(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state = in->state;
   const u8 reg = (u8)(((opc >> 8) & 0x7) + 0x18);
   const u16 addr = (u16)((state->r.cr << 8) | (opc & 0xFF));

   dspint_op_write_register(in, reg, sdsp_read_dmem(state, addr));
   dspint_conditional_extend_accum(in, reg);
}

/* LR $D, @M
 * 0000 0000 110d dddd
 * mmmm mmmm mmmm mmmm
 * Move value from data memory pointed by address M to register $D. */
void dspint_lr(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state = in->state;
   const u8 reg = opc & 0x1F;
   const u16 addr = sdsp_fetch(state);
   const u16 val = sdsp_read_dmem(state, addr);

   dspint_op_write_register(in, reg, val);
   dspint_conditional_extend_accum(in, reg);
}

/* SR @M, $S
 * 0000 0000 111s ssss
 * mmmm mmmm mmmm mmmm
 * Store value from register $S to a memory pointed by address M. */
void dspint_sr(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state = in->state;
   const u8 reg = opc & 0x1F;
   const u16 addr = sdsp_fetch(state);

   sdsp_write_dmem(state, addr, dspint_op_read_register(in, reg));
}

/* SI @M, #I
 * 0001 0110 mmmm mmmm
 * iiii iiii iiii iiii
 * Store 16-bit immediate value I to a memory location pointed by address
 * M (M is 8-bit value sign extended). */
void dspint_si(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state = in->state;
   const u16 addr = (u16)((s8)opc);
   const u16 imm = sdsp_fetch(state);

   sdsp_write_dmem(state, addr, imm);
}

/* LRR $D, @$arS
 * 0001 1000 0ssd dddd
 * Move value from data memory pointed by addressing register $arS to register $D. */
void dspint_lrr(dsp_interpreter_t *in, u16 opc)
{
   const u8 sreg = (opc >> 5) & 0x3;
   const u8 dreg = opc & 0x1f;
   sdsp_t *state = in->state;

   const u16 val = sdsp_read_dmem(state, dspint_op_read_register(in, sreg));

   dspint_op_write_register(in, dreg, val);
   dspint_conditional_extend_accum(in, dreg);
}

/* LRRD $D, @$arS
 * 0001 1000 1ssd dddd
 * Move value from data memory pointed by addressing register $arS to register $D.
 * Decrement register $arS. */
void dspint_lrrd(dsp_interpreter_t *in, u16 opc)
{
   const u8 sreg = (opc >> 5) & 0x3;
   const u8 dreg = opc & 0x1f;
   sdsp_t *state = in->state;

   const u16 val = sdsp_read_dmem(state, dspint_op_read_register(in, sreg));

   dspint_op_write_register(in, dreg, val);
   dspint_conditional_extend_accum(in, dreg);
   state->r.ar[sreg] = dspint_decrement_address_register(in, sreg);
}

/* LRRI $D, @$arS
 * 0001 1001 0ssd dddd
 * Move value from data memory pointed by addressing register $arS to register $D.
 * Increment register $arS. */
void dspint_lrri(dsp_interpreter_t *in, u16 opc)
{
   const u8 sreg = (opc >> 5) & 0x3;
   const u8 dreg = opc & 0x1f;
   sdsp_t *state = in->state;

   const u16 val = sdsp_read_dmem(state, dspint_op_read_register(in, sreg));

   dspint_op_write_register(in, dreg, val);
   dspint_conditional_extend_accum(in, dreg);
   state->r.ar[sreg] = dspint_increment_address_register(in, sreg);
}

/* LRRN $D, @$arS
 * 0001 1001 1ssd dddd
 * Move value from data memory pointed by addressing register $arS to register $D.
 * Add corresponding indexing register $ixS to register $arS. */
void dspint_lrrn(dsp_interpreter_t *in, u16 opc)
{
   const u8 sreg = (opc >> 5) & 0x3;
   const u8 dreg = opc & 0x1f;
   sdsp_t *state = in->state;

   const u16 val = sdsp_read_dmem(state, dspint_op_read_register(in, sreg));

   dspint_op_write_register(in, dreg, val);
   dspint_conditional_extend_accum(in, dreg);
   state->r.ar[sreg] = dspint_increase_address_register(in, sreg, (s16)state->r.ix[sreg]);
}

/* SRR @$arD, $S
 * 0001 1010 0dds ssss
 * Store value from source register $S to a memory location pointed by
 * addressing register $arD. */
void dspint_srr(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 5) & 0x3;
   const u8 sreg = opc & 0x1f;
   sdsp_t *state = in->state;

   sdsp_write_dmem(state, state->r.ar[dreg], dspint_op_read_register(in, sreg));
}

/* SRRD @$arD, $S
 * 0001 1010 1dds ssss
 * Store value from source register $S to a memory location pointed by
 * addressing register $arD. Decrement register $arD. */
void dspint_srrd(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 5) & 0x3;
   const u8 sreg = opc & 0x1f;
   sdsp_t *state = in->state;

   sdsp_write_dmem(state, state->r.ar[dreg], dspint_op_read_register(in, sreg));

   state->r.ar[dreg] = dspint_decrement_address_register(in, dreg);
}

/* SRRI @$arD, $S
 * 0001 1011 0dds ssss
 * Store value from source register $S to a memory location pointed by
 * addressing register $arD. Increment register $arD. */
void dspint_srri(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 5) & 0x3;
   const u8 sreg = opc & 0x1f;
   sdsp_t *state = in->state;

   sdsp_write_dmem(state, state->r.ar[dreg], dspint_op_read_register(in, sreg));

   state->r.ar[dreg] = dspint_increment_address_register(in, dreg);
}

/* SRRN @$arD, $S
 * 0001 1011 1dds ssss
 * Store value from source register $S to a memory location pointed by
 * addressing register $arD. Add corresponding indexing register $ixD to register $arD. */
void dspint_srrn(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 5) & 0x3;
   const u8 sreg = opc & 0x1f;
   sdsp_t *state = in->state;

   sdsp_write_dmem(state, state->r.ar[dreg], dspint_op_read_register(in, sreg));

   state->r.ar[dreg] = dspint_increase_address_register(in, dreg, (s16)state->r.ix[dreg]);
}

/* ILRR $acD.m, @$arS
 * 0000 001d 0001 00ss
 * Move value from instruction memory pointed by addressing register
 * $arS to mid accumulator register $acD.m. */
void dspint_ilrr(dsp_interpreter_t *in, u16 opc)
{
   const u16 reg = opc & 0x3;
   const u16 dreg = DSP_REG_ACM0 + ((opc >> 8) & 1);
   sdsp_t *state = in->state;

   state->r.ac[dreg - DSP_REG_ACM0].part.m = sdsp_read_imem(state, state->r.ar[reg]);
   dspint_conditional_extend_accum(in, dreg);
}

/* ILRRD $acD.m, @$arS
 * 0000 001d 0001 01ss
 * Move value from instruction memory pointed by addressing register
 * $arS to mid accumulator register $acD.m. Decrement addressing register $arS. */
void dspint_ilrrd(dsp_interpreter_t *in, u16 opc)
{
   const u16 reg = opc & 0x3;
   const u16 dreg = DSP_REG_ACM0 + ((opc >> 8) & 1);
   sdsp_t *state = in->state;

   state->r.ac[dreg - DSP_REG_ACM0].part.m = sdsp_read_imem(state, state->r.ar[reg]);
   dspint_conditional_extend_accum(in, dreg);
   state->r.ar[reg] = dspint_decrement_address_register(in, reg);
}

/* ILRRI $acD.m, @$S
 * 0000 001d 0001 10ss
 * Move value from instruction memory pointed by addressing register
 * $arS to mid accumulator register $acD.m. Increment addressing register $arS. */
void dspint_ilrri(dsp_interpreter_t *in, u16 opc)
{
   const u16 reg = opc & 0x3;
   const u16 dreg = DSP_REG_ACM0 + ((opc >> 8) & 1);
   sdsp_t *state = in->state;

   state->r.ac[dreg - DSP_REG_ACM0].part.m = sdsp_read_imem(state, state->r.ar[reg]);
   dspint_conditional_extend_accum(in, dreg);
   state->r.ar[reg] = dspint_increment_address_register(in, reg);
}

/* ILRRN $acD.m, @$arS
 * 0000 001d 0001 11ss
 * Move value from instruction memory pointed by addressing register
 * $arS to mid accumulator register $acD.m. Add corresponding indexing
 * register $ixS to addressing register $arS. */
void dspint_ilrrn(dsp_interpreter_t *in, u16 opc)
{
   const u16 reg = opc & 0x3;
   const u16 dreg = DSP_REG_ACM0 + ((opc >> 8) & 1);
   sdsp_t *state = in->state;

   state->r.ac[dreg - DSP_REG_ACM0].part.m = sdsp_read_imem(state, state->r.ar[reg]);
   dspint_conditional_extend_accum(in, dreg);
   state->r.ar[reg] = dspint_increase_address_register(in, reg, (s16)state->r.ix[reg]);
}
