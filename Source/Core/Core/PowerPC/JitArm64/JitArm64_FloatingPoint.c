/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/JitArm64/Jit.h"

#include "Common/CPUDetect.h"
#include "Common/Config/Config.h"
#include "Core/Config/SessionSettings.h"

void jit_arm64_set_fprf_if_needed(jit_arm64_t *jit, bool single, ARM64Reg reg)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   const ARM64Reg routine_input_reg = single ? ARM64_REG_W0 : ARM64_REG_X0;

   if (!jit->base.m_fprf || !js->op->wantsFPRF)
      return;

   arm64_rc_lock(gpr,
         COMMON_BIT(0) | COMMON_BIT(1) | COMMON_BIT(2) | COMMON_BIT(3) | COMMON_BIT(4)
               | COMMON_BIT(30));

   if (common_arm64_is_vector(reg))
   {
      common_arm64_fp_fmov(emit, routine_input_reg,
            single ? common_arm64_encode_reg_to_single(reg)
                   : common_arm64_encode_reg_to_double(reg),
            false);
   }
   else if (reg != routine_input_reg)
   {
      common_arm64_mov(emit, routine_input_reg, reg);
   }

   common_arm64_bl_to(emit, single ? jit->routines.fprf_single : jit->routines.fprf_double);

   arm64_rc_unlock(gpr,
         COMMON_BIT(0) | COMMON_BIT(1) | COMMON_BIT(2) | COMMON_BIT(3) | COMMON_BIT(4)
               | COMMON_BIT(30));
}

void jit_arm64_force_25bit_precision(jit_arm64_t *jit, ARM64Reg output, ARM64Reg input)
{
   arm64_emitter_t *emit = &jit->code.emit;
   if (common_arm64_is_quad(input))
   {
      common_arm64_fp_urshr_v(emit, 64, output, input, 28);
      common_arm64_fp_shl_v(emit, 64, output, output, 28);
   }
   else
   {
      common_arm64_fp_urshr(emit, output, input, 28);
      common_arm64_fp_shl(emit, output, output, 28);
   }
}

static bool inputs_are_singles(
      const arm64_reg_cache_t *rc, UGeckoInstruction inst, bool use_b, bool use_c)
{
   return arm64_fpr_is_single(rc, inst.FA, true)
         && (!use_b || arm64_fpr_is_single(rc, inst.FB, true))
         && (!use_c || arm64_fpr_is_single(rc, inst.FC, true));
}

