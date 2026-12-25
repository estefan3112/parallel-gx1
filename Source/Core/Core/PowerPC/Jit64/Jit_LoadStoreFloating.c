/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/Jit64/Jit.h"

#include "Common/CPUDetect.h"
#include "Core/PowerPC/MMU.h"

/* TODO: Add peephole optimizations for multiple consecutive lfd/lfs/stfd/stfs since they are so
 * common, and pshufb could help a lot. */

void jit64_lfxxx(jit64_t *jit, UGeckoInstruction inst)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   reg_cache_t *fpr = &jit->fpr;
   bool indexed = inst.OPCD == 31;
   bool update = indexed ? !!(inst.SUBOP10 & 0x20) : !!(inst.OPCD & 1);
   bool single = indexed ? !(inst.SUBOP10 & 0x40) : !(inst.OPCD & 2);
   int d = inst.RD;
   int a = inst.RA;
   int b = inst.RB;
   s32 offset = 0;
   rc_reg_t addr;
   enum rc_mode Rd_mode = !single ? RC_READWRITE : RC_WRITE;
   rc_reg_t Rd;
   u32 registersInUse;

   JIT64_DISABLE(bJITLoadStoreFloatingOff);
   update &= indexed || (inst.SIMM_16 != 0);

   JIT64_FALLBACK_IF(!indexed && !a);

   addr = rc_bind(gpr, a, update ? RC_READWRITE : RC_READ);
   rc_realize(&addr);

   if (update && jit->base.jo.memcheck)
   {
      common_x64_mov(emit, 32, common_x64_r(RSCRATCH2), rc_arg(&addr));
      rc_unlock(&addr);
      addr = rc_xreg(RSCRATCH2);
   }
   if (indexed)
   {
      rc_reg_t Rb = rc_use(gpr, b, RC_READ);

      rc_realize(&Rb);
      if (update)
      {
         common_x64_add(emit, 32, rc_arg(&addr), rc_arg(&Rb));
      }
      else
      {
         common_x64_mov_sum(
               emit, 32, RSCRATCH2, a ? rc_arg(&addr) : common_x64_imm32(0), rc_arg(&Rb));
         rc_unlock(&addr);
         addr = rc_xreg(RSCRATCH2);
      }
      rc_unlock(&Rb);
   }
   else
   {
      if (update)
         common_x64_add(emit, 32, rc_arg(&addr), common_x64_imm32((s32)(s16)inst.SIMM_16));
      else
         offset = (s16)inst.SIMM_16;
   }

   Rd = jit->base.jo.memcheck && single ? rc_revertable_bind(fpr, d, Rd_mode)
                                        : rc_bind(fpr, d, Rd_mode);
   rc_realize(&Rd);
   registersInUse = jit64_caller_saved_registers_in_use(jit, 0);
   if (update && jit->base.jo.memcheck)
      registersInUse |= COMMON_BIT(RSCRATCH2);
   jit64_safe_load_to_reg(
         e, RSCRATCH, rc_arg(&addr), single ? 32 : 64, offset, registersInUse, false, 0);

   if (single)
   {
      jit64_convert_single_to_double(e, rc_reg(&Rd), RSCRATCH, true);
   }
   else
   {
      common_x64_movq_xmm_rm(emit, XMM0, common_x64_r(RSCRATCH));
      common_x64_movsd_rm(emit, rc_reg(&Rd), common_x64_r(XMM0));
   }
   if (update && jit->base.jo.memcheck)
   {
      rc_reg_t Ra = rc_bind(gpr, a, RC_WRITE);

      rc_realize(&Ra);
      common_x64_mov(emit, 32, rc_arg(&Ra), rc_arg(&addr));
      rc_unlock(&Ra);
   }
   rc_unlock2(&addr, &Rd);
}

