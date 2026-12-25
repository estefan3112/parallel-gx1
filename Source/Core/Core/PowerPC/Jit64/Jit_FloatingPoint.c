/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/Jit64/Jit.h"

#include <math.h>

#include "Common/CPUDetect.h"
#include "Common/Config/Config.h"
#include "Core/Config/SessionSettings.h"
#include "Core/PowerPC/PPCAnalyst.h"

static const PPC_ALIGNED(16) u64 psSignBits[2] = {
      UINT64_C(0x8000000000000000), UINT64_C(0x0000000000000000)};
static const PPC_ALIGNED(16) u64 psSignBits2[2] = {
      UINT64_C(0x8000000000000000), UINT64_C(0x8000000000000000)};
static const PPC_ALIGNED(16) u64 psAbsMask[2] = {
      UINT64_C(0x7FFFFFFFFFFFFFFF), UINT64_C(0xFFFFFFFFFFFFFFFF)};
static const PPC_ALIGNED(16) u64 psAbsMask2[2] = {
      UINT64_C(0x7FFFFFFFFFFFFFFF), UINT64_C(0x7FFFFFFFFFFFFFFF)};
static const PPC_ALIGNED(16) u64 psGeneratedQNaN[2] = {
      UINT64_C(0x7FF8000000000000), UINT64_C(0x7FF8000000000000)};
static const PPC_ALIGNED(16) double half_qnan_and_s32_max[2] = {0x7FFFFFFF, -0x80000};

/* We can avoid calculating FPRF if it's not needed; every float operation resets it, so
 * if it's going to be clobbered in a future instruction before being read, we can just
 * not calculate it. */
static void set_fprf_if_needed(jit64_t *jit, x64_oparg_t input, bool single)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   X64Reg xmm = XMM0;

   /* As far as we know, the games that use this flag only need FPRF for fmul and fmadd, but
    * FPRF is fast enough in JIT that we might as well just enable it for every float instruction
    * if the FPRF flag is set. */
   if (!jit->base.m_fprf || !js->op->wantsFPRF)
      return;

   if (common_x64_oparg_is_simple_reg(input))
      xmm = common_x64_oparg_get_simple_reg(input);
   else
      common_x64_movsd_rm(emit, xmm, input);

   jit64_set_fprf(e, xmm, single);
}

void jit64_finalize_single_result(
      jit64_t *jit, X64Reg output, x64_oparg_t input, bool packed, bool duplicate)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   /* Most games don't need these. Zelda requires it though - some platforms get stuck without
    * them. */
   if (jit->base.jo.accurateSinglePrecision)
   {
      if (packed)
      {
         common_x64_cvtpd2ps(emit, output, input);
         set_fprf_if_needed(jit, common_x64_r(output), true);
         common_x64_cvtps2pd(emit, output, common_x64_r(output));
      }
      else
      {
         common_x64_cvtsd2ss(emit, output, input);
         set_fprf_if_needed(jit, common_x64_r(output), true);
         common_x64_cvtss2sd(emit, output, common_x64_r(output));
         if (duplicate)
            common_x64_movddup(emit, output, common_x64_r(output));
      }
   }
   else
   {
      if (!common_x64_oparg_is_simple_reg_eq(input, output))
      {
         if (duplicate)
            common_x64_movddup(emit, output, input);
         else
            common_x64_movapd_rm(emit, output, input);
      }

      set_fprf_if_needed(jit, input, false);
   }
}

static void finalize_double_result(jit64_t *jit, X64Reg output, x64_oparg_t input)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   if (!common_x64_oparg_is_simple_reg_eq(input, output))
      common_x64_movsd_rm(emit, output, input);

   set_fprf_if_needed(jit, input, false);
}

/* Whether two of the inputs are the same */
static bool same_input(const x64_oparg_t *a, const x64_oparg_t *b)
{
   return a && b && common_x64_oparg_equals(*a, *b);
}

/* The first input that is a NaN, or else the PPC default NaN, for a scalar result */
static void pick_scalar_nan(emu_code_block_t *e, X64Reg xmm, const x64_oparg_t *const *inputs)
{
   x64_emitter_t *emit = &e->m_code.emit;
   x64_fixup_branch_t fixups[3];
   u32 num_fixups = 0;
   u32 i;

   for (i = 0; i < 3; i++)
   {
      if (!inputs[i])
         continue;
      common_x64_movddup(emit, xmm, *inputs[i]);
      common_x64_ucomisd(emit, xmm, common_x64_r(xmm));
      fixups[num_fixups++] = common_x64_j_cc(emit, CC_P, X64_JUMP_SHORT);
   }

   /* Otherwise, pick the PPC default NaN (will be finished below) */
   common_x64_xorpd(emit, xmm, common_x64_r(xmm));

   /* Turn SNaNs into QNaNs (or finish writing the PPC default NaN) */
   for (i = 0; i < num_fixups; i++)
      common_x64_set_jump_target(emit, fixups[i]);
   common_x64_orpd(emit, xmm, JIT64_MCONST(e, psGeneratedQNaN));
}

/* The same for each half of a paired result, the inputs last to first */
static void pick_paired_nans_sse41(
      emu_code_block_t *e, X64Reg xmm, X64Reg clobber, const x64_oparg_t *const *inputs)
{
   x64_emitter_t *emit = &e->m_code.emit;
   int i;

   /* Replace NaNs with PPC default NaN. BLENDVPD implicitly uses XMM0. */
   JIT64_ASSERT(clobber == XMM0);
   common_x64_blendvpd(emit, xmm, JIT64_MCONST(e, psGeneratedQNaN));

   /* If any inputs are NaNs, use those instead */
   for (i = 2; i >= 0; i--)
   {
      if (!inputs[i])
         continue;
      jit64_avx_op_imm(e, common_x64_vcmppd, common_x64_cmppd, clobber, *inputs[i], *inputs[i],
            CMP_UNORD, XMM0);
      common_x64_blendvpd(emit, xmm, *inputs[i]);
   }
}

static void pick_paired_nans_sse2(
      emu_code_block_t *e, X64Reg xmm, X64Reg clobber, X64Reg tmp, const x64_oparg_t *const *inputs)
{
   x64_emitter_t *emit = &e->m_code.emit;
   int i;

   /* Replace NaNs with PPC default NaN */
   common_x64_movapd_rm(emit, tmp, common_x64_r(clobber));
   common_x64_andnpd(emit, clobber, common_x64_r(xmm));
   common_x64_andpd(emit, tmp, JIT64_MCONST(e, psGeneratedQNaN));
   common_x64_orpd(emit, tmp, common_x64_r(clobber));
   common_x64_movapd_rm(emit, xmm, common_x64_r(tmp));

   /* If any inputs are NaNs, use those instead */
   for (i = 2; i >= 0; i--)
   {
      if (!inputs[i])
         continue;
      common_x64_movapd_rm(emit, clobber, *inputs[i]);
      common_x64_cmppd(emit, clobber, common_x64_r(clobber), CMP_ORD);
      common_x64_movapd_rm(emit, tmp, common_x64_r(clobber));
      common_x64_andnpd(emit, clobber, *inputs[i]);
      common_x64_andpd(emit, xmm, common_x64_r(tmp));
      common_x64_orpd(emit, xmm, common_x64_r(clobber));
   }
}