void jit_arm64_fp_arith(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   const u32 a = inst.FA;
   const u32 b = inst.FB;
   const u32 c = inst.FC;
   const u32 d = inst.FD;
   const u32 op5 = inst.SUBOP5;
   const bool use_c = op5 >= 25; /* fmul and all kinds of fmaddXX */
   const bool use_b = op5 != 25; /* fmul uses no B */
   const bool fma = use_b && use_c;
   const bool negate_result = (op5 & ~0x1) == 30;
   const bool negate_b = op5 == 28 || op5 == 30;
   const bool output_is_single = inst.OPCD == 59;
   bool nonfused_requested, error_free_transformation_requested, round_c, single;
   enum arm64_fpr_type type, type_out;
   arm64_reg_encoder_t reg_encoder;
   bool nonfused, error_free_transformation;
   ARM64Reg VA, VB, VC, VD;

   JIT_ARM64_DISABLE(bJITFloatingPointOff);
   JIT_ARM64_FALLBACK_IF(inst.Rc);
   JIT_ARM64_FALLBACK_IF(
         jit->base.jo.fp_exceptions || (jit->base.jo.div_by_zero_exceptions && inst.SUBOP5 == 18));

   nonfused_requested = fma && !config_get_bool(&SESSION_USE_FMA);
   error_free_transformation_requested = fma && jit->base.m_accurate_fmadds;
   round_c = use_c && output_is_single && !(js->op->fprIsSingle & COMMON_BIT(c));

   single = inputs_are_singles(&jit->fpr, inst, use_b, use_c) && output_is_single
         && (error_free_transformation_requested || !nonfused_requested);
   type = single ? ARM64_FPR_LOWER_PAIR_SINGLE : ARM64_FPR_LOWER_PAIR;
   type_out = output_is_single ? (single ? ARM64_FPR_DUPLICATED_SINGLE : ARM64_FPR_DUPLICATED)
                               : ARM64_FPR_LOWER_PAIR;
   reg_encoder = single ? common_arm64_encode_reg_to_single : common_arm64_encode_reg_to_double;

   nonfused = nonfused_requested && !single;
   error_free_transformation = error_free_transformation_requested && !single && output_is_single;

   if (error_free_transformation)
   {
      arm64_rc_lock(gpr, COMMON_BIT(0) | COMMON_BIT(1) | COMMON_BIT(30));
      arm64_rc_lock(fpr, COMMON_BIT(0) | COMMON_BIT(1) | COMMON_BIT(2));
   }

   VA = reg_encoder(arm64_fpr_r(fpr, a, type));
   VB = use_b ? reg_encoder(arm64_fpr_r(fpr, b, type)) : ARM64_REG_INVALID_REG;
   VC = use_c ? reg_encoder(arm64_fpr_r(fpr, c, type)) : ARM64_REG_INVALID_REG;
   VD = reg_encoder(arm64_fpr_rw(fpr, d, type_out, true));

   {
      ARM64Reg V0Q = ARM64_REG_INVALID_REG;

      ARM64Reg rounded_c_reg = VC;
      ARM64Reg result_reg, nonfused_reg;
      arm64_fixup_branch_t nan_fixups[4];
      u32 num_nan_fixups = 0;
      u32 i;
      arm64_fixup_branch_t nan_early_fixup;
      bool has_nan_early_fixup = false;

      if (round_c)
      {
         V0Q = arm64_rc_get_reg(fpr);
         rounded_c_reg = reg_encoder(V0Q);
      }

      result_reg = VD;
      nonfused_reg = VD;
      if (error_free_transformation)
      {
         result_reg = reg_encoder(ARM64_REG_Q0);
         nonfused_reg = reg_encoder(ARM64_REG_Q0);

         if (nonfused && V0Q == ARM64_REG_INVALID_REG)
            V0Q = arm64_rc_get_reg(fpr);
      }
      else
      {
         const bool preserve_d = jit->base.m_accurate_nans
               && (VD == VA || (use_b && VD == VB) || (use_c && VD == VC));

         if (preserve_d)
         {
            if (V0Q == ARM64_REG_INVALID_REG)
               V0Q = arm64_rc_get_reg(fpr);
            result_reg = reg_encoder(V0Q);
            nonfused_reg = reg_encoder(V0Q);
         }
         else if (fma && nonfused && VD == VB)
         {
            if (V0Q == ARM64_REG_INVALID_REG)
               V0Q = arm64_rc_get_reg(fpr);
            nonfused_reg = reg_encoder(V0Q);
         }
      }

      if (round_c)
      {
         JIT_ARM64_ASSERT(!single);
         jit_arm64_force_25bit_precision(jit, rounded_c_reg, VC);
      }

      switch (op5)
      {
         case 18:
            common_arm64_fp_fdiv(emit, result_reg, VA, VB);
            break;
         case 20:
            common_arm64_fp_fsub(emit, result_reg, VA, VB);
            break;
         case 21:
            common_arm64_fp_fadd(emit, result_reg, VA, VB);
            break;
         case 25:
            common_arm64_fp_fmul(emit, result_reg, VA, rounded_c_reg);
            break;
         /* While it may seem like PowerPC's nmadd/nmsub map to AArch64's nmadd/msub [sic],
          * the subtly different definitions affect how signed zeroes are handled.
          * Also, PowerPC's nmadd/nmsub perform rounding before the final negation.
          * So, we negate using a separate FNEG instruction instead of using AArch64's nmadd/msub.
          * */
         case 28: /* fmsub: "D = A*C - B" vs "Vd = (-Va) + Vn*Vm" */
         case 30: /* fnmsub: "D = -(A*C - B)" vs "Vd = -((-Va) + Vn*Vm)" */
            if (nonfused)
            {
               common_arm64_fp_fmul(emit, nonfused_reg, VA, rounded_c_reg);
               common_arm64_fp_fsub(emit, result_reg, nonfused_reg, VB);
            }
            else
            {
               common_arm64_fp_fnmsub(emit, result_reg, VA, rounded_c_reg, VB);
            }
            break;
         case 29: /* fmadd: "D = A*C + B" vs "Vd = Va + Vn*Vm" */
         case 31: /* fnmadd: "D = -(A*C + B)" vs "Vd = -(Va + Vn*Vm)" */
            if (nonfused)
            {
               common_arm64_fp_fmul(emit, nonfused_reg, VA, rounded_c_reg);
               common_arm64_fp_fadd(emit, result_reg, nonfused_reg, VB);
            }
            else
            {
               common_arm64_fp_fmadd(emit, result_reg, VA, rounded_c_reg, VB);
            }
            break;
         default:
            JIT_ARM64_REPORT("fp_arith", 0);
            break;
      }

      if (jit->base.m_accurate_nans)
      {
         arm64_fixup_branch_t no_nan, nan;
         ARM64Reg inputs[3];
         u32 num_inputs = 0;

         /* Check if we need to handle NaNs */
         common_arm64_fp_fcmp_zero(emit, result_reg);
         no_nan = common_arm64_b_cc(emit, CC_VC);
         nan = common_arm64_b(emit);
         common_arm64_set_jump_target(emit, no_nan);

         jit_arm64_switch_to_far_code(jit);
         common_arm64_set_jump_target(emit, nan);

         inputs[num_inputs++] = VA;
         if (use_b && VA != VB)
            inputs[num_inputs++] = VB;
         if (use_c && VA != VC && (!use_b || VB != VC))
            inputs[num_inputs++] = VC;

         /* If any inputs are NaNs, pick the first NaN of them and set its quiet bit.
          * However, we can skip checking the last input, because if exactly one input is NaN,
          * AArch64 arithmetic instructions automatically pick that NaN and make it quiet, just
          * like we want. */
         for (i = 0; i < num_inputs - 1; ++i)
         {
            const ARM64Reg input = inputs[i];

            arm64_fixup_branch_t skip;

            common_arm64_fp_fcmp_zero(emit, input);
            skip = common_arm64_b_cc(emit, CC_VC);

            /* Make the NaN quiet */
            common_arm64_fp_fadd(emit, VD, input, input);

            nan_fixups[num_nan_fixups++] = common_arm64_b(emit);

            common_arm64_set_jump_target(emit, skip);
         }

         if (negate_result)
         {
            /* If we have a NaN, we must not execute FNEG. */
            if (result_reg != VD)
               common_arm64_fp_mov(emit, common_arm64_encode_reg_to_double(VD),
                     common_arm64_encode_reg_to_double(result_reg));
            nan_fixups[num_nan_fixups++] = common_arm64_b(emit);
         }
         else
         {
            nan_early_fixup = common_arm64_b(emit);
            has_nan_early_fixup = true;
         }

         jit_arm64_switch_to_near_code(jit);
      }

      /* Read the comment in the interpreter function NI_madd_msub to find out what's going on
       * here */
      if (error_free_transformation)
      {
         /* We've calculated s := a + b (with a = VA * rounded_c_reg, b = negate_b ? -VB : VB) */

         /* a' := s - b */
         if (negate_b)
            common_arm64_fp_fadd(emit, ARM64_REG_D1, result_reg, VB);
         else
            common_arm64_fp_fsub(emit, ARM64_REG_D1, result_reg, VB);

         /* b' := s - a' */
         common_arm64_fp_fsub(emit, ARM64_REG_D2, result_reg, ARM64_REG_D1);

         /* da := a - a' */
         if (nonfused)
         {
            common_arm64_fp_fmul(emit, common_arm64_encode_reg_to_double(V0Q), VA, rounded_c_reg);
            common_arm64_fp_fsub(
                  emit, ARM64_REG_D1, common_arm64_encode_reg_to_double(V0Q), ARM64_REG_D1);
         }
         else
         {
            common_arm64_fp_fnmsub(emit, ARM64_REG_D1, VA, rounded_c_reg, ARM64_REG_D1);
         }

         /* db := b - b'
          * (Transformed into -db := b' - b) */
         if (negate_b)
            common_arm64_fp_fadd(emit, ARM64_REG_D2, ARM64_REG_D2, VB);
         else
            common_arm64_fp_fsub(emit, ARM64_REG_D2, ARM64_REG_D2, VB);

         common_arm64_bl_to(emit, jit->routines.fmadds_eft);
      }

      if (has_nan_early_fixup)
         common_arm64_set_jump_target(emit, nan_early_fixup);

      /* PowerPC's nmadd/nmsub perform rounding before the final negation, which is not the case
       * for any of AArch64's FMA instructions, so we negate using a separate instruction. */
      if (negate_result)
         common_arm64_fp_fneg(emit, VD, result_reg);
      else if (result_reg != VD)
         common_arm64_fp_mov(emit, common_arm64_encode_reg_to_double(VD),
               common_arm64_encode_reg_to_double(result_reg));

      for (i = 0; i < num_nan_fixups; ++i)
         common_arm64_set_jump_target(emit, nan_fixups[i]);
      arm64_rc_unlock_reg(fpr, V0Q);
   }

   if (output_is_single)
   {
      JIT_ARM64_ASSERT(single == inputs_are_singles(&jit->fpr, inst, use_b, use_c));

      arm64_fpr_fix_single_precision(fpr, d);
   }

   if (error_free_transformation)
      arm64_rc_unlock(gpr, COMMON_BIT(0) | COMMON_BIT(1) | COMMON_BIT(30));

   jit_arm64_set_fprf_if_needed(jit, output_is_single, VD);

   if (error_free_transformation)
      arm64_rc_unlock(fpr, COMMON_BIT(0) | COMMON_BIT(1) | COMMON_BIT(2));
}

