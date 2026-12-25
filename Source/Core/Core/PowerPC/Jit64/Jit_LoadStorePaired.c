/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/Jit64/Jit.h"

#include "Common/CPUDetect.h"
#include "Core/PowerPC/Jit64Common/Jit64AsmCommon.h"

/* The big problem is likely instructions that set the quantizers in the same block.
 * We will have to break block after quantizers are written to. */
void jit64_psq_stxx(jit64_t *jit, UGeckoInstruction inst)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   reg_cache_t *gpr = &jit->gpr;
   reg_cache_t *fpr = &jit->fpr;
   s32 offset = inst.SIMM_12;
   bool indexed = inst.OPCD == 4;
   bool update = (inst.OPCD == 61 && offset) || (inst.OPCD == 4 && !!(inst.SUBOP6 & 32));
   int a = inst.RA;
   int b = indexed ? inst.RB : a;
   int s = inst.FS;
   int i = indexed ? inst.Ix : inst.I;
   int w = indexed ? inst.Wx : inst.W;
   rc_reg_t scratch_guard, Ra, Rb, Rs;
   bool gqrIsConstant;

   JIT64_DISABLE(bJITLoadStorePairedOff);

   /* For performance, the AsmCommon routines assume address translation is on. */
   JIT64_FALLBACK_IF(!(jit->base.m_ppc_state->feature_flags & FEATURE_FLAG_MSR_DR));

   JIT64_FALLBACK_IF(!a);

   scratch_guard = rc_scratch_xreg(gpr, RSCRATCH_EXTRA);
   Ra = update ? rc_bind(gpr, a, RC_READWRITE) : rc_use(gpr, a, RC_READ);
   Rb = indexed ? rc_use(gpr, b, RC_READ) : rc_imm((u32)offset);
   Rs = rc_use(fpr, s, RC_READ);
   rc_realize4(&scratch_guard, &Ra, &Rb, &Rs);

   common_x64_mov_sum(emit, 32, RSCRATCH_EXTRA, rc_arg(&Ra), rc_arg(&Rb));

   /* In memcheck mode, don't update the address until the exception check */
   if (update && !jit->base.jo.memcheck)
      common_x64_mov(emit, 32, rc_arg(&Ra), common_x64_r(RSCRATCH_EXTRA));

   if (w)
      common_x64_cvtsd2ss(emit, XMM0, rc_arg(&Rs));
   /* one */
   else
      common_x64_cvtpd2ps(emit, XMM0, rc_arg(&Rs));
   /* pair */

   gqrIsConstant = (js->constantGqrValid & COMMON_BIT(i)) != 0;
   if (gqrIsConstant)
   {
      const u32 gqrValue = js->constantGqr[i] & 0xffff;
      int type = gqrValue & 0x7;

      /* Paired stores (other than w/type zero) don't yield any real change in
       * performance right now, but if we can improve fastmem support this might change */
      if (gqrValue == 0)
      {
         if (w)
            jit64_gen_quantized_store(e, true, (EQuantizeType)(type), (gqrValue & 0x3F00) >> 8);
         else
            jit64_gen_quantized_store(e, false, (EQuantizeType)(type), (gqrValue & 0x3F00) >> 8);
      }
      else
      {
         jit64_flush_pc(e);

         /* We know what GQR is here, so we can load RSCRATCH2 and call into the store method
          * directly
          * with just the scale bits. */
         common_x64_mov(emit, 32, common_x64_r(RSCRATCH2), common_x64_imm32(gqrValue & 0x3F00));

         if (w)
            common_x64_call(emit, jit->base.routines->single_store_quantized[type]);
         else
            common_x64_call(emit, jit->base.routines->paired_store_quantized[type]);
      }
   }
   else
   {
      jit64_flush_pc(e);

      /* Some games (e.g. Dirt 2) incorrectly set the unused bits which breaks the lookup table
       * code.
       * Hence, we need to mask out the unused bits. The layout of the GQR register is
       * UU[SCALE]UUUUU[TYPE] where SCALE is 6 bits and TYPE is 3 bits, so we have to AND with
       * 0b0011111100000111, or 0x3F07. */
      common_x64_mov(emit, 32, common_x64_r(RSCRATCH2), common_x64_imm32(0x3F07));
      common_x64_and(emit, 32, common_x64_r(RSCRATCH2), PPCSTATE_SPR(SPR_GQR0 + i));
      common_x64_lea(emit, 64, RSCRATCH,
            common_x64_m(w ? jit->base.routines->single_store_quantized
                           : jit->base.routines->paired_store_quantized));
      /* 8-bit operations do not zero upper 32-bits of 64-bit registers.
       * Here we know that RSCRATCH's least significant byte is zero. */
      common_x64_or(emit, 8, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH2));
      common_x64_shl(emit, 8, common_x64_r(RSCRATCH), common_x64_imm8(3));
      common_x64_callptr(emit, common_x64_mat_r(RSCRATCH));
   }

   if (update && jit->base.jo.memcheck)
   {
      common_x64_add(emit, 32, rc_arg(&Ra), rc_arg(&Rb));
   }
   rc_unlock4(&scratch_guard, &Ra, &Rb, &Rs);
}

