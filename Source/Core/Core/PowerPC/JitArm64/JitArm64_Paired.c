/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/JitArm64/Jit.h"

#include "Common/Config/Config.h"
#include "Core/Config/SessionSettings.h"

void jit_arm64_ps_mergexx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *fpr = &jit->fpr;
   const u32 a = inst.FA;
   const u32 b = inst.FB;
   const u32 d = inst.FD;
   bool singles;
   enum arm64_fpr_type type;
   u8 size;
   arm64_reg_encoder_t reg_encoder;
   ARM64Reg VA, VB, VD;

   JIT_ARM64_DISABLE(bJITPairedOff);
   JIT_ARM64_FALLBACK_IF(inst.Rc);

   singles = arm64_fpr_is_single(fpr, a, false) && arm64_fpr_is_single(fpr, b, false);
   type = singles ? ARM64_FPR_SINGLE : ARM64_FPR_REGISTER;
   size = singles ? 32 : 64;
   reg_encoder = singles ? common_arm64_encode_reg_to_double : common_arm64_encode_reg_to_quad;

   VA = reg_encoder(arm64_fpr_r(fpr, a, type));
   VB = reg_encoder(arm64_fpr_r(fpr, b, type));
   VD = reg_encoder(arm64_fpr_rw(fpr, d, type, true));

   switch (inst.SUBOP10)
   {
      case 528: /* 00 */
         common_arm64_fp_trn1(emit, size, VD, VA, VB);
         break;
      case 560: /* 01 */
         if (d != b)
         {
            if (d != a)
               common_arm64_fp_mov(emit, VD, VA);
            if (a != b)
               common_arm64_fp_ins_elem(emit, size, VD, 1, VB, 1);
         }
         else if (d != a)
         {
            common_arm64_fp_ins_elem(emit, size, VD, 0, VA, 0);
         }
         break;
      case 592: /* 10 */
         common_arm64_fp_ext(emit, VD, VA, VB, size >> 3);
         break;
      case 624: /* 11 */
         common_arm64_fp_trn2(emit, size, VD, VA, VB);
         break;
      default:
         JIT_ARM64_REPORT("ps_merge - invalid op", 0);
         break;
   }

   JIT_ARM64_ASSERT(
         singles == (arm64_fpr_is_single(fpr, a, false) && arm64_fpr_is_single(fpr, b, false)));
}

static bool inputs_are_singles(
      const arm64_reg_cache_t *rc, UGeckoInstruction inst, bool use_b, bool use_c)
{
   return arm64_fpr_is_single(rc, inst.FA, false)
         && (!use_b || arm64_fpr_is_single(rc, inst.FB, false))
         && (!use_c || arm64_fpr_is_single(rc, inst.FC, false));
}

/* Where the input is a NaN, the result is it */
static void pick_nans(
      arm64_emitter_t *emit, u8 size, ARM64Reg result, ARM64Reg input, ARM64Reg temp)
{
   common_arm64_fp_fcmeq(emit, size, temp, input, input);
   common_arm64_fp_bif(emit, result, input, temp);
}

