/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/DSP/Jit/x64/DSPEmitter.h"

/* It is safe to directly write to the address registers as they are
 * neither read nor written by any extendable opcode. The same is true
 * for memory accesses.
 * It probably even is safe to write to all registers except for
 * SR, ACx.x, AXx.x and PROD, which may be modified by the main op.
 *
 * This code uses EBX to keep the values of the registers written by
 * the extended op so the main op can still access the old values.
 * store_index and store_index2 control where the lower and upper 16bits
 * of EBX are written to. Additionally, the upper 16bits can contain the
 * original SR so we can do sign extension in 40bit mode. There is only
 * the 'ld family of opcodes writing to two registers at the same time,
 * and those always are AXx.x, thus no need to leave space for SR for
 * sign extension. */

/* Of the opcodes that move data, the bit that has the memory's address register added its indexing
 * register to after, instead of incremented; and the one that does the same for $ar3, of those
 * that move two. */
#define EXT_N 0x4
#define EXT_M 0x8

static void dspjit_advance_addr_reg(dsp_emitter_t *jit, int reg, bool by_index)
{
   if (by_index)
      dspjit_increase_addr_reg(jit, reg, reg);
   else
      dspjit_increment_addr_reg(jit, reg);
}

/* Reads the memory at address register sreg into EAX */
static void dspjit_read_ext_value(dsp_emitter_t *jit, u16 sreg)
{
   const X64Reg tmp1 = dsprc_get_xreg(&jit->gpr);

   dspjit_op_read_reg(jit, sreg, tmp1, DSPRC_EXTEND_ZERO);
   dspjit_dmem_read(jit, tmp1);

   dsprc_put_xreg(&jit->gpr, tmp1);
}

/* Pushes the value from the address in sreg into EBX, for dreg */
static void dspjit_push_ext_value(dsp_emitter_t *jit, u16 dreg, u16 sreg)
{
   dspjit_read_ext_value(jit, sreg);
   common_x64_movzx(&jit->code.emit, 32, 16, EBX, common_x64_r(EAX));

   jit->store_index = dreg;
}

/* The same into the upper half of EBX */
static void dspjit_push_ext_value2(dsp_emitter_t *jit, u16 dreg, u16 sreg)
{
   x64_emitter_t *emit = &jit->code.emit;

   dspjit_read_ext_value(jit, sreg);
   common_x64_shl(emit, 32, common_x64_r(EAX), common_x64_imm8(16));
   common_x64_or(emit, 32, common_x64_r(EBX), common_x64_r(EAX));

   jit->store_index2 = dreg;
}

void dspjit_pop_ext_value(dsp_emitter_t *jit)
{
   x64_emitter_t *emit  = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;

   /* in practice, we rarely ever have a non-NX main op
    * with an extended op, so the OR here is either
    * not run (store_index == -1) or ends up OR'ing
    * EBX with 0 (becoming the MOV we have here)
    * nakee wants to keep it clean, so lets do that.
    * [nakeee] the or case never happens in real
    * [nakeee] it's just how the hardware works so we added it */
   if (jit->store_index != -1)
   {
      dspjit_op_write_reg(jit, jit->store_index, RBX);
      if (jit->store_index >= DSP_REG_ACM0 && jit->store_index2 == -1)
      {
         const int acc = jit->store_index - DSP_REG_ACM0;
         x64_fixup_branch_t not_40bit;
         dsp_reg_cache_t c;

         common_x64_test(
               emit, 32, common_x64_r(EBX), common_x64_imm32((u32)SR_40_MODE_BIT << 16));
         not_40bit = common_x64_j_cc(emit, CC_Z, X64_JUMP_NEAR);
         c         = *gpr;
         /* In 40-bit mode, sign extend into whole accum. */
         common_x64_movsx(emit, 32, 16, EAX, common_x64_r(EBX));
         common_x64_shr(emit, 32, common_x64_r(EAX), common_x64_imm8(16));
         dspjit_set_acc_h(jit, acc, common_x64_r(RAX));
         dspjit_set_acc_l(jit, acc, common_x64_imm16(0));
         dsprc_merge(gpr, &c, true);
         common_x64_set_jump_target(emit, not_40bit);
      }
   }

   jit->store_index = -1;

   if (jit->store_index2 != -1)
   {
      common_x64_shr(emit, 32, common_x64_r(EBX), common_x64_imm8(16));
      dspjit_op_write_reg(jit, jit->store_index2, RBX);
   }

   jit->store_index2 = -1;
}

/* DR $arR
 * xxxx xxxx 0000 01rr
 * Decrement addressing register $arR. */