void jit_arm64_fp_logic(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *fpr = &jit->fpr;
   const u32 b = inst.FB;
   const u32 d = inst.FD;
   const u32 op10 = inst.SUBOP10;
   bool packed = inst.OPCD == 4;
   bool single;
   u8 size;

   JIT_ARM64_DISABLE(bJITFloatingPointOff);
   JIT_ARM64_FALLBACK_IF(inst.Rc);

   /* MR with source === dest => no-op */
   if (op10 == 72 && b == d)
      return;

   single = arm64_fpr_is_single(fpr, b, !packed);
   size = single ? 32 : 64;

   if (packed)
   {
      const enum arm64_fpr_type type = single ? ARM64_FPR_SINGLE : ARM64_FPR_REGISTER;
      arm64_reg_encoder_t reg_encoder =
            single ? common_arm64_encode_reg_to_double : common_arm64_encode_reg_to_quad;

      const ARM64Reg VB = reg_encoder(arm64_fpr_r(fpr, b, type));
      const ARM64Reg VD = reg_encoder(arm64_fpr_rw(fpr, d, type, true));

      switch (op10)
      {
         case 40:
            common_arm64_fp_fneg_v(emit, size, VD, VB);
            break;
         case 72:
            common_arm64_fp_orr(emit, VD, VB, VB);
            break;
         case 136:
            common_arm64_fp_fabs_v(emit, size, VD, VB);
            common_arm64_fp_fneg_v(emit, size, VD, VD);
            break;
         case 264:
            common_arm64_fp_fabs_v(emit, size, VD, VB);
            break;
         default:
            JIT_ARM64_REPORT("fp_logic", 0);
            break;
      }
   }
   else
   {
      const enum arm64_fpr_type type = single ? ARM64_FPR_LOWER_PAIR_SINGLE : ARM64_FPR_LOWER_PAIR;
      arm64_reg_encoder_t reg_encoder =
            single ? common_arm64_encode_reg_to_single : common_arm64_encode_reg_to_double;

      const ARM64Reg VB = arm64_fpr_r(fpr, b, type);
      const ARM64Reg VD = arm64_fpr_rw(fpr, d, type, true);

      switch (op10)
      {
         case 40:
            common_arm64_fp_fneg(emit, reg_encoder(VD), reg_encoder(VB));
            break;
         case 72:
            common_arm64_fp_ins_elem(emit, size, VD, 0, VB, 0);
            break;
         case 136:
            common_arm64_fp_fabs(emit, reg_encoder(VD), reg_encoder(VB));
            common_arm64_fp_fneg(emit, reg_encoder(VD), reg_encoder(VD));
            break;
         case 264:
            common_arm64_fp_fabs(emit, reg_encoder(VD), reg_encoder(VB));
            break;
         default:
            JIT_ARM64_REPORT("fp_logic", 0);
            break;
      }
   }

   JIT_ARM64_ASSERT(single == arm64_fpr_is_single(fpr, b, !packed));
}