void jit_arm64_ps_arith(jit_arm64_t *jit, UGeckoInstruction inst)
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
   const bool muls = (op5 & ~0x1) == 12;
   const bool madds = (op5 & ~0x1) == 14;
   const bool use_c = op5 == 25 || (op5 & ~0x13) == 12; /* mul, muls, and all kinds of maddXX */
   const bool use_b = op5 != 25 && !muls;               /* mul and muls don't use B */
   const bool duplicated_c = muls || madds;
   const bool fma = use_b && use_c;
   const bool negate_result = (op5 & ~0x1) == 30;
   const bool negate_b = op5 == 28 || op5 == 30;
   bool nonfused_requested, error_free_transformation_requested, round_c, single;
   enum arm64_fpr_type type;
   u8 size;
   arm64_reg_encoder_t reg_encoder;
   bool nonfused, error_free_transformation;
   ARM64Reg VA, VB, VC, VD;

   JIT_ARM64_DISABLE(bJITPairedOff);
   JIT_ARM64_FALLBACK_IF(inst.Rc);
   JIT_ARM64_FALLBACK_IF(jit->base.jo.fp_exceptions);

   nonfused_requested = fma && !config_get_bool(&SESSION_USE_FMA);
   error_free_transformation_requested = fma && jit->base.m_accurate_fmadds;
   round_c = use_c && !(js->op->fprIsSingle & COMMON_BIT(c));

   single = inputs_are_singles(&jit->fpr, inst, use_b, use_c)
         && (error_free_transformation_requested || !nonfused_requested);
   type = single ? ARM64_FPR_SINGLE : ARM64_FPR_REGISTER;
   size = single ? 32 : 64;
   reg_encoder = single ? common_arm64_encode_reg_to_double : common_arm64_encode_reg_to_quad;

   nonfused = nonfused_requested && !single;
   error_free_transformation = error_free_transformation_requested && !single;

   if (error_free_transformation)
   {
      arm64_rc_lock(gpr, COMMON_BIT(0) | COMMON_BIT(30));
      arm64_rc_lock(
            fpr, COMMON_BIT(0) | COMMON_BIT(1) | COMMON_BIT(2) | COMMON_BIT(3) | COMMON_BIT(4));
   }

   VA = reg_encoder(arm64_fpr_r(fpr, a, type));
   VB = use_b ? reg_encoder(arm64_fpr_r(fpr, b, type)) : ARM64_REG_INVALID_REG;
   VC = use_c ? reg_encoder(arm64_fpr_r(fpr, c, type)) : ARM64_REG_INVALID_REG;
   VD = reg_encoder(arm64_fpr_rw(fpr, d, type, true));

   {
      ARM64Reg V0Q = ARM64_REG_INVALID_REG;
      ARM64Reg V1Q = ARM64_REG_INVALID_REG;
      ARM64Reg V2Q = ARM64_REG_INVALID_REG;

      ARM64Reg rounded_c_reg = VC;
      ARM64Reg result_reg, nonfused_reg;
      /* Temporary registers of the NaN handling */
      ARM64Reg nan_reg = ARM64_REG_INVALID_REG;
      ARM64Reg nan_reg_2 = ARM64_REG_INVALID_REG;
      /* INVALID_REG until b is negated into a register */
      ARM64Reg negated_b_reg = ARM64_REG_INVALID_REG;
      arm64_fixup_branch_t nan_fixup;

      if (round_c)
      {
         if (error_free_transformation)
         {
            /* This register happens to be free, so we can skip allocating one */
            rounded_c_reg = ARM64_REG_Q3;
         }
         else
         {
            V0Q = arm64_rc_get_reg(fpr);
            rounded_c_reg = reg_encoder(V0Q);
         }
      }

      result_reg = VD;
      nonfused_reg = VD;
      if (error_free_transformation)
      {
         result_reg = reg_encoder(ARM64_REG_Q0);
         nonfused_reg = reg_encoder(ARM64_REG_Q0);
      }
      else
      {
         const bool need_fused_fma_reg =
               fma && !nonfused && (negate_b || VD != VB) && (VD == VA || VD == rounded_c_reg);
         const bool preserve_d = jit->base.m_accurate_nans
               && (VD == VA || (use_b && VD == VB) || (use_c && VD == VC));

         if (need_fused_fma_reg || preserve_d)
         {
            if (V0Q == ARM64_REG_INVALID_REG)
               V0Q = arm64_rc_get_reg(fpr);
            result_reg = reg_encoder(V0Q);
            nonfused_reg = reg_encoder(V0Q);

            if (need_fused_fma_reg && round_c)
            {
               V1Q = arm64_rc_get_reg(fpr);
               rounded_c_reg = reg_encoder(V1Q);
            }
         }
         else if (fma && nonfused && VD == VB)
         {
            if (V0Q == ARM64_REG_INVALID_REG)
               V0Q = arm64_rc_get_reg(fpr);
            nonfused_reg = reg_encoder(V0Q);
         }
      }

      if (jit->base.m_accurate_nans)
      {
         if (error_free_transformation)
         {
            /* These registers happen to be free, so we can skip allocating new ones */
            nan_reg = ARM64_REG_Q1;
            nan_reg_2 = ARM64_REG_Q2;
         }
         else
         {
            if (V1Q == ARM64_REG_INVALID_REG)
               V1Q = arm64_rc_get_reg(fpr);

            if (duplicated_c || VD == result_reg)
               V2Q = arm64_rc_get_reg(fpr);

            nan_reg = V1Q;
            nan_reg_2 = V2Q;
         }
      }

      if (round_c)
      {
         JIT_ARM64_ASSERT(!single);
         jit_arm64_force_25bit_precision(jit, rounded_c_reg, VC);
      }

      switch (op5)
      {
         case 12: /* ps_muls0: d = a * c.ps0 */
            common_arm64_fp_fmul_v_elem(emit, size, result_reg, VA, rounded_c_reg, 0);
            break;
         case 13: /* ps_muls1: d = a * c.ps1 */
            common_arm64_fp_fmul_v_elem(emit, size, result_reg, VA, rounded_c_reg, 1);
            break;
         case 14: /* ps_madds0: d = a * c.ps0 + b */
            if (nonfused)
            {
               common_arm64_fp_fmul_v_elem(emit, size, nonfused_reg, VA, rounded_c_reg, 0);
               common_arm64_fp_fadd_v(emit, size, result_reg, nonfused_reg, VB);
            }
            else
            {
               if (result_reg != VB)
                  common_arm64_fp_mov(emit, result_reg, VB);
               common_arm64_fp_fmla_elem(emit, size, result_reg, VA, rounded_c_reg, 0);
            }
            break;
         case 15: /* ps_madds1: d = a * c.ps1 + b */
            if (nonfused)
            {
               common_arm64_fp_fmul_v_elem(emit, size, nonfused_reg, VA, rounded_c_reg, 1);
               common_arm64_fp_fadd_v(emit, size, result_reg, nonfused_reg, VB);
            }
            else
            {
               if (result_reg != VB)
                  common_arm64_fp_mov(emit, result_reg, VB);
               common_arm64_fp_fmla_elem(emit, size, result_reg, VA, rounded_c_reg, 1);
            }
            break;
         case 18: /* ps_div */
            common_arm64_fp_fdiv_v(emit, size, result_reg, VA, VB);
            break;
         case 20: /* ps_sub */
            common_arm64_fp_fsub_v(emit, size, result_reg, VA, VB);
            break;
         case 21: /* ps_add */
            common_arm64_fp_fadd_v(emit, size, result_reg, VA, VB);
            break;
         case 25: /* ps_mul */
            common_arm64_fp_fmul_v(emit, size, result_reg, VA, rounded_c_reg);
            break;
         case 28: /* ps_msub:  d = a * c - b */
         case 30: /* ps_nmsub: d = -(a * c - b) */
            if (nonfused)
            {
               common_arm64_fp_fmul_v(emit, size, nonfused_reg, VA, rounded_c_reg);
               common_arm64_fp_fsub_v(emit, size, result_reg, nonfused_reg, VB);
            }
            else
            {
               common_arm64_fp_fneg_v(emit, size, result_reg, VB);
               if (error_free_transformation)
               {
                  common_arm64_fp_mov(emit, ARM64_REG_Q4, result_reg);
                  negated_b_reg = ARM64_REG_Q4;
               }
               common_arm64_fp_fmla(emit, size, result_reg, VA, rounded_c_reg);
            }
            break;
         case 29: /* ps_madd:  d = a * c + b */
         case 31: /* ps_nmadd: d = -(a * c + b) */
            if (nonfused)
            {
               common_arm64_fp_fmul_v(emit, size, nonfused_reg, VA, rounded_c_reg);
               common_arm64_fp_fadd_v(emit, size, result_reg, nonfused_reg, VB);
            }
            else
            {
               if (result_reg != VB)
                  common_arm64_fp_mov(emit, result_reg, VB);
               common_arm64_fp_fmla(emit, size, result_reg, VA, rounded_c_reg);
            }
            break;
         default:
            JIT_ARM64_REPORT("ps_arith - invalid op", 0);
            break;
      }

      /* Read the comment in the interpreter function NI_madd_msub to find out what's going on
       * here */
      if (error_free_transformation)
      {
         /* We've calculated s := a + b (with a = VA * rounded_c_reg, b = negate_b ? -VB : VB) */

         /* a' := s - b
          * (Transformed into -a' := b - s) */
         if (negate_b)
         {
            if (negated_b_reg == ARM64_REG_INVALID_REG)
            {
               common_arm64_fp_fneg_v(emit, size, ARM64_REG_Q4, VB);
               negated_b_reg = ARM64_REG_Q4;
            }
            common_arm64_fp_fsub_v(emit, size, ARM64_REG_Q1, negated_b_reg, result_reg);
         }
         else
         {
            common_arm64_fp_fsub_v(emit, size, ARM64_REG_Q1, VB, result_reg);
         }

         /* b' := s - a'
          * (Transformed into b' := s + -a') */
         common_arm64_fp_fadd_v(emit, size, ARM64_REG_Q2, result_reg, ARM64_REG_Q1);

         /* da := a - a'
          * (Transformed into da := a + -a') */
         if (nonfused)
         {
            switch (op5)
            {
               case 14: /* ps_madds0: d = a * c.ps0 + b */
                  common_arm64_fp_fmul_v_elem(emit, size, ARM64_REG_Q3, VA, rounded_c_reg, 0);
                  break;
               case 15: /* ps_madds1: d = a * c.ps1 + b */
                  common_arm64_fp_fmul_v_elem(emit, size, ARM64_REG_Q3, VA, rounded_c_reg, 1);
                  break;
               default:
                  common_arm64_fp_fmul_v(emit, size, ARM64_REG_Q3, VA, rounded_c_reg);
                  break;
            }
            common_arm64_fp_fadd_v(emit, size, ARM64_REG_Q1, ARM64_REG_Q3, ARM64_REG_Q1);
         }
         else
         {
            switch (op5)
            {
               case 14: /* ps_madds0: d = a * c.ps0 + b */
                  common_arm64_fp_fmla_elem(emit, size, ARM64_REG_Q1, VA, rounded_c_reg, 0);
                  break;
               case 15: /* ps_madds1: d = a * c.ps1 + b */
                  common_arm64_fp_fmla_elem(emit, size, ARM64_REG_Q1, VA, rounded_c_reg, 1);
                  break;
               default:
                  common_arm64_fp_fmla(emit, size, ARM64_REG_Q1, VA, rounded_c_reg);
                  break;
            }
         }

         /* db := b - b'
          * (Transformed into -db := b' - b) */
         if (negate_b)
            common_arm64_fp_fadd_v(emit, size, ARM64_REG_Q2, ARM64_REG_Q2, VB);
         else
            common_arm64_fp_fsub_v(emit, size, ARM64_REG_Q2, ARM64_REG_Q2, VB);

         common_arm64_bl_to(emit, jit->routines.ps_madd_eft);
      }

      if (jit->base.m_accurate_nans)
      {
         const ARM64Reg nan_temp_reg = single ? common_arm64_encode_reg_to_single(nan_reg)
                                              : common_arm64_encode_reg_to_double(nan_reg);
         const ARM64Reg nan_temp_reg_paired = reg_encoder(nan_reg);

         arm64_fixup_branch_t no_nan, nan;
         ARM64Reg c_reg_for_nan_purposes, quiet_nan_reg;

         /* Check if we need to handle NaNs */

         common_arm64_fp_fmaxp(emit, nan_temp_reg, result_reg);
         common_arm64_fp_fcmp_zero(emit, nan_temp_reg);
         no_nan = common_arm64_b_cc(emit, CC_VC);
         nan = common_arm64_b(emit);
         common_arm64_set_jump_target(emit, no_nan);

         jit_arm64_switch_to_far_code(jit);
         common_arm64_set_jump_target(emit, nan);

         /* Pick the right NaNs */

         c_reg_for_nan_purposes = VC;
         if (duplicated_c)
         {
            c_reg_for_nan_purposes = reg_encoder(nan_reg_2);
            common_arm64_fp_dup_elem(emit, size, c_reg_for_nan_purposes, VC, op5 & 0x1);
         }

         if (use_c)
            pick_nans(emit, size, result_reg, c_reg_for_nan_purposes, nan_temp_reg_paired);

         if (use_b && (!use_c || VB != c_reg_for_nan_purposes))
            pick_nans(emit, size, result_reg, VB, nan_temp_reg_paired);

         if ((!use_b || VA != VB) && (!use_c || VA != c_reg_for_nan_purposes))
            pick_nans(emit, size, result_reg, VA, nan_temp_reg_paired);

         /* Make the NaNs quiet */

         quiet_nan_reg = VD == result_reg ? reg_encoder(nan_reg_2) : VD;

         common_arm64_fp_fadd_v(emit, size, quiet_nan_reg, result_reg, result_reg);
         common_arm64_fp_fcmeq(emit, size, nan_temp_reg_paired, result_reg, result_reg);
         if (negate_result)
            common_arm64_fp_fneg_v(emit, size, result_reg, result_reg);
         if (VD == result_reg)
            common_arm64_fp_bif(emit, VD, quiet_nan_reg, nan_temp_reg_paired);
         else
            /* quiet_nan_reg == VD */
            common_arm64_fp_bit(emit, VD, result_reg, nan_temp_reg_paired);

         nan_fixup = common_arm64_b(emit);

         jit_arm64_switch_to_near_code(jit);
      }

      /* PowerPC's nmadd/nmsub perform rounding before the final negation, which is not the case
       * for any of AArch64's FMA instructions, so we negate using a separate instruction. */
      if (negate_result)
         common_arm64_fp_fneg_v(emit, size, VD, result_reg);
      else if (result_reg != VD)
         common_arm64_fp_mov(emit, VD, result_reg);

      if (jit->base.m_accurate_nans)
         common_arm64_set_jump_target(emit, nan_fixup);
      arm64_rc_unlock_reg(fpr, V0Q);
      arm64_rc_unlock_reg(fpr, V1Q);
      arm64_rc_unlock_reg(fpr, V2Q);
   }

   JIT_ARM64_ASSERT(single == inputs_are_singles(&jit->fpr, inst, use_b, use_c));

   arm64_fpr_fix_single_precision(fpr, d);

   if (error_free_transformation)
      arm64_rc_unlock(gpr, COMMON_BIT(0) | COMMON_BIT(30));

   jit_arm64_set_fprf_if_needed(jit, true, VD);

   if (error_free_transformation)
      arm64_rc_unlock(
            fpr, COMMON_BIT(0) | COMMON_BIT(1) | COMMON_BIT(2) | COMMON_BIT(3) | COMMON_BIT(4));
}

