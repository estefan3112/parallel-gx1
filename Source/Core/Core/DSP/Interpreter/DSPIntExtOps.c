/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/DSP/Interpreter/DSPIntUtil.h"

/* Extended opcodes do not exist on their own. These opcodes can only be
 * attached to opcodes that allow extending (8 (or 7) lower bits of opcode not used by
 * opcode). Extended opcodes do not modify program counter $pc register. */

/* Most of the suffixes increment or decrement one or more addressing registers
 * (the first four, ARx). The increment/decrement is either 1, or the
 * corresponding "index" register (the second four, IXx). The addressing
 * registers will wrap in odd ways, dictated by the corresponding wrapping
 * register, WR0-3. */

static bool dspint_is_same_mem_area(u16 a, u16 b)
{
   /* LM: tested on Wii */
   return (a >> 10) == (b >> 10);
}

/* DR $arR
 * xxxx xxxx 0000 01rr
 * Decrement addressing register $arR. */
void dspint_dr(dsp_interpreter_t *in, u16 opc)
{
   dspint_write_to_back_log(in, 0, opc & 0x3, dspint_decrement_address_register(in, opc & 0x3));
}

/* IR $arR
 * xxxx xxxx 0000 10rr
 * Increment addressing register $arR. */
void dspint_ir(dsp_interpreter_t *in, u16 opc)
{
   dspint_write_to_back_log(in, 0, opc & 0x3, dspint_increment_address_register(in, opc & 0x3));
}

/* NR $arR
 * xxxx xxxx 0000 11rr
 * Add corresponding indexing register $ixR to addressing register $arR. */
void dspint_nr(dsp_interpreter_t *in, u16 opc)
{
   const u8 reg = opc & 0x3;
   sdsp_t *state = in->state;

   dspint_write_to_back_log(
         in, 0, reg, dspint_increase_address_register(in, reg, (s16)state->r.ix[reg]));
}

/* MV $axD.D, $acS.S
 * xxxx xxxx 0001 ddss
 * Move value of $acS.S to the $axD.D. */
void dspint_mv(dsp_interpreter_t *in, u16 opc)
{
   const u8 sreg = (opc & 0x3) + DSP_REG_ACL0;
   const u8 dreg = ((opc >> 2) & 0x3);

   dspint_write_to_back_log(in, 0, dreg + DSP_REG_AXL0, dspint_op_read_register(in, sreg));
}

/* S @$arD, $acS.S
 * xxxx xxxx 001s s0dd
 * Store value of $acS.S in the memory pointed by register $arD.
 * Post increment register $arD. */
void dspint_s(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = opc & 0x3;
   const u8 sreg = ((opc >> 3) & 0x3) + DSP_REG_ACL0;
   sdsp_t *state = in->state;

   sdsp_write_dmem(state, state->r.ar[dreg], dspint_op_read_register(in, sreg));
   dspint_write_to_back_log(in, 0, dreg, dspint_increment_address_register(in, dreg));
}

/* SN @$arD, $acS.S
 * xxxx xxxx 001s s1dd
 * Store value of register $acS.S in the memory pointed by register $arD.
 * Add indexing register $ixD to register $arD. */
void dspint_sn(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = opc & 0x3;
   const u8 sreg = ((opc >> 3) & 0x3) + DSP_REG_ACL0;
   sdsp_t *state = in->state;

   sdsp_write_dmem(state, state->r.ar[dreg], dspint_op_read_register(in, sreg));
   dspint_write_to_back_log(
         in, 0, dreg, dspint_increase_address_register(in, dreg, (s16)state->r.ix[dreg]));
}

/* L $axD.D, @$arS
 * xxxx xxxx 01dd d0ss
 * Load $axD.D/$acD.D with value from memory pointed by register $arS.
 * Post increment register $arS. */