void jit_arm64_fselx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *fpr = &jit->fpr;
   const u32 a = inst.FA;
   const u32 b = inst.FB;
   const u32 c = inst.FC;
   const u32 d = inst.FD;
   bool b_and_c_singles;
   enum arm64_fpr_type b_and_c_type;
   arm64_reg_encoder_t b_and_c_reg_encoder;
   bool a_single;
   enum arm64_fpr_type a_type;
   arm64_reg_encoder_t a_reg_encoder;
   ARM64Reg VA, VB, VC, VD;

   JIT_ARM64_DISABLE(bJITFloatingPointOff);
   JIT_ARM64_FALLBACK_IF(inst.Rc);

   b_and_c_singles = arm64_fpr_is_single(fpr, b, true) && arm64_fpr_is_single(fpr, c, true);
   b_and_c_type = b_and_c_singles ? ARM64_FPR_LOWER_PAIR_SINGLE : ARM64_FPR_LOWER_PAIR;
   b_and_c_reg_encoder =
         b_and_c_singles ? common_arm64_encode_reg_to_single : common_arm64_encode_reg_to_double;

   a_single = arm64_fpr_is_single(fpr, a, true) && (b_and_c_singles || (a != b && a != c));
   a_type = a_single ? ARM64_FPR_LOWER_PAIR_SINGLE : ARM64_FPR_LOWER_PAIR;
   a_reg_encoder = a_single ? common_arm64_encode_reg_to_single : common_arm64_encode_reg_to_double;

   VA = arm64_fpr_r(fpr, a, a_type);
   VB = arm64_fpr_r(fpr, b, b_and_c_type);
   VC = arm64_fpr_r(fpr, c, b_and_c_type);

   /* If a == d, the RW call below may change the type of a to double. This is okay, because the
    * actual value in the register is not altered by RW. So let's just assert before calling RW. */
   JIT_ARM64_ASSERT(a_single == arm64_fpr_is_single(fpr, a, true));

   VD = arm64_fpr_rw(fpr, d, b_and_c_type, true);

   common_arm64_fp_fcmpe_zero(emit, a_reg_encoder(VA));
   common_arm64_fp_fcsel(
         emit, b_and_c_reg_encoder(VD), b_and_c_reg_encoder(VC), b_and_c_reg_encoder(VB), CC_GE);

   JIT_ARM64_ASSERT(b_and_c_singles
         == (arm64_fpr_is_single(fpr, b, true) && arm64_fpr_is_single(fpr, c, true)));
}

void jit_arm64_frspx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *fpr = &jit->fpr;
   const u32 b = inst.FB;
   const u32 d = inst.FD;
   bool single;

   JIT_ARM64_DISABLE(bJITFloatingPointOff);
   JIT_ARM64_FALLBACK_IF(inst.Rc);
   JIT_ARM64_FALLBACK_IF(jit->base.jo.fp_exceptions);

   single = arm64_fpr_is_single(fpr, b, true);
   if (single && (js->fpr_is_store_safe & COMMON_BIT(b)))
   {
      /* Source is already in single precision, so no need to do anything but to copy to PSR1. */
      const ARM64Reg VB = arm64_fpr_r(fpr, b, ARM64_FPR_LOWER_PAIR_SINGLE);
      const ARM64Reg VD = arm64_fpr_rw(fpr, d, ARM64_FPR_DUPLICATED_SINGLE, true);

      if (b != d)
         common_arm64_fp_fmov(emit, common_arm64_encode_reg_to_single(VD),
               common_arm64_encode_reg_to_single(VB), false);

      JIT_ARM64_ASSERT(arm64_fpr_is_single(fpr, b, true));

      jit_arm64_set_fprf_if_needed(jit, true, VD);
   }
   else
   {
      const ARM64Reg VB = arm64_fpr_r(fpr, b, ARM64_FPR_LOWER_PAIR);
      const ARM64Reg VD = arm64_fpr_rw(fpr, d, ARM64_FPR_DUPLICATED_SINGLE, true);

      common_arm64_fp_fcvt(emit, 32, 64, common_arm64_encode_reg_to_double(VD),
            common_arm64_encode_reg_to_double(VB));

      jit_arm64_set_fprf_if_needed(jit, true, VD);
   }
}