void jit_arm64_ps_sel(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *fpr = &jit->fpr;
   const u32 a = inst.FA;
   const u32 b = inst.FB;
   const u32 c = inst.FC;
   const u32 d = inst.FD;
   bool singles;
   enum arm64_fpr_type type;
   u8 size;
   arm64_reg_encoder_t reg_encoder;
   ARM64Reg VA, VB, VC, VD;

   JIT_ARM64_DISABLE(bJITPairedOff);
   JIT_ARM64_FALLBACK_IF(inst.Rc);

   singles = arm64_fpr_is_single(fpr, a, false) && arm64_fpr_is_single(fpr, b, false)
         && arm64_fpr_is_single(fpr, c, false);
   type = singles ? ARM64_FPR_SINGLE : ARM64_FPR_REGISTER;
   size = singles ? 32 : 64;
   reg_encoder = singles ? common_arm64_encode_reg_to_double : common_arm64_encode_reg_to_quad;

   VA = reg_encoder(arm64_fpr_r(fpr, a, type));
   VB = reg_encoder(arm64_fpr_r(fpr, b, type));
   VC = reg_encoder(arm64_fpr_r(fpr, c, type));
   VD = reg_encoder(arm64_fpr_rw(fpr, d, type, true));

   if (d != b && d != c)
   {
      common_arm64_fp_fcmge_zero(emit, size, VD, VA);
      common_arm64_fp_bsl(emit, VD, VC, VB);
   }
   else
   {
      ARM64Reg V0Q = arm64_rc_get_reg(fpr);
      const ARM64Reg V0 = reg_encoder(V0Q);

      common_arm64_fp_fcmge_zero(emit, size, V0, VA);
      if (d == b)
         common_arm64_fp_bit(emit, VD, VC, V0);
      else
         /* d == c */
         common_arm64_fp_bif(emit, VD, VB, V0);
      arm64_rc_unlock_reg(fpr, V0Q);
   }

   JIT_ARM64_ASSERT(singles
         == (arm64_fpr_is_single(fpr, a, false) && arm64_fpr_is_single(fpr, b, false)
               && arm64_fpr_is_single(fpr, c, false)));
}

