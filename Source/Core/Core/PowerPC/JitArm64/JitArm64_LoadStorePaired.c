/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/JitArm64/Jit.h"

void jit_arm64_psq_lxx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   /* X30 is LR
    * X0 is a temporary
    * X1 is the address
    * X2 is the scale
    * Q0 is the return register
    * Q1 is a temporary */
   const s32 offset = inst.SIMM_12;
   const bool indexed = inst.OPCD == 4;
   const bool update = inst.OPCD == 57 || (inst.OPCD == 4 && !!(inst.SUBOP6 & 32));
   const int i = indexed ? inst.Ix : inst.I;
   const int w = indexed ? inst.Wx : inst.W;
   const ARM64Reg type_reg = ARM64_REG_W0;
   const ARM64Reg addr_reg = ARM64_REG_W1;
   const ARM64Reg scale_reg = ARM64_REG_W2;
   ARM64Reg VS;
   bool early_update;
   ARM64Reg VS_again;

   JIT_ARM64_DISABLE(bJITLoadStorePairedOff);

   /* If fastmem is enabled, the asm routines assume address translation is on. */
   JIT_ARM64_FALLBACK_IF(!js->assumeNoPairedQuantize && jit->base.jo.fastmem
         && !(jit->base.m_ppc_state->feature_flags & FEATURE_FLAG_MSR_DR));

   arm64_rc_lock(gpr, COMMON_BIT(1) | COMMON_BIT(30));
   arm64_rc_lock(fpr, COMMON_BIT(0));
   if (!js->assumeNoPairedQuantize)
   {
      arm64_rc_lock(gpr, COMMON_BIT(0) | COMMON_BIT(2) | COMMON_BIT(3));
      arm64_rc_lock(fpr, COMMON_BIT(1));
   }
   else if (jit->base.jo.memcheck || !jit->base.jo.fastmem)
   {
      arm64_rc_lock(gpr, COMMON_BIT(0));
   }

   VS = arm64_fpr_rw(fpr, inst.RS, ARM64_FPR_SINGLE, false);

   if (inst.RA || update)
   {
      /* Always uses the register on update */
      if (indexed)
         common_arm64_add(emit, addr_reg, arm64_gpr_r(gpr, inst.RA), arm64_gpr_r(gpr, inst.RB));
      else
         common_arm64_addi2r(emit, addr_reg, arm64_gpr_r(gpr, inst.RA), offset, addr_reg);
   }
   else
   {
      if (indexed)
         common_arm64_mov(emit, addr_reg, arm64_gpr_r(gpr, inst.RB));
      else
         common_arm64_movi2r(emit, addr_reg, (u32)offset);
   }

   early_update = !jit->base.jo.memcheck;
   if (update && early_update)
   {
      arm64_gpr_bind(gpr, inst.RA, false, true);
      common_arm64_mov(emit, arm64_gpr_r(gpr, inst.RA), addr_reg);
   }

   if (js->assumeNoPairedQuantize)
   {
      u32 gprs_in_use = arm64_rc_caller_saved_used(gpr);
      u32 fprs_in_use = arm64_rc_caller_saved_used(fpr);

      u32 flags = BACKPATCH_FLAG_LOAD | BACKPATCH_FLAG_FLOAT | BACKPATCH_FLAG_SIZE_32;

      /* Wipe the registers we are using as temporaries */
      if (!update || early_update)
         gprs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W1));
      if (jit->base.jo.memcheck || !jit->base.jo.fastmem)
         gprs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W0));
      fprs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_Q0));
      if (!jit->base.jo.memcheck)
         fprs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(VS));

      if (!w)
         flags |= BACKPATCH_FLAG_PAIR;

      jit_arm64_emit_backpatch_routine(jit, flags, ARM64_ACCESS_AUTO, VS,
            common_arm64_encode_reg_to_64(addr_reg), gprs_in_use, fprs_in_use, false);
   }
   else
   {
      common_arm64_ldr(
            emit, ARM64_INDEX_UNSIGNED, scale_reg, PPC_REG, PPCSTATE_OFF_SPR(SPR_GQR0 + i));

      jit_arm64_flush_ppc_state_before_slow_access(jit, ARM64_REG_W30);

      common_arm64_ubfm(emit, type_reg, scale_reg, 16, 18);  /* Type */
      common_arm64_ubfm(emit, scale_reg, scale_reg, 24, 29); /* Scale */

      common_arm64_movp2r(emit, ARM64_REG_X30,
            w ? jit->routines.single_load_quantized : jit->routines.paired_load_quantized);
      common_arm64_ldr_reg(emit, common_arm64_encode_reg_to_64(type_reg), ARM64_REG_X30,
            common_arm64_arith_option(common_arm64_encode_reg_to_64(type_reg), true));
      common_arm64_blr(emit, common_arm64_encode_reg_to_64(type_reg));

      jit_arm64_write_conditional_exception_exit_with(
            jit, EXCEPTION_DSI, ARM64_REG_W30, ARM64_REG_Q1, 0);

      common_arm64_fp_orr(emit, common_arm64_encode_reg_to_double(VS), ARM64_REG_D0, ARM64_REG_D0);
   }

   if (w)
   {
      common_arm64_fp_fmov_imm(emit, ARM64_REG_S0, 0x70); /* 1.0 as a Single */
      common_arm64_fp_ins_elem(emit, 32, VS, 1, ARM64_REG_Q0, 0);
   }

   VS_again = arm64_fpr_rw(fpr, inst.RS, ARM64_FPR_SINGLE, true);
   JIT_ARM64_ASSERT(VS == VS_again);

   if (update && !early_update)
   {
      arm64_gpr_bind(gpr, inst.RA, false, true);
      common_arm64_mov(emit, arm64_gpr_r(gpr, inst.RA), addr_reg);
   }

   arm64_rc_unlock(gpr, COMMON_BIT(1) | COMMON_BIT(30));
   arm64_rc_unlock(fpr, COMMON_BIT(0));
   if (!js->assumeNoPairedQuantize)
   {
      arm64_rc_unlock(gpr, COMMON_BIT(0) | COMMON_BIT(2) | COMMON_BIT(3));
      arm64_rc_unlock(fpr, COMMON_BIT(1));
   }
   else if (jit->base.jo.memcheck || !jit->base.jo.fastmem)
   {
      arm64_rc_unlock(gpr, COMMON_BIT(0));
   }
}