void dspint_l(dsp_interpreter_t *in, u16 opc)
{
   const u8 sreg = opc & 0x3;
   const u8 dreg = ((opc >> 3) & 0x7) + DSP_REG_AXL0;
   sdsp_t *state = in->state;

   if (dreg >= DSP_REG_ACM0 && dspint_is_sr_flag_set(in, SR_40_MODE_BIT))
   {
      const u16 val = sdsp_read_dmem(state, state->r.ar[sreg]);

      dspint_write_to_back_log(
            in, 0, dreg - DSP_REG_ACM0 + DSP_REG_ACH0, (val & 0x8000) != 0 ? 0xFFFF : 0x0000);
      dspint_write_to_back_log(in, 1, dreg, val);
      dspint_write_to_back_log(in, 2, dreg - DSP_REG_ACM0 + DSP_REG_ACL0, 0);
      dspint_write_to_back_log(in, 3, sreg, dspint_increment_address_register(in, sreg));
   }
   else
   {
      dspint_write_to_back_log(in, 0, dreg, sdsp_read_dmem(state, state->r.ar[sreg]));
      dspint_write_to_back_log(in, 1, sreg, dspint_increment_address_register(in, sreg));
   }
}

/* LN $axD.D, @$arS
 * xxxx xxxx 01dd d1ss
 * Load $axD.D/$acD.D with value from memory pointed by register $arS.
 * Add indexing register $ixS to register $arS. */
void dspint_ln(dsp_interpreter_t *in, u16 opc)
{
   const u8 sreg = opc & 0x3;
   const u8 dreg = ((opc >> 3) & 0x7) + DSP_REG_AXL0;
   sdsp_t *state = in->state;

   if (dreg >= DSP_REG_ACM0 && dspint_is_sr_flag_set(in, SR_40_MODE_BIT))
   {
      const u16 val = sdsp_read_dmem(state, state->r.ar[sreg]);

      dspint_write_to_back_log(
            in, 0, dreg - DSP_REG_ACM0 + DSP_REG_ACH0, (val & 0x8000) != 0 ? 0xFFFF : 0x0000);
      dspint_write_to_back_log(in, 1, dreg, val);
      dspint_write_to_back_log(in, 2, dreg - DSP_REG_ACM0 + DSP_REG_ACL0, 0);
      dspint_write_to_back_log(
            in, 3, sreg, dspint_increase_address_register(in, sreg, (s16)state->r.ix[sreg]));
   }
   else
   {
      dspint_write_to_back_log(in, 0, dreg, sdsp_read_dmem(state, state->r.ar[sreg]));
      dspint_write_to_back_log(
            in, 1, sreg, dspint_increase_address_register(in, sreg, (s16)state->r.ix[sreg]));
   }
}

/* LS $axD.D, $acS.m
 * xxxx xxxx 10dd 000s
 * Load register $axD.D with value from memory pointed by register
 * $ar0. Store value from register $acS.m to memory location pointed by
 * register $ar3. Increment both $ar0 and $ar3. */
void dspint_ls(dsp_interpreter_t *in, u16 opc)
{
   const u8 sreg = (opc & 0x1) + DSP_REG_ACM0;
   const u8 dreg = ((opc >> 4) & 0x3) + DSP_REG_AXL0;
   sdsp_t *state = in->state;

   sdsp_write_dmem(state, state->r.ar[3], dspint_op_read_register(in, sreg));

   dspint_write_to_back_log(in, 0, dreg, sdsp_read_dmem(state, state->r.ar[0]));
   dspint_write_to_back_log(in, 1, DSP_REG_AR3, dspint_increment_address_register(in, DSP_REG_AR3));
   dspint_write_to_back_log(in, 2, DSP_REG_AR0, dspint_increment_address_register(in, DSP_REG_AR0));
}

/* LSN $axD.D, $acS.m
 * xxxx xxxx 10dd 010s
 * Load register $axD.D with value from memory pointed by register
 * $ar0. Store value from register $acS.m to memory location pointed by
 * register $ar3. Add corresponding indexing register $ix0 to addressing
 * register $ar0 and increment $ar3. */
void dspint_lsn(dsp_interpreter_t *in, u16 opc)
{
   const u8 sreg = (opc & 0x1) + DSP_REG_ACM0;
   const u8 dreg = ((opc >> 4) & 0x3) + DSP_REG_AXL0;
   sdsp_t *state = in->state;

   sdsp_write_dmem(state, state->r.ar[3], dspint_op_read_register(in, sreg));

   dspint_write_to_back_log(in, 0, dreg, sdsp_read_dmem(state, state->r.ar[0]));
   dspint_write_to_back_log(in, 1, DSP_REG_AR3, dspint_increment_address_register(in, DSP_REG_AR3));
   dspint_write_to_back_log(in, 2, DSP_REG_AR0,
         dspint_increase_address_register(in, DSP_REG_AR0, (s16)state->r.ix[0]));
}