void dspjit_dr(dsp_emitter_t *jit, u16 opc)
{
   dspjit_decrement_addr_reg(jit, opc & 0x3);
}

/* IR $arR
 * xxxx xxxx 0000 10rr
 * Increment addressing register $arR. */
void dspjit_ir(dsp_emitter_t *jit, u16 opc)
{
   dspjit_increment_addr_reg(jit, opc & 0x3);
}

/* NR $arR
 * xxxx xxxx 0000 11rr
 * Add corresponding indexing register $ixR to addressing register $arR. */
void dspjit_nr(dsp_emitter_t *jit, u16 opc)
{
   dspjit_increase_addr_reg(jit, opc & 0x3, opc & 0x3);
}

/* MV $axD.D, $acS.S
 * xxxx xxxx 0001 ddss
 * Move value of $acS.S to the $axD.D. */
void dspjit_mv(dsp_emitter_t *jit, u16 opc)
{
   dspjit_op_read_reg(jit, (opc & 0x3) + DSP_REG_ACL0, RBX, DSPRC_EXTEND_ZERO);
   jit->store_index = ((opc >> 2) & 0x3) + DSP_REG_AXL0;
}

/* Stores register sreg in the memory pointed by address register dreg */
static void dspjit_store_ext(dsp_emitter_t *jit, int dreg, int sreg)
{
   X64Reg tmp1;

   dspjit_op_read_reg(jit, dreg, RAX, DSPRC_EXTEND_ZERO);
   tmp1 = dsprc_get_xreg(&jit->gpr);
   dspjit_op_read_reg(jit, sreg, tmp1, DSPRC_EXTEND_ZERO);
   dspjit_dmem_write(jit, tmp1);
   dsprc_put_xreg(&jit->gpr, tmp1);
}

/* S @$arD, $acS.S
 * xxxx xxxx 001s s0dd
 * Store value of $acS.S in the memory pointed by register $arD.
 * Post increment register $arD.
 *
 * SN @$arD, $acS.S
 * xxxx xxxx 001s s1dd
 * Add indexing register $ixD to register $arD instead. */
void dspjit_s(dsp_emitter_t *jit, u16 opc)
{
   const int dreg = opc & 0x3;

   dspjit_store_ext(jit, dreg, ((opc >> 3) & 0x3) + DSP_REG_ACL0);
   dspjit_advance_addr_reg(jit, dreg, (opc & EXT_N) != 0);
}

/* L $axD.D, @$arS
 * xxxx xxxx 01dd d0ss
 * Load $axD.D/$acD.D with value from memory pointed by register $arS.
 * Post increment register $arS.
 *
 * LN $axD.D, @$arS
 * xxxx xxxx 01dd d1ss
 * Add indexing register $ixS to register $arS instead. */
void dspjit_l(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   const u16 sreg      = opc & 0x3;
   const u16 dreg      = ((opc >> 3) & 0x7) + DSP_REG_AXL0; /* AX?.?, AC?.[LM] */

   dspjit_push_ext_value(jit, dreg, sreg);

   if (dreg >= DSP_REG_ACM0)
   {
      /* save SR too, so we can decide later.
       * even if only for one bit, can only
       * store (up to) two registers in EBX,
       * so store all of SR */
      dspjit_op_read_reg(jit, DSP_REG_SR, RAX, DSPRC_EXTEND_NONE);
      common_x64_shl(emit, 32, common_x64_r(EAX), common_x64_imm8(16));
      common_x64_or(emit, 32, common_x64_r(EBX), common_x64_r(EAX));
   }

   dspjit_advance_addr_reg(jit, sreg, (opc & EXT_N) != 0);
}

/* LS $axD.D, $acS.m
 * xxxx xxxx 10dd mn0s
 * Load register $axD.D with value from memory pointed by register
 * $ar0. Store value from register $acS.m to memory location pointed by
 * register $ar3. Increment both $ar0 and $ar3; with LSN, LSNM ($ar0) and LSM, LSNM ($ar3), add
 * the corresponding indexing register instead. */
void dspjit_ls(dsp_emitter_t *jit, u16 opc)
{
   dspjit_store_ext(jit, DSP_REG_AR3, (opc & 0x1) + DSP_REG_ACM0);
   dspjit_push_ext_value(jit, ((opc >> 4) & 0x3) + DSP_REG_AXL0, DSP_REG_AR0);
   dspjit_advance_addr_reg(jit, DSP_REG_AR3, (opc & EXT_M) != 0);
   dspjit_advance_addr_reg(jit, DSP_REG_AR0, (opc & EXT_N) != 0);
}