void jit_arm64_psq_stxx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   const s32 offset = inst.SIMM_12;
   const bool indexed = inst.OPCD == 4;
   const bool update = inst.OPCD == 61 || (inst.OPCD == 4 && !!(inst.SUBOP6 & 32));
   const int i = indexed ? inst.Ix : inst.I;
   const int w = indexed ? inst.Wx : inst.W;
   bool have_single, convert;
   ARM64Reg VS;
   const ARM64Reg type_reg = ARM64_REG_W0;
   const ARM64Reg scale_reg = ARM64_REG_W1;
   const ARM64Reg addr_reg = ARM64_REG_W2;
   bool early_update;

   JIT_ARM64_DISABLE(bJITLoadStorePairedOff);

   /* If fastmem is enabled, the asm routines assume address translation is on. */
   JIT_ARM64_FALLBACK_IF(!js->assumeNoPairedQuantize && jit->base.jo.fastmem
         && !(jit->base.m_ppc_state->feature_flags & FEATURE_FLAG_MSR_DR));

   /* X30 is LR
    * X0 is a temporary
    * X1 is the scale
    * X2 is the address
    * Q0 is the store register */

   arm64_rc_lock(fpr, COMMON_BIT(0));
   if (!js->assumeNoPairedQuantize)
      arm64_rc_lock(fpr, COMMON_BIT(1));

   have_single = arm64_fpr_is_single(fpr, inst.RS, false);

   convert = js->assumeNoPairedQuantize && !have_single;

   VS = arm64_fpr_r(fpr, inst.RS, have_single ? ARM64_FPR_SINGLE : ARM64_FPR_REGISTER);

   if (js->assumeNoPairedQuantize)
   {
      if (convert)
      {
         ARM64Reg single_reg = arm64_rc_get_reg(fpr);

         if (w)
            common_arm64_fp_fcvt(emit, 32, 64, common_arm64_encode_reg_to_double(single_reg),
                  common_arm64_encode_reg_to_double(VS));
         else
            common_arm64_fp_fcvtn(emit, 32, common_arm64_encode_reg_to_double(single_reg),
                  common_arm64_encode_reg_to_double(VS));

         VS = single_reg;
      }
   }
   else
   {
      if (have_single)
      {
         common_arm64_fp_orr(emit, ARM64_REG_D0, VS, VS);
      }
      else
      {
         if (w)
            common_arm64_fp_fcvt(emit, 32, 64, ARM64_REG_D0, VS);
         else
            common_arm64_fp_fcvtn(emit, 32, ARM64_REG_D0, VS);
      }
   }

   arm64_rc_lock(gpr, COMMON_BIT(1) | COMMON_BIT(2) | COMMON_BIT(30));
   if (!js->assumeNoPairedQuantize || !jit->base.jo.fastmem)
      arm64_rc_lock(gpr, COMMON_BIT(0));
   if (!js->assumeNoPairedQuantize && !jit->base.jo.fastmem)
      arm64_rc_lock(gpr, COMMON_BIT(3));

   if (inst.RA || update)
   {
      /* Always uses the register on update */
      if (indexed)
         common_arm64_add(emit, addr_reg, arm64_gpr_r(gpr, inst.RA), arm64_gpr_r(gpr, inst.RB));
      else
         common_arm64_addi2r(emit, addr_reg, arm64_gpr_r(gpr, inst.RA), offset, addr_reg);
   }
   else
   {
      if (indexed)
         common_arm64_mov(emit, addr_reg, arm64_gpr_r(gpr, inst.RB));
      else
         common_arm64_movi2r(emit, addr_reg, (u32)offset);
   }

   early_update = !jit->base.jo.memcheck;
   if (update && early_update)
   {
      arm64_gpr_bind(gpr, inst.RA, false, true);
      common_arm64_mov(emit, arm64_gpr_r(gpr, inst.RA), addr_reg);
   }

   if (js->assumeNoPairedQuantize)
   {
      u32 gprs_in_use = arm64_rc_caller_saved_used(gpr);
      u32 fprs_in_use = arm64_rc_caller_saved_used(fpr);

      u32 flags = BACKPATCH_FLAG_STORE | BACKPATCH_FLAG_FLOAT | BACKPATCH_FLAG_SIZE_32;

      /* Wipe the registers we are using as temporaries */
      gprs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W1));
      if (!update || early_update)
         gprs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W2));
      if (!jit->base.jo.fastmem)
         gprs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W0));

      if (!w)
         flags |= BACKPATCH_FLAG_PAIR;

      jit_arm64_emit_backpatch_routine(jit, flags, ARM64_ACCESS_AUTO, VS,
            common_arm64_encode_reg_to_64(addr_reg), gprs_in_use, fprs_in_use, false);
   }
   else
   {
      common_arm64_ldr(
            emit, ARM64_INDEX_UNSIGNED, scale_reg, PPC_REG, PPCSTATE_OFF_SPR(SPR_GQR0 + i));

      jit_arm64_flush_ppc_state_before_slow_access(jit, ARM64_REG_W30);

      common_arm64_ubfm(emit, type_reg, scale_reg, 0, 2);   /* Type */
      common_arm64_ubfm(emit, scale_reg, scale_reg, 8, 13); /* Scale */

      common_arm64_movp2r(emit, ARM64_REG_X30,
            w ? jit->routines.single_store_quantized : jit->routines.paired_store_quantized);
      common_arm64_ldr_reg(emit, common_arm64_encode_reg_to_64(type_reg), ARM64_REG_X30,
            common_arm64_arith_option(common_arm64_encode_reg_to_64(type_reg), true));
      common_arm64_blr(emit, common_arm64_encode_reg_to_64(type_reg));

      jit_arm64_write_conditional_exception_exit_with(
            jit, EXCEPTION_DSI, ARM64_REG_W30, ARM64_REG_Q1, 0);
   }

   if (update && !early_update)
   {
      arm64_gpr_bind(gpr, inst.RA, false, true);
      common_arm64_mov(emit, arm64_gpr_r(gpr, inst.RA), addr_reg);
   }

   arm64_rc_unlock(gpr, COMMON_BIT(1) | COMMON_BIT(2) | COMMON_BIT(30));
   arm64_rc_unlock(fpr, COMMON_BIT(0));
   if (!js->assumeNoPairedQuantize || !jit->base.jo.fastmem)
      arm64_rc_unlock(gpr, COMMON_BIT(0));
   if (!js->assumeNoPairedQuantize && !jit->base.jo.fastmem)
      arm64_rc_unlock(gpr, COMMON_BIT(3));
   if (!js->assumeNoPairedQuantize)
      arm64_rc_unlock(fpr, COMMON_BIT(1));
   if (convert)
      arm64_rc_unlock_reg(fpr, VS);
}