/* LSM $axD.D, $acS.m
 * xxxx xxxx 10dd 100s
 * Load register $axD.D with value from memory pointed by register
 * $ar0. Store value from register $acS.m to memory location pointed by
 * register $ar3. Add corresponding indexing register $ix3 to addressing
 * register $ar3 and increment $ar0. */
void dspint_lsm(dsp_interpreter_t *in, u16 opc)
{
   const u8 sreg = (opc & 0x1) + DSP_REG_ACM0;
   const u8 dreg = ((opc >> 4) & 0x3) + DSP_REG_AXL0;
   sdsp_t *state = in->state;

   sdsp_write_dmem(state, state->r.ar[3], dspint_op_read_register(in, sreg));

   dspint_write_to_back_log(in, 0, dreg, sdsp_read_dmem(state, state->r.ar[0]));
   dspint_write_to_back_log(in, 1, DSP_REG_AR3,
         dspint_increase_address_register(in, DSP_REG_AR3, (s16)state->r.ix[3]));
   dspint_write_to_back_log(in, 2, DSP_REG_AR0, dspint_increment_address_register(in, DSP_REG_AR0));
}

/* LSMN $axD.D, $acS.m
 * xxxx xxxx 10dd 110s
 * Load register $axD.D with value from memory pointed by register
 * $ar0. Store value from register $acS.m to memory location pointed by
 * register $ar3. Add corresponding indexing register $ix0 to addressing
 * register $ar0 and add corresponding indexing register $ix3 to addressing
 * register $ar3. */
void dspint_lsnm(dsp_interpreter_t *in, u16 opc)
{
   const u8 sreg = (opc & 0x1) + DSP_REG_ACM0;
   const u8 dreg = ((opc >> 4) & 0x3) + DSP_REG_AXL0;
   sdsp_t *state = in->state;

   sdsp_write_dmem(state, state->r.ar[3], dspint_op_read_register(in, sreg));

   dspint_write_to_back_log(in, 0, dreg, sdsp_read_dmem(state, state->r.ar[0]));
   dspint_write_to_back_log(in, 1, DSP_REG_AR3,
         dspint_increase_address_register(in, DSP_REG_AR3, (s16)state->r.ix[3]));
   dspint_write_to_back_log(in, 2, DSP_REG_AR0,
         dspint_increase_address_register(in, DSP_REG_AR0, (s16)state->r.ix[0]));
}

/* SL $acS.m, $axD.D
 * xxxx xxxx 10dd 001s
 * Store value from register $acS.m to memory location pointed by register
 * $ar0. Load register $axD.D with value from memory pointed by register
 * $ar3. Increment both $ar0 and $ar3. */
void dspint_sl(dsp_interpreter_t *in, u16 opc)
{
   const u8 sreg = (opc & 0x1) + DSP_REG_ACM0;
   const u8 dreg = ((opc >> 4) & 0x3) + DSP_REG_AXL0;
   sdsp_t *state = in->state;

   sdsp_write_dmem(state, state->r.ar[0], dspint_op_read_register(in, sreg));

   dspint_write_to_back_log(in, 0, dreg, sdsp_read_dmem(state, state->r.ar[3]));
   dspint_write_to_back_log(in, 1, DSP_REG_AR3, dspint_increment_address_register(in, DSP_REG_AR3));
   dspint_write_to_back_log(in, 2, DSP_REG_AR0, dspint_increment_address_register(in, DSP_REG_AR0));
}

/* SLN $acS.m, $axD.D
 * xxxx xxxx 10dd 011s
 * Store value from register $acS.m to memory location pointed by register
 * $ar0. Load register $axD.D with value from memory pointed by register
 * $ar3. Add corresponding indexing register $ix0 to addressing register $ar0
 * and increment $ar3. */
void dspint_sln(dsp_interpreter_t *in, u16 opc)
{
   const u8 sreg = (opc & 0x1) + DSP_REG_ACM0;
   const u8 dreg = ((opc >> 4) & 0x3) + DSP_REG_AXL0;
   sdsp_t *state = in->state;

   sdsp_write_dmem(state, state->r.ar[0], dspint_op_read_register(in, sreg));

   dspint_write_to_back_log(in, 0, dreg, sdsp_read_dmem(state, state->r.ar[3]));
   dspint_write_to_back_log(in, 1, DSP_REG_AR3, dspint_increment_address_register(in, DSP_REG_AR3));
   dspint_write_to_back_log(in, 2, DSP_REG_AR0,
         dspint_increase_address_register(in, DSP_REG_AR0, (s16)state->r.ix[0]));
}

