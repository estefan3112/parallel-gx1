/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/DSP/Jit/x64/DSPEmitter.h"

/* clobbers:
 * EAX = (s8)reg_stack_ptrs[stack_reg]
 * expects: */
void dspjit_reg_stack_push(dsp_emitter_t *jit, int stack_reg)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   X64Reg tmp1, tmp2;

   /* reg_stack_ptrs[stack_reg]++;
    * reg_stack_ptrs[stack_reg] &= DSP_STACK_MASK; */
   common_x64_mov(emit, 8, common_x64_r(AL), M_DSP_STACK_PTR(stack_reg));
   common_x64_add(emit, 8, common_x64_r(AL), common_x64_imm8(1));
   common_x64_and(emit, 8, common_x64_r(AL), common_x64_imm8(DSP_STACK_MASK));
   common_x64_mov(emit, 8, M_DSP_STACK_PTR(stack_reg), common_x64_r(AL));

   tmp1 = dsprc_get_xreg(gpr);
   tmp2 = dsprc_get_xreg(gpr);
   /* reg_stack[stack_reg][reg_stack_ptrs[stack_reg]] = r[DSP_REG_ST0 +
    * stack_reg]; */
   common_x64_mov(emit, 16, common_x64_r(tmp1), M_DSP_STACK_TOP(stack_reg));
   common_x64_movzx(emit, 64, 8, RAX, common_x64_r(AL));
   common_x64_mov(
         emit, 64, common_x64_r(tmp2), common_x64_imm_ptr(jit->dsp->reg_stacks[stack_reg]));
   common_x64_mov(emit, 16, common_x64_mcomplex(tmp2, EAX, SCALE_2, 0), common_x64_r(tmp1));
   dsprc_put_xreg(gpr, tmp1);
   dsprc_put_xreg(gpr, tmp2);
}

/* clobbers:
 * EAX = (s8)reg_stack_ptrs[stack_reg]
 * expects: */
void dspjit_reg_stack_pop(dsp_emitter_t *jit, int stack_reg)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   X64Reg tmp1, tmp2;

   /* r[DSP_REG_ST0 + stack_reg] =
    * reg_stack[stack_reg][reg_stack_ptrs[stack_reg]]; */
   common_x64_mov(emit, 8, common_x64_r(AL), M_DSP_STACK_PTR(stack_reg));
   tmp1 = dsprc_get_xreg(gpr);
   tmp2 = dsprc_get_xreg(gpr);
   common_x64_movzx(emit, 64, 8, RAX, common_x64_r(AL));
   common_x64_mov(
         emit, 64, common_x64_r(tmp2), common_x64_imm_ptr(jit->dsp->reg_stacks[stack_reg]));
   common_x64_mov(emit, 16, common_x64_r(tmp1), common_x64_mcomplex(tmp2, EAX, SCALE_2, 0));
   common_x64_mov(emit, 16, M_DSP_STACK_TOP(stack_reg), common_x64_r(tmp1));
   dsprc_put_xreg(gpr, tmp1);
   dsprc_put_xreg(gpr, tmp2);

   /* reg_stack_ptrs[stack_reg]--;
    * reg_stack_ptrs[stack_reg] &= DSP_STACK_MASK; */
   common_x64_sub(emit, 8, common_x64_r(AL), common_x64_imm8(1));
   common_x64_and(emit, 8, common_x64_r(AL), common_x64_imm8(DSP_STACK_MASK));
   common_x64_mov(emit, 8, M_DSP_STACK_PTR(stack_reg), common_x64_r(AL));
}

void dspjit_reg_store_stack(dsp_emitter_t *jit, int stack_reg, X64Reg host_sreg)
{
   x64_emitter_t *emit = &jit->code.emit;

   if (host_sreg != EDX)
      common_x64_mov(emit, 16, common_x64_r(EDX), common_x64_r(host_sreg));

   dspjit_reg_stack_push(jit, stack_reg);

   /* r[DSP_REG_ST0 + stack_reg] = val; */
   common_x64_mov(emit, 16, M_DSP_STACK_TOP(stack_reg), common_x64_r(EDX));
}

void dspjit_reg_load_stack(dsp_emitter_t *jit, int stack_reg, X64Reg host_dreg)
{
   x64_emitter_t *emit = &jit->code.emit;
   /* u16 val = r[DSP_REG_ST0 + stack_reg]; */
   common_x64_mov(emit, 16, common_x64_r(EDX), M_DSP_STACK_TOP(stack_reg));

   dspjit_reg_stack_pop(jit, stack_reg);

   if (host_dreg != EDX)
      common_x64_mov(emit, 16, common_x64_r(host_dreg), common_x64_r(EDX));
}

void dspjit_reg_store_stack_imm(dsp_emitter_t *jit, int stack_reg, u16 val)
{
   x64_emitter_t *emit = &jit->code.emit;
   dspjit_reg_stack_push(jit, stack_reg);

   /* r[DSP_REG_ST0 + stack_reg] = val; */
   common_x64_mov(emit, 16, M_DSP_STACK_TOP(stack_reg), common_x64_imm16(val));
}

