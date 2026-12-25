/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Additional copyrights go to Duddie and Tratax (c) 2004 */

#include "Core/DSP/Jit/x64/DSPEmitter.h"

/* What an opcode does to the address register it used: nothing, decrement it, increment it, or
 * add the corresponding indexing register */
static void dspjit_move_addr_reg(dsp_emitter_t *jit, int reg, int how)
{
   switch (how & 0x3)
   {
      case 1:
         dspjit_decrement_addr_reg(jit, reg);
         break;
      case 2:
         dspjit_increment_addr_reg(jit, reg);
         break;
      case 3:
         dspjit_increase_addr_reg(jit, reg, reg);
         break;
      default:
         break;
   }
}

/* SRSH and SRS: stores register reg at CR[0-7] | M */
static void dspjit_store_cr(dsp_emitter_t *jit, u16 opc, int reg)
{
   x64_emitter_t *emit = &jit->code.emit;
   const X64Reg tmp1   = dsprc_get_xreg(&jit->gpr);

   /* u16 addr = (r.cr << 8) | (opc & 0xFF); */
   dspjit_op_read_reg(jit, reg, tmp1, DSPRC_EXTEND_ZERO);
   dspjit_op_read_reg(jit, DSP_REG_CR, RAX, DSPRC_EXTEND_ZERO);
   common_x64_shl(emit, 16, common_x64_r(EAX), common_x64_imm8(8));
   common_x64_or(emit, 16, common_x64_r(EAX), common_x64_imm16(opc & 0xFF));
   dspjit_dmem_write(jit, tmp1);

   dsprc_put_xreg(&jit->gpr, tmp1);
}

/* SRSH @M, $acS.h
 * 0010 10ss mmmm mmmm
 * Move value from register $acS.h to data memory pointed by address
 * CR[0-7] | M. That is, the upper 8 bits of the address are the
 * bottom 8 bits from CR, and the lower 8 bits are from the 8-bit immediate. */
void dspjit_srsh(dsp_emitter_t *jit, u16 opc)
{
   dspjit_store_cr(jit, opc, ((opc >> 8) & 0x1) + DSP_REG_ACH0);
}

/* SRS @M, $(0x1C+S)
 * 0010 11ss mmmm mmmm
 * Move value from register $(0x1C+S) to data memory pointed by address
 * CR[0-7] | M. That is, the upper 8 bits of the address are the
 * bottom 8 bits from CR, and the lower 8 bits are from the 8-bit immediate. */
void dspjit_srs(dsp_emitter_t *jit, u16 opc)
{
   dspjit_store_cr(jit, opc, ((opc >> 8) & 0x3) + DSP_REG_ACL0);
}

/* LRS $(0x18+D), @M
 * 0010 0ddd mmmm mmmm
 * Move value from data memory pointed by address CR[0-7] | M to register
 * $(0x18+D).  That is, the upper 8 bits of the address are the bottom 8 bits
 * from CR, and the lower 8 bits are from the 8-bit immediate. */
void dspjit_lrs(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   const int reg       = ((opc >> 8) & 0x7) + 0x18;
   const X64Reg tmp1   = dsprc_get_xreg(&jit->gpr);

   /* u16 addr = (r[DSP_REG_CR] << 8) | (opc & 0xFF); */
   dspjit_op_read_reg(jit, DSP_REG_CR, tmp1, DSPRC_EXTEND_ZERO);
   common_x64_shl(emit, 16, common_x64_r(tmp1), common_x64_imm8(8));
   common_x64_or(emit, 16, common_x64_r(tmp1), common_x64_imm16(opc & 0xFF));
   dspjit_dmem_read(jit, tmp1);

   dsprc_put_xreg(&jit->gpr, tmp1);

   dspjit_op_write_reg(jit, reg, RAX);
   dspjit_conditional_extend_accum(jit, reg);
}

/* LR $D, @M
 * 0000 0000 110d dddd
 * mmmm mmmm mmmm mmmm
 * Move value from data memory pointed by address M to register $D. */
void dspjit_lr(dsp_emitter_t *jit, u16 opc)
{
   const int reg = opc & 0x1F;

   dspjit_dmem_read_imm(jit, sdsp_read_imem(jit->dsp, (u16)(jit->compile_pc + 1)));
   dspjit_op_write_reg(jit, reg, EAX);
   dspjit_conditional_extend_accum(jit, reg);
}

/* SR @M, $S
 * 0000 0000 111s ssss
 * mmmm mmmm mmmm mmmm
 * Store value from register $S to a memory pointed by address M. */