void jit_arm64_float_compare(jit_arm64_t *jit, UGeckoInstruction inst, bool upper)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   const bool fprf = jit->base.m_fprf && js->op->wantsFPRF;

   const u32 a = inst.FA;
   const u32 b = inst.FB;
   const int crf = inst.CRFD;

   /* On the GC/Wii CPU, outputs are flushed to zero if FPSCR.NI is set, and inputs are never
    * flushed to zero. Ideally we would emulate FPSCR.NI by setting FPCR.FZ and FPCR.AH, but
    * unfortunately FPCR.AH is a very new feature that we can't rely on (as of 2021). For CPUs
    * without FPCR.AH, the best we can do (without killing the performance by explicitly flushing
    * outputs using bitwise operations) is to only set FPCR.FZ, which flushes both inputs and
    * outputs. This may cause problems in some cases, and one such case is Pokémon Battle
    * Revolution, which does not progress past the title screen if a denormal single compares
    * equal to zero. Workaround: Perform the comparison using a double operation instead. This
    * ensures that denormal singles behave correctly in comparisons, but we still have a problem
    * with denormal doubles. */
   const bool input_ftz_workaround = !cpu_info.bAFP
         && (!(js->fpr_is_store_safe & COMMON_BIT(a)) || !(js->fpr_is_store_safe & COMMON_BIT(b)));

   const bool singles = arm64_fpr_is_single(fpr, a, !upper) && arm64_fpr_is_single(fpr, b, !upper)
         && !input_ftz_workaround;
   const enum arm64_fpr_type lower_type =
         singles ? ARM64_FPR_LOWER_PAIR_SINGLE : ARM64_FPR_LOWER_PAIR;
   const enum arm64_fpr_type upper_type = singles ? ARM64_FPR_SINGLE : ARM64_FPR_REGISTER;
   arm64_reg_encoder_t reg_encoder =
         singles ? common_arm64_encode_reg_to_single : common_arm64_encode_reg_to_double;
   arm64_reg_encoder_t paired_reg_encoder =
         singles ? common_arm64_encode_reg_to_double : common_arm64_encode_reg_to_quad;

   const bool upper_a = upper && !(js->op->fprIsDuplicated & COMMON_BIT(a));
   const bool upper_b = upper && !(js->op->fprIsDuplicated & COMMON_BIT(b));
   ARM64Reg VA = reg_encoder(arm64_fpr_r(fpr, a, upper_a ? upper_type : lower_type));
   ARM64Reg VB = reg_encoder(arm64_fpr_r(fpr, b, upper_b ? upper_type : lower_type));

   ARM64Reg XA;
   ARM64Reg fpscr_reg = ARM64_REG_INVALID_REG;
   arm64_fixup_branch_t pNaN, pLesser, pGreater, continue1, continue2, continue3;

   arm64_gpr_bind_cr(gpr, crf, false, true);
   XA = arm64_gpr_cr(gpr, crf);

   if (fprf)
   {
      fpscr_reg = arm64_rc_get_reg(gpr);
      common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, fpscr_reg, PPC_REG, PPCSTATE_OFF(fpscr));
      common_arm64_and_imm(
            emit, fpscr_reg, fpscr_reg, common_arm64_logical_imm(~FPCC_MASK, ARM64_GPR_B32));
   }

   {
      ARM64Reg V0Q = ARM64_REG_INVALID_REG;
      ARM64Reg V1Q = ARM64_REG_INVALID_REG;

      if (upper_a)
      {
         V0Q = arm64_rc_get_reg(fpr);
         common_arm64_fp_dup_elem(
               emit, singles ? 32 : 64, paired_reg_encoder(V0Q), paired_reg_encoder(VA), 1);
         VA = reg_encoder(V0Q);
      }
      if (upper_b)
      {
         if (a == b)
         {
            VB = VA;
         }
         else
         {
            V1Q = arm64_rc_get_reg(fpr);
            common_arm64_fp_dup_elem(
                  emit, singles ? 32 : 64, paired_reg_encoder(V1Q), paired_reg_encoder(VB), 1);
            VB = reg_encoder(V1Q);
         }
      }

      common_arm64_fp_fcmp(emit, VA, VB);
      arm64_rc_unlock_reg(fpr, V0Q);
      arm64_rc_unlock_reg(fpr, V1Q);
   }

   if (a != b)
   {
      /* if B > A goto Greater's jump target */
      pGreater = common_arm64_b_cc(emit, CC_GT);
      /* if B < A, goto Lesser's jump target */
      pLesser = common_arm64_b_cc(emit, CC_MI);
   }

   pNaN = common_arm64_b_cc(emit, CC_VS);

   /* A == B */
   common_arm64_movi2r(emit, XA, 0);
   if (fprf)
      common_arm64_orr_imm(emit, fpscr_reg, fpscr_reg,
            common_arm64_logical_imm(PPC_CR_EQ << FPRF_SHIFT, ARM64_GPR_B32));

   continue1 = common_arm64_b(emit);

   common_arm64_set_jump_target(emit, pNaN);
   common_arm64_movi2r(emit, XA, ~(UINT64_C(1) << PPC_CR_EMU_LT_BIT));
   if (fprf)
      common_arm64_orr_imm(emit, fpscr_reg, fpscr_reg,
            common_arm64_logical_imm(PPC_CR_SO << FPRF_SHIFT, ARM64_GPR_B32));

   if (a != b)
   {
      continue2 = common_arm64_b(emit);

      common_arm64_set_jump_target(emit, pGreater);
      common_arm64_movi2r(emit, XA, 1);
      if (fprf)
         common_arm64_orr_imm(emit, fpscr_reg, fpscr_reg,
               common_arm64_logical_imm(PPC_CR_GT << FPRF_SHIFT, ARM64_GPR_B32));

      continue3 = common_arm64_b(emit);

      common_arm64_set_jump_target(emit, pLesser);
      common_arm64_movi2r(emit, XA, ~(UINT64_C(1) << PPC_CR_EMU_SO_BIT));
      if (fprf)
         common_arm64_orr_imm(emit, fpscr_reg, fpscr_reg,
               common_arm64_logical_imm(PPC_CR_LT << FPRF_SHIFT, ARM64_GPR_B32));

      common_arm64_set_jump_target(emit, continue2);
      common_arm64_set_jump_target(emit, continue3);
   }
   common_arm64_set_jump_target(emit, continue1);

   JIT_ARM64_ASSERT(
         singles == (arm64_fpr_is_single(fpr, a, true) && arm64_fpr_is_single(fpr, b, true)));

   if (fprf)
   {
      common_arm64_str(emit, ARM64_INDEX_UNSIGNED, fpscr_reg, PPC_REG, PPCSTATE_OFF(fpscr));
   }
   arm64_rc_unlock_reg(gpr, fpscr_reg);
}