void dspjit_op_write_reg(dsp_emitter_t *jit, int reg, X64Reg host_sreg)
{
   dsp_reg_cache_t *gpr = &jit->gpr;

   switch (reg & 0x1f)
   {
      /* Stack registers. */
      case DSP_REG_ST0:
      case DSP_REG_ST1:
      case DSP_REG_ST2:
      case DSP_REG_ST3:
         dspjit_reg_store_stack(jit, (reg - DSP_REG_ST0), host_sreg);
         break;

      default:
         dsprc_write(gpr, reg, common_x64_r(host_sreg));
         break;
   }
}

void dspjit_op_write_reg_imm(dsp_emitter_t *jit, int reg, u16 val)
{
   dsp_reg_cache_t *gpr = &jit->gpr;

   switch (reg & 0x1f)
   {
      /* Stack registers. */
      case DSP_REG_ST0:
      case DSP_REG_ST1:
      case DSP_REG_ST2:
      case DSP_REG_ST3:
         dspjit_reg_store_stack_imm(jit, (reg - DSP_REG_ST0), val);
         break;

      default:
         dsprc_write(gpr, reg, common_x64_imm16(val));
         break;
   }
}

void dspjit_conditional_extend_accum(dsp_emitter_t *jit, int reg)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;

   switch (reg)
   {
      case DSP_REG_ACM0:
      case DSP_REG_ACM1:
      {
         const x64_oparg_t sr_reg = dsprc_get(gpr, DSP_REG_SR, true);
         dsp_reg_cache_t c;
         x64_fixup_branch_t not_40bit;

         c = *gpr;
         common_x64_test(emit, 16, sr_reg, common_x64_imm16(SR_40_MODE_BIT));
         not_40bit = common_x64_j_cc(emit, CC_Z, X64_JUMP_NEAR);
         /* if (r[DSP_REG_SR] & SR_40_MODE_BIT)
          * {
          * Sign extend into whole accum.
          * u16 val = r[reg]; */
         dspjit_get_acc_m(jit, reg - DSP_REG_ACM0, EAX, true);
         common_x64_shr(emit, 32, common_x64_r(EAX), common_x64_imm8(16));
         /* r[reg - DSP_REG_ACM0 + DSP_REG_ACH0] = (val & 0x8000) ? 0xFFFF : 0x0000;
          * r[reg - DSP_REG_ACM0 + DSP_REG_ACL0] = 0; */
         dspjit_set_acc_h(jit, reg - DSP_REG_ACM0, common_x64_r(RAX));
         dspjit_set_acc_l(jit, reg - DSP_REG_ACM0, common_x64_imm16(0));
         /* } */
         dsprc_merge(gpr, &c, true);
         common_x64_set_jump_target(emit, not_40bit);
         dsprc_put(gpr, DSP_REG_SR, false);
      }
   }
}

void dspjit_conditional_extend_accum_imm(dsp_emitter_t *jit, int reg, u16 val)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;

   switch (reg)
   {
      case DSP_REG_ACM0:
      case DSP_REG_ACM1:
      {
         const x64_oparg_t sr_reg = dsprc_get(gpr, DSP_REG_SR, true);
         dsp_reg_cache_t c;
         x64_fixup_branch_t not_40bit;

         c = *gpr;
         common_x64_test(emit, 16, sr_reg, common_x64_imm16(SR_40_MODE_BIT));
         not_40bit = common_x64_j_cc(emit, CC_Z, X64_JUMP_NEAR);
         /* if (r[DSP_REG_SR] & SR_40_MODE_BIT)
          * {
          * Sign extend into whole accum.
          * r[reg - DSP_REG_ACM0 + DSP_REG_ACH0] = (val & 0x8000) ? 0xFFFF : 0x0000;
          * r[reg - DSP_REG_ACM0 + DSP_REG_ACL0] = 0; */
         dspjit_set_acc_h(
               jit, reg - DSP_REG_ACM0, common_x64_imm16((val & 0x8000) ? 0xffff : 0x0000));
         dspjit_set_acc_l(jit, reg - DSP_REG_ACM0, common_x64_imm16(0));
         /* } */
         dsprc_merge(gpr, &c, true);
         common_x64_set_jump_target(emit, not_40bit);
         dsprc_put(gpr, DSP_REG_SR, false);
      }
   }
}