x64_fixup_branch_t jit64_handle_nans(jit64_t *jit, UGeckoInstruction inst, X64Reg xmm,
      X64Reg clobber, const x64_oparg_t *Ra, const x64_oparg_t *Rb, const x64_oparg_t *Rc)
{
   /*                      | PowerPC  | x86
    * ---------------------+----------+---------
    * input NaN precedence | 1*3 + 2  | 1*2 + 3
    * generated QNaN       | positive | negative
    *
    * Some titles require generated NaNs
    * to be positive, so we'll have to handle them manually. */
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &e->m_code.emit;
   const x64_oparg_t *inputs[3];
   x64_fixup_branch_t handle_nan, done;

   /* each only once, where its NaN takes precedence: the first of the scalar inputs, and of the
    * paired ones, which are gone through from the last, the one gone through first */
   inputs[0] = Ra;
   inputs[1] = Rb;
   inputs[2] = Rc;

   if (inst.OPCD != 4)
   {
      /* not paired-single */
      if (same_input(Ra, Rb))
         inputs[1] = NULL;
      if (same_input(Ra, Rc) || same_input(Rb, Rc))
         inputs[2] = NULL;

      common_x64_ucomisd(emit, xmm, common_x64_r(xmm));
      handle_nan = common_x64_j_cc(emit, CC_P, X64_JUMP_NEAR);
      jit64_switch_to_far_code(e);
      common_x64_set_jump_target(emit, handle_nan);
      pick_scalar_nan(e, xmm, inputs);
   }
   else
   {
      /* paired-single */
      JIT64_ASSERT(xmm != clobber);
      if (same_input(Rb, Rc))
         inputs[1] = NULL;
      if (same_input(Ra, Rb) || same_input(Ra, Rc))
         inputs[0] = NULL;

      if (cpu_info.bSSE4_1)
      {
         jit64_avx_op_imm(e, common_x64_vcmppd, common_x64_cmppd, clobber, common_x64_r(xmm),
               common_x64_r(xmm), CMP_UNORD, XMM0);
         common_x64_ptest(emit, clobber, common_x64_r(clobber));
         handle_nan = common_x64_j_cc(emit, CC_NZ, X64_JUMP_NEAR);
         jit64_switch_to_far_code(e);
         common_x64_set_jump_target(emit, handle_nan);
         pick_paired_nans_sse41(e, xmm, clobber, inputs);
      }
      else
      {
         rc_reg_t tmp = rc_scratch(&jit->fpr);
         common_x64_movapd_rm(emit, clobber, common_x64_r(xmm));
         common_x64_cmppd(emit, clobber, common_x64_r(clobber), CMP_UNORD);
         common_x64_movmskpd(emit, RSCRATCH, common_x64_r(clobber));
         common_x64_test(emit, 32, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH));
         handle_nan = common_x64_j_cc(emit, CC_NZ, X64_JUMP_NEAR);
         jit64_switch_to_far_code(e);
         common_x64_set_jump_target(emit, handle_nan);
         pick_paired_nans_sse2(e, xmm, clobber, rc_reg(&tmp), inputs);
         rc_unlock(&tmp);
      }

      /* Turn SNaNs into QNaNs */
      jit64_avx_op_imm(e, common_x64_vcmppd, common_x64_cmppd, clobber, common_x64_r(xmm),
            common_x64_r(xmm), CMP_UNORD, XMM0);
      common_x64_andpd(emit, clobber, JIT64_MCONST(e, psGeneratedQNaN));
      common_x64_orpd(emit, xmm, common_x64_r(clobber));
   }

   done = common_x64_j(emit, X64_JUMP_NEAR);
   jit64_switch_to_near_code(e);
   return done;
}

void jit64_fp_arith(jit64_t *jit, UGeckoInstruction inst)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   reg_cache_t *fpr = &jit->fpr;
   int a = inst.FA;
   int b = inst.FB;
   int c = inst.FC;
   int d = inst.FD;
   int arg2 = inst.SUBOP5 == 25 ? c : b;
   bool single = inst.OPCD == 4 || inst.OPCD == 59;
   bool packed;
   u8 op_prefix;
   u16 op = 0;
   bool reversible = false;
   bool round_rhs = false;
   bool preserve_inputs = false;
   rc_reg_t Rd, Ra, Rarg2;
   X64Reg dest;

   JIT64_DISABLE(bJITFloatingPointOff);
   JIT64_FALLBACK_IF(inst.Rc);
   JIT64_FALLBACK_IF(
         jit->base.jo.fp_exceptions || (jit->base.jo.div_by_zero_exceptions && inst.SUBOP5 == 18));

   /* If both the inputs are known to have identical top and bottom halves, we can skip the MOVDDUP
    * at the end by using packed arithmetic instead. */
   packed = inst.OPCD == 4
            || (inst.OPCD == 59 && (js->op->fprIsDuplicated & COMMON_BIT(a))
                  && (js->op->fprIsDuplicated & COMMON_BIT(arg2)));
   /* Packed divides are slower than scalar divides on basically all x86, so this optimization isn't
    * worth it in that case. Atoms (and a few really old CPUs) are also slower on packed operations
    * than scalar ones. */
   if (inst.OPCD == 59 && (inst.SUBOP5 == 18 || cpu_info.bAtom))
      packed = false;

   /* the scalar and the packed form of an operation differ in their prefix alone */
   op_prefix = packed ? 0x66 : 0xF2;
   switch (inst.SUBOP5)
   {
      case 18:
         preserve_inputs = jit->base.m_accurate_nans;
         op = sseDIV;
         break;
      case 20:
         op = sseSUB;
         break;
      case 21:
         reversible = !jit->base.m_accurate_nans;
         op = sseADD;
         break;
      case 25:
         reversible = true;
         round_rhs = single && !(js->op->fprIsSingle & COMMON_BIT(c));
         preserve_inputs = jit->base.m_accurate_nans;
         op = sseMUL;
         break;
      default:
         JIT64_REPORT("fp_arith WTF!!!", inst.hex);
   }

   Rd = rc_bind(fpr, d, !single ? RC_READWRITE : RC_WRITE);
   Ra = rc_use(fpr, a, RC_READ);
   Rarg2 = rc_use(fpr, arg2, RC_READ);
   rc_realize3(&Rd, &Ra, &Rarg2);

   dest = rc_reg(&Rd);
   if (preserve_inputs && (a == d || arg2 == d))
      dest = XMM1;
   if (round_rhs)
   {
      if (a == d && !preserve_inputs)
      {
         jit64_force_25_bit_precision(e, XMM0, rc_arg(&Rarg2), XMM1);
         common_x64_write_sse_op(emit, op_prefix, op, rc_reg(&Rd), common_x64_r(XMM0), 0);
      }
      else
      {
         jit64_force_25_bit_precision(e, dest, rc_arg(&Rarg2), XMM0);
         common_x64_write_sse_op(emit, op_prefix, op, dest, rc_arg(&Ra), 0);
      }
   }
   else
   {
      if (rc_is_reg(&Ra, dest))
      {
         common_x64_write_sse_op(emit, op_prefix, op, dest, rc_arg(&Rarg2), 0);
      }
      else if (reversible && rc_is_reg(&Rarg2, dest))
      {
         common_x64_write_sse_op(emit, op_prefix, op, dest, rc_arg(&Ra), 0);
      }
      else if (cpu_info.bAVX && rc_is_simple_reg(&Ra))
      {
         common_x64_write_avx_op(emit, op_prefix, op, dest, rc_reg(&Ra), rc_arg(&Rarg2), 0, 0);
      }
      else if (cpu_info.bAVX && reversible && rc_is_simple_reg(&Rarg2))
      {
         common_x64_write_avx_op(emit, op_prefix, op, dest, rc_reg(&Rarg2), rc_arg(&Ra), 0, 0);
      }
      else
      {
         if (rc_is_reg(&Rarg2, dest))
            dest = XMM1;

         if (packed)
            common_x64_movapd_rm(emit, dest, rc_arg(&Ra));
         else
            common_x64_movsd_rm(emit, dest, rc_arg(&Ra));
         common_x64_write_sse_op(
               emit, op_prefix, op, dest, a == arg2 ? common_x64_r(dest) : rc_arg(&Rarg2), 0);
      }
   }

   if (jit->base.m_accurate_nans)
   {
      const x64_oparg_t a_arg = rc_arg(&Ra);
      const x64_oparg_t arg2_arg = rc_arg(&Rarg2);

      switch (inst.SUBOP5)
      {
         case 18:
            common_x64_set_jump_target(
                  emit, jit64_handle_nans(jit, inst, dest, XMM0, &a_arg, &arg2_arg, NULL));
            break;
         case 25:
            common_x64_set_jump_target(
                  emit, jit64_handle_nans(jit, inst, dest, XMM0, &a_arg, NULL, &arg2_arg));
            break;
      }
   }

   if (single)
      jit64_finalize_single_result(jit, rc_reg(&Rd), common_x64_r(dest), packed, true);
   else
      finalize_double_result(jit, rc_reg(&Rd), common_x64_r(dest));
   rc_unlock3(&Rd, &Ra, &Rarg2);
}