void jit_arm64_ps_sumx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *fpr = &jit->fpr;
   const u32 a = inst.FA;
   const u32 b = inst.FB;
   const u32 c = inst.FC;
   const u32 d = inst.FD;
   const bool upper = inst.SUBOP5 & 0x1;
   bool singles;
   enum arm64_fpr_type type;
   u8 size;
   arm64_reg_encoder_t reg_encoder, scalar_reg_encoder;
   ARM64Reg VA, VB, VC, VD;

   JIT_ARM64_DISABLE(bJITPairedOff);
   JIT_ARM64_FALLBACK_IF(inst.Rc);
   JIT_ARM64_FALLBACK_IF(jit->base.jo.fp_exceptions);

   singles = arm64_fpr_is_single(fpr, a, false) && arm64_fpr_is_single(fpr, b, false)
         && arm64_fpr_is_single(fpr, c, false);
   type = singles ? ARM64_FPR_SINGLE : ARM64_FPR_REGISTER;
   size = singles ? 32 : 64;
   reg_encoder = singles ? common_arm64_encode_reg_to_double : common_arm64_encode_reg_to_quad;
   scalar_reg_encoder =
         singles ? common_arm64_encode_reg_to_single : common_arm64_encode_reg_to_double;

   VA = arm64_fpr_r(fpr, a, type);
   VB = arm64_fpr_r(fpr, b, type);
   VC = arm64_fpr_r(fpr, c, type);
   VD = arm64_fpr_rw(fpr, d, type, true);

   {
      ARM64Reg V0 = arm64_rc_get_reg(fpr);

      common_arm64_fp_dup_elem(emit, size, reg_encoder(V0), reg_encoder(VB), 1);

      if (jit->base.m_accurate_nans)
      {
         arm64_fixup_branch_t a_not_nan;

         /* If the first input is NaN, set the temp register for the second input to 0. This is
          * because:
          *
          * - If the second input is also NaN, setting it to 0 ensures that the first NaN will be
          * picked.
          * - If only the first input is NaN, setting the second input to 0 has no effect on the
          * result.
          *
          * Either way, we can then do an FADD as usual, and the FADD will make the NaN quiet. */
         common_arm64_fp_fcmp_zero(emit, scalar_reg_encoder(VA));
         a_not_nan = common_arm64_b_cc(emit, CC_VC);
         common_arm64_fp_movi(emit, 64, scalar_reg_encoder(V0), 0, 0);
         common_arm64_set_jump_target(emit, a_not_nan);
      }

      if (upper)
      {
         common_arm64_fp_fadd(
               emit, scalar_reg_encoder(V0), scalar_reg_encoder(V0), scalar_reg_encoder(VA));
         common_arm64_fp_trn1(emit, size, reg_encoder(VD), reg_encoder(VC), reg_encoder(V0));
      }
      else if (d != c)
      {
         common_arm64_fp_fadd(
               emit, scalar_reg_encoder(VD), scalar_reg_encoder(V0), scalar_reg_encoder(VA));
         common_arm64_fp_ins_elem(emit, size, VD, 1, VC, 1);
      }
      else
      {
         common_arm64_fp_fadd(
               emit, scalar_reg_encoder(V0), scalar_reg_encoder(V0), scalar_reg_encoder(VA));
         common_arm64_fp_ins_elem(emit, size, VD, 0, V0, 0);
      }
      arm64_rc_unlock_reg(fpr, V0);
   }

   JIT_ARM64_ASSERT(singles
         == (arm64_fpr_is_single(fpr, a, false) && arm64_fpr_is_single(fpr, b, false)
               && arm64_fpr_is_single(fpr, c, false)));

   arm64_fpr_fix_single_precision(fpr, d);

   jit_arm64_set_fprf_if_needed(jit, true, VD);
}