void jit_arm64_fcmpx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   JIT_ARM64_DISABLE(bJITFloatingPointOff);
   JIT_ARM64_FALLBACK_IF(jit->base.jo.fp_exceptions);

   jit_arm64_float_compare(jit, inst, false);
}

void jit_arm64_fctiwx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   const u32 b = inst.FB;
   const u32 d = inst.FD;
   bool single;
   const bool is_fctiwzx = inst.SUBOP10 == 15;
   ARM64Reg VB, VD;

   JIT_ARM64_DISABLE(bJITFloatingPointOff);
   JIT_ARM64_FALLBACK_IF(inst.Rc);
   JIT_ARM64_FALLBACK_IF(jit->base.jo.fp_exceptions);

   single = arm64_fpr_is_single(fpr, b, true);

   VB = arm64_fpr_r(fpr, b, single ? ARM64_FPR_LOWER_PAIR_SINGLE : ARM64_FPR_LOWER_PAIR);
   VD = arm64_fpr_rw(fpr, d, ARM64_FPR_LOWER_PAIR, true);

   /* TODO: The upper 32 bits of the result are set to 0xfff80000, except for -0.0 where should be
    * set to 0xfff80001 (TODO). */

   if (single)
   {
      ARM64Reg V0 = arm64_rc_get_reg(fpr);

      common_arm64_fp_fcmp_zero(emit, common_arm64_encode_reg_to_single(VB));

      if (is_fctiwzx)
      {
         common_arm64_fp_fcvts(emit, common_arm64_encode_reg_to_single(VD),
               common_arm64_encode_reg_to_single(VB), ARM64_ROUND_Z);
      }
      else
      {
         common_arm64_fp_frinti(
               emit, common_arm64_encode_reg_to_single(VD), common_arm64_encode_reg_to_single(VB));
         common_arm64_fp_fcvts(emit, common_arm64_encode_reg_to_single(VD),
               common_arm64_encode_reg_to_single(VD), ARM64_ROUND_Z);
      }

      /* For NaN, select 0x80000000 */
      common_arm64_fp_movi(emit, 32, common_arm64_encode_reg_to_single(V0), 0x80, 24);
      common_arm64_fp_fcsel(emit, common_arm64_encode_reg_to_single(VD),
            common_arm64_encode_reg_to_single(V0), common_arm64_encode_reg_to_single(VD), CC_VS);

      /* Generate 0xFFF8'0000'0000'0000ULL */
      common_arm64_fp_movi(
            emit, 64, common_arm64_encode_reg_to_double(V0), UINT64_C(0xFFFF000000000000), 0);
      common_arm64_fp_bic_imm(emit, 16, common_arm64_encode_reg_to_double(V0), 0x7, 0);

      common_arm64_fp_orr(emit, common_arm64_encode_reg_to_double(VD),
            common_arm64_encode_reg_to_double(VD), common_arm64_encode_reg_to_double(V0));
      arm64_rc_unlock_reg(fpr, V0);
   }
   else
   {
      ARM64Reg WA = arm64_rc_get_reg(gpr);
      ARM64Reg WB = arm64_rc_get_reg(gpr);

      common_arm64_fp_fcmp_zero(emit, common_arm64_encode_reg_to_double(VB));

      if (is_fctiwzx)
      {
         common_arm64_fp_fcvts(emit, WA, common_arm64_encode_reg_to_double(VB), ARM64_ROUND_Z);
      }
      else
      {
         common_arm64_fp_frinti(
               emit, common_arm64_encode_reg_to_double(VD), common_arm64_encode_reg_to_double(VB));
         common_arm64_fp_fcvts(emit, WA, common_arm64_encode_reg_to_double(VD), ARM64_ROUND_Z);
      }

      /* For NaN, select 0x80000000 */
      common_arm64_movi2r(emit, WB, 0x80000000);
      common_arm64_csel(emit, WA, WB, WA, CC_VS);

      common_arm64_orr_imm(emit, common_arm64_encode_reg_to_64(WA),
            common_arm64_encode_reg_to_64(WA),
            common_arm64_logical_imm(UINT64_C(0xFFF8000000000000), ARM64_GPR_B64));
      common_arm64_fp_fmov(
            emit, common_arm64_encode_reg_to_double(VD), common_arm64_encode_reg_to_64(WA), false);
      arm64_rc_unlock_reg(gpr, WA);
      arm64_rc_unlock_reg(gpr, WB);
   }

   JIT_ARM64_ASSERT(b == d || single == arm64_fpr_is_single(fpr, b, true));
}

void jit_arm64_fresx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   const u32 b = inst.FB;
   const u32 d = inst.FD;
   ARM64Reg VB, VD;

   JIT_ARM64_DISABLE(bJITFloatingPointOff);
   JIT_ARM64_FALLBACK_IF(inst.Rc);
   JIT_ARM64_FALLBACK_IF(jit->base.jo.fp_exceptions || jit->base.jo.div_by_zero_exceptions);

   arm64_rc_lock(fpr, COMMON_BIT(0));

   VB = arm64_fpr_r(fpr, b, ARM64_FPR_LOWER_PAIR);
   VD = arm64_fpr_rw(fpr, d, ARM64_FPR_DUPLICATED, true);

   arm64_rc_lock(gpr,
         COMMON_BIT(0) | COMMON_BIT(1) | COMMON_BIT(2) | COMMON_BIT(3) | COMMON_BIT(4)
               | COMMON_BIT(30));

   common_arm64_fp_fmov(emit, ARM64_REG_X1, common_arm64_encode_reg_to_double(VB), false);
   common_arm64_fp_frecpe(emit, ARM64_REG_D0, common_arm64_encode_reg_to_double(VB));

   common_arm64_bl_to(emit, jit->routines.fres);

   common_arm64_fp_fmov(emit, common_arm64_encode_reg_to_double(VD), ARM64_REG_X0, false);

   /* The routine locks them itself, X0 among them */
   arm64_rc_unlock(gpr,
         COMMON_BIT(0) | COMMON_BIT(1) | COMMON_BIT(2) | COMMON_BIT(3) | COMMON_BIT(4)
               | COMMON_BIT(30));

   jit_arm64_set_fprf_if_needed(jit, false, ARM64_REG_X0);

   arm64_rc_unlock(fpr, COMMON_BIT(0));
}