/* What a call made with these scratch registers in use has to keep: the ones to save of them, and
 * what the register caches hold */
static u32 registers_to_save_across_call(jit64_t *jit, u32 scratch, u32 to_save)
{
   return jit64_caller_saved_registers_in_use(jit, to_save) & ~(scratch & ~to_save);
}

void jit64_fmaddxx(jit64_t *jit, UGeckoInstruction inst)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   reg_cache_t *fpr = &jit->fpr;
   bool use_fma, software_fma;
   const int a = inst.FA;
   const int b = inst.FB;
   const int c = inst.FC;
   const int d = inst.FD;
   const bool subtract = inst.SUBOP5 == 28 || inst.SUBOP5 == 30; /* msub, nmsub */
   const bool negate = inst.SUBOP5 == 30 || inst.SUBOP5 == 31;   /* nmsub, nmadd */
   const bool madds0 = inst.SUBOP5 == 14;
   const bool madds1 = inst.SUBOP5 == 15;
   const bool single = inst.OPCD == 4 || inst.OPCD == 59;
   bool round_input, error_free_transformation, packed, want_rc_rounded,
         error_free_transformation_wants_rc_duplicated, accurate_nans_wants_rc_duplicated,
         want_rc_duplicated, preserve_d_due_to_a_or_b, preserve_d_due_to_c, preserve_d;
   X64Reg scratch_xmm = XMM0;
   X64Reg result_xmm = XMM1;
   X64Reg Rc_duplicated = XMM2;
   X64Reg Rc_rounded = XMM3;
   u32 scratch_registers = COMMON_BIT(XMM0 + 16) | COMMON_BIT(XMM1 + 16);
   rc_reg_t xmm2_guard, xmm3_guard, Ra, Rb, Rc, Rd, result_xmm_guard, Rc_duplicated_guard;
   x64_fixup_branch_t handled_nans;
   bool have_handled_nans = false;

   JIT64_DISABLE(bJITFloatingPointOff);
   JIT64_FALLBACK_IF(inst.Rc);
   JIT64_FALLBACK_IF(jit->base.jo.fp_exceptions);

   /* We would like to emulate FMA instructions accurately without rounding error if possible, but
    * unfortunately, emulating FMA in software is just too slow on CPUs that are too old to have FMA
    * instructions, so we have the SESSION_USE_FMA setting to determine whether we should
    * emulate FMA instructions accurately or by a performing a multiply followed by a separate add.
    *
    * Why have a setting instead of just checking cpu_info.bFMA, you might wonder? Because for
    * netplay and TAS, it's important that everyone gets exactly the same results. The setting
    * is not user configurable - Dolphin automatically sets it based on what is supported by the
    * CPUs of everyone in the netplay room (or when not using netplay, simply the system's CPU).
    *
    * There is one circumstance where the software FMA path does get used: when an input recording
    * is created on a CPU that has FMA instructions and then gets played back on a CPU that doesn't.
    * (Or if the user just really wants to override the setting and knows how to do so.) */
   use_fma = config_get_bool(&SESSION_USE_FMA);
   software_fma = use_fma && !cpu_info.bFMA;

   round_input = single && !(js->op->fprIsSingle & COMMON_BIT(c));

   error_free_transformation = single && jit->base.m_accurate_fmadds;
   packed = inst.OPCD == 4
            || (!cpu_info.bAtom && !software_fma && !error_free_transformation && single
                  && (js->op->fprIsDuplicated & COMMON_BIT(a))
                  && (js->op->fprIsDuplicated & COMMON_BIT(b))
                  && (js->op->fprIsDuplicated & COMMON_BIT(c)));

   want_rc_rounded = (error_free_transformation || (software_fma && packed)) && round_input;
   error_free_transformation_wants_rc_duplicated =
         (error_free_transformation && !want_rc_rounded) && (madds0 || madds1);
   accurate_nans_wants_rc_duplicated = jit->base.m_accurate_nans && (madds0 || madds1);
   want_rc_duplicated =
         error_free_transformation_wants_rc_duplicated || accurate_nans_wants_rc_duplicated;

   preserve_d_due_to_a_or_b =
         (jit->base.m_accurate_nans || error_free_transformation) && (a == d || b == d);
   preserve_d_due_to_c = c == d
                         && ((jit->base.m_accurate_nans && (!want_rc_duplicated || software_fma))
                               || (error_free_transformation && !want_rc_rounded));
   preserve_d = preserve_d_due_to_a_or_b || preserve_d_due_to_c;

   xmm2_guard = rc_none();
   xmm3_guard = rc_none();
   if (error_free_transformation)
   {
      xmm2_guard = rc_scratch_xreg(fpr, XMM2);
      xmm3_guard = rc_scratch_xreg(fpr, XMM3);
      rc_realize2(&xmm2_guard, &xmm3_guard);
      scratch_registers |= COMMON_BIT(XMM2 + 16);
      scratch_registers |= COMMON_BIT(XMM3 + 16);
   }
   else if (software_fma)
   {
      xmm2_guard = rc_scratch_xreg(fpr, XMM2);
      rc_realize(&xmm2_guard);
      scratch_registers |= COMMON_BIT(XMM2 + 16);
   }

   Ra = rc_none();
   Rb = rc_none();
   Rc = rc_none();
   Rd = rc_none();
   result_xmm_guard = rc_none();
   Rc_duplicated_guard = rc_none();
   if (software_fma)
   {
      Ra = packed || error_free_transformation ? rc_bind(fpr, a, RC_READ) : rc_use(fpr, a, RC_READ);
      Rb = packed || error_free_transformation ? rc_bind(fpr, b, RC_READ) : rc_use(fpr, b, RC_READ);
      Rc = packed || (error_free_transformation && !want_rc_rounded && !want_rc_duplicated)
                 ? rc_bind(fpr, c, RC_READ)
                 : rc_use(fpr, c, RC_READ);
      Rd = rc_bind(fpr, d, single ? RC_WRITE : RC_READWRITE);
      if (preserve_d && packed)
      {
         result_xmm_guard = rc_scratch(fpr);
         rc_realize5(&Ra, &Rb, &Rc, &Rd, &result_xmm_guard);
         result_xmm = rc_reg(&result_xmm_guard);
         scratch_registers |= COMMON_BIT(result_xmm + 16);
      }
      else
      {
         rc_realize4(&Ra, &Rb, &Rc, &Rd);
         result_xmm = packed ? rc_reg(&Rd) : XMM0;
      }
   }
   else
   {
      /* For use_fma == true:
       *   Statistics suggests b is a lot less likely to be unbound in practice, so
       *   if we have to pick one of a or b to bind, let's make it b. */
      Ra = error_free_transformation ? rc_bind(fpr, a, RC_READ) : rc_use(fpr, a, RC_READ);
      Rb = use_fma || error_free_transformation ? rc_bind(fpr, b, RC_READ)
                                                : rc_use(fpr, b, RC_READ);
      Rc = error_free_transformation && !want_rc_rounded && !want_rc_duplicated
                 ? rc_bind(fpr, c, RC_READ)
                 : rc_use(fpr, c, RC_READ);
      Rd = rc_bind(fpr, d, single ? RC_WRITE : RC_READWRITE);
      rc_realize4(&Ra, &Rb, &Rc, &Rd);
   }

   if (error_free_transformation_wants_rc_duplicated
         || (accurate_nans_wants_rc_duplicated
               && ((!software_fma && !error_free_transformation)
                     || (error_free_transformation && packed))))
   {
      Rc_duplicated_guard = rc_scratch(fpr);
      rc_realize(&Rc_duplicated_guard);
      Rc_duplicated = rc_reg(&Rc_duplicated_guard);
      scratch_registers |= COMMON_BIT(Rc_duplicated + 16);
   }

   if (software_fma)
   {
      int i;

      if (want_rc_rounded)
      {
         if (error_free_transformation && madds0)
         {
            common_x64_movddup(emit, Rc_rounded, rc_arg(&Rc));
            jit64_force_25_bit_precision(e, Rc_rounded, common_x64_r(Rc_rounded), XMM2);
         }
         else if (error_free_transformation && madds1)
         {
            jit64_avx_op_imm(e, common_x64_vshufpd, common_x64_shufpd, Rc_rounded, rc_arg(&Rc),
                  rc_arg(&Rc), 3, XMM0);
            jit64_force_25_bit_precision(e, Rc_rounded, common_x64_r(Rc_rounded), XMM2);
         }
         else
         {
            jit64_force_25_bit_precision(e, Rc_rounded, rc_arg(&Rc), XMM2);
         }
      }

      for (i = packed ? 1 : 0; i >= 0; i--)
      {
         u32 scratch_registers_to_save = 0;
         u32 registers_in_use;

         if (madds0 || (i == 0 && !madds1)
               || (want_rc_rounded && error_free_transformation && madds1))
         {
            if (want_rc_rounded)
               common_x64_movapd_rm(emit, XMM1, common_x64_r(Rc_rounded));
            else if (round_input)
               jit64_force_25_bit_precision(e, XMM1, rc_arg(&Rc), XMM2);
            else if (rc_is_simple_reg(&Rc))
               common_x64_movapd_rm(emit, XMM1, rc_arg(&Rc));
            else
               common_x64_movsd_rm(emit, XMM1, rc_arg(&Rc));
         }
         else
         {
            common_x64_movhlps(emit, XMM1, want_rc_rounded ? Rc_rounded : rc_reg(&Rc));
            if (round_input && !want_rc_rounded)
               jit64_force_25_bit_precision(e, XMM1, common_x64_r(XMM1), XMM2);
         }

         /* Write the result from the previous loop iteration into result_xmm so we don't lose it.
          * It's important that this is done after reading Rc above, in case we have madds1 and
          * !want_rc_rounded and result_xmm == Rd == Rc. */
         if (packed && i == 0)
            common_x64_movlhps(emit, result_xmm, XMM0);

         if (i == 0)
         {
            if (rc_is_simple_reg(&Ra))
               common_x64_movapd_rm(emit, XMM0, rc_arg(&Ra));
            else
               common_x64_movsd_rm(emit, XMM0, rc_arg(&Ra));

            if (rc_is_simple_reg(&Rb))
               common_x64_movapd_rm(emit, XMM2, rc_arg(&Rb));
            else
               common_x64_movsd_rm(emit, XMM2, rc_arg(&Rb));
         }
         else
         {
            common_x64_movhlps(emit, XMM0, rc_reg(&Ra));
            common_x64_movhlps(emit, XMM2, rc_reg(&Rb));
         }

         if (subtract)
            common_x64_xorps(emit, XMM2, JIT64_MCONST(e, psSignBits));

         if (packed && i == 0)
            scratch_registers_to_save |= COMMON_BIT(result_xmm + 16);
         if (want_rc_rounded && (error_free_transformation || i == 1))
            scratch_registers_to_save |= COMMON_BIT(Rc_rounded + 16);

         registers_in_use =
               registers_to_save_across_call(jit, scratch_registers, scratch_registers_to_save);
         common_x64_abi_push_registers_and_adjust_stack(emit, registers_in_use, 0, 0);
         common_x64_abi_call_function(emit, (const void *)fma);
         common_x64_abi_pop_registers_and_adjust_stack(emit, registers_in_use, 0, 0);
      }

      if (packed)
      {
         /* result_xmm's upper lane has the result of the first loop iteration */
         common_x64_movsd_mr(emit, common_x64_r(result_xmm), XMM0);
      }
      else
      {
         JIT64_DEBUG_ASSERT(result_xmm == XMM0);
      }

      if (want_rc_duplicated)
      {
         if (madds0)
            common_x64_movddup(emit, Rc_duplicated, rc_arg(&Rc));
         else if (madds1)
            jit64_avx_op_imm(e, common_x64_vshufpd, common_x64_shufpd, Rc_duplicated, rc_arg(&Rc),
                  rc_arg(&Rc), 3, XMM0);
         else
            JIT64_DEBUG_ASSERT(false);
      }
   }
   else
   {
      if (madds0)
      {
         common_x64_movddup(emit, result_xmm, rc_arg(&Rc));
         if (want_rc_duplicated)
            common_x64_movapd_mr(emit, common_x64_r(Rc_duplicated), result_xmm);
         if (round_input)
            jit64_force_25_bit_precision(e, result_xmm, common_x64_r(result_xmm), scratch_xmm);
      }
      else if (madds1)
      {
         jit64_avx_op_imm(e, common_x64_vshufpd, common_x64_shufpd, result_xmm, rc_arg(&Rc),
               rc_arg(&Rc), 3, XMM0);
         if (want_rc_duplicated)
            common_x64_movapd_mr(emit, common_x64_r(Rc_duplicated), result_xmm);
         if (round_input)
            jit64_force_25_bit_precision(e, result_xmm, common_x64_r(result_xmm), scratch_xmm);
      }
      else
      {
         JIT64_DEBUG_ASSERT(!want_rc_duplicated);
         if (round_input)
            jit64_force_25_bit_precision(e, result_xmm, rc_arg(&Rc), scratch_xmm);
         else
            common_x64_movapd_rm(emit, result_xmm, rc_arg(&Rc));
      }
      if (want_rc_rounded)
         common_x64_movapd_mr(emit, common_x64_r(Rc_rounded), result_xmm);

      if (use_fma)
      {
         if (subtract)
         {
            if (packed)
               common_x64_vfmsub132pd(emit, result_xmm, rc_reg(&Rb), rc_arg(&Ra));
            else
               common_x64_vfmsub132sd(emit, result_xmm, rc_reg(&Rb), rc_arg(&Ra));
         }
         else
         {
            if (packed)
               common_x64_vfmadd132pd(emit, result_xmm, rc_reg(&Rb), rc_arg(&Ra));
            else
               common_x64_vfmadd132sd(emit, result_xmm, rc_reg(&Rb), rc_arg(&Ra));
         }
      }
      else
      {
         if (packed)
         {
            common_x64_mulpd(emit, result_xmm, rc_arg(&Ra));
            if (subtract)
               common_x64_subpd(emit, result_xmm, rc_arg(&Rb));
            else
               common_x64_addpd(emit, result_xmm, rc_arg(&Rb));
         }
         else
         {
            common_x64_mulsd(emit, result_xmm, rc_arg(&Ra));
            if (subtract)
               common_x64_subsd(emit, result_xmm, rc_arg(&Rb));
            else
               common_x64_addsd(emit, result_xmm, rc_arg(&Rb));
         }
      }
   }

   if (jit->base.m_accurate_nans && result_xmm == XMM0)
   {
      /* jit64_handle_nans needs to clobber XMM0 */
      result_xmm = error_free_transformation ? XMM1 : rc_reg(&Rd);
      common_x64_movapd_rm(emit, result_xmm, common_x64_r(XMM0));
      JIT64_DEBUG_ASSERT(!preserve_d);
   }

   if (!packed && jit->base.m_accurate_nans)
   {
      /* The clobber register is unused when not packed. */
      const x64_oparg_t a_arg = rc_arg(&Ra);
      const x64_oparg_t b_arg = rc_arg(&Rb);
      const x64_oparg_t c_arg = want_rc_duplicated ? common_x64_r(Rc_duplicated) : rc_arg(&Rc);

      handled_nans = jit64_handle_nans(jit, inst, result_xmm, XMM0, &a_arg, &b_arg, &c_arg);
      have_handled_nans = true;
   }

   /* Read the comment in the interpreter function NI_madd_msub to find out what's going on here. */
   if (error_free_transformation)
   {
      X64Reg Rc_rounded_duplicated;
      u32 scratch_registers_to_save = COMMON_BIT(XMM1 + 16) | COMMON_BIT(XMM2 + 16);

      if (result_xmm != XMM1)
      {
         common_x64_movapd_rm(emit, XMM1, common_x64_r(result_xmm));
         result_xmm = XMM1;
      }

      if (want_rc_rounded)
      {
         Rc_rounded_duplicated = Rc_rounded;
         scratch_registers_to_save |= COMMON_BIT(Rc_rounded + 16);
      }
      else if (want_rc_duplicated)
      {
         Rc_rounded_duplicated = Rc_duplicated;
         scratch_registers_to_save |= COMMON_BIT(Rc_duplicated + 16);
      }
      else
      {
         Rc_rounded_duplicated = rc_reg(&Rc);
      }

      /* We've calculated s := a + b, with a = Ra * Rc_rounded_duplicated, b = subtract ? -Rb :
       * Rb */

      if (packed)
      {
         /* a' := s - b */
         if (subtract)
            jit64_avx_op(e, 0x66, sseADD, XMM0, common_x64_r(XMM1), rc_arg(&Rb), true, false, XMM0);
         else
            jit64_avx_op(e, 0x66, sseSUB, XMM0, common_x64_r(XMM1), rc_arg(&Rb), true, false, XMM0);

         /* b' := s - a' */
         jit64_avx_op(
               e, 0x66, sseSUB, XMM2, common_x64_r(XMM1), common_x64_r(XMM0), true, false, XMM0);

         /* da := a - a' */
         if (software_fma)
         {
            u32 registers_in_use_1, registers_in_use_2;

            scratch_registers_to_save |= COMMON_BIT(XMM0 + 16);
            registers_in_use_1 =
                  registers_to_save_across_call(jit, scratch_registers, scratch_registers_to_save);
            common_x64_abi_push_registers_and_adjust_stack(emit, registers_in_use_1, 0, 0);

            jit64_avx_op(e, 0x00, sseXOR, XMM2, common_x64_r(XMM0), JIT64_MCONST(e, psSignBits),
                  true, false, XMM0);
            common_x64_movapd_rm(emit, XMM0, common_x64_r(Rc_rounded_duplicated));
            common_x64_movapd_rm(emit, XMM1, rc_arg(&Ra));

            common_x64_abi_call_function(emit, (const void *)fma);

            /* We will read from the upper lane of Rc_rounded_duplicated later,
             * so we need to make sure that that lane isn't overwritten. */
            if (Rc_rounded_duplicated == XMM3)
               common_x64_movsd_rm(emit, XMM3, common_x64_r(XMM0));
            else
               common_x64_movapd_rm(emit, XMM3, common_x64_r(XMM0));

            common_x64_abi_pop_registers_and_adjust_stack(emit, registers_in_use_1, 0, 0);

            scratch_registers_to_save &= ~COMMON_BIT(XMM0 + 16);
            scratch_registers_to_save |= COMMON_BIT(XMM3 + 16);
            registers_in_use_2 =
                  registers_to_save_across_call(jit, scratch_registers, scratch_registers_to_save);
            common_x64_abi_push_registers_and_adjust_stack(emit, registers_in_use_2, 0, 0);

            common_x64_movhlps(emit, XMM2, XMM0);
            common_x64_xorps(emit, XMM2, JIT64_MCONST(e, psSignBits));
            common_x64_movhlps(emit, XMM0, Rc_rounded_duplicated);
            common_x64_movhlps(emit, XMM1, rc_reg(&Ra));

            common_x64_abi_call_function(emit, (const void *)fma);

            common_x64_abi_pop_registers_and_adjust_stack(emit, registers_in_use_2, 0, 0);

            common_x64_unpcklpd(emit, XMM0, common_x64_r(XMM3));
         }
         else if (use_fma)
         {
            common_x64_vfmsub231pd(emit, XMM0, Rc_rounded_duplicated, rc_arg(&Ra));
         }
         else
         {
            jit64_avx_op(e, 0x66, sseMUL, XMM3, common_x64_r(Rc_rounded_duplicated), rc_arg(&Ra),
                  true, false, XMM0);
            jit64_avx_op(
                  e, 0x66, sseSUB, XMM0, common_x64_r(XMM3), common_x64_r(XMM0), true, false, XMM3);
         }

         /* db := b - b'
          * (Transformed into -db := b' - b) */
         if (subtract)
            jit64_avx_op(e, 0x66, sseADD, XMM2, common_x64_r(XMM2), rc_arg(&Rb), true, false, XMM0);
         else
            jit64_avx_op(e, 0x66, sseSUB, XMM2, common_x64_r(XMM2), rc_arg(&Rb), true, false, XMM0);

         common_x64_call(emit, jit->base.routines->ps_madd_eft);
      }
      else
      {
         /* a' := s - b */
         if (subtract)
            jit64_avx_op(
                  e, 0xF2, sseADD, XMM0, common_x64_r(XMM1), rc_arg(&Rb), false, false, XMM0);
         else
            jit64_avx_op(
                  e, 0xF2, sseSUB, XMM0, common_x64_r(XMM1), rc_arg(&Rb), false, false, XMM0);

         /* b' := s - a' */
         jit64_avx_op(
               e, 0xF2, sseSUB, XMM2, common_x64_r(XMM1), common_x64_r(XMM0), false, false, XMM0);

         /* da := a - a' */
         if (software_fma)
         {
            const u32 registers_in_use =
                  registers_to_save_across_call(jit, scratch_registers, scratch_registers_to_save);

            common_x64_abi_push_registers_and_adjust_stack(emit, registers_in_use, 0, 0);

            jit64_avx_op(e, 0x00, sseXOR, XMM2, common_x64_r(XMM0), JIT64_MCONST(e, psSignBits),
                  true, false, XMM0);
            common_x64_movapd_rm(emit, XMM0, common_x64_r(Rc_rounded_duplicated));
            common_x64_movapd_rm(emit, XMM1, rc_arg(&Ra));

            common_x64_abi_call_function(emit, (const void *)fma);

            common_x64_abi_pop_registers_and_adjust_stack(emit, registers_in_use, 0, 0);
         }
         else if (use_fma)
         {
            common_x64_vfmsub231sd(emit, XMM0, Rc_rounded_duplicated, rc_arg(&Ra));
         }
         else
         {
            jit64_avx_op(e, 0xF2, sseMUL, XMM3, common_x64_r(Rc_rounded_duplicated), rc_arg(&Ra),
                  false, false, XMM0);
            jit64_avx_op(e, 0xF2, sseSUB, XMM0, common_x64_r(XMM3), common_x64_r(XMM0), false,
                  false, XMM3);
         }

         /* db := b - b'
          * (Transformed into -db := b' - b) */
         if (subtract)
            common_x64_addsd(emit, XMM2, rc_arg(&Rb));
         else
            common_x64_subsd(emit, XMM2, rc_arg(&Rb));

         common_x64_call(emit, jit->base.routines->fmadds_eft);
      }
   }

   /* Using x64's nmadd/nmsub would require us to swap the sign of the addend
    * (i.e. PPC nmadd maps to x64 nmsub), which can cause problems with signed zeroes.
    * Also, PowerPC's nmadd/nmsub round before the final negation unlike x64's nmadd/nmsub.
    * So, negate using a separate instruction instead of using x64's nmadd/nmsub. */
   if (negate)
      common_x64_xorpd(emit, result_xmm,
            (packed ? JIT64_MCONST(e, psSignBits2) : JIT64_MCONST(e, psSignBits)));

   if (packed && jit->base.m_accurate_nans)
   {
      /* If packed, the clobber register must be XMM0. */
      const x64_oparg_t a_arg = rc_arg(&Ra);
      const x64_oparg_t b_arg = rc_arg(&Rb);
      const x64_oparg_t c_arg = want_rc_duplicated ? common_x64_r(Rc_duplicated) : rc_arg(&Rc);

      handled_nans = jit64_handle_nans(jit, inst, result_xmm, XMM0, &a_arg, &b_arg, &c_arg);
      have_handled_nans = true;
   }

   /* If the handled_nans branch was taken in the non-packed case, that means the result is NaN,
    * so we can skip the XORPD and the error-free transformation. If the handled_nans branch was
    * taken in the packed case, we don't know if both of the results were NaN or only one, so we
    * can't skip anything. */
   if (have_handled_nans)
      common_x64_set_jump_target(emit, handled_nans);

   if (single)
      jit64_finalize_single_result(jit, rc_reg(&Rd), common_x64_r(result_xmm), packed, true);
   else
      finalize_double_result(jit, rc_reg(&Rd), common_x64_r(result_xmm));
   rc_unlock5(&xmm2_guard, &xmm3_guard, &Ra, &Rb, &Rc);
   rc_unlock3(&Rd, &result_xmm_guard, &Rc_duplicated_guard);
}

