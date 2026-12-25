/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/JitArm64/Jit.h"

#include "Core/PowerPC/MMU.h"

void jit_arm64_lfxx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   u32 a = inst.RA;
   u32 b = inst.RB;
   s32 offset = inst.SIMM_16;
   u32 flags = BACKPATCH_FLAG_LOAD | BACKPATCH_FLAG_FLOAT;
   bool update = false;
   s32 offset_reg = -1;
   u32 imm_addr = 0;
   bool is_immediate = false;
   enum arm64_fpr_type type;
   ARM64Reg VD;
   ARM64Reg addr_reg = ARM64_REG_W1;
   ARM64Reg XA;
   bool early_update;
   u32 regs_in_use, fprs_in_use;
   ARM64Reg VD_again;

   JIT_ARM64_DISABLE(bJITLoadStoreFloatingOff);

   switch (inst.OPCD)
   {
      case 31:
         switch (inst.SUBOP10)
         {
            case 567: /* lfsux */
               flags |= BACKPATCH_FLAG_SIZE_32;
               update = true;
               offset_reg = b;
               break;
            case 535: /* lfsx */
               flags |= BACKPATCH_FLAG_SIZE_32;
               offset_reg = b;
               break;
            case 631: /* lfdux */
               flags |= BACKPATCH_FLAG_SIZE_64;
               update = true;
               offset_reg = b;
               break;
            case 599: /* lfdx */
               flags |= BACKPATCH_FLAG_SIZE_64;
               offset_reg = b;
               break;
         }
         break;
      case 49: /* lfsu */
         flags |= BACKPATCH_FLAG_SIZE_32;
         update = true;
         break;
      case 48: /* lfs */
         flags |= BACKPATCH_FLAG_SIZE_32;
         break;
      case 51: /* lfdu */
         flags |= BACKPATCH_FLAG_SIZE_64;
         update = true;
         break;
      case 50: /* lfd */
         flags |= BACKPATCH_FLAG_SIZE_64;
         break;
   }

   type =
         (flags & BACKPATCH_FLAG_SIZE_64) != 0 ? ARM64_FPR_LOWER_PAIR : ARM64_FPR_DUPLICATED_SINGLE;

   arm64_rc_lock(gpr, COMMON_BIT(1) | COMMON_BIT(30));
   arm64_rc_lock(fpr, COMMON_BIT(0));
   if (jit->base.jo.memcheck || !jit->base.jo.fastmem)
      arm64_rc_lock(gpr, COMMON_BIT(0));

   VD = arm64_fpr_rw(fpr, inst.FD, type, false);

   if (update)
   {
      /* Always uses RA */
      if (arm64_gpr_is_imm(gpr, a) && offset_reg == -1)
      {
         is_immediate = true;
         imm_addr = offset + arm64_gpr_imm(gpr, a);
      }
      else if (arm64_gpr_is_imm(gpr, a) && offset_reg != -1 && arm64_gpr_is_imm(gpr, offset_reg))
      {
         is_immediate = true;
         imm_addr = arm64_gpr_imm(gpr, a) + arm64_gpr_imm(gpr, offset_reg);
      }
      else
      {
         if (offset_reg == -1)
         {
            common_arm64_addi2r(emit, addr_reg, arm64_gpr_r(gpr, a), offset, addr_reg);
         }
         else
         {
            common_arm64_add(emit, addr_reg, arm64_gpr_r(gpr, offset_reg), arm64_gpr_r(gpr, a));
         }
      }
   }
   else
   {
      if (offset_reg == -1)
      {
         if (a && arm64_gpr_is_imm(gpr, a))
         {
            is_immediate = true;
            imm_addr = arm64_gpr_imm(gpr, a) + offset;
         }
         else if (a)
         {
            common_arm64_addi2r(emit, addr_reg, arm64_gpr_r(gpr, a), offset, addr_reg);
         }
         else
         {
            is_immediate = true;
            imm_addr = offset;
         }
      }
      else
      {
         if (a && arm64_gpr_is_imm(gpr, a) && arm64_gpr_is_imm(gpr, offset_reg))
         {
            is_immediate = true;
            imm_addr = arm64_gpr_imm(gpr, a) + arm64_gpr_imm(gpr, offset_reg);
         }
         else if (!a && arm64_gpr_is_imm(gpr, offset_reg))
         {
            is_immediate = true;
            imm_addr = arm64_gpr_imm(gpr, offset_reg);
         }
         else if (a)
         {
            common_arm64_add(emit, addr_reg, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, offset_reg));
         }
         else
         {
            common_arm64_mov(emit, addr_reg, arm64_gpr_r(gpr, offset_reg));
         }
      }
   }

   XA = common_arm64_encode_reg_to_64(addr_reg);

   if (is_immediate)
      common_arm64_movi2r(emit, XA, imm_addr);

   early_update = !jit->base.jo.memcheck;
   if (update && early_update)
   {
      arm64_gpr_bind(gpr, a, false, true);
      common_arm64_mov(emit, arm64_gpr_r(gpr, a), addr_reg);
   }

   regs_in_use = arm64_rc_caller_saved_used(gpr);
   fprs_in_use = arm64_rc_caller_saved_used(fpr);
   if (!update || early_update)
      regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W1));
   if (jit->base.jo.memcheck || !jit->base.jo.fastmem)
      regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W0));
   fprs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_Q0));
   if (!jit->base.jo.memcheck)
      fprs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(VD));

   if (is_immediate
         && mmu_is_optimizable_ram_address(jit->base.m_mmu, imm_addr, backpatch_flag_size(flags)))
   {
      jit_arm64_emit_backpatch_routine(
            jit, flags, ARM64_ACCESS_ALWAYS_FAST, VD, XA, regs_in_use, fprs_in_use, false);
   }
   else
   {
      jit_arm64_emit_backpatch_routine(
            jit, flags, ARM64_ACCESS_AUTO, VD, XA, regs_in_use, fprs_in_use, false);
   }

   VD_again = arm64_fpr_rw(fpr, inst.FD, type, true);
   JIT_ARM64_ASSERT(VD == VD_again);

   if (update && !early_update)
   {
      arm64_gpr_bind(gpr, a, false, true);
      common_arm64_mov(emit, arm64_gpr_r(gpr, a), addr_reg);
   }

   arm64_rc_unlock(gpr, COMMON_BIT(1) | COMMON_BIT(30));
   arm64_rc_unlock(fpr, COMMON_BIT(0));
   if (jit->base.jo.memcheck || !jit->base.jo.fastmem)
      arm64_rc_unlock(gpr, COMMON_BIT(0));
}