void dspjit_op_read_reg(dsp_emitter_t *jit, int reg, X64Reg host_dreg, int extend)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;

   switch (reg & 0x1f)
   {
      case DSP_REG_ST0:
      case DSP_REG_ST1:
      case DSP_REG_ST2:
      case DSP_REG_ST3:
         dspjit_reg_load_stack(jit, (reg - DSP_REG_ST0), host_dreg);
         switch (extend)
         {
            case DSPRC_EXTEND_SIGN:
               common_x64_movsx(emit, 64, 16, host_dreg, common_x64_r(host_dreg));
               break;
            case DSPRC_EXTEND_ZERO:
               common_x64_movzx(emit, 64, 16, host_dreg, common_x64_r(host_dreg));
               break;
            case DSPRC_EXTEND_NONE:
            default:
               break;
         }
         return;
      case DSP_REG_ACM0:
      case DSP_REG_ACM1:
      {
         /* we already know this is ACCM0 or ACCM1 */
         const x64_oparg_t acc_reg = dsprc_get(gpr, reg - DSP_REG_ACM0 + DSP_REG_ACC0_64, true);
         const x64_oparg_t sr_reg = dsprc_get(gpr, DSP_REG_SR, true);

         dsp_reg_cache_t c;
         x64_fixup_branch_t not_40bit, no_saturate, negative, done_positive, done_negative;

         c = *gpr;
         common_x64_test(emit, 16, sr_reg, common_x64_imm16(SR_40_MODE_BIT));
         not_40bit = common_x64_j_cc(emit, CC_Z, X64_JUMP_NEAR);

         common_x64_movsx(emit, 64, 32, host_dreg, acc_reg);
         common_x64_cmp(emit, 64, common_x64_r(host_dreg), acc_reg);
         no_saturate = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);

         common_x64_test(emit, 64, acc_reg, acc_reg);
         negative = common_x64_j_cc(emit, CC_LE, X64_JUMP_SHORT);

         common_x64_mov(emit, 64, common_x64_r(host_dreg),
               common_x64_imm32(0x7fff)); /* this works for all extend modes */
         done_positive = common_x64_j(emit, X64_JUMP_SHORT);

         common_x64_set_jump_target(emit, negative);
         if (extend == DSPRC_EXTEND_NONE || extend == DSPRC_EXTEND_ZERO)
            common_x64_mov(emit, 64, common_x64_r(host_dreg), common_x64_imm32(0x00008000));
         else
            common_x64_mov(emit, 64, common_x64_r(host_dreg), common_x64_imm32(0xffff8000));
         done_negative = common_x64_j(emit, X64_JUMP_SHORT);

         common_x64_set_jump_target(emit, no_saturate);
         common_x64_set_jump_target(emit, not_40bit);

         common_x64_mov(emit, 64, common_x64_r(host_dreg), acc_reg);
         if (extend == DSPRC_EXTEND_NONE || extend == DSPRC_EXTEND_ZERO)
            common_x64_shr(emit, 64, common_x64_r(host_dreg), common_x64_imm8(16));
         else
            common_x64_sar(emit, 64, common_x64_r(host_dreg), common_x64_imm8(16));
         common_x64_set_jump_target(emit, done_positive);
         common_x64_set_jump_target(emit, done_negative);
         dsprc_merge(gpr, &c, true);
         dsprc_put(gpr, reg - DSP_REG_ACM0 + DSP_REG_ACC0_64, false);

         dsprc_put(gpr, DSP_REG_SR, false);
      }
         return;
      default:
         dsprc_read(gpr, reg, host_dreg, extend);
         return;
   }
}

/* addr math
 *
 * These functions detect overflow by checking if
 * the bit past the top of the mask(WR) has changed in AR.
 * They detect values under the minimum for a mask by adding wr + 1
 * and checking if the bit past the top of the mask doesn't change.
 * Both are done while ignoring changes due to values/holes in IX
 * above the mask. */

/* EAX = r.ar[reg]
 * EDX = r.wr[reg] */
void dspjit_increment_addr_reg(dsp_emitter_t *jit, int reg)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   const x64_oparg_t wr_reg = dsprc_get(gpr, DSP_REG_WR0 + reg, true);
   x64_oparg_t ar_reg;
   X64Reg tmp1;
   x64_fixup_branch_t nowrap;

   common_x64_movzx(emit, 32, 16, EDX, wr_reg);
   dsprc_put(gpr, DSP_REG_WR0 + reg, false);

   ar_reg = dsprc_get(gpr, DSP_REG_AR0 + reg, true);
   tmp1 = dsprc_get_xreg(gpr);
   common_x64_movzx(emit, 32, 16, tmp1, ar_reg);

   /* u32 nar = ar + 1; */
   common_x64_lea(emit, 32, EAX, common_x64_mdisp(tmp1, 1));

   /* if ((nar ^ ar) > ((wr | 1) << 1))
    * nar -= wr + 1; */
   common_x64_xor(emit, 32, common_x64_r(tmp1), common_x64_r(EAX));
   common_x64_lea(emit, 32, ECX, common_x64_mreg_sum(EDX, EDX));
   common_x64_or(emit, 32, common_x64_r(ECX), common_x64_imm8(2));
   common_x64_cmp(emit, 32, common_x64_r(tmp1), common_x64_r(ECX));
   nowrap = common_x64_j_cc(emit, CC_BE, X64_JUMP_SHORT);
   common_x64_sub(emit, 16, common_x64_r(AX), common_x64_r(DX));
   common_x64_sub(emit, 16, common_x64_r(AX), common_x64_imm8(1));
   common_x64_set_jump_target(emit, nowrap);
   dsprc_put_xreg(gpr, tmp1);
   /* r.ar[reg] = nar; */

   common_x64_mov(emit, 16, ar_reg, common_x64_r(AX));
   dsprc_put(gpr, DSP_REG_AR0 + reg, true);
}