void jit64_fsign(jit64_t *jit, UGeckoInstruction inst)
{
   emu_code_block_t *e = &jit->block;
   reg_cache_t *fpr = &jit->fpr;
   int d = inst.FD;
   int b = inst.FB;
   bool packed = inst.OPCD == 4;
   rc_reg_t src, Rd;

   JIT64_DISABLE(bJITFloatingPointOff);
   JIT64_FALLBACK_IF(inst.Rc);

   src = rc_use(fpr, b, RC_READ);
   Rd = rc_bind(fpr, d, RC_WRITE);
   rc_realize2(&src, &Rd);

   switch (inst.SUBOP10)
   {
      case 40:
         /* neg */
         jit64_avx_op(e, 0x66, sseXOR, rc_reg(&Rd), rc_arg(&src),
               (packed ? JIT64_MCONST(e, psSignBits2) : JIT64_MCONST(e, psSignBits)), packed, false,
               XMM0);
         break;
      case 136:
         /* nabs */
         jit64_avx_op(e, 0x66, sseOR, rc_reg(&Rd), rc_arg(&src),
               (packed ? JIT64_MCONST(e, psSignBits2) : JIT64_MCONST(e, psSignBits)), packed, false,
               XMM0);
         break;
      case 264:
         /* abs */
         jit64_avx_op(e, 0x66, sseAND, rc_reg(&Rd), rc_arg(&src),
               (packed ? JIT64_MCONST(e, psAbsMask2) : JIT64_MCONST(e, psAbsMask)), packed, false,
               XMM0);
         break;
      default:
         JIT64_REPORT("fsign bleh", inst.hex);
         break;
   }
   rc_unlock2(&src, &Rd);
}