void jit64_psq_lxx(jit64_t *jit, UGeckoInstruction inst)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   reg_cache_t *gpr = &jit->gpr;
   reg_cache_t *fpr = &jit->fpr;
   s32 offset = inst.SIMM_12;
   bool indexed = inst.OPCD == 4;
   bool update = (inst.OPCD == 57 && offset) || (inst.OPCD == 4 && !!(inst.SUBOP6 & 32));
   int a = inst.RA;
   int b = indexed ? inst.RB : a;
   int s = inst.FS;
   int i = indexed ? inst.Ix : inst.I;
   int w = indexed ? inst.Wx : inst.W;
   rc_reg_t scratch_guard, Ra, Rb, Rs;
   bool gqrIsConstant;

   JIT64_DISABLE(bJITLoadStorePairedOff);

   /* For performance, the AsmCommon routines assume address translation is on. */
   JIT64_FALLBACK_IF(!(jit->base.m_ppc_state->feature_flags & FEATURE_FLAG_MSR_DR));

   JIT64_FALLBACK_IF(!a);

   scratch_guard = rc_scratch_xreg(gpr, RSCRATCH_EXTRA);
   Ra = rc_bind(gpr, a, update ? RC_READWRITE : RC_READ);
   Rb = indexed ? rc_use(gpr, b, RC_READ) : rc_imm((u32)offset);
   Rs = rc_bind(fpr, s, RC_WRITE);
   rc_realize4(&scratch_guard, &Ra, &Rb, &Rs);

   common_x64_mov_sum(emit, 32, RSCRATCH_EXTRA, rc_arg(&Ra), rc_arg(&Rb));

   /* In memcheck mode, don't update the address until the exception check */
   if (update && !jit->base.jo.memcheck)
      common_x64_mov(emit, 32, rc_arg(&Ra), common_x64_r(RSCRATCH_EXTRA));

   gqrIsConstant = (js->constantGqrValid & COMMON_BIT(i)) != 0;
   if (gqrIsConstant)
   {
      const u32 gqrValue = js->constantGqr[i] >> 16;

      jit64_gen_quantized_load(
            e, w == 1, (EQuantizeType)(gqrValue & 0x7), (gqrValue & 0x3F00) >> 8);
   }
   else
   {
      x64_oparg_t gqr;

      jit64_flush_pc(e);

      /* Get the high part of the GQR register */
      gqr = PPCSTATE_SPR(SPR_GQR0 + i);
      common_x64_oparg_add_mem_offset(&gqr, 2);
      common_x64_mov(emit, 32, common_x64_r(RSCRATCH2), common_x64_imm32(0x3F07));
      common_x64_and(emit, 32, common_x64_r(RSCRATCH2), gqr);
      common_x64_lea(emit, 64, RSCRATCH,
            common_x64_m(w ? jit->base.routines->single_load_quantized
                           : jit->base.routines->paired_load_quantized));
      /* 8-bit operations do not zero upper 32-bits of 64-bit registers.
       * Here we know that RSCRATCH's least significant byte is zero. */
      common_x64_or(emit, 8, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH2));
      common_x64_shl(emit, 8, common_x64_r(RSCRATCH), common_x64_imm8(3));
      common_x64_callptr(emit, common_x64_mat_r(RSCRATCH));
   }

   common_x64_cvtps2pd(emit, rc_reg(&Rs), common_x64_r(XMM0));
   if (update && jit->base.jo.memcheck)
   {
      common_x64_add(emit, 32, rc_arg(&Ra), rc_arg(&Rb));
   }
   rc_unlock4(&scratch_guard, &Ra, &Rb, &Rs);
}