void jit64_stfxxx(jit64_t *jit, UGeckoInstruction inst)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   reg_cache_t *gpr = &jit->gpr;
   reg_cache_t *fpr = &jit->fpr;
   bool indexed = inst.OPCD == 31;
   bool update = indexed ? !!(inst.SUBOP10 & 0x20) : !!(inst.OPCD & 1);
   bool single = indexed ? !(inst.SUBOP10 & 0x40) : !(inst.OPCD & 2);
   int s = inst.RS;
   int a = inst.RA;
   int b = inst.RB;
   s32 imm = (s16)inst.SIMM_16;
   int accessSize = single ? 32 : 64;
   s32 offset = 0;
   rc_reg_t base;
   u32 registersInUse;

   JIT64_DISABLE(bJITLoadStoreFloatingOff);
   update &= indexed || (inst.SIMM_16 != 0);

   JIT64_FALLBACK_IF(update && jit->base.jo.memcheck && indexed && a == b);

   if (single)
   {
      if ((js->fpr_is_store_safe & COMMON_BIT(s)) && (js->op->fprIsSingle & COMMON_BIT(s)))
      {
         rc_reg_t Rs = rc_use(fpr, s, RC_READ);

         rc_realize(&Rs);
         common_x64_cvtsd2ss(emit, XMM0, rc_arg(&Rs));
         common_x64_movd_xmm_mr(emit, common_x64_r(RSCRATCH), XMM0);
         rc_unlock(&Rs);
      }
      else
      {
         rc_reg_t Rs = rc_bind(fpr, s, RC_READ);

         rc_realize(&Rs);
         common_x64_movapd_rm(emit, XMM0, rc_arg(&Rs));
         common_x64_call(emit, jit->base.routines->cdts);
         rc_unlock(&Rs);
      }
   }
   else
   {
      rc_reg_t Rs = rc_use(fpr, s, RC_READ);

      rc_realize(&Rs);
      if (rc_is_simple_reg(&Rs))
         common_x64_movq_xmm_mr(emit, common_x64_r(RSCRATCH), rc_reg(&Rs));
      else
         common_x64_mov(emit, 64, common_x64_r(RSCRATCH), rc_arg(&Rs));
      rc_unlock(&Rs);
   }

   if (!indexed && (!a || rc_preg_is_imm(gpr, a)))
   {
      u32 addr = (a ? rc_preg_imm32(gpr, a) : 0) + imm;
      bool exception = jit64_write_to_const_address(e, accessSize, common_x64_r(RSCRATCH), addr,
            jit64_caller_saved_registers_in_use(jit, 0), update);

      if (update)
      {
         if (!jit->base.jo.memcheck || !exception)
         {
            rc_set_imm32(gpr, a, addr, true);
         }
         else
         {
            rc_reg_t Ra = rc_revertable_bind(gpr, a, RC_WRITE);

            rc_realize(&Ra);
            jit64_memory_exception_check(e);
            common_x64_mov(emit, 32, rc_arg(&Ra), common_x64_imm32(addr));
            rc_unlock(&Ra);
         }
      }
      return;
   }

   base = update ? rc_bind(gpr, a, RC_READWRITE) : rc_use(gpr, a, RC_READ);
   rc_realize(&base);
   if (indexed)
   {
      rc_reg_t Rb = rc_use(gpr, b, RC_READ);

      rc_realize(&Rb);
      common_x64_mov_sum(emit, 32, RSCRATCH2, a ? rc_arg(&base) : common_x64_imm32(0), rc_arg(&Rb));
      rc_unlock(&Rb);
   }
   else
   {
      if (update)
      {
         common_x64_mov_sum(emit, 32, RSCRATCH2, rc_arg(&base), common_x64_imm32(imm));
      }
      else
      {
         offset = imm;
         common_x64_mov(emit, 32, common_x64_r(RSCRATCH2), rc_arg(&base));
      }
   }

   registersInUse = jit64_caller_saved_registers_in_use(jit, 0);
   /* We need to save the (usually scratch) address register for the update. */
   if (update)
      registersInUse |= COMMON_BIT(RSCRATCH2);

   jit64_safe_write_reg_to_reg(
         e, common_x64_r(RSCRATCH), RSCRATCH2, accessSize, offset, registersInUse, 0);

   if (update)
      common_x64_mov(emit, 32, rc_arg(&base), common_x64_r(RSCRATCH2));
   rc_unlock(&base);
}

/* This one is a little bit weird; it stores the low 32 bits of a double without converting it */
void jit64_stfiwx(jit64_t *jit, UGeckoInstruction inst)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   reg_cache_t *fpr = &jit->fpr;
   int s = inst.RS;
   int a = inst.RA;
   int b = inst.RB;
   rc_reg_t Ra, Rb, Rs;

   JIT64_DISABLE(bJITLoadStoreFloatingOff);

   Ra = a ? rc_use(gpr, a, RC_READ) : rc_imm(0);
   Rb = rc_use(gpr, b, RC_READ);
   Rs = rc_use(fpr, s, RC_READ);
   rc_realize3(&Ra, &Rb, &Rs);

   common_x64_mov_sum(emit, 32, RSCRATCH2, rc_arg(&Ra), rc_arg(&Rb));

   if (rc_is_simple_reg(&Rs))
      common_x64_movd_xmm_mr(emit, common_x64_r(RSCRATCH), rc_reg(&Rs));
   else
      common_x64_mov(emit, 32, common_x64_r(RSCRATCH), rc_arg(&Rs));
   jit64_safe_write_reg_to_reg(e, common_x64_r(RSCRATCH), RSCRATCH2, 32, 0,
         jit64_caller_saved_registers_in_use(jit, 0), 0);
   rc_unlock3(&Ra, &Rb, &Rs);
}
