/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/DSP/Jit/x64/DSPEmitter.h"

/* MRR $D, $S
 * 0001 11dd ddds ssss
 * Move value from register $S to register $D. */
void dspjit_mrr(dsp_emitter_t *jit, u16 opc)
{
   u8 sreg = opc & 0x1f;
   u8 dreg = (opc >> 5) & 0x1f;

   dspjit_op_read_reg(jit, sreg, EDX, DSPRC_EXTEND_NONE);
   dspjit_op_write_reg(jit, dreg, EDX);
   dspjit_conditional_extend_accum(jit, dreg);
}

/* LRI $D, #I
 * 0000 0000 100d dddd
 * iiii iiii iiii iiii
 * Load immediate value I to register $D.
 *
 * DSPSpy discovery: This, and possibly other instructions that load a
 * register, has a different behaviour in S40 mode if loaded to AC0.M: The
 * value gets sign extended to the whole accumulator! This does not happen in
 * S16 mode. */
void dspjit_lri(dsp_emitter_t *jit, u16 opc)
{
   const u8 reg = opc & 0x1F;
   const u16 imm = sdsp_read_imem(jit->dsp, jit->compile_pc + 1);

   dspjit_op_write_reg_imm(jit, reg, imm);
   dspjit_conditional_extend_accum_imm(jit, reg, imm);
}

/* LRIS $(0x18+D), #I
 * 0000 1ddd iiii iiii
 * Load immediate value I (8-bit sign extended) to accumulator register. */
void dspjit_lris(dsp_emitter_t *jit, u16 opc)
{
   u8 reg = ((opc >> 8) & 0x7) + DSP_REG_AXL0;
   u16 imm = (s8)opc;

   dspjit_op_write_reg_imm(jit, reg, imm);
   dspjit_conditional_extend_accum_imm(jit, reg, imm);
}

/* ---- */

/* NOP
 * 0000 0000 0000 0000 */
void dspjit_nop(dsp_emitter_t *jit, u16 opc)
{
   (void)jit;
   (void)opc;
}

/* NX
 * 1000 -000 xxxx xxxx
 * No operation, but can be extended with extended opcode.
 * This opcode is supposed to do nothing - it's used if you want to use
 * an opcode extension but not do anything. At least according to duddie. */
void dspjit_nx(dsp_emitter_t *jit, u16 opc)
{
   (void)jit;
   (void)opc;
}

/* ---- */

/* DAR $arD
 * 0000 0000 0000 01dd
 * Decrement address register $arD. */
void dspjit_dar(dsp_emitter_t *jit, u16 opc)
{
   /* r[opc & 0x3] = decrement_addr_reg(opc & 0x3); */
   dspjit_decrement_addr_reg(jit, opc & 0x3);
}

/* IAR $arD
 * 0000 0000 0000 10dd
 * Increment address register $arD. */
void dspjit_iar(dsp_emitter_t *jit, u16 opc)
{
   /* r[opc & 0x3] = increment_addr_reg(opc & 0x3); */
   dspjit_increment_addr_reg(jit, opc & 0x3);
}

/* SUBARN $arD
 * 0000 0000 0000 11dd
 * Subtract indexing register $ixD from an addressing register $arD.
 * used only in IPL-NTSC ucode */
void dspjit_subarn(dsp_emitter_t *jit, u16 opc)
{
   /* u8 dreg = opc & 0x3;
    * r[dreg] = decrease_addr_reg(dreg, (s16)r[DSP_REG_IX0 + dreg]); */
   dspjit_decrease_addr_reg(jit, opc & 0x3);
}

/* ADDARN $arD, $ixS
 * 0000 0000 0001 ssdd
 * Adds indexing register $ixS to an addressing register $arD.
 * It is critical for the Zelda ucode that this one wraps correctly. */
void dspjit_addarn(dsp_emitter_t *jit, u16 opc)
{
   /* u8 dreg = opc & 0x3;
    * u8 sreg = (opc >> 2) & 0x3;
    * r[dreg] = increase_addr_reg(dreg, (s16)r[DSP_REG_IX0 + sreg]); */

   /* From looking around it is always called with the matching index register */
   dspjit_increase_addr_reg(jit, opc & 0x3, (opc >> 2) & 0x3);
}

/* ---- */

static void dspjit_set_sr_bits(dsp_emitter_t *jit, u16 bit)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   /* r[DSP_REG_SR] |= bit */
   const x64_oparg_t sr_reg = dsprc_get(gpr, DSP_REG_SR, true);

   common_x64_or(emit, 16, sr_reg, common_x64_imm16(bit));
   dsprc_put(gpr, DSP_REG_SR, true);
}

static void dspjit_clear_sr_bits(dsp_emitter_t *jit, u16 bit)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   /* r[DSP_REG_SR] &= bit */
   const x64_oparg_t sr_reg = dsprc_get(gpr, DSP_REG_SR, true);

   common_x64_and(emit, 16, sr_reg, common_x64_imm16(~bit));
   dsprc_put(gpr, DSP_REG_SR, true);
}
/* SBCLR #I
 * 0001 0011 aaaa aiii
 * Clear bit of status register $sr. Bit number is calculated by adding 6 to immediate value I;
 * thus, bits 6 through 13 (LZ through AM) can be cleared with this instruction. */
void dspjit_sbclr(dsp_emitter_t *jit, u16 opc)
{
   u8 bit = (opc & 0x7) + 6;

   dspjit_clear_sr_bits(jit, 1 << bit);
}

/* SBSET #I
 * 0001 0010 aaaa aiii
 * Set bit of status register $sr. Bit number is calculated by adding 6 to immediate value I;
 * thus, bits 6 through 13 (LZ through AM) can be set with this instruction. */
void dspjit_sbset(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   u8 bit = (opc & 0x7) + 6;

   dspjit_set_sr_bits(jit, 1 << bit);

   /* an interrupt raised while masked is taken before the next instruction */
   if ((1 << bit) == SR_EXT_INT_ENABLE)
   {
      dsprc_push(gpr);
      common_x64_abi_call_function_p(emit, (const void*)sdsp_check_external_interrupt, jit->dsp);
      dsprc_pop(gpr);
   }
}

/* 1000 1bbb xxxx xxxx, bbb >= 010
 * This is a bunch of flag setters, flipping bits in SR. So far so good,
 * but it's harder to know exactly what effect they have. */
void dspjit_srbith(dsp_emitter_t *jit, u16 opc)
{
   switch ((opc >> 8) & 0xf)
   {
      /* M0/M2 change the multiplier mode (it can multiply by 2 for free). */
      case 0xa: /* M2 */
         dspjit_clear_sr_bits(jit, SR_MUL_MODIFY);
         break;
      case 0xb: /* M0 */
         dspjit_set_sr_bits(jit, SR_MUL_MODIFY);
         break;

      /* If set, treat multiplicands as unsigned.
       * If clear, treat them as signed. */
      case 0xc: /* CLR15 */
         dspjit_clear_sr_bits(jit, SR_MUL_UNSIGNED);
         break;
      case 0xd: /* SET15 */
         dspjit_set_sr_bits(jit, SR_MUL_UNSIGNED);
         break;

      /* Automatic 40-bit sign extension when loading ACx.M.
       * SET40 changes something very important: see the LRI instruction above. */
      case 0xe: /* SET16 (CLR40) */
         dspjit_clear_sr_bits(jit, SR_40_MODE_BIT);
         break;

      case 0xf: /* SET40 */
         dspjit_set_sr_bits(jit, SR_40_MODE_BIT);
         break;

      default:
         break;
   }
}