void jit64_fselx(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *fpr = &jit->fpr;
   int d = inst.FD;
   int a = inst.FA;
   int b = inst.FB;
   int c = inst.FC;
   bool packed = inst.OPCD == 4; /* ps_sel */
   rc_reg_t Ra, Rb, Rc, Rd;

   JIT64_DISABLE(bJITFloatingPointOff);
   JIT64_FALLBACK_IF(inst.Rc);

   Ra = rc_use(fpr, a, RC_READ);
   Rb = rc_use(fpr, b, RC_READ);
   Rc = rc_use(fpr, c, RC_READ);
   Rd = rc_bind(fpr, d, packed ? RC_WRITE : RC_READWRITE);
   rc_realize4(&Ra, &Rb, &Rc, &Rd);

   common_x64_xorpd(emit, XMM0, common_x64_r(XMM0));
   /* This condition is very tricky; there's only one right way to handle both the case of
    * negative/positive zero and NaN properly.
    * (a >= -0.0 ? c : b) transforms into (0 > a ? b : c), hence the NLE. */
   if (packed)
      common_x64_cmppd(emit, XMM0, rc_arg(&Ra), CMP_NLE);
   else
      common_x64_cmpsd(emit, XMM0, rc_arg(&Ra), CMP_NLE);

   if (cpu_info.bAVX)
   {
      X64Reg src1 = XMM1;

      /* Prefer BLENDVPD over VBLENDVPD if the latter doesn't save any
       * instructions.
       *
       * VBLENDVPD allows separate source and destination registers, which can
       * eliminate a MOVAPD/MOVSD. However, on Intel since Skylake, VBLENDVPD
       * takes additional uops to execute compared to BLENDVPD (according to
       * https://uops.info). On AMD and older Intel microarchitectures there is no
       * difference. */
      if (d == c)
      {
         common_x64_blendvpd(emit, rc_reg(&Rd), rc_arg(&Rb));
         rc_unlock4(&Ra, &Rb, &Rc, &Rd);
         return;
      }

      if (rc_is_simple_reg(&Rc))
      {
         src1 = rc_reg(&Rc);
      }
      else
      {
         common_x64_movapd_rm(emit, XMM1, rc_arg(&Rc));
      }

      if (packed)
      {
         common_x64_vblendvpd(emit, rc_reg(&Rd), src1, rc_arg(&Rb), XMM0);
         rc_unlock4(&Ra, &Rb, &Rc, &Rd);
         return;
      }

      common_x64_vblendvpd(emit, XMM1, src1, rc_arg(&Rb), XMM0);
   }
   else if (cpu_info.bSSE4_1)
   {
      if (d == c)
      {
         common_x64_blendvpd(emit, rc_reg(&Rd), rc_arg(&Rb));
         rc_unlock4(&Ra, &Rb, &Rc, &Rd);
         return;
      }

      common_x64_movapd_rm(emit, XMM1, rc_arg(&Rc));
      common_x64_blendvpd(emit, XMM1, rc_arg(&Rb));
   }
   else
   {
      common_x64_movapd_rm(emit, XMM1, common_x64_r(XMM0));
      common_x64_andpd(emit, XMM0, rc_arg(&Rb));
      common_x64_andnpd(emit, XMM1, rc_arg(&Rc));
      common_x64_orpd(emit, XMM1, common_x64_r(XMM0));
   }

   if (packed)
      common_x64_movapd_rm(emit, rc_reg(&Rd), common_x64_r(XMM1));
   else
      common_x64_movsd_rm(emit, rc_reg(&Rd), common_x64_r(XMM1));
   rc_unlock4(&Ra, &Rb, &Rc, &Rd);
}