/* SL $acS.m, $axD.D
 * xxxx xxxx 10dd mn1s
 * Store value from register $acS.m to memory location pointed by register
 * $ar0. Load register $axD.D with value from memory pointed by register
 * $ar3. The registers move as for LS, with SLN, SLNM ($ar0) and SLM, SLNM ($ar3). */
void dspjit_sl(dsp_emitter_t *jit, u16 opc)
{
   dspjit_store_ext(jit, DSP_REG_AR0, (opc & 0x1) + DSP_REG_ACM0);
   dspjit_push_ext_value(jit, ((opc >> 4) & 0x3) + DSP_REG_AXL0, DSP_REG_AR3);
   dspjit_advance_addr_reg(jit, DSP_REG_AR3, (opc & EXT_M) != 0);
   dspjit_advance_addr_reg(jit, DSP_REG_AR0, (opc & EXT_N) != 0);
}

/* Loads dreg from the memory at $sreg and dreg2 from that at $ar3, or at $sreg again when both
 * are in the same memory area */
static void dspjit_load_ext2(dsp_emitter_t *jit, u16 opc, u16 dreg, u16 dreg2, u16 sreg)
{
   x64_emitter_t *emit  = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   dsp_reg_cache_t c;
   x64_fixup_branch_t not_equal, after;
   X64Reg tmp;

   dspjit_push_ext_value(jit, dreg, sreg);

   tmp = dsprc_get_xreg(gpr);
   dspjit_op_read_reg(jit, sreg, RCX, DSPRC_EXTEND_NONE);
   dspjit_op_read_reg(jit, DSP_REG_AR3, tmp, DSPRC_EXTEND_NONE);
   common_x64_xor(emit, 16, common_x64_r(ECX), common_x64_r(tmp));
   dsprc_put_xreg(gpr, tmp);
   c = *gpr;
   common_x64_test(emit, 16, common_x64_r(ECX), common_x64_imm16(0xfc00));
   not_equal = common_x64_j_cc(emit, CC_NE, X64_JUMP_NEAR);
   dspjit_push_ext_value2(jit, dreg2, sreg);
   dsprc_merge(gpr, &c, true);
   after = common_x64_j(emit, X64_JUMP_NEAR);
   common_x64_set_jump_target(emit, not_equal);
   dspjit_push_ext_value2(jit, dreg2, DSP_REG_AR3);
   dsprc_merge(gpr, &c, true);
   common_x64_set_jump_target(emit, after);

   dspjit_advance_addr_reg(jit, sreg, (opc & EXT_N) != 0);
   dspjit_advance_addr_reg(jit, DSP_REG_AR3, (opc & EXT_M) != 0);
}

/* LD $ax0.D, $ax1.R, @$arS
 * xxxx xxxx 11dr mnss
 * Load register $ax0.D (either $ax0.l or $ax0.h) with value from memory pointed by register $arS.
 * Load register $ax1.R (either $ax1.l or $ax1.h) with value from memory pointed by register $ar3.
 * Increment both $arS and $ar3; with LDN, LDNM ($arS) and LDM, LDNM ($ar3), add the corresponding
 * indexing register instead.
 * S cannot be 3, as that encodes LDAX.  Thus $arS and $ar3 are known to be distinct.
 * If $ar0 and $ar3 point into the same memory page (upper 6 bits of addr are the same -> games are
 * not doing that!) then the value pointed by $ar0 is loaded to BOTH $ax0.D and $ax1.R.
 * If $ar0 points into an invalid memory page (ie 0x2000), then $ax0.D keeps its old value. (not
 * implemented yet)
 * If $ar3 points into an invalid memory page, then $ax1.R gets the same value as $ax0.D. (not
 * implemented yet) */
void dspjit_ld(dsp_emitter_t *jit, u16 opc)
{
   const u16 dreg = (opc >> 5) & 0x1;
   const u16 rreg = (opc >> 4) & 0x1;

   dspjit_load_ext2(
         jit, opc, (dreg << 1) + DSP_REG_AXL0, (rreg << 1) + DSP_REG_AXL1, opc & 0x3);
}

/* LDAX $axR, @$arS
 * xxxx xxxx 11sr mn11
 * Load register $axR.h with value from memory pointed by register $arS, and $axR.l with value from
 * memory pointed by register $ar3. The registers move as for LD, with LDAXN, LDAXM and LDAXNM. */
void dspjit_ldax(dsp_emitter_t *jit, u16 opc)
{
   const u16 rreg = (opc >> 4) & 0x1;

   dspjit_load_ext2(jit, opc, rreg + DSP_REG_AXH0, rreg + DSP_REG_AXL0, (opc >> 5) & 0x1);
}