void jit_arm64_frsqrtex(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   const u32 b = inst.FB;
   const u32 d = inst.FD;
   ARM64Reg VB, VD;

   JIT_ARM64_DISABLE(bJITFloatingPointOff);
   JIT_ARM64_FALLBACK_IF(inst.Rc);
   JIT_ARM64_FALLBACK_IF(jit->base.jo.fp_exceptions || jit->base.jo.div_by_zero_exceptions);

   arm64_rc_lock(fpr, COMMON_BIT(0));

   VB = arm64_fpr_r(fpr, b, ARM64_FPR_LOWER_PAIR);
   VD = arm64_fpr_rw(fpr, d, ARM64_FPR_LOWER_PAIR, true);

   arm64_rc_lock(
         gpr, COMMON_BIT(0) | COMMON_BIT(1) | COMMON_BIT(2) | COMMON_BIT(3) | COMMON_BIT(30));

   common_arm64_fp_fmov(emit, ARM64_REG_X1, common_arm64_encode_reg_to_double(VB), false);
   common_arm64_fp_frsqrte(emit, ARM64_REG_D0, common_arm64_encode_reg_to_double(VB));

   common_arm64_bl_to(emit, jit->routines.frsqrte);

   common_arm64_fp_fmov(emit, common_arm64_encode_reg_to_double(VD), ARM64_REG_X0, false);

   /* The routine locks them itself, X0 among them */
   arm64_rc_unlock(
         gpr, COMMON_BIT(0) | COMMON_BIT(1) | COMMON_BIT(2) | COMMON_BIT(3) | COMMON_BIT(30));

   jit_arm64_set_fprf_if_needed(jit, false, ARM64_REG_X0);

   arm64_rc_unlock(fpr, COMMON_BIT(0));
}

/* Since the following float conversion functions are used in non-arithmetic PPC float
 * instructions, they must convert floats bitexact and never flush denormals to zero or turn SNaNs
 * into QNaNs. This means we can't just use FCVT/FCVTL/FCVTN. */

void jit_arm64_convert_double_to_single_lower(
      jit_arm64_t *jit, size_t guest_reg, ARM64Reg dest_reg, ARM64Reg src_reg)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   u32 gpr_saved;

   if ((js->fpr_is_store_safe & COMMON_BIT(guest_reg))
         && (js->op->fprIsSingle & COMMON_BIT(guest_reg)))
   {
      common_arm64_fp_fcvt(emit, 32, 64, common_arm64_encode_reg_to_double(dest_reg),
            common_arm64_encode_reg_to_double(src_reg));
      return;
   }

   jit_arm64_flush_carry(jit);

   gpr_saved = arm64_rc_caller_saved_used(gpr)
         & (COMMON_BIT(0) | COMMON_BIT(1) | COMMON_BIT(2) | COMMON_BIT(3) | COMMON_BIT(30));
   common_arm64_abi_push_registers(emit, gpr_saved);

   common_arm64_fp_fmov(emit, ARM64_REG_X0, common_arm64_encode_reg_to_double(src_reg), false);
   common_arm64_bl_to(emit, jit->routines.cdts);
   common_arm64_fp_fmov(emit, common_arm64_encode_reg_to_single(dest_reg), ARM64_REG_W1, false);

   common_arm64_abi_pop_registers(emit, gpr_saved, 0);
}

void jit_arm64_convert_single_to_double_lower(
      jit_arm64_t *jit, size_t guest_reg, ARM64Reg dest_reg, ARM64Reg src_reg, ARM64Reg scratch_reg)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   bool switch_to_farcode;
   arm64_fixup_branch_t fast;
   u32 gpr_saved;

   JIT_ARM64_ASSERT(scratch_reg != src_reg);

   if (js->fpr_is_store_safe & COMMON_BIT(guest_reg))
   {
      common_arm64_fp_fcvt(emit, 64, 32, common_arm64_encode_reg_to_double(dest_reg),
            common_arm64_encode_reg_to_double(src_reg));
      return;
   }

   switch_to_farcode = !jit->in_far_code;

   jit_arm64_flush_carry(jit);

   /* Do we know that the input isn't NaN, and that the input isn't denormal or FPCR.FZ is not set?
    * (This check unfortunately also catches zeroes) */

   if (scratch_reg != ARM64_REG_INVALID_REG)
   {
      common_arm64_fp_fabs(emit, common_arm64_encode_reg_to_single(scratch_reg),
            common_arm64_encode_reg_to_single(src_reg));
      common_arm64_fp_fcmp_zero(emit, common_arm64_encode_reg_to_single(scratch_reg));
      fast = common_arm64_b_cc(emit, CC_GT);

      if (switch_to_farcode)
      {
         arm64_fixup_branch_t slow = common_arm64_b(emit);

         jit_arm64_switch_to_far_code(jit);
         common_arm64_set_jump_target(emit, slow);
      }
   }

   /* If no (or if we don't have a scratch register), call the bit-exact routine */

   gpr_saved = arm64_rc_caller_saved_used(gpr)
         & (COMMON_BIT(0) | COMMON_BIT(1) | COMMON_BIT(2) | COMMON_BIT(3) | COMMON_BIT(4)
               | COMMON_BIT(30));
   common_arm64_abi_push_registers(emit, gpr_saved);

   common_arm64_fp_fmov(emit, ARM64_REG_W0, common_arm64_encode_reg_to_single(src_reg), false);
   common_arm64_bl_to(emit, jit->routines.cstd);
   common_arm64_fp_fmov(emit, common_arm64_encode_reg_to_double(dest_reg), ARM64_REG_X1, false);

   common_arm64_abi_pop_registers(emit, gpr_saved, 0);

   /* If yes, do a fast conversion with FCVT */

   if (scratch_reg != ARM64_REG_INVALID_REG)
   {
      arm64_fixup_branch_t continue1 = common_arm64_b(emit);

      if (switch_to_farcode)
         jit_arm64_switch_to_near_code(jit);

      common_arm64_set_jump_target(emit, fast);

      common_arm64_fp_fcvt(emit, 64, 32, common_arm64_encode_reg_to_double(dest_reg),
            common_arm64_encode_reg_to_double(src_reg));

      common_arm64_set_jump_target(emit, continue1);
   }
}

