/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/Jit64/Jit.h"

void jit64_ps_mr(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *fpr = &jit->fpr;
   int d = inst.FD;
   int b = inst.FB;
   rc_reg_t Rb, Rd;

   JIT64_DISABLE(bJITPairedOff);
   JIT64_FALLBACK_IF(inst.Rc);

   if (d == b)
      return;

   Rb = rc_use(fpr, b, RC_READ);
   Rd = rc_bind(fpr, d, RC_WRITE);
   rc_realize2(&Rb, &Rd);
   common_x64_movapd_rm(emit, rc_reg(&Rd), rc_arg(&Rb));
   rc_unlock2(&Rb, &Rd);
}

void jit64_ps_sum(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *fpr = &jit->fpr;
   int d = inst.FD;
   int a = inst.FA;
   int b = inst.FB;
   int c = inst.FC;
   rc_reg_t Ra, Rb, Rc, Rd;
   X64Reg tmp = XMM1;

   JIT64_DISABLE(bJITPairedOff);
   JIT64_FALLBACK_IF(inst.Rc);
   JIT64_FALLBACK_IF(jit->base.jo.fp_exceptions);

   Ra = rc_use(fpr, a, RC_READ);
   Rb = rc_use(fpr, b, RC_READ);
   Rc = rc_use(fpr, c, RC_READ);
   Rd = rc_bind(fpr, d, RC_WRITE);
   rc_realize4(&Ra, &Rb, &Rc, &Rd);

   common_x64_movddup(emit, tmp, rc_arg(&Ra)); /* {a.ps0, a.ps0} */
   common_x64_addpd(emit, tmp, rc_arg(&Rb));   /* {a.ps0 + b.ps0, a.ps0 + b.ps1} */
   switch (inst.SUBOP5)
   {
      case 10:
         /* ps_sum0: {a.ps0 + b.ps1, c.ps1} */
         common_x64_unpckhpd(emit, tmp, rc_arg(&Rc));
         break;
      case 11:
         /* ps_sum1: {c.ps0, a.ps0 + b.ps1} */
         if (rc_is_simple_reg(&Rc))
            common_x64_movsd_rm(emit, tmp, rc_arg(&Rc));
         else
            common_x64_movlpd_rm(emit, tmp, rc_arg(&Rc));
         break;
      default:
         JIT64_REPORT("ps_sum WTF!!!", inst.hex);
   }
   /* We're intentionally not calling jit64_handle_nans here.
    * For addition and subtraction specifically, x86's NaN behavior matches PPC's. */
   jit64_finalize_single_result(jit, rc_reg(&Rd), common_x64_r(tmp), true, false);
   rc_unlock4(&Ra, &Rb, &Rc, &Rd);
}

void jit64_ps_muls(jit64_t *jit, UGeckoInstruction inst)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   reg_cache_t *fpr = &jit->fpr;
   int d = inst.FD;
   int a = inst.FA;
   int c = inst.FC;
   bool round_input;
   rc_reg_t Ra, Rc, Rd, Rc_duplicated;

   JIT64_DISABLE(bJITPairedOff);
   JIT64_FALLBACK_IF(inst.Rc);
   JIT64_FALLBACK_IF(jit->base.jo.fp_exceptions);

   round_input = !(js->op->fprIsSingle & COMMON_BIT(c));

   Ra = rc_use(fpr, a, RC_READ);
   Rc = rc_use(fpr, c, RC_READ);
   Rd = rc_bind(fpr, d, RC_WRITE);
   Rc_duplicated = jit->base.m_accurate_nans ? rc_scratch(fpr) : rc_scratch_xreg(fpr, XMM1);
   rc_realize4(&Ra, &Rc, &Rd, &Rc_duplicated);

   switch (inst.SUBOP5)
   {
      case 12:
         /* ps_muls0 */
         common_x64_movddup(emit, rc_reg(&Rc_duplicated), rc_arg(&Rc));
         break;
      case 13:
         /* ps_muls1 */
         jit64_avx_op_imm(e, common_x64_vshufpd, common_x64_shufpd, rc_reg(&Rc_duplicated),
               rc_arg(&Rc), rc_arg(&Rc), 3, XMM0);
         break;
      default:
         JIT64_REPORT("ps_muls WTF!!!", inst.hex);
   }

   if (round_input)
      jit64_force_25_bit_precision(e, XMM1, common_x64_r(rc_reg(&Rc_duplicated)), XMM0);
   else if (XMM1 != rc_reg(&Rc_duplicated))
      common_x64_movapd_rm(emit, XMM1, rc_arg(&Rc_duplicated));
   common_x64_mulpd(emit, XMM1, rc_arg(&Ra));

   if (jit->base.m_accurate_nans)
   {
      const x64_oparg_t a_arg = rc_arg(&Ra);
      const x64_oparg_t c_arg = rc_arg(&Rc_duplicated);
      const x64_fixup_branch_t handled_nans =
            jit64_handle_nans(jit, inst, XMM1, XMM0, &a_arg, NULL, &c_arg);

      common_x64_set_jump_target(emit, handled_nans);
   }

   jit64_finalize_single_result(jit, rc_reg(&Rd), common_x64_r(XMM1), true, false);
   rc_unlock4(&Ra, &Rc, &Rd, &Rc_duplicated);
}