/* EAX = r.ar[reg]
 * EDX = r.wr[reg] */
void dspjit_decrement_addr_reg(dsp_emitter_t *jit, int reg)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   const x64_oparg_t wr_reg = dsprc_get(gpr, DSP_REG_WR0 + reg, true);
   x64_oparg_t ar_reg;
   X64Reg tmp1;
   x64_fixup_branch_t nowrap;

   common_x64_movzx(emit, 32, 16, EDX, wr_reg);
   dsprc_put(gpr, DSP_REG_WR0 + reg, false);

   ar_reg = dsprc_get(gpr, DSP_REG_AR0 + reg, true);
   common_x64_movzx(emit, 32, 16, EAX, ar_reg);

   tmp1 = dsprc_get_xreg(gpr);
   /* u32 nar = ar + wr;
    * edi = nar */
   common_x64_lea(emit, 32, tmp1, common_x64_mreg_sum(EAX, EDX));

   /* if (((nar ^ ar) & ((wr | 1) << 1)) > wr)
    * nar -= wr + 1; */
   common_x64_xor(emit, 32, common_x64_r(EAX), common_x64_r(tmp1));
   common_x64_lea(emit, 32, ECX, common_x64_mreg_sum(EDX, EDX));
   common_x64_or(emit, 32, common_x64_r(ECX), common_x64_imm8(2));
   common_x64_and(emit, 32, common_x64_r(EAX), common_x64_r(ECX));
   common_x64_cmp(emit, 32, common_x64_r(EAX), common_x64_r(EDX));
   nowrap = common_x64_j_cc(emit, CC_BE, X64_JUMP_SHORT);
   common_x64_sub(emit, 16, common_x64_r(tmp1), common_x64_r(DX));
   common_x64_sub(emit, 16, common_x64_r(tmp1), common_x64_imm8(1));
   common_x64_set_jump_target(emit, nowrap);
   /* r.ar[reg] = nar; */

   common_x64_mov(emit, 16, ar_reg, common_x64_r(tmp1));
   dsprc_put(gpr, DSP_REG_AR0 + reg, true);
   dsprc_put_xreg(gpr, tmp1);
}

/* Increase addr register according to the correspond ix register
 * EAX = r.ar[reg]
 * EDX = r.wr[reg]
 * ECX = r.ix[reg] */
void dspjit_increase_addr_reg(dsp_emitter_t *jit, int reg, int _ix_reg)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   const x64_oparg_t wr_reg = dsprc_get(gpr, DSP_REG_WR0 + reg, true);
   x64_oparg_t ix_reg, ar_reg;
   X64Reg tmp1;
   x64_fixup_branch_t negative, done, done2, done3;

   common_x64_movzx(emit, 32, 16, EDX, wr_reg);
   dsprc_put(gpr, DSP_REG_WR0 + reg, false);

   ix_reg = dsprc_get(gpr, DSP_REG_IX0 + _ix_reg, true);
   common_x64_movsx(emit, 32, 16, ECX, ix_reg);
   dsprc_put(gpr, DSP_REG_IX0 + _ix_reg, false);

   ar_reg = dsprc_get(gpr, DSP_REG_AR0 + reg, true);
   common_x64_movzx(emit, 32, 16, EAX, ar_reg);

   tmp1 = dsprc_get_xreg(gpr);
   /* u32 nar = ar + ix;
    * edi = nar */
   common_x64_lea(emit, 32, tmp1, common_x64_mreg_sum(EAX, ECX));

   /* u32 dar = (nar ^ ar ^ ix) & ((wr | 1) << 1);
    * eax = dar */
   common_x64_xor(emit, 32, common_x64_r(EAX), common_x64_r(ECX));
   common_x64_xor(emit, 32, common_x64_r(EAX), common_x64_r(tmp1));

   /* if (ix >= 0) */
   common_x64_test(emit, 32, common_x64_r(ECX), common_x64_r(ECX));
   negative = common_x64_j_cc(emit, CC_S, X64_JUMP_SHORT);
   common_x64_lea(emit, 32, ECX, common_x64_mreg_sum(EDX, EDX));
   common_x64_or(emit, 32, common_x64_r(ECX), common_x64_imm8(2));
   common_x64_and(emit, 32, common_x64_r(EAX), common_x64_r(ECX));

   /* if (dar > wr) */
   common_x64_cmp(emit, 32, common_x64_r(EAX), common_x64_r(EDX));
   done = common_x64_j_cc(emit, CC_BE, X64_JUMP_SHORT);
   /* nar -= wr + 1; */
   common_x64_sub(emit, 16, common_x64_r(tmp1), common_x64_r(DX));
   common_x64_sub(emit, 16, common_x64_r(tmp1), common_x64_imm8(1));
   done2 = common_x64_j(emit, X64_JUMP_SHORT);

   /* else */
   common_x64_set_jump_target(emit, negative);
   common_x64_lea(emit, 32, ECX, common_x64_mreg_sum(EDX, EDX));
   common_x64_or(emit, 32, common_x64_r(ECX), common_x64_imm8(2));
   common_x64_and(emit, 32, common_x64_r(EAX), common_x64_r(ECX));

   /* if ((((nar + wr + 1) ^ nar) & dar) <= wr) */
   common_x64_lea(emit, 32, ECX, common_x64_mcomplex(tmp1, EDX, SCALE_1, 1));
   common_x64_xor(emit, 32, common_x64_r(ECX), common_x64_r(tmp1));
   common_x64_and(emit, 32, common_x64_r(ECX), common_x64_r(EAX));
   common_x64_cmp(emit, 32, common_x64_r(ECX), common_x64_r(EDX));
   done3 = common_x64_j_cc(emit, CC_A, X64_JUMP_SHORT);
   /* nar += wr + 1; */
   common_x64_lea(emit, 32, tmp1, common_x64_mcomplex(tmp1, EDX, SCALE_1, 1));

   common_x64_set_jump_target(emit, done);
   common_x64_set_jump_target(emit, done2);
   common_x64_set_jump_target(emit, done3);
   /* r.ar[reg] = nar; */

   common_x64_mov(emit, 16, ar_reg, common_x64_r(tmp1));
   dsprc_put(gpr, DSP_REG_AR0 + reg, true);
   dsprc_put_xreg(gpr, tmp1);
}