void jit_arm64_convert_single_to_double_pair(
      jit_arm64_t *jit, size_t guest_reg, ARM64Reg dest_reg, ARM64Reg src_reg, ARM64Reg scratch_reg)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   bool switch_to_farcode;
   arm64_fixup_branch_t fast;
   u32 gpr_saved;

   JIT_ARM64_ASSERT(scratch_reg != src_reg);

   if (js->fpr_is_store_safe & COMMON_BIT(guest_reg))
   {
      common_arm64_fp_fcvtl(emit, 64, common_arm64_encode_reg_to_double(dest_reg),
            common_arm64_encode_reg_to_double(src_reg));
      return;
   }

   switch_to_farcode = !jit->in_far_code;

   jit_arm64_flush_carry(jit);

   /* Do we know that neither input is NaN, and that neither input is denormal or FPCR.FZ is not
    * set? (This check unfortunately also catches zeroes) */

   if (scratch_reg != ARM64_REG_INVALID_REG)
   {
      /* Set each 32-bit element of scratch_reg to 0x0000'0000 or 0xFFFF'FFFF depending on whether
       * the absolute value of the corresponding element in src_reg compares greater than 0 */
      common_arm64_fp_movi(emit, 64, common_arm64_encode_reg_to_double(scratch_reg), 0, 0);
      common_arm64_fp_facgt(emit, 32, common_arm64_encode_reg_to_double(scratch_reg),
            common_arm64_encode_reg_to_double(src_reg),
            common_arm64_encode_reg_to_double(scratch_reg));

      /* 0x0000'0000'0000'0000 (zero)     -> 0x0000'0000'0000'0000 (zero)
       * 0x0000'0000'FFFF'FFFF (denormal) -> 0xFF00'0000'FFFF'FFFF (normal)
       * 0xFFFF'FFFF'0000'0000 (NaN)      -> 0x00FF'FFFF'0000'0000 (normal)
       * 0xFFFF'FFFF'FFFF'FFFF (NaN)      -> 0xFFFF'FFFF'FFFF'FFFF (NaN) */
      common_arm64_fp_ins_elem(emit, 8, common_arm64_encode_reg_to_double(scratch_reg), 7,
            common_arm64_encode_reg_to_double(scratch_reg), 0);

      /* Is scratch_reg a NaN (0xFFFF'FFFF'FFFF'FFFF)? */
      common_arm64_fp_fcmp_zero(emit, common_arm64_encode_reg_to_double(scratch_reg));
      fast = common_arm64_b_cc(emit, CC_VS);

      if (switch_to_farcode)
      {
         arm64_fixup_branch_t slow = common_arm64_b(emit);

         jit_arm64_switch_to_far_code(jit);
         common_arm64_set_jump_target(emit, slow);
      }
   }

   /* If no (or if we don't have a scratch register), call the bit-exact routine */

   gpr_saved = arm64_rc_caller_saved_used(gpr)
         & (COMMON_BIT(0) | COMMON_BIT(1) | COMMON_BIT(2) | COMMON_BIT(3) | COMMON_BIT(4)
               | COMMON_BIT(30));
   common_arm64_abi_push_registers(emit, gpr_saved);

   common_arm64_fp_fmov(emit, ARM64_REG_W0, common_arm64_encode_reg_to_single(src_reg), false);
   common_arm64_bl_to(emit, jit->routines.cstd);
   common_arm64_fp_umov(emit, 32, ARM64_REG_W0, src_reg, 1);
   common_arm64_fp_fmov(emit, common_arm64_encode_reg_to_double(dest_reg), ARM64_REG_X1, false);
   common_arm64_bl_to(emit, jit->routines.cstd);
   common_arm64_fp_ins(emit, 64, dest_reg, 1, ARM64_REG_X1);

   common_arm64_abi_pop_registers(emit, gpr_saved, 0);

   /* If yes, do a fast conversion with FCVTL */

   if (scratch_reg != ARM64_REG_INVALID_REG)
   {
      arm64_fixup_branch_t continue1 = common_arm64_b(emit);

      if (switch_to_farcode)
         jit_arm64_switch_to_near_code(jit);

      common_arm64_set_jump_target(emit, fast);
      common_arm64_fp_fcvtl(emit, 64, common_arm64_encode_reg_to_double(dest_reg),
            common_arm64_encode_reg_to_double(src_reg));

      common_arm64_set_jump_target(emit, continue1);
   }
}