/* SLM $acS.m, $axD.D
 * xxxx xxxx 10dd 101s
 * Store value from register $acS.m to memory location pointed by register
 * $ar0. Load register $axD.D with value from memory pointed by register
 * $ar3. Add corresponding indexing register $ix3 to addressing register $ar3
 * and increment $ar0. */
void dspint_slm(dsp_interpreter_t *in, u16 opc)
{
   const u8 sreg = (opc & 0x1) + DSP_REG_ACM0;
   const u8 dreg = ((opc >> 4) & 0x3) + DSP_REG_AXL0;
   sdsp_t *state = in->state;

   sdsp_write_dmem(state, state->r.ar[0], dspint_op_read_register(in, sreg));

   dspint_write_to_back_log(in, 0, dreg, sdsp_read_dmem(state, state->r.ar[3]));
   dspint_write_to_back_log(in, 1, DSP_REG_AR3,
         dspint_increase_address_register(in, DSP_REG_AR3, (s16)state->r.ix[3]));
   dspint_write_to_back_log(in, 2, DSP_REG_AR0, dspint_increment_address_register(in, DSP_REG_AR0));
}

/* SLMN $acS.m, $axD.D
 * xxxx xxxx 10dd 111s
 * Store value from register $acS.m to memory location pointed by register
 * $ar0. Load register $axD.D with value from memory pointed by register
 * $ar3. Add corresponding indexing register $ix0 to addressing register $ar0
 * and add corresponding indexing register $ix3 to addressing register $ar3. */
void dspint_slnm(dsp_interpreter_t *in, u16 opc)
{
   const u8 sreg = (opc & 0x1) + DSP_REG_ACM0;
   const u8 dreg = ((opc >> 4) & 0x3) + DSP_REG_AXL0;
   sdsp_t *state = in->state;

   sdsp_write_dmem(state, state->r.ar[0], dspint_op_read_register(in, sreg));

   dspint_write_to_back_log(in, 0, dreg, sdsp_read_dmem(state, state->r.ar[3]));
   dspint_write_to_back_log(in, 1, DSP_REG_AR3,
         dspint_increase_address_register(in, DSP_REG_AR3, (s16)state->r.ix[3]));
   dspint_write_to_back_log(in, 2, DSP_REG_AR0,
         dspint_increase_address_register(in, DSP_REG_AR0, (s16)state->r.ix[0]));
}

/* LD $ax0.D, $ax1.R, @$arS
 * xxxx xxxx 11dr 00ss
 * Load register $ax0.D (either $ax0.l or $ax0.h) with value from memory pointed by register $arS.
 * Load register $ax1.R (either $ax1.l or $ax1.h) with value from memory pointed by register $ar3.
 * Increment both $arS and $ar3.
 * S cannot be 3, as that encodes LDAX.  Thus $arS and $ar3 are known to be distinct.
 * If $ar0 and $ar3 point into the same memory page (upper 6 bits of addr are the same -> games are
 * not doing that!) then the value pointed by $ar0 is loaded to BOTH $ax0.D and $ax1.R.
 * If $ar0 points into an invalid memory page (ie 0x2000), then $ax0.D keeps its old value. (not
 * implemented yet)
 * If $ar3 points into an invalid memory page, then $ax1.R gets the same value as $ax0.D. (not
 * implemented yet) */
void dspint_ld(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 5) & 0x1;
   const u8 rreg = (opc >> 4) & 0x1;
   const u8 sreg = opc & 0x3;
   sdsp_t *state = in->state;

   dspint_write_to_back_log(
         in, 0, (dreg << 1) + DSP_REG_AXL0, sdsp_read_dmem(state, state->r.ar[sreg]));

   if (dspint_is_same_mem_area(state->r.ar[sreg], state->r.ar[3]))
      dspint_write_to_back_log(
            in, 1, (rreg << 1) + DSP_REG_AXL1, sdsp_read_dmem(state, state->r.ar[sreg]));
   else
      dspint_write_to_back_log(
            in, 1, (rreg << 1) + DSP_REG_AXL1, sdsp_read_dmem(state, state->r.ar[3]));

   dspint_write_to_back_log(in, 2, sreg, dspint_increment_address_register(in, sreg));

   dspint_write_to_back_log(in, 3, DSP_REG_AR3, dspint_increment_address_register(in, DSP_REG_AR3));
}