void jit_arm64_ps_res(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   const u32 b = inst.FB;
   const u32 d = inst.FD;
   ARM64Reg VB, VD;

   JIT_ARM64_DISABLE(bJITPairedOff);
   JIT_ARM64_FALLBACK_IF(inst.Rc);
   JIT_ARM64_FALLBACK_IF(jit->base.jo.fp_exceptions || jit->base.jo.div_by_zero_exceptions);

   arm64_rc_lock(gpr,
         COMMON_BIT(0) | COMMON_BIT(1) | COMMON_BIT(2) | COMMON_BIT(3) | COMMON_BIT(4)
               | COMMON_BIT(30));
   arm64_rc_lock(fpr, COMMON_BIT(0));

   VB = arm64_fpr_r(fpr, b, ARM64_FPR_REGISTER);
   VD = arm64_fpr_rw(fpr, d, ARM64_FPR_REGISTER, true);

   common_arm64_fp_fmov(emit, ARM64_REG_X1, common_arm64_encode_reg_to_double(VB), false);
   common_arm64_fp_frecpe_v(emit, 64, ARM64_REG_Q0, common_arm64_encode_reg_to_quad(VB));
   common_arm64_bl_to(emit, jit->routines.fres);
   common_arm64_fp_umov(emit, 64, ARM64_REG_X1, common_arm64_encode_reg_to_quad(VB), 1);
   common_arm64_fp_dup_elem(emit, 64, ARM64_REG_Q0, ARM64_REG_Q0, 1);
   common_arm64_fp_fmov(emit, common_arm64_encode_reg_to_double(VD), ARM64_REG_X0, false);
   common_arm64_bl_to(emit, jit->routines.fres);
   common_arm64_fp_ins(emit, 64, common_arm64_encode_reg_to_quad(VD), 1, ARM64_REG_X0);

   arm64_rc_unlock(gpr,
         COMMON_BIT(0) | COMMON_BIT(1) | COMMON_BIT(2) | COMMON_BIT(3) | COMMON_BIT(4)
               | COMMON_BIT(30));
   arm64_rc_unlock(fpr, COMMON_BIT(0));

   arm64_fpr_fix_single_precision(fpr, d);

   jit_arm64_set_fprf_if_needed(jit, true, VD);
}