/* Decrease addr register according to the correspond ix register
 * EAX = r.ar[reg]
 * EDX = r.wr[reg]
 * ECX = r.ix[reg] */
void dspjit_decrease_addr_reg(dsp_emitter_t *jit, int reg)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   const x64_oparg_t wr_reg = dsprc_get(gpr, DSP_REG_WR0 + reg, true);
   x64_oparg_t ix_reg, ar_reg;
   X64Reg tmp1;
   x64_fixup_branch_t positive, done, done2, done3;

   common_x64_movzx(emit, 32, 16, EDX, wr_reg);
   dsprc_put(gpr, DSP_REG_WR0 + reg, false);

   ix_reg = dsprc_get(gpr, DSP_REG_IX0 + reg, true);
   common_x64_movsx(emit, 32, 16, ECX, ix_reg);
   dsprc_put(gpr, DSP_REG_IX0 + reg, false);

   ar_reg = dsprc_get(gpr, DSP_REG_AR0 + reg, true);
   common_x64_movzx(emit, 32, 16, EAX, ar_reg);

   common_x64_not(emit, 32, common_x64_r(ECX)); /* esi = ~ix */

   tmp1 = dsprc_get_xreg(gpr);
   /* u32 nar = ar - ix; (ar + ~ix + 1) */
   common_x64_lea(emit, 32, tmp1, common_x64_mcomplex(EAX, ECX, SCALE_1, 1));

   /* u32 dar = (nar ^ ar ^ ~ix) & ((wr | 1) << 1);
    * eax = dar */
   common_x64_xor(emit, 32, common_x64_r(EAX), common_x64_r(ECX));
   common_x64_xor(emit, 32, common_x64_r(EAX), common_x64_r(tmp1));

   /* if ((u32)ix > 0xFFFF8000)  ==> (~ix < 0x00007FFF) */
   common_x64_cmp(emit, 32, common_x64_r(ECX), common_x64_imm32(0x00007FFF));
   positive = common_x64_j_cc(emit, CC_AE, X64_JUMP_SHORT);
   common_x64_lea(emit, 32, ECX, common_x64_mreg_sum(EDX, EDX));
   common_x64_or(emit, 32, common_x64_r(ECX), common_x64_imm8(2));
   common_x64_and(emit, 32, common_x64_r(EAX), common_x64_r(ECX));

   /* if (dar > wr) */
   common_x64_cmp(emit, 32, common_x64_r(EAX), common_x64_r(EDX));
   done = common_x64_j_cc(emit, CC_BE, X64_JUMP_SHORT);
   /* nar -= wr + 1; */
   common_x64_sub(emit, 16, common_x64_r(tmp1), common_x64_r(DX));
   common_x64_sub(emit, 16, common_x64_r(tmp1), common_x64_imm8(1));
   done2 = common_x64_j(emit, X64_JUMP_SHORT);

   /* else */
   common_x64_set_jump_target(emit, positive);
   common_x64_lea(emit, 32, ECX, common_x64_mreg_sum(EDX, EDX));
   common_x64_or(emit, 32, common_x64_r(ECX), common_x64_imm8(2));
   common_x64_and(emit, 32, common_x64_r(EAX), common_x64_r(ECX));

   /* if ((((nar + wr + 1) ^ nar) & dar) <= wr) */
   common_x64_lea(emit, 32, ECX, common_x64_mcomplex(tmp1, EDX, SCALE_1, 1));
   common_x64_xor(emit, 32, common_x64_r(ECX), common_x64_r(tmp1));
   common_x64_and(emit, 32, common_x64_r(ECX), common_x64_r(EAX));
   common_x64_cmp(emit, 32, common_x64_r(ECX), common_x64_r(EDX));
   done3 = common_x64_j_cc(emit, CC_A, X64_JUMP_SHORT);
   /* nar += wr + 1; */
   common_x64_lea(emit, 32, tmp1, common_x64_mcomplex(tmp1, EDX, SCALE_1, 1));

   common_x64_set_jump_target(emit, done);
   common_x64_set_jump_target(emit, done2);
   common_x64_set_jump_target(emit, done3);
   /* return nar */

   common_x64_mov(emit, 16, ar_reg, common_x64_r(tmp1));
   dsprc_put(gpr, DSP_REG_AR0 + reg, true);
   dsprc_put_xreg(gpr, tmp1);
}