/* LDAX $axR, @$arS
 * xxxx xxxx 11sr 0011
 * Load register $axR.h with value from memory pointed by register $arS.
 * Load register $axR.l with value from memory pointed by register $ar3.
 * Increment both $arS and $ar3. */
void dspint_ldax(dsp_interpreter_t *in, u16 opc)
{
   const u8 sreg = (opc >> 5) & 0x1;
   const u8 rreg = (opc >> 4) & 0x1;
   sdsp_t *state = in->state;

   dspint_write_to_back_log(in, 0, rreg + DSP_REG_AXH0, sdsp_read_dmem(state, state->r.ar[sreg]));

   if (dspint_is_same_mem_area(state->r.ar[sreg], state->r.ar[3]))
      dspint_write_to_back_log(
            in, 1, rreg + DSP_REG_AXL0, sdsp_read_dmem(state, state->r.ar[sreg]));
   else
      dspint_write_to_back_log(in, 1, rreg + DSP_REG_AXL0, sdsp_read_dmem(state, state->r.ar[3]));

   dspint_write_to_back_log(in, 2, sreg, dspint_increment_address_register(in, sreg));

   dspint_write_to_back_log(in, 3, DSP_REG_AR3, dspint_increment_address_register(in, DSP_REG_AR3));
}

/* LDN $ax0.D, $ax1.R, @$arS
 * xxxx xxxx 11dr 01ss */
void dspint_ldn(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 5) & 0x1;
   const u8 rreg = (opc >> 4) & 0x1;
   const u8 sreg = opc & 0x3;
   sdsp_t *state = in->state;

   dspint_write_to_back_log(
         in, 0, (dreg << 1) + DSP_REG_AXL0, sdsp_read_dmem(state, state->r.ar[sreg]));

   if (dspint_is_same_mem_area(state->r.ar[sreg], state->r.ar[3]))
      dspint_write_to_back_log(
            in, 1, (rreg << 1) + DSP_REG_AXL1, sdsp_read_dmem(state, state->r.ar[sreg]));
   else
      dspint_write_to_back_log(
            in, 1, (rreg << 1) + DSP_REG_AXL1, sdsp_read_dmem(state, state->r.ar[3]));

   dspint_write_to_back_log(
         in, 2, sreg, dspint_increase_address_register(in, sreg, (s16)state->r.ix[sreg]));

   dspint_write_to_back_log(in, 3, DSP_REG_AR3, dspint_increment_address_register(in, DSP_REG_AR3));
}

/* LDAXN $axR, @$arS
 * xxxx xxxx 11sr 0111 */
void dspint_ldaxn(dsp_interpreter_t *in, u16 opc)
{
   const u8 sreg = (opc >> 5) & 0x1;
   const u8 rreg = (opc >> 4) & 0x1;
   sdsp_t *state = in->state;

   dspint_write_to_back_log(in, 0, rreg + DSP_REG_AXH0, sdsp_read_dmem(state, state->r.ar[sreg]));

   if (dspint_is_same_mem_area(state->r.ar[sreg], state->r.ar[3]))
      dspint_write_to_back_log(
            in, 1, rreg + DSP_REG_AXL0, sdsp_read_dmem(state, state->r.ar[sreg]));
   else
      dspint_write_to_back_log(in, 1, rreg + DSP_REG_AXL0, sdsp_read_dmem(state, state->r.ar[3]));

   dspint_write_to_back_log(
         in, 2, sreg, dspint_increase_address_register(in, sreg, (s16)state->r.ix[sreg]));

   dspint_write_to_back_log(in, 3, DSP_REG_AR3, dspint_increment_address_register(in, DSP_REG_AR3));
}

/* LDM $ax0.D, $ax1.R, @$arS
 * xxxx xxxx 11dr 10ss */