void jit64_fmrx(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *fpr = &jit->fpr;
   int d = inst.FD;
   int b = inst.FB;
   rc_reg_t Rd;

   JIT64_DISABLE(bJITFloatingPointOff);
   JIT64_FALLBACK_IF(inst.Rc);

   if (d == b)
      return;

   Rd = rc_use(fpr, d, RC_WRITE);
   rc_realize(&Rd);
   if (rc_is_simple_reg(&Rd))
   {
      rc_reg_t Rb = rc_use(fpr, b, RC_READ);

      rc_realize(&Rb);
      /* We have to use MOVLPD if b isn't loaded because "MOVSD reg, mem" sets the upper bits (64+)
       * to zero and we don't want that. */
      if (!rc_is_simple_reg(&Rb))
         common_x64_movlpd_rm(emit, rc_reg(&Rd), rc_arg(&Rb));
      else
         common_x64_movsd_mr(emit, rc_arg(&Rd), rc_reg(&Rb));
      rc_unlock(&Rb);
   }
   else
   {
      rc_reg_t Rb = rc_bind(fpr, b, RC_READ);

      rc_realize(&Rb);
      common_x64_movsd_mr(emit, rc_arg(&Rd), rc_reg(&Rb));
      rc_unlock(&Rb);
   }
   rc_unlock(&Rd);
}