/* In: EAX - destination address, zero extended
 * Clobbers ECX */
void dspjit_dmem_write(dsp_emitter_t *jit, X64Reg value)
{
   x64_emitter_t *emit  = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   x64_fixup_branch_t other, end;
   dsp_reg_cache_t c;

   /* if (address < DSP_DRAM_SIZE)
    *    dram[address] = value; */
   common_x64_cmp(emit, 32, common_x64_r(EAX), common_x64_imm32(DSP_DRAM_MASK));
   other = common_x64_j_cc(emit, CC_A, X64_JUMP_SHORT);
   common_x64_mov(emit, 64, common_x64_r(ECX), common_x64_imm_ptr(jit->dsp->dram));
   common_x64_mov(emit, 16, common_x64_mcomplex(ECX, EAX, SCALE_2, 0), common_x64_r(value));
   end = common_x64_j(emit, X64_JUMP_NEAR);

   /* the hardware registers, the coefficients, which are not written, or nothing */
   common_x64_set_jump_target(emit, other);
   c = *gpr;
   common_x64_movzx(emit, 32, 16, value, common_x64_r(value));
   dsprc_push(gpr);
   common_x64_abi_call_function_prr(
         emit, (const void*)sdsp_write_dmem_other, jit->dsp, EAX, value);
   dsprc_pop(gpr);
   dsprc_merge(gpr, &c, true);
   common_x64_set_jump_target(emit, end);
}

void dspjit_dmem_write_imm(dsp_emitter_t *jit, u16 address, X64Reg value)
{
   x64_emitter_t *emit = &jit->code.emit;

   if (address < DSP_DRAM_SIZE)
   {
      common_x64_mov(emit, 64, common_x64_r(RDX), common_x64_imm_ptr(jit->dsp->dram));
      common_x64_mov(emit, 16, common_x64_mdisp(RDX, address * 2), common_x64_r(value));
      return;
   }

   /* what is called may take them for zero extended */
   common_x64_mov(emit, 32, common_x64_r(EAX), common_x64_imm32(address));
   common_x64_movzx(emit, 32, 16, value, common_x64_r(value));
   dsprc_push(&jit->gpr);
   common_x64_abi_call_function_prr(
         emit, (const void*)sdsp_write_dmem_other, jit->dsp, EAX, value);
   dsprc_pop(&jit->gpr);
}

/* In:  (address) - the address to read, zero extended
 * Out: EAX - the result of the read (used by caller)
 * Clobbers ECX and the address */
void dspjit_imem_read(dsp_emitter_t *jit, X64Reg address)
{
   x64_emitter_t *emit = &jit->code.emit;
   x64_fixup_branch_t other, unmapped, end;

   /* if (address < DSP_IRAM_SIZE)
    *    return iram[address]; */
   common_x64_cmp(emit, 32, common_x64_r(address), common_x64_imm32(DSP_IRAM_MASK));
   other = common_x64_j_cc(emit, CC_A, X64_JUMP_SHORT);
   common_x64_mov(emit, 64, common_x64_r(ECX), common_x64_imm_ptr(jit->dsp->iram));
   common_x64_mov(emit, 16, common_x64_r(EAX), common_x64_mcomplex(ECX, address, SCALE_2, 0));
   end = common_x64_j(emit, X64_JUMP_SHORT);

   /* the ROM, or nothing */
   common_x64_set_jump_target(emit, other);
   common_x64_xor(emit, 32, common_x64_r(EAX), common_x64_r(EAX));
   common_x64_sub(emit, 32, common_x64_r(address), common_x64_imm32(DSP_RESET_VECTOR));
   common_x64_cmp(emit, 32, common_x64_r(address), common_x64_imm32(DSP_IROM_MASK));
   unmapped = common_x64_j_cc(emit, CC_A, X64_JUMP_SHORT);
   common_x64_mov(emit, 64, common_x64_r(ECX), common_x64_imm_ptr(jit->dsp->irom));
   common_x64_mov(emit, 16, common_x64_r(EAX), common_x64_mcomplex(ECX, address, SCALE_2, 0));

   common_x64_set_jump_target(emit, unmapped);
   common_x64_set_jump_target(emit, end);
}

/* In:  (address) - the address to read, zero extended
 * Out: EAX - the result of the read (used by caller)
 * ECX - Base */