void jit64_ps_mergexx(jit64_t *jit, UGeckoInstruction inst)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *fpr = &jit->fpr;
   int d = inst.FD;
   int a = inst.FA;
   int b = inst.FB;
   rc_reg_t Ra, Rb, Rd;

   JIT64_DISABLE(bJITPairedOff);
   JIT64_FALLBACK_IF(inst.Rc);

   Ra = rc_use(fpr, a, RC_READ);
   Rb = rc_use(fpr, b, RC_READ);
   Rd = rc_bind(fpr, d, RC_WRITE);
   rc_realize3(&Ra, &Rb, &Rd);

   switch (inst.SUBOP10)
   {
      case 528:
         jit64_avx_op(e, 0x66, 0x14 /* UNPCKLPD */, rc_reg(&Rd), rc_arg(&Ra), rc_arg(&Rb), true,
               false, XMM0);
         break; /* 00 */
      case 560:
         if (d != b)
            jit64_avx_op_imm(e, common_x64_vshufpd, common_x64_shufpd, rc_reg(&Rd), rc_arg(&Ra),
                  rc_arg(&Rb), 2, XMM0);
         else if (rc_is_simple_reg(&Ra))
            common_x64_movsd_rm(emit, rc_reg(&Rd), rc_arg(&Ra));
         else
            common_x64_movlpd_rm(emit, rc_reg(&Rd), rc_arg(&Ra));
         break; /* 01 */
      case 592:
         jit64_avx_op_imm(e, common_x64_vshufpd, common_x64_shufpd, rc_reg(&Rd), rc_arg(&Ra),
               rc_arg(&Rb), 1, XMM0);
         break; /* 10 */
      case 624:
         jit64_avx_op(e, 0x66, 0x15 /* UNPCKHPD */, rc_reg(&Rd), rc_arg(&Ra), rc_arg(&Rb), true,
               false, XMM0);
         break; /* 11 */
      default:
         JIT64_REPORT("ps_merge - invalid op", inst.hex);
   }
   rc_unlock3(&Ra, &Rb, &Rd);
}

void jit64_ps_rsqrte(jit64_t *jit, UGeckoInstruction inst)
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
   Rb = rc_bind(fpr, b, RC_READ);
   Rd = rc_bind(fpr, d, RC_WRITE);
   rc_realize3(&scratch_guard, &Rb, &Rd);

   common_x64_movsd_rm(emit, XMM0, rc_arg(&Rb));
   common_x64_call(emit, jit->base.routines->frsqrte);
   common_x64_movsd_mr(emit, rc_arg(&Rd), XMM0);

   common_x64_movhlps(emit, XMM0, rc_reg(&Rb));
   common_x64_call(emit, jit->base.routines->frsqrte);
   common_x64_movlhps(emit, rc_reg(&Rd), XMM0);

   jit64_finalize_single_result(jit, rc_reg(&Rd), rc_arg(&Rd), true, false);
   rc_unlock3(&scratch_guard, &Rb, &Rd);
}

void jit64_ps_res(jit64_t *jit, UGeckoInstruction inst)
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
   Rb = rc_bind(fpr, b, RC_READ);
   Rd = rc_bind(fpr, d, RC_WRITE);
   rc_realize3(&scratch_guard, &Rb, &Rd);

   common_x64_movsd_rm(emit, XMM0, rc_arg(&Rb));
   common_x64_call(emit, jit->base.routines->fres);
   common_x64_movsd_mr(emit, rc_arg(&Rd), XMM0);

   common_x64_movhlps(emit, XMM0, rc_reg(&Rb));
   common_x64_call(emit, jit->base.routines->fres);
   common_x64_movlhps(emit, rc_reg(&Rd), XMM0);

   jit64_finalize_single_result(jit, rc_reg(&Rd), rc_arg(&Rd), true, false);
   rc_unlock3(&scratch_guard, &Rb, &Rd);
}

void jit64_ps_cmpxx(jit64_t *jit, UGeckoInstruction inst)
{
   JIT64_DISABLE(bJITFloatingPointOff);
   JIT64_FALLBACK_IF(jit->base.jo.fp_exceptions);

   jit64_float_compare(jit, inst, !!(inst.SUBOP10 & 64));
}