void dspjit_sr(dsp_emitter_t *jit, u16 opc)
{
   const u16 address = sdsp_read_imem(jit->dsp, (u16)(jit->compile_pc + 1));
   const X64Reg tmp1 = dsprc_get_xreg(&jit->gpr);

   dspjit_op_read_reg(jit, opc & 0x1F, tmp1, DSPRC_EXTEND_NONE);
   dspjit_dmem_write_imm(jit, address, tmp1);

   dsprc_put_xreg(&jit->gpr, tmp1);
}

/* SI @M, #I
 * 0001 0110 mmmm mmmm
 * iiii iiii iiii iiii
 * Store 16-bit immediate value I to a memory location pointed by address
 * M (M is 8-bit value sign extended). */
void dspjit_si(dsp_emitter_t *jit, u16 opc)
{
   const u16 imm     = sdsp_read_imem(jit->dsp, (u16)(jit->compile_pc + 1));
   const X64Reg tmp1 = dsprc_get_xreg(&jit->gpr);

   common_x64_mov(&jit->code.emit, 32, common_x64_r(tmp1), common_x64_imm32((u32)imm));
   dspjit_dmem_write_imm(jit, (u16)(s8)opc, tmp1);

   dsprc_put_xreg(&jit->gpr, tmp1);
}

/* LRR $D, @$arS
 * 0001 1000 0ssd dddd
 * Move value from data memory pointed by addressing register $arS to register $D.
 *
 * LRRD $D, @$arS
 * 0001 1000 1ssd dddd
 * Decrement register $arS.
 *
 * LRRI $D, @$arS
 * 0001 1001 0ssd dddd
 * Increment register $arS.
 *
 * LRRN $D, @$arS
 * 0001 1001 1ssd dddd
 * Add indexing register $ixS to register $arS. */
void dspjit_lrr(dsp_emitter_t *jit, u16 opc)
{
   const int sreg    = (opc >> 5) & 0x3;
   const int dreg    = opc & 0x1f;
   const X64Reg tmp1 = dsprc_get_xreg(&jit->gpr);

   dspjit_op_read_reg(jit, sreg, tmp1, DSPRC_EXTEND_ZERO);
   dspjit_dmem_read(jit, tmp1);

   dsprc_put_xreg(&jit->gpr, tmp1);

   dspjit_op_write_reg(jit, dreg, EAX);
   dspjit_conditional_extend_accum(jit, dreg);
   dspjit_move_addr_reg(jit, sreg, opc >> 7);
}

/* SRR @$arD, $S
 * 0001 1010 0dds ssss
 * Store value from source register $S to a memory location pointed by
 * addressing register $arD.
 *
 * SRRD @$arD, $S
 * 0001 1010 1dds ssss
 * Decrement register $arD.
 *
 * SRRI @$arD, $S
 * 0001 1011 0dds ssss
 * Increment register $arD.
 *
 * SRRN @$arD, $S
 * 0001 1011 1dds ssss
 * Add corresponding indexing register $ixD to register $arD. */
void dspjit_srr(dsp_emitter_t *jit, u16 opc)
{
   const int dreg    = (opc >> 5) & 0x3;
   const X64Reg tmp1 = dsprc_get_xreg(&jit->gpr);

   dspjit_op_read_reg(jit, opc & 0x1f, tmp1, DSPRC_EXTEND_NONE);
   dspjit_op_read_reg(jit, dreg, RAX, DSPRC_EXTEND_ZERO);
   dspjit_dmem_write(jit, tmp1);

   dsprc_put_xreg(&jit->gpr, tmp1);

   dspjit_move_addr_reg(jit, dreg, opc >> 7);
}

/* ILRR $acD.m, @$arS
 * 0000 001d 0001 00ss
 * Move value from instruction memory pointed by addressing register
 * $arS to mid accumulator register $acD.m.
 *
 * ILRRD $acD.m, @$arS
 * 0000 001d 0001 01ss
 * Decrement addressing register $arS.
 *
 * ILRRI $acD.m, @$S
 * 0000 001d 0001 10ss
 * Increment addressing register $arS.
 *
 * ILRRN $acD.m, @$arS
 * 0000 001d 0001 11ss
 * Add corresponding indexing register $ixS to addressing register $arS. */
void dspjit_ilrr(dsp_emitter_t *jit, u16 opc)
{
   const int reg     = opc & 0x3;
   const int dreg    = (opc >> 8) & 1;
   const X64Reg tmp1 = dsprc_get_xreg(&jit->gpr);

   dspjit_op_read_reg(jit, reg, tmp1, DSPRC_EXTEND_ZERO);
   dspjit_imem_read(jit, tmp1);

   dsprc_put_xreg(&jit->gpr, tmp1);

   dspjit_set_acc_m(jit, dreg, common_x64_r(RAX));
   dspjit_conditional_extend_accum(jit, dreg + DSP_REG_ACM0);
   dspjit_move_addr_reg(jit, reg, opc >> 2);
}