void jit64_float_compare(jit64_t *jit, UGeckoInstruction inst, bool upper)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   reg_cache_t *fpr = &jit->fpr;
   bool fprf = jit->base.m_fprf && js->op->wantsFPRF;
   /* bool ordered = !!(inst.SUBOP10 & 32); */
   int a = inst.FA;
   int b = inst.FB;
   u32 crf = inst.CRFD;
   int output[4] = {PPC_CR_SO, PPC_CR_EQ, PPC_CR_GT, PPC_CR_LT};

   /* Merge neighboring fcmp and cror (the primary use of cror). */
   UGeckoInstruction next = js->op[1].inst;
   rc_reg_t Ra, Rb;
   x64_fixup_branch_t pNaN, pLesser, pGreater, continue1, continue2, continue3;

   if ((jit->base.analyzer.options & PPC_ANALYST_CROR_MERGE)
         && jit_base_can_merge_next_instructions(&jit->base, 1) && next.OPCD == 19
         && next.SUBOP10 == 449 && (u32)(next.CRBA >> 2) == crf && (u32)(next.CRBB >> 2) == crf
         && (u32)(next.CRBD >> 2) == crf)
   {
      int dst;

      js->skipInstructions = 1;
      js->downcountAmount++;
      dst = 3 - (next.CRBD & 3);
      output[3 - (next.CRBD & 3)] &= ~(1 << dst);
      output[3 - (next.CRBA & 3)] |= 1 << dst;
      output[3 - (next.CRBB & 3)] |= 1 << dst;
   }

   Ra = upper ? rc_bind(fpr, a, RC_READ) : rc_use(fpr, a, RC_READ);
   Rb = rc_bind(fpr, b, RC_READ);
   rc_realize2(&Ra, &Rb);

   if (fprf)
      common_x64_and(emit, 32, PPCSTATE(fpscr), common_x64_imm32(~FPCC_MASK));

   if (upper)
   {
      common_x64_movhlps(emit, XMM0, rc_reg(&Ra));
      common_x64_movhlps(emit, XMM1, rc_reg(&Rb));
      common_x64_ucomisd(emit, XMM1, common_x64_r(XMM0));
   }
   else
   {
      common_x64_ucomisd(emit, rc_reg(&Rb), rc_arg(&Ra));
   }

   if (a != b)
   {
      /* if B > A, goto Lesser's jump target */
      pLesser = common_x64_j_cc(emit, CC_A, X64_JUMP_SHORT);
   }

   /* if (B != B) or (A != A), goto NaN's jump target */
   pNaN = common_x64_j_cc(emit, CC_P, X64_JUMP_SHORT);

   if (a != b)
   {
      /* if B < A, goto Greater's jump target
       * JB can't precede the NaN check because it doesn't test ZF */
      pGreater = common_x64_j_cc(emit, CC_B, X64_JUMP_SHORT);
   }

   common_x64_mov(
         emit, 64, common_x64_r(RSCRATCH), common_x64_imm64(ppc_cr_table[output[PPC_CR_EQ_BIT]]));
   if (fprf)
      common_x64_or(emit, 32, PPCSTATE(fpscr), common_x64_imm32(PPC_CR_EQ << FPRF_SHIFT));

   continue1 = common_x64_j(emit, X64_JUMP_SHORT);

   common_x64_set_jump_target(emit, pNaN);
   common_x64_mov(
         emit, 64, common_x64_r(RSCRATCH), common_x64_imm64(ppc_cr_table[output[PPC_CR_SO_BIT]]));
   if (fprf)
      common_x64_or(emit, 32, PPCSTATE(fpscr), common_x64_imm32(PPC_CR_SO << FPRF_SHIFT));

   if (a != b)
   {
      continue2 = common_x64_j(emit, X64_JUMP_SHORT);

      common_x64_set_jump_target(emit, pGreater);
      common_x64_mov(emit, 64, common_x64_r(RSCRATCH),
            common_x64_imm64(ppc_cr_table[output[PPC_CR_GT_BIT]]));
      if (fprf)
         common_x64_or(emit, 32, PPCSTATE(fpscr), common_x64_imm32(PPC_CR_GT << FPRF_SHIFT));
      continue3 = common_x64_j(emit, X64_JUMP_SHORT);

      common_x64_set_jump_target(emit, pLesser);
      common_x64_mov(emit, 64, common_x64_r(RSCRATCH),
            common_x64_imm64(ppc_cr_table[output[PPC_CR_LT_BIT]]));
      if (fprf)
         common_x64_or(emit, 32, PPCSTATE(fpscr), common_x64_imm32(PPC_CR_LT << FPRF_SHIFT));
   }

   common_x64_set_jump_target(emit, continue1);
   if (a != b)
   {
      common_x64_set_jump_target(emit, continue2);
      common_x64_set_jump_target(emit, continue3);
   }

   common_x64_mov(emit, 64, PPCSTATE_CR(crf), common_x64_r(RSCRATCH));
   rc_unlock2(&Ra, &Rb);
}