void dspjit_dmem_read(dsp_emitter_t *jit, X64Reg address)
{
   x64_emitter_t *emit  = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   x64_fixup_branch_t other, ifx, end, end2;
   dsp_reg_cache_t c;

   /* if (address < DSP_DRAM_SIZE)
    *    return dram[address]; */
   common_x64_cmp(emit, 32, common_x64_r(address), common_x64_imm32(DSP_DRAM_MASK));
   other = common_x64_j_cc(emit, CC_A, X64_JUMP_SHORT);
   common_x64_mov(emit, 64, common_x64_r(ECX), common_x64_imm_ptr(jit->dsp->dram));
   common_x64_mov(emit, 16, common_x64_r(EAX), common_x64_mcomplex(ECX, address, SCALE_2, 0));
   end = common_x64_j(emit, X64_JUMP_NEAR);

   /* the coefficients */
   common_x64_set_jump_target(emit, other);
   common_x64_cmp(emit, 32, common_x64_r(address), common_x64_imm32(0x1fff));
   ifx = common_x64_j_cc(emit, CC_A, X64_JUMP_SHORT);
   common_x64_and(emit, 32, common_x64_r(address), common_x64_imm32(DSP_COEF_MASK));
   common_x64_mov(emit, 64, common_x64_r(ECX), common_x64_imm_ptr(jit->dsp->coef));
   common_x64_mov(emit, 16, common_x64_r(EAX), common_x64_mcomplex(ECX, address, SCALE_2, 0));
   end2 = common_x64_j(emit, X64_JUMP_NEAR);

   /* the hardware registers, or nothing */
   common_x64_set_jump_target(emit, ifx);
   c = *gpr;
   dsprc_push(gpr);
   common_x64_abi_call_function_pr(
         emit, (const void*)sdsp_read_dmem_other, jit->dsp, address);
   dsprc_pop(gpr);
   dsprc_merge(gpr, &c, true);
   common_x64_set_jump_target(emit, end);
   common_x64_set_jump_target(emit, end2);
}

void dspjit_dmem_read_imm(dsp_emitter_t *jit, u16 address)
{
   x64_emitter_t *emit = &jit->code.emit;

   if (address < DSP_DRAM_SIZE)
   {
      common_x64_mov(emit, 64, common_x64_r(RDX), common_x64_imm_ptr(jit->dsp->dram));
      common_x64_mov(emit, 16, common_x64_r(EAX), common_x64_mdisp(RDX, address * 2));
   }
   else if ((address >> 12) == 0x1)
   {
      common_x64_mov(emit, 64, common_x64_r(RDX), common_x64_imm_ptr(jit->dsp->coef));
      common_x64_mov(
            emit, 16, common_x64_r(EAX), common_x64_mdisp(RDX, (address & DSP_COEF_MASK) * 2));
   }
   else /* the hardware registers, or nothing */
   {
      dsprc_push(&jit->gpr);
      common_x64_abi_call_function_pc(
            emit, (const void*)sdsp_read_dmem_other, jit->dsp, address);
      dsprc_pop(&jit->gpr);
   }
}

/* Returns s64 in RAX */
void dspjit_get_long_prod(dsp_emitter_t *jit, X64Reg long_prod)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   /* s64 val   = (s8)(u8)r[DSP_REG_PRODH]; */
   const x64_oparg_t prod_reg = dsprc_get(gpr, DSP_REG_PROD_64, true);
   X64Reg tmp;

   common_x64_mov(emit, 64, common_x64_r(long_prod), prod_reg);
   dsprc_put(gpr, DSP_REG_PROD_64, false);
   /* no use in keeping prod_reg any longer. */
   tmp = dsprc_get_xreg(gpr);
   common_x64_mov(emit, 64, common_x64_r(tmp), common_x64_r(long_prod));
   common_x64_shl(emit, 64, common_x64_r(long_prod), common_x64_imm8(64 - 40)); /* sign extend */
   common_x64_sar(emit, 64, common_x64_r(long_prod), common_x64_imm8(64 - 40));
   common_x64_shr(emit, 64, common_x64_r(tmp), common_x64_imm8(48));
   common_x64_shl(emit, 64, common_x64_r(tmp), common_x64_imm8(16));
   common_x64_add(emit, 64, common_x64_r(long_prod), common_x64_r(tmp));
   dsprc_put_xreg(gpr, tmp);
}

/* Returns s64 in RAX */
void dspjit_get_long_prod_round_prodl(dsp_emitter_t *jit, X64Reg long_prod)
{
   /* s64 prod = get_long_prod(); */
   dspjit_get_long_prod(jit, long_prod);

   dspjit_round_long_acc(jit, long_prod);
}

/* For accurate emulation, this is wrong - but the real prod registers behave
 * in completely bizarre ways. Probably not meaningful to emulate them accurately.
 * In: RAX = s64 val */
void dspjit_set_long_prod(dsp_emitter_t *jit)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   X64Reg tmp = dsprc_get_xreg(gpr);

   x64_oparg_t prod_reg;

   common_x64_mov(emit, 64, common_x64_r(tmp), common_x64_imm64(UINT64_C(0x000000ffffffffff)));
   common_x64_and(emit, 64, common_x64_r(RAX), common_x64_r(tmp));
   dsprc_put_xreg(gpr, tmp);
   prod_reg = dsprc_get(gpr, DSP_REG_PROD_64, false);
   /* r[DSP_REG_PRODL] = (u16)val; */
   common_x64_mov(emit, 64, prod_reg, common_x64_r(RAX));

   dsprc_put(gpr, DSP_REG_PROD_64, true);
}