void jit_arm64_stfxx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   u32 a = inst.RA;
   u32 b = inst.RB;
   bool want_single = false;
   s32 offset = inst.SIMM_16;
   u32 flags = BACKPATCH_FLAG_STORE | BACKPATCH_FLAG_FLOAT;
   bool update = false;
   s32 offset_reg = -1;
   u32 imm_addr = 0;
   bool is_immediate = false;
   bool have_single;
   ARM64Reg V0;
   bool convert;
   ARM64Reg addr_reg = ARM64_REG_W2;
   ARM64Reg XA;
   bool addr_reg_set, early_update;
   u32 regs_in_use, fprs_in_use;

   JIT_ARM64_DISABLE(bJITLoadStoreFloatingOff);

   switch (inst.OPCD)
   {
      case 31:
         switch (inst.SUBOP10)
         {
            case 663: /* stfsx */
               want_single = true;
               flags |= BACKPATCH_FLAG_SIZE_32;
               offset_reg = b;
               break;
            case 695: /* stfsux */
               want_single = true;
               flags |= BACKPATCH_FLAG_SIZE_32;
               update = true;
               offset_reg = b;
               break;
            case 727: /* stfdx */
               flags |= BACKPATCH_FLAG_SIZE_64;
               offset_reg = b;
               break;
            case 759: /* stfdux */
               flags |= BACKPATCH_FLAG_SIZE_64;
               update = true;
               offset_reg = b;
               break;
            case 983: /* stfiwx */
               /* This instruction writes the lower 32 bits of a double. want_single must be false
                * */
               flags |= BACKPATCH_FLAG_SIZE_32;
               offset_reg = b;
               break;
         }
         break;
      case 53: /* stfsu */
         want_single = true;
         flags |= BACKPATCH_FLAG_SIZE_32;
         update = true;
         break;
      case 52: /* stfs */
         want_single = true;
         flags |= BACKPATCH_FLAG_SIZE_32;
         break;
      case 55: /* stfdu */
         flags |= BACKPATCH_FLAG_SIZE_64;
         update = true;
         break;
      case 54: /* stfd */
         flags |= BACKPATCH_FLAG_SIZE_64;
         break;
   }

   arm64_rc_lock(fpr, COMMON_BIT(0));

   have_single = arm64_fpr_is_single(fpr, inst.FS, true);

   V0 = arm64_fpr_r(fpr, inst.FS,
         want_single && have_single ? ARM64_FPR_LOWER_PAIR_SINGLE : ARM64_FPR_LOWER_PAIR);

   convert = want_single && !have_single;
   if (convert)
   {
      ARM64Reg single_reg = arm64_rc_get_reg(fpr);

      jit_arm64_convert_double_to_single_lower(jit, inst.FS, single_reg, V0);
      V0 = single_reg;
   }

   arm64_rc_lock(gpr, COMMON_BIT(1) | COMMON_BIT(2) | COMMON_BIT(30));
   if (!jit->base.jo.fastmem)
      arm64_rc_lock(gpr, COMMON_BIT(0));

   if (update)
   {
      /* Always uses RA */
      if (arm64_gpr_is_imm(gpr, a) && offset_reg == -1)
      {
         is_immediate = true;
         imm_addr = offset + arm64_gpr_imm(gpr, a);
      }
      else if (arm64_gpr_is_imm(gpr, a) && offset_reg != -1 && arm64_gpr_is_imm(gpr, offset_reg))
      {
         is_immediate = true;
         imm_addr = arm64_gpr_imm(gpr, a) + arm64_gpr_imm(gpr, offset_reg);
      }
      else
      {
         if (offset_reg == -1)
         {
            common_arm64_addi2r(emit, addr_reg, arm64_gpr_r(gpr, a), offset, addr_reg);
         }
         else
         {
            common_arm64_add(emit, addr_reg, arm64_gpr_r(gpr, offset_reg), arm64_gpr_r(gpr, a));
         }
      }
   }
   else
   {
      if (offset_reg == -1)
      {
         if (a && arm64_gpr_is_imm(gpr, a))
         {
            is_immediate = true;
            imm_addr = arm64_gpr_imm(gpr, a) + offset;
         }
         else if (a)
         {
            common_arm64_addi2r(emit, addr_reg, arm64_gpr_r(gpr, a), offset, addr_reg);
         }
         else
         {
            is_immediate = true;
            imm_addr = offset;
         }
      }
      else
      {
         if (a && arm64_gpr_is_imm(gpr, a) && arm64_gpr_is_imm(gpr, offset_reg))
         {
            is_immediate = true;
            imm_addr = arm64_gpr_imm(gpr, a) + arm64_gpr_imm(gpr, offset_reg);
         }
         else if (!a && arm64_gpr_is_imm(gpr, offset_reg))
         {
            is_immediate = true;
            imm_addr = arm64_gpr_imm(gpr, offset_reg);
         }
         else if (a)
         {
            common_arm64_add(emit, addr_reg, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, offset_reg));
         }
         else
         {
            common_arm64_mov(emit, addr_reg, arm64_gpr_r(gpr, offset_reg));
         }
      }
   }

   XA = common_arm64_encode_reg_to_64(addr_reg);

   addr_reg_set = !is_immediate;

   early_update = !jit->base.jo.memcheck;
   if (update && early_update)
   {
      arm64_gpr_bind(gpr, a, false, true);
      if (!addr_reg_set)
         common_arm64_movi2r(emit, XA, imm_addr);
      common_arm64_mov(emit, arm64_gpr_r(gpr, a), addr_reg);
   }

   regs_in_use = arm64_rc_caller_saved_used(gpr);
   fprs_in_use = arm64_rc_caller_saved_used(fpr);
   regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W1));
   if (!update || early_update)
      regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W2));
   if (!jit->base.jo.fastmem)
      regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W0));
   fprs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_Q0));

   if (is_immediate)
   {
      if (jit->base.jo.optimizeGatherPipe
            && mmu_is_optimizable_gather_pipe_write(jit->base.m_mmu, imm_addr))
      {
         int accessSize;

         if (flags & BACKPATCH_FLAG_SIZE_64)
            accessSize = 64;
         else
            accessSize = 32;

         common_arm64_ldr(
               emit, ARM64_INDEX_UNSIGNED, ARM64_REG_X2, PPC_REG, PPCSTATE_OFF(gather_pipe_ptr));

         if (flags & BACKPATCH_FLAG_SIZE_64)
            common_arm64_fp_rev64(emit, 8, ARM64_REG_Q0, V0);
         else if (flags & BACKPATCH_FLAG_SIZE_32)
            common_arm64_fp_rev32(emit, 8, ARM64_REG_D0, V0);

         common_arm64_fp_str(emit, accessSize, ARM64_INDEX_POST,
               accessSize == 64 ? ARM64_REG_Q0 : ARM64_REG_D0, ARM64_REG_X2, accessSize >> 3);

         common_arm64_str(
               emit, ARM64_INDEX_UNSIGNED, ARM64_REG_X2, PPC_REG, PPCSTATE_OFF(gather_pipe_ptr));
         js->fifoBytesSinceCheck += accessSize >> 3;
      }
      else if (mmu_is_optimizable_ram_address(
                     jit->base.m_mmu, imm_addr, backpatch_flag_size(flags)))
      {
         if (!addr_reg_set)
            common_arm64_movi2r(emit, XA, imm_addr);
         jit_arm64_emit_backpatch_routine(
               jit, flags, ARM64_ACCESS_ALWAYS_FAST, V0, XA, regs_in_use, fprs_in_use, false);
      }
      else
      {
         if (!addr_reg_set)
            common_arm64_movi2r(emit, XA, imm_addr);
         jit_arm64_emit_backpatch_routine(
               jit, flags, ARM64_ACCESS_ALWAYS_SLOW, V0, XA, regs_in_use, fprs_in_use, false);
      }
   }
   else
   {
      if (!addr_reg_set)
         common_arm64_movi2r(emit, XA, imm_addr);
      jit_arm64_emit_backpatch_routine(
            jit, flags, ARM64_ACCESS_AUTO, V0, XA, regs_in_use, fprs_in_use, false);
   }

   if (update && !early_update)
   {
      arm64_gpr_bind(gpr, a, false, true);
      if (!addr_reg_set)
         common_arm64_movi2r(emit, XA, imm_addr);
      common_arm64_mov(emit, arm64_gpr_r(gpr, a), addr_reg);
   }

   arm64_rc_unlock(gpr, COMMON_BIT(1) | COMMON_BIT(2) | COMMON_BIT(30));
   arm64_rc_unlock(fpr, COMMON_BIT(0));
   if (!jit->base.jo.fastmem)
      arm64_rc_unlock(gpr, COMMON_BIT(0));
   if (convert)
      arm64_rc_unlock_reg(fpr, V0);
}