void jit64_fcmpx(jit64_t *jit, UGeckoInstruction inst)
{
   JIT64_DISABLE(bJITFloatingPointOff);
   JIT64_FALLBACK_IF(jit->base.jo.fp_exceptions);

   jit64_float_compare(jit, inst, false);
}

void jit64_fctiwx(jit64_t *jit, UGeckoInstruction inst)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *fpr = &jit->fpr;
   int d = inst.RD;
   int b = inst.RB;
   rc_reg_t Rb, Rd;

   JIT64_DISABLE(bJITFloatingPointOff);
   JIT64_FALLBACK_IF(inst.Rc);
   JIT64_FALLBACK_IF(jit->base.jo.fp_exceptions);

   Rb = rc_use(fpr, b, RC_READ);
   Rd = rc_bind(fpr, d, RC_WRITE);
   rc_realize2(&Rb, &Rd);

   /* Intel uses 0x80000000 as a generic error code while PowerPC uses clamping:
    *
    * input       | output fctiw | output CVTPD2DQ
    * ------------+--------------+----------------
    * > +2^31 - 1 | 0x7fffffff   | 0x80000000
    * < -2^31     | 0x80000000   | 0x80000000
    * any NaN     | 0x80000000   | 0x80000000
    *
    * The upper 32 bits of the result are set to 0xfff80000,
    * except for -0.0 where they are set to 0xfff80001 (TODO). */

   common_x64_movapd_rm(emit, XMM0, JIT64_MCONST(e, half_qnan_and_s32_max));
   common_x64_minsd(emit, XMM0, rc_arg(&Rb));
   switch (inst.SUBOP10)
   {
      /* fctiwx */
      case 14:
         common_x64_cvtpd2dq(emit, XMM0, common_x64_r(XMM0));
         break;

      /* fctiwzx */
      case 15:
         common_x64_cvttpd2dq(emit, XMM0, common_x64_r(XMM0));
         break;
   }
   /* d[64+] must not be modified */
   common_x64_movsd_mr(emit, rc_arg(&Rd), XMM0);
   rc_unlock2(&Rb, &Rd);
}

void jit64_frspx(jit64_t *jit, UGeckoInstruction inst)
{
   jit_state_t *js = &jit->base.js;
   reg_cache_t *fpr = &jit->fpr;
   int b = inst.FB;
   int d = inst.FD;
   bool packed;
   rc_reg_t Rb, Rd;

   JIT64_DISABLE(bJITFloatingPointOff);
   JIT64_FALLBACK_IF(inst.Rc);
   JIT64_FALLBACK_IF(jit->base.jo.fp_exceptions);
   packed = (js->op->fprIsDuplicated & COMMON_BIT(b)) && !cpu_info.bAtom;

   Rb = rc_bind(fpr, b, RC_READ);
   Rd = rc_bind(fpr, d, RC_WRITE);
   rc_realize2(&Rb, &Rd);

   jit64_finalize_single_result(jit, rc_reg(&Rd), rc_arg(&Rb), packed, true);
   rc_unlock2(&Rb, &Rd);
}

void jit64_frsqrtex(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   reg_cache_t *fpr = &jit->fpr;
   int b = inst.FB;
   int d = inst.FD;
   rc_reg_t scratch_guard, Rb, Rd;

   JIT64_DISABLE(bJITFloatingPointOff);
   JIT64_FALLBACK_IF(inst.Rc);
   JIT64_FALLBACK_IF(jit->base.jo.fp_exceptions || jit->base.jo.div_by_zero_exceptions);

   scratch_guard = rc_scratch_xreg(gpr, RSCRATCH_EXTRA);
   Rb = rc_use(fpr, b, RC_READ);
   Rd = rc_bind(fpr, d, RC_WRITE);
   rc_realize3(&scratch_guard, &Rb, &Rd);

   common_x64_movapd_rm(emit, XMM0, rc_arg(&Rb));
   common_x64_call(emit, jit->base.routines->frsqrte);
   finalize_double_result(jit, rc_reg(&Rd), common_x64_r(XMM0));
   rc_unlock3(&scratch_guard, &Rb, &Rd);
}

void jit64_fresx(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   reg_cache_t *fpr = &jit->fpr;
   int b = inst.FB;
   int d = inst.FD;
   rc_reg_t scratch_guard, Rb, Rd;

   JIT64_DISABLE(bJITFloatingPointOff);
   JIT64_FALLBACK_IF(inst.Rc);
   JIT64_FALLBACK_IF(jit->base.jo.fp_exceptions || jit->base.jo.div_by_zero_exceptions);

   scratch_guard = rc_scratch_xreg(gpr, RSCRATCH_EXTRA);
   Rb = rc_use(fpr, b, RC_READ);
   Rd = rc_bind(fpr, d, RC_WRITE);
   rc_realize3(&scratch_guard, &Rb, &Rd);

   common_x64_movapd_rm(emit, XMM0, rc_arg(&Rb));
   common_x64_call(emit, jit->base.routines->fres);
   common_x64_movddup(emit, rc_reg(&Rd), common_x64_r(XMM0));
   set_fprf_if_needed(jit, common_x64_r(XMM0), true);
   rc_unlock3(&scratch_guard, &Rb, &Rd);
}