/* s64 -> s40 in long_acc */
void dspjit_convert_long_acc(dsp_emitter_t *jit, X64Reg long_acc)
{
   x64_emitter_t *emit = &jit->code.emit;
   /* return ((long_acc << (64 - 40)) >> (64 - 40)) */
   common_x64_shl(emit, 64, common_x64_r(long_acc), common_x64_imm8(64 - 40)); /* sign extend */
   common_x64_sar(emit, 64, common_x64_r(long_acc), common_x64_imm8(64 - 40));
}

/* Returns s64 in long_acc */
void dspjit_round_long_acc(dsp_emitter_t *jit, X64Reg long_acc)
{
   x64_emitter_t *emit = &jit->code.emit;
   /* if (prod & 0x10000) prod = (prod + 0x8000) & ~0xffff;
    * else prod = (prod + 0x7fff) & ~0xffff; */
   common_x64_bt(emit, 32, common_x64_r(long_acc), common_x64_imm8(16));
   common_x64_adc(emit, 64, common_x64_r(long_acc), common_x64_imm32(0x7FFF));
   common_x64_xor(emit, 16, common_x64_r(long_acc), common_x64_r(long_acc));
   /* return prod; */
}

/* Returns s64 in acc */
void dspjit_get_long_acc(dsp_emitter_t *jit, int _reg, X64Reg acc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   const x64_oparg_t reg = dsprc_get(gpr, DSP_REG_ACC0_64 + _reg, true);

   common_x64_mov(emit, 64, common_x64_r(acc), reg);
   dsprc_put(gpr, DSP_REG_ACC0_64 + _reg, false);
}

/* In: acc = s64 val */
void dspjit_set_long_acc(dsp_emitter_t *jit, int _reg, X64Reg acc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   const x64_oparg_t reg = dsprc_get(gpr, DSP_REG_ACC0_64 + _reg, false);

   common_x64_mov(emit, 64, reg, common_x64_r(acc));
   dsprc_put(gpr, DSP_REG_ACC0_64 + _reg, true);
}

/* Returns s16 in AX */
void dspjit_set_acc_l(dsp_emitter_t *jit, int _reg, x64_oparg_t arg)
{
   dsp_reg_cache_t *gpr = &jit->gpr;
   /* return r[DSP_REG_ACM0 + _reg]; */
   dsprc_write(gpr, _reg + DSP_REG_ACL0, arg);
}

/* Returns s16 in AX */
void dspjit_get_acc_m(dsp_emitter_t *jit, int _reg, X64Reg acm, bool sign)
{
   dsp_reg_cache_t *gpr = &jit->gpr;
   /* return r[DSP_REG_ACM0 + _reg]; */
   dsprc_read(gpr, _reg + DSP_REG_ACM0, acm, sign ? DSPRC_EXTEND_SIGN : DSPRC_EXTEND_ZERO);
}

/* In: s16 in AX */
void dspjit_set_acc_m(dsp_emitter_t *jit, int _reg, x64_oparg_t arg)
{
   dsp_reg_cache_t *gpr = &jit->gpr;
   /* return r.ac[_reg].m; */
   dsprc_write(gpr, _reg + DSP_REG_ACM0, arg);
}

/* Returns s16 in AX
 * In: s16 in AX */
void dspjit_set_acc_h(dsp_emitter_t *jit, int _reg, x64_oparg_t arg)
{
   dsp_reg_cache_t *gpr = &jit->gpr;
   /* return r[DSP_REG_ACM0 + _reg]; */
   dsprc_write(gpr, _reg + DSP_REG_ACH0, arg);
}

/* Returns u32 in EAX */
void dspjit_get_long_acx(dsp_emitter_t *jit, int _reg, X64Reg acx)
{
   dsp_reg_cache_t *gpr = &jit->gpr;
   /* return ((u32)r[DSP_REG_AXH0 + _reg] << 16) | r[DSP_REG_AXL0 + _reg]; */
   dsprc_read(gpr, _reg + DSP_REG_AX0_32, acx, DSPRC_EXTEND_SIGN);
}

/* Returns s16 in EAX */
void dspjit_get_ax_l(dsp_emitter_t *jit, int _reg, X64Reg axl)
{
   dsp_reg_cache_t *gpr = &jit->gpr;
   /* return (s16)r[DSP_REG_AXL0 + _reg]; */
   dsprc_read(gpr, _reg + DSP_REG_AXL0, axl, DSPRC_EXTEND_SIGN);
}

/* Returns s16 in EAX */
void dspjit_get_ax_h(dsp_emitter_t *jit, int _reg, X64Reg axh)
{
   dsp_reg_cache_t *gpr = &jit->gpr;
   /* return (s16)r[DSP_REG_AXH0 + _reg]; */
   dsprc_read(gpr, _reg + DSP_REG_AXH0, axh, DSPRC_EXTEND_SIGN);
}