void jit_arm64_ps_rsqrte(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   const u32 b = inst.FB;
   const u32 d = inst.FD;
   ARM64Reg VB, VD;

   JIT_ARM64_DISABLE(bJITPairedOff);
   JIT_ARM64_FALLBACK_IF(inst.Rc);
   JIT_ARM64_FALLBACK_IF(jit->base.jo.fp_exceptions || jit->base.jo.div_by_zero_exceptions);

   arm64_rc_lock(
         gpr, COMMON_BIT(0) | COMMON_BIT(1) | COMMON_BIT(2) | COMMON_BIT(3) | COMMON_BIT(30));
   arm64_rc_lock(fpr, COMMON_BIT(0));

   VB = arm64_fpr_r(fpr, b, ARM64_FPR_REGISTER);
   VD = arm64_fpr_rw(fpr, d, ARM64_FPR_REGISTER, true);

   common_arm64_fp_fmov(emit, ARM64_REG_X1, common_arm64_encode_reg_to_double(VB), false);
   common_arm64_fp_frsqrte_v(emit, 64, ARM64_REG_Q0, common_arm64_encode_reg_to_quad(VB));
   common_arm64_bl_to(emit, jit->routines.frsqrte);
   common_arm64_fp_umov(emit, 64, ARM64_REG_X1, common_arm64_encode_reg_to_quad(VB), 1);
   common_arm64_fp_dup_elem(emit, 64, ARM64_REG_Q0, ARM64_REG_Q0, 1);
   common_arm64_fp_fmov(emit, common_arm64_encode_reg_to_double(VD), ARM64_REG_X0, false);
   common_arm64_bl_to(emit, jit->routines.frsqrte);
   common_arm64_fp_ins(emit, 64, common_arm64_encode_reg_to_quad(VD), 1, ARM64_REG_X0);

   arm64_rc_unlock(
         gpr, COMMON_BIT(0) | COMMON_BIT(1) | COMMON_BIT(2) | COMMON_BIT(3) | COMMON_BIT(30));
   arm64_rc_unlock(fpr, COMMON_BIT(0));

   arm64_fpr_fix_single_precision(fpr, d);

   jit_arm64_set_fprf_if_needed(jit, true, VD);
}

void jit_arm64_ps_cmpxx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   const bool upper = inst.SUBOP10 & 64;

   JIT_ARM64_DISABLE(bJITPairedOff);
   JIT_ARM64_FALLBACK_IF(jit->base.jo.fp_exceptions);

   jit_arm64_float_compare(jit, inst, upper);
}