void dspint_ldm(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 5) & 0x1;
   const u8 rreg = (opc >> 4) & 0x1;
   const u8 sreg = opc & 0x3;
   sdsp_t *state = in->state;

   dspint_write_to_back_log(
         in, 0, (dreg << 1) + DSP_REG_AXL0, sdsp_read_dmem(state, state->r.ar[sreg]));

   if (dspint_is_same_mem_area(state->r.ar[sreg], state->r.ar[3]))
      dspint_write_to_back_log(
            in, 1, (rreg << 1) + DSP_REG_AXL1, sdsp_read_dmem(state, state->r.ar[sreg]));
   else
      dspint_write_to_back_log(
            in, 1, (rreg << 1) + DSP_REG_AXL1, sdsp_read_dmem(state, state->r.ar[3]));

   dspint_write_to_back_log(in, 2, sreg, dspint_increment_address_register(in, sreg));

   dspint_write_to_back_log(in, 3, DSP_REG_AR3,
         dspint_increase_address_register(in, DSP_REG_AR3, (s16)state->r.ix[3]));
}

/* LDAXM $axR, @$arS
 * xxxx xxxx 11sr 1011 */
void dspint_ldaxm(dsp_interpreter_t *in, u16 opc)
{
   const u8 sreg = (opc >> 5) & 0x1;
   const u8 rreg = (opc >> 4) & 0x1;
   sdsp_t *state = in->state;

   dspint_write_to_back_log(in, 0, rreg + DSP_REG_AXH0, sdsp_read_dmem(state, state->r.ar[sreg]));

   if (dspint_is_same_mem_area(state->r.ar[sreg], state->r.ar[3]))
      dspint_write_to_back_log(
            in, 1, rreg + DSP_REG_AXL0, sdsp_read_dmem(state, state->r.ar[sreg]));
   else
      dspint_write_to_back_log(in, 1, rreg + DSP_REG_AXL0, sdsp_read_dmem(state, state->r.ar[3]));

   dspint_write_to_back_log(in, 2, sreg, dspint_increment_address_register(in, sreg));

   dspint_write_to_back_log(in, 3, DSP_REG_AR3,
         dspint_increase_address_register(in, DSP_REG_AR3, (s16)state->r.ix[3]));
}

/* LDNM $ax0.D, $ax1.R, @$arS
 * xxxx xxxx 11dr 11ss */
void dspint_ldnm(dsp_interpreter_t *in, u16 opc)
{
   const u8 dreg = (opc >> 5) & 0x1;
   const u8 rreg = (opc >> 4) & 0x1;
   const u8 sreg = opc & 0x3;
   sdsp_t *state = in->state;

   dspint_write_to_back_log(
         in, 0, (dreg << 1) + DSP_REG_AXL0, sdsp_read_dmem(state, state->r.ar[sreg]));

   if (dspint_is_same_mem_area(state->r.ar[sreg], state->r.ar[3]))
      dspint_write_to_back_log(
            in, 1, (rreg << 1) + DSP_REG_AXL1, sdsp_read_dmem(state, state->r.ar[sreg]));
   else
      dspint_write_to_back_log(
            in, 1, (rreg << 1) + DSP_REG_AXL1, sdsp_read_dmem(state, state->r.ar[3]));

   dspint_write_to_back_log(
         in, 2, sreg, dspint_increase_address_register(in, sreg, (s16)state->r.ix[sreg]));

   dspint_write_to_back_log(in, 3, DSP_REG_AR3,
         dspint_increase_address_register(in, DSP_REG_AR3, (s16)state->r.ix[3]));
}

/* LDAXNM $axR, @$arS
 * xxxx xxxx 11dr 1111 */
void dspint_ldaxnm(dsp_interpreter_t *in, u16 opc)
{
   const u8 sreg = (opc >> 5) & 0x1;
   const u8 rreg = (opc >> 4) & 0x1;
   sdsp_t *state = in->state;

   dspint_write_to_back_log(in, 0, rreg + DSP_REG_AXH0, sdsp_read_dmem(state, state->r.ar[sreg]));

   if (dspint_is_same_mem_area(state->r.ar[sreg], state->r.ar[3]))
      dspint_write_to_back_log(
            in, 1, rreg + DSP_REG_AXL0, sdsp_read_dmem(state, state->r.ar[sreg]));
   else
      dspint_write_to_back_log(in, 1, rreg + DSP_REG_AXL0, sdsp_read_dmem(state, state->r.ar[3]));

   dspint_write_to_back_log(
         in, 2, sreg, dspint_increase_address_register(in, sreg, (s16)state->r.ix[sreg]));

   dspint_write_to_back_log(in, 3, DSP_REG_AR3,
         dspint_increase_address_register(in, DSP_REG_AR3, (s16)state->r.ix[3]));
}

void dspint_nop_ext(dsp_interpreter_t *in, u16 opc)
{
   (void)in;
   (void)opc;
}
