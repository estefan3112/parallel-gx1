/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/JitArm64/Jit.h"

#include "Common/MathUtil.h"
#include "Core/HW/Memmap.h"
#include "Core/PowerPC/JitArm64/Jit_Util.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/MMU.h"

static void safe_load_to_reg(
      jit_arm64_t *jit, u32 dest, s32 addr, s32 offsetReg, u32 flags, s32 offset, bool update)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   ARM64Reg dest_reg;
   ARM64Reg up_reg = ARM64_REG_INVALID_REG;
   ARM64Reg off_reg = ARM64_REG_INVALID_REG;
   ARM64Reg addr_reg = ARM64_REG_W1;
   u32 imm_addr = 0;
   bool is_immediate = false;
   ARM64Reg XA;
   bool addr_reg_set, early_update;
   u32 regs_in_use, fprs_in_use, access_size;
   u32 mmio_address = 0;

   /* We want to make sure to not get LR as a temp register */
   arm64_rc_lock(gpr, COMMON_BIT(1) | COMMON_BIT(30));
   if (jit->base.jo.memcheck || !jit->base.jo.fastmem)
      arm64_rc_lock(gpr, COMMON_BIT(0));

   arm64_gpr_bind(gpr, dest, dest == (u32)addr || dest == (u32)offsetReg, false);
   dest_reg = arm64_gpr_r(gpr, dest);

   if (addr != -1 && !arm64_gpr_is_imm(gpr, addr))
      up_reg = arm64_gpr_r(gpr, addr);

   if (offsetReg != -1 && !arm64_gpr_is_imm(gpr, offsetReg))
      off_reg = arm64_gpr_r(gpr, offsetReg);

   if (offsetReg == -1)
   {
      if (addr != -1)
      {
         if (arm64_gpr_is_imm(gpr, addr))
         {
            is_immediate = true;
            imm_addr = arm64_gpr_imm(gpr, addr) + offset;
         }
         else
         {
            common_arm64_addi2r(emit, addr_reg, up_reg, offset, addr_reg);
         }
      }
      else
      {
         is_immediate = true;
         imm_addr = offset;
      }
   }
   else
   {
      if (addr != -1)
      {
         if (arm64_gpr_is_imm(gpr, addr) && arm64_gpr_is_imm(gpr, offsetReg))
         {
            is_immediate = true;
            imm_addr = arm64_gpr_imm(gpr, addr) + arm64_gpr_imm(gpr, offsetReg);
         }
         else if (arm64_gpr_is_imm(gpr, addr) && !arm64_gpr_is_imm(gpr, offsetReg))
         {
            u32 reg_offset = arm64_gpr_imm(gpr, addr);

            common_arm64_addi2r(emit, addr_reg, off_reg, reg_offset, addr_reg);
         }
         else if (!arm64_gpr_is_imm(gpr, addr) && arm64_gpr_is_imm(gpr, offsetReg))
         {
            u32 reg_offset = arm64_gpr_imm(gpr, offsetReg);

            common_arm64_addi2r(emit, addr_reg, up_reg, reg_offset, addr_reg);
         }
         else
         {
            common_arm64_add(emit, addr_reg, up_reg, off_reg);
         }
      }
      else
      {
         if (arm64_gpr_is_imm(gpr, offsetReg))
         {
            is_immediate = true;
            imm_addr = arm64_gpr_imm(gpr, offsetReg);
         }
         else
         {
            common_arm64_mov(emit, addr_reg, off_reg);
         }
      }
   }

   XA = common_arm64_encode_reg_to_64(addr_reg);

   addr_reg_set = !is_immediate;

   early_update = !jit->base.jo.memcheck && dest != (u32)(addr);
   if (update && early_update)
   {
      arm64_gpr_bind(gpr, addr, false, true);
      if (!addr_reg_set)
         common_arm64_movi2r(emit, XA, imm_addr);
      common_arm64_mov(emit, arm64_gpr_r(gpr, addr), addr_reg);
   }

   regs_in_use = arm64_rc_caller_saved_used(gpr);
   fprs_in_use = arm64_rc_caller_saved_used(fpr);
   if (!update || early_update)
      regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W1));
   if (jit->base.jo.memcheck || !jit->base.jo.fastmem)
      regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W0));
   if (!jit->base.jo.memcheck)
      regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(dest_reg));

   access_size = backpatch_flag_size(flags);
   if (is_immediate)
      mmio_address = mmu_is_optimizable_mmio_access(jit->base.m_mmu, imm_addr, access_size);

   if (is_immediate && mmu_is_optimizable_ram_address(jit->base.m_mmu, imm_addr, access_size))
   {
      if (!addr_reg_set)
         common_arm64_movi2r(emit, XA, imm_addr);
      jit_arm64_emit_backpatch_routine(
            jit, flags, ARM64_ACCESS_ALWAYS_FAST, dest_reg, XA, regs_in_use, fprs_in_use, false);
   }
   else if (mmio_address)
   {
      regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W1));
      regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W30));
      regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(dest_reg));
      jit_arm64_mmio_load_to_reg(jit->base.m_system,
            core_system_memory(jit->base.m_system)->mmio_mapping, emit, regs_in_use, fprs_in_use,
            dest_reg, mmio_address, flags);
      addr_reg_set = false;
   }
   else
   {
      if (!addr_reg_set)
         common_arm64_movi2r(emit, XA, imm_addr);
      jit_arm64_emit_backpatch_routine(
            jit, flags, ARM64_ACCESS_AUTO, dest_reg, XA, regs_in_use, fprs_in_use, false);
   }

   arm64_gpr_bind(gpr, dest, false, true);
   JIT_ARM64_ASSERT(dest_reg == arm64_gpr_r(gpr, dest));

   if (update && !early_update)
   {
      arm64_gpr_bind(gpr, addr, false, true);
      if (!addr_reg_set)
         common_arm64_movi2r(emit, XA, imm_addr);
      common_arm64_mov(emit, arm64_gpr_r(gpr, addr), addr_reg);
   }

   arm64_rc_unlock(gpr, COMMON_BIT(1) | COMMON_BIT(30));
   if (jit->base.jo.memcheck || !jit->base.jo.fastmem)
      arm64_rc_unlock(gpr, COMMON_BIT(0));
}

static void safe_store_from_reg(
      jit_arm64_t *jit, s32 dest, u32 value, s32 regOffset, u32 flags, s32 offset, bool update)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   ARM64Reg RS;
   ARM64Reg reg_dest = ARM64_REG_INVALID_REG;
   ARM64Reg reg_off = ARM64_REG_INVALID_REG;
   ARM64Reg addr_reg = ARM64_REG_W2;
   u32 imm_addr = 0;
   bool is_immediate = false;
   ARM64Reg XA;
   bool addr_reg_set, early_update;
   u32 regs_in_use, fprs_in_use, access_size;
   u32 mmio_address = 0;

   /* We want to make sure to not get LR as a temp register */
   arm64_rc_lock(gpr, COMMON_BIT(1) | COMMON_BIT(2) | COMMON_BIT(30));
   if (!jit->base.jo.fastmem)
      arm64_rc_lock(gpr, COMMON_BIT(0));

   /* Don't materialize zero. */
   RS = arm64_gpr_is_imm_value(gpr, value, 0) ? ARM64_REG_WZR : arm64_gpr_r(gpr, value);

   if (regOffset != -1 && !arm64_gpr_is_imm(gpr, regOffset))
      reg_off = arm64_gpr_r(gpr, regOffset);
   if (dest != -1 && !arm64_gpr_is_imm(gpr, dest))
      reg_dest = arm64_gpr_r(gpr, dest);

   if (regOffset == -1)
   {
      if (dest != -1)
      {
         if (arm64_gpr_is_imm(gpr, dest))
         {
            is_immediate = true;
            imm_addr = arm64_gpr_imm(gpr, dest) + offset;
         }
         else
         {
            common_arm64_addi2r(emit, addr_reg, reg_dest, offset, addr_reg);
         }
      }
      else
      {
         is_immediate = true;
         imm_addr = offset;
      }
   }
   else
   {
      if (dest != -1)
      {
         if (arm64_gpr_is_imm(gpr, dest) && arm64_gpr_is_imm(gpr, regOffset))
         {
            is_immediate = true;
            imm_addr = arm64_gpr_imm(gpr, dest) + arm64_gpr_imm(gpr, regOffset);
         }
         else if (arm64_gpr_is_imm(gpr, dest) && !arm64_gpr_is_imm(gpr, regOffset))
         {
            u32 reg_offset = arm64_gpr_imm(gpr, dest);

            common_arm64_addi2r(emit, addr_reg, reg_off, reg_offset, addr_reg);
         }
         else if (!arm64_gpr_is_imm(gpr, dest) && arm64_gpr_is_imm(gpr, regOffset))
         {
            u32 reg_offset = arm64_gpr_imm(gpr, regOffset);

            common_arm64_addi2r(emit, addr_reg, reg_dest, reg_offset, addr_reg);
         }
         else
         {
            common_arm64_add(emit, addr_reg, reg_dest, reg_off);
         }
      }
      else
      {
         if (arm64_gpr_is_imm(gpr, regOffset))
         {
            is_immediate = true;
            imm_addr = arm64_gpr_imm(gpr, regOffset);
         }
         else
         {
            common_arm64_mov(emit, addr_reg, reg_off);
         }
      }
   }

   XA = common_arm64_encode_reg_to_64(addr_reg);

   addr_reg_set = !is_immediate;

   early_update = !jit->base.jo.memcheck && value != (u32)(dest);
   if (update && early_update)
   {
      arm64_gpr_bind(gpr, dest, false, true);
      if (!addr_reg_set)
         common_arm64_movi2r(emit, XA, imm_addr);
      common_arm64_mov(emit, arm64_gpr_r(gpr, dest), addr_reg);
   }

   regs_in_use = arm64_rc_caller_saved_used(gpr);
   fprs_in_use = arm64_rc_caller_saved_used(fpr);
   regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W1));
   if (!update || early_update)
      regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W2));
   if (!jit->base.jo.fastmem)
      regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W0));

   access_size = backpatch_flag_size(flags);
   if (is_immediate)
      mmio_address = mmu_is_optimizable_mmio_access(jit->base.m_mmu, imm_addr, access_size);

   if (is_immediate && jit->base.jo.optimizeGatherPipe
         && mmu_is_optimizable_gather_pipe_write(jit->base.m_mmu, imm_addr))
   {
      int accessSize;
      ARM64Reg temp = ARM64_REG_W1;

      if (flags & BACKPATCH_FLAG_SIZE_32)
         accessSize = 32;
      else if (flags & BACKPATCH_FLAG_SIZE_16)
         accessSize = 16;
      else
         accessSize = 8;

      common_arm64_ldr(
            emit, ARM64_INDEX_UNSIGNED, ARM64_REG_X2, PPC_REG, PPCSTATE_OFF(gather_pipe_ptr));

      temp = jit_arm64_byteswap_before_store(emit, temp, RS, flags, true);

      if (accessSize == 32)
         common_arm64_str(emit, ARM64_INDEX_POST, temp, ARM64_REG_X2, 4);
      else if (accessSize == 16)
         common_arm64_strh(emit, ARM64_INDEX_POST, temp, ARM64_REG_X2, 2);
      else
         common_arm64_strb(emit, ARM64_INDEX_POST, temp, ARM64_REG_X2, 1);

      common_arm64_str(
            emit, ARM64_INDEX_UNSIGNED, ARM64_REG_X2, PPC_REG, PPCSTATE_OFF(gather_pipe_ptr));

      js->fifoBytesSinceCheck += accessSize >> 3;
   }
   else if (is_immediate && mmu_is_optimizable_ram_address(jit->base.m_mmu, imm_addr, access_size))
   {
      if (!addr_reg_set)
         common_arm64_movi2r(emit, XA, imm_addr);
      jit_arm64_emit_backpatch_routine(
            jit, flags, ARM64_ACCESS_ALWAYS_FAST, RS, XA, regs_in_use, fprs_in_use, false);
   }
   else if (mmio_address)
   {
      regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W1));
      regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W2));
      regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W30));
      jit_arm64_mmio_write_reg(jit->base.m_system,
            core_system_memory(jit->base.m_system)->mmio_mapping, emit, regs_in_use, fprs_in_use,
            RS, mmio_address, flags);
      addr_reg_set = false;
   }
   else
   {
      if (!addr_reg_set)
         common_arm64_movi2r(emit, XA, imm_addr);
      jit_arm64_emit_backpatch_routine(
            jit, flags, ARM64_ACCESS_AUTO, RS, XA, regs_in_use, fprs_in_use, false);
   }

   if (update && !early_update)
   {
      arm64_gpr_bind(gpr, dest, false, true);
      if (!addr_reg_set)
         common_arm64_movi2r(emit, XA, imm_addr);
      common_arm64_mov(emit, arm64_gpr_r(gpr, dest), addr_reg);
   }

   arm64_rc_unlock(gpr, COMMON_BIT(1) | COMMON_BIT(2) | COMMON_BIT(30));
   if (!jit->base.jo.fastmem)
      arm64_rc_unlock(gpr, COMMON_BIT(0));
}

static arm64_fixup_branch_t bat_address_lookup(
      jit_arm64_t *jit, ARM64Reg addr_out, ARM64Reg addr_in, ARM64Reg tmp, const void *bat_table)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_fixup_branch_t pass, fail;

   tmp = common_arm64_encode_reg_to_64(tmp);

   common_arm64_movp2r(emit, tmp, bat_table);
   common_arm64_lsr(emit, addr_out, addr_in, PPC_BAT_INDEX_SHIFT);
   common_arm64_ldr_reg(emit, addr_out, tmp, common_arm64_arith_option(addr_out, true));
   pass = common_arm64_tbnz(emit, addr_out, common_int_log2(PPC_BAT_MAPPED_BIT));
   fail = common_arm64_b(emit);
   common_arm64_set_jump_target(emit, pass);
   return fail;
}

arm64_fixup_branch_t jit_arm64_check_if_safe_address(
      jit_arm64_t *jit, ARM64Reg addr, ARM64Reg tmp1, ARM64Reg tmp2)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_fixup_branch_t pass, fail;

   tmp2 = common_arm64_encode_reg_to_64(tmp2);

   common_arm64_movp2r(emit, tmp2, jit->base.m_mmu->dbat_table);
   common_arm64_lsr(emit, tmp1, addr, PPC_BAT_INDEX_SHIFT);
   common_arm64_ldr_reg(emit, tmp1, tmp2, common_arm64_arith_option(tmp1, true));
   pass = common_arm64_tbnz(emit, tmp1, common_int_log2(PPC_BAT_PHYSICAL_BIT));
   fail = common_arm64_b(emit);
   common_arm64_set_jump_target(emit, pass);
   return fail;
}

void jit_arm64_lxx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   u32 a = inst.RA;
   u32 b = inst.RB;
   u32 d = inst.RD;
   s32 offset = inst.SIMM_16;
   s32 offsetReg = -1;
   u32 flags = BACKPATCH_FLAG_LOAD;
   bool update = false;

   JIT_ARM64_DISABLE(bJITLoadStoreOff);

   switch (inst.OPCD)
   {
      case 31:
         offsetReg = b;
         switch (inst.SUBOP10)
         {
            case 55: /* lwzux */
               update = true;
            /* fall through */
            case 23: /* lwzx */
               flags |= BACKPATCH_FLAG_SIZE_32;
               break;
            case 119: /* lbzux */
               update = true;
            /* fall through */
            case 87: /* lbzx */
               flags |= BACKPATCH_FLAG_SIZE_8;
               break;
            case 311: /* lhzux */
               update = true;
            /* fall through */
            case 279: /* lhzx */
               flags |= BACKPATCH_FLAG_SIZE_16;
               break;
            case 375: /* lhaux */
               update = true;
            /* fall through */
            case 343: /* lhax */
               flags |= BACKPATCH_FLAG_EXTEND | BACKPATCH_FLAG_SIZE_16;
               break;
            case 534: /* lwbrx */
               flags |= BACKPATCH_FLAG_REVERSE | BACKPATCH_FLAG_SIZE_32;
               break;
            case 790: /* lhbrx */
               flags |= BACKPATCH_FLAG_REVERSE | BACKPATCH_FLAG_SIZE_16;
               break;
         }
         break;
      case 33: /* lwzu */
         update = true;
      /* fall through */
      case 32: /* lwz */
         flags |= BACKPATCH_FLAG_SIZE_32;
         break;
      case 35: /* lbzu */
         update = true;
      /* fall through */
      case 34: /* lbz */
         flags |= BACKPATCH_FLAG_SIZE_8;
         break;
      case 41: /* lhzu */
         update = true;
      /* fall through */
      case 40: /* lhz */
         flags |= BACKPATCH_FLAG_SIZE_16;
         break;
      case 43: /* lhau */
         update = true;
      /* fall through */
      case 42: /* lha */
         flags |= BACKPATCH_FLAG_EXTEND | BACKPATCH_FLAG_SIZE_16;
         break;
   }

   safe_load_to_reg(jit, d, update || a ? (s32)a : -1, offsetReg, flags, offset, update);
}

void jit_arm64_stx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   u32 a = inst.RA;
   u32 b = inst.RB;
   u32 s = inst.RS;
   s32 offset = inst.SIMM_16;
   s32 regOffset = -1;
   u32 flags = BACKPATCH_FLAG_STORE;
   bool update = false;

   JIT_ARM64_DISABLE(bJITLoadStoreOff);

   switch (inst.OPCD)
   {
      case 31:
         regOffset = b;
         switch (inst.SUBOP10)
         {
            case 183: /* stwux */
               update = true;
            /* fall through */
            case 151: /* stwx */
               flags |= BACKPATCH_FLAG_SIZE_32;
               break;
            case 247: /* stbux */
               update = true;
            /* fall through */
            case 215: /* stbx */
               flags |= BACKPATCH_FLAG_SIZE_8;
               break;
            case 439: /* sthux */
               update = true;
            /* fall through */
            case 407: /* sthx */
               flags |= BACKPATCH_FLAG_SIZE_16;
               break;
            case 662: /* stwbrx */
               flags |= BACKPATCH_FLAG_REVERSE | BACKPATCH_FLAG_SIZE_32;
               break;
            case 918: /* sthbrx */
               flags |= BACKPATCH_FLAG_REVERSE | BACKPATCH_FLAG_SIZE_16;
               break;
         }
         break;
      case 37: /* stwu */
         update = true;
      /* fall through */
      case 36: /* stw */
         flags |= BACKPATCH_FLAG_SIZE_32;
         break;
      case 39: /* stbu */
         update = true;
      /* fall through */
      case 38: /* stb */
         flags |= BACKPATCH_FLAG_SIZE_8;
         break;
      case 45: /* sthu */
         update = true;
      /* fall through */
      case 44: /* sth */
         flags |= BACKPATCH_FLAG_SIZE_16;
         break;
   }

   safe_store_from_reg(jit, update || a ? (s32)a : -1, s, regOffset, flags, offset, update);
}

void jit_arm64_lmw(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   u32 a = inst.RA;
   u32 d = inst.RD;
   s32 offset = inst.SIMM_16;
   /* MMU games make use of a >= d despite this being invalid according to the PEM.
    * If a >= d occurs, we must make sure to not re-read rA after starting doing the loads. */
   ARM64Reg addr_reg = ARM64_REG_W1;
   bool a_is_addr_base_reg = false;
   ARM64Reg addr_base_reg = ARM64_REG_INVALID_REG;
   u32 gprs_to_discard = 0;
   u32 gprs_to_undirty, gprs_to_flush;
   /* TODO: This doesn't handle rollback on DSI correctly */
   const u32 flags = BACKPATCH_FLAG_LOAD | BACKPATCH_FLAG_SIZE_32;
   u32 i;

   JIT_ARM64_DISABLE(bJITLoadStoreOff);

   arm64_rc_lock(gpr, COMMON_BIT(1) | COMMON_BIT(30));
   if (jit->base.jo.memcheck || !jit->base.jo.fastmem)
      arm64_rc_lock(gpr, COMMON_BIT(0));

   if (!a)
      common_arm64_movi2r(emit, addr_reg, offset);
   else if (arm64_gpr_is_imm(gpr, a))
      common_arm64_movi2r(emit, addr_reg, arm64_gpr_imm(gpr, a) + offset);
   else if (a < d && offset + (31 - d) * 4 < 0x1000)
      a_is_addr_base_reg = true;
   else
      common_arm64_addi2r(emit, addr_reg, arm64_gpr_r(gpr, a), offset, addr_reg);

   if (!a_is_addr_base_reg)
   {
      addr_base_reg = arm64_rc_get_reg(gpr);
      common_arm64_mov(emit, addr_base_reg, addr_reg);
   }

   if (!jit->base.jo.memcheck)
   {
      gprs_to_discard = js->op->gprDiscardable;
      if (gprs_to_discard & COMMON_BIT(a))
      {
         if (a_is_addr_base_reg)
            gprs_to_discard &= ~COMMON_BIT(a);
         else if (a < d)
            arm64_rc_discard(gpr, COMMON_BIT(a));
      }
   }

   gprs_to_undirty = ~js->op->gprWillBeWritten & (0xFFFFFFFFU << d);

   gprs_to_flush = ~(js->op->gprWillBeWritten | js->op->gprWillBeRead);
   if (a_is_addr_base_reg)
      gprs_to_flush &= ~COMMON_BIT(a);

   for (i = d; i < 32; i++)
   {
      ARM64Reg dest_reg;
      u32 regs_in_use, fprs_in_use;

      arm64_gpr_bind(gpr, i, false, false);
      dest_reg = arm64_gpr_r(gpr, i);

      if (a_is_addr_base_reg)
         common_arm64_addi2r(
               emit, addr_reg, arm64_gpr_r(gpr, a), offset + (i - d) * 4, ARM64_REG_INVALID_REG);
      else if (i != d)
         common_arm64_addi2r(emit, addr_reg, addr_base_reg, (i - d) * 4, ARM64_REG_INVALID_REG);

      regs_in_use = arm64_rc_caller_saved_used(gpr);
      fprs_in_use = arm64_rc_caller_saved_used(fpr);
      regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(addr_reg));
      if (jit->base.jo.memcheck || !jit->base.jo.fastmem)
         regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W0));
      if (!jit->base.jo.memcheck)
         regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(dest_reg));

      jit_arm64_emit_backpatch_routine(jit, flags, ARM64_ACCESS_AUTO, dest_reg,
            common_arm64_encode_reg_to_64(addr_reg), regs_in_use, fprs_in_use, false);

      arm64_gpr_bind(gpr, i, false, true);
      JIT_ARM64_ASSERT(dest_reg == arm64_gpr_r(gpr, i));

      /* To reduce register pressure and to avoid getting a pipeline-unfriendly long run of stores
       * after this instruction, flush registers that would be flushed after this instruction
       * anyway.
       *
       * We try to store two registers at a time when possible to let the register cache use STP. */
      if (gprs_to_discard & COMMON_BIT(i))
      {
         arm64_rc_discard(gpr, COMMON_BIT(i));
      }
      else if (gprs_to_undirty & COMMON_BIT(i))
      {
         u32 gprs_to_undirty_this_time = 0;

         if (i != 0 && (gprs_to_undirty & COMMON_BIT(i - 1)))
            gprs_to_undirty_this_time = COMMON_BIT(i - 1) | COMMON_BIT(i);
         else if (i == 31 || !(gprs_to_undirty & COMMON_BIT(i + 1)))
            gprs_to_undirty_this_time = COMMON_BIT(i);
         else
            continue;

         arm64_gpr_flush_regs(
               gpr, gprs_to_undirty_this_time, ARM64_FLUSH_UNDIRTY, ARM64_REG_INVALID_REG);
         arm64_gpr_flush_regs(gpr, gprs_to_undirty_this_time & gprs_to_flush, ARM64_FLUSH_FULL,
               ARM64_REG_INVALID_REG);
         gprs_to_undirty &= ~gprs_to_undirty_this_time;
      }
   }

   arm64_rc_unlock(gpr, COMMON_BIT(1) | COMMON_BIT(30));
   if (jit->base.jo.memcheck || !jit->base.jo.fastmem)
      arm64_rc_unlock(gpr, COMMON_BIT(0));
   arm64_rc_unlock_reg(gpr, addr_base_reg);
}

void jit_arm64_stmw(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   u32 a = inst.RA;
   u32 s = inst.RS;
   s32 offset = inst.SIMM_16;
   ARM64Reg addr_reg = ARM64_REG_W2;
   bool a_is_addr_base_reg = false;
   ARM64Reg addr_base_reg = ARM64_REG_INVALID_REG;
   u32 gprs_to_discard = 0;
   u32 gprs_to_flush;
   /* TODO: This doesn't handle rollback on DSI correctly */
   const u32 flags = BACKPATCH_FLAG_STORE | BACKPATCH_FLAG_SIZE_32;
   u32 i;

   JIT_ARM64_DISABLE(bJITLoadStoreOff);

   arm64_rc_lock(gpr, COMMON_BIT(1) | COMMON_BIT(2) | COMMON_BIT(30));
   if (!jit->base.jo.fastmem)
      arm64_rc_lock(gpr, COMMON_BIT(0));

   if (!a)
      common_arm64_movi2r(emit, addr_reg, offset);
   else if (arm64_gpr_is_imm(gpr, a))
      common_arm64_movi2r(emit, addr_reg, arm64_gpr_imm(gpr, a) + offset);
   else if (offset + (31 - s) * 4 < 0x1000)
      a_is_addr_base_reg = true;
   else
      common_arm64_addi2r(emit, addr_reg, arm64_gpr_r(gpr, a), offset, addr_reg);

   if (!a_is_addr_base_reg)
   {
      addr_base_reg = arm64_rc_get_reg(gpr);
      common_arm64_mov(emit, addr_base_reg, addr_reg);
   }

   if (!jit->base.jo.memcheck)
   {
      gprs_to_discard = js->op->gprDiscardable;
      if (gprs_to_discard & COMMON_BIT(a))
      {
         if (a_is_addr_base_reg)
            gprs_to_discard &= ~COMMON_BIT(a);
         else if (a < s)
            arm64_rc_discard(gpr, COMMON_BIT(a));
      }
   }

   gprs_to_flush = ~(js->op->gprWillBeRead | js->op->gprWillBeWritten);

   for (i = s; i < 32; i++)
   {
      ARM64Reg src_reg = arm64_gpr_r(gpr, i);

      u32 regs_in_use, fprs_in_use;

      if (a_is_addr_base_reg)
         common_arm64_addi2r(
               emit, addr_reg, arm64_gpr_r(gpr, a), offset + (i - s) * 4, ARM64_REG_INVALID_REG);
      else if (i != s)
         common_arm64_addi2r(emit, addr_reg, addr_base_reg, (i - s) * 4, ARM64_REG_INVALID_REG);

      regs_in_use = arm64_rc_caller_saved_used(gpr);
      fprs_in_use = arm64_rc_caller_saved_used(fpr);
      regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W1));
      regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(addr_reg));
      if (!jit->base.jo.fastmem)
         regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W0));

      jit_arm64_emit_backpatch_routine(jit, flags, ARM64_ACCESS_AUTO, src_reg,
            common_arm64_encode_reg_to_64(addr_reg), regs_in_use, fprs_in_use, false);

      /* To reduce register pressure, flush registers that would be flushed after this instruction
       * anyway. */
      if (gprs_to_discard & COMMON_BIT(i))
         arm64_rc_discard(gpr, COMMON_BIT(i));
      else if (gprs_to_flush & COMMON_BIT(i))
         arm64_gpr_flush_regs(gpr, COMMON_BIT(i), ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);
   }

   arm64_rc_unlock(gpr, COMMON_BIT(1) | COMMON_BIT(2) | COMMON_BIT(30));
   if (!jit->base.jo.fastmem)
      arm64_rc_unlock(gpr, COMMON_BIT(0));
   arm64_rc_unlock_reg(gpr, addr_base_reg);
}

void jit_arm64_dcbx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   u32 a = inst.RA;
   u32 b = inst.RB;
   bool make_loop;
   const ARM64Reg WA = ARM64_REG_W0;
   const ARM64Reg WB = ARM64_REG_W1;
   const ARM64Reg loop_counter = ARM64_REG_W2;
   const ARM64Reg effective_addr = WB;
   ARM64Reg physical_addr;
   const u8 *loop_start;
   arm64_fixup_branch_t bat_lookup_failed, bit_not_set, invalidate_needed;
   u32 gprs_to_push, fprs_to_push;
   arm64_fixup_branch_t near_addr;

   JIT_ARM64_DISABLE(bJITLoadStoreOff);
   JIT_ARM64_FALLBACK_IF(jit->base.m_accurate_cpu_cache_enabled);

   /* Check if the next instructions match a known looping pattern:
    * - dcbx rX
    * - addi rX,rX,32
    * - bdnz+ -8 */
   make_loop = a == 0 && b != 0 && jit_base_can_merge_next_instructions(&jit->base, 2)
         && (js->op[1].inst.hex & 0xfc00ffff) == 0x38000020 && js->op[1].inst.RA_6 == b
         && js->op[1].inst.RD_2 == b && js->op[2].inst.hex == 0x4200fff8;

   /* Be careful, loop_counter is only locked when make_loop == true. */
   arm64_rc_lock(gpr, COMMON_BIT(0) | COMMON_BIT(1));

   if (make_loop)
   {
      ARM64Reg reg_cycle_count, reg_downcount;
      u8 cycle_count_per_loop;
      arm64_fixup_branch_t downcount_is_zero_or_negative;

      arm64_rc_lock(gpr, COMMON_BIT(2));
      arm64_gpr_bind(gpr, b, true, true);

      /* We'll execute somewhere between one single cacheline invalidation and however many are
       * needed to reduce the downcount to zero, never exceeding the amount requested by the game.
       * To stay consistent with the rest of the code we adjust the involved registers (CTR and Rb)
       * by the amount of cache lines we invalidate minus one -- since we'll run the regular addi
       * and bdnz afterwards! So if we invalidate a single cache line, we don't adjust the
       * registers at all, if we invalidate 2 cachelines we adjust the registers by one step, and
       * so on. */

      reg_cycle_count = arm64_rc_get_reg(gpr);
      reg_downcount = arm64_rc_get_reg(gpr);

      /* Figure out how many loops we want to do. */
      cycle_count_per_loop = js->op[0].opinfo->num_cycles + js->op[1].opinfo->num_cycles
            + js->op[2].opinfo->num_cycles;

      common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, reg_downcount, PPC_REG, PPCSTATE_OFF(downcount));
      common_arm64_movi2r(emit, WA, 0);
      common_arm64_cmp_imm(emit, reg_downcount, 0, false); /* if (downcount <= 0) */
      downcount_is_zero_or_negative =
            common_arm64_b_cc(emit, CC_LE); /* only do 1 invalidation; else: */
      common_arm64_ldr(
            emit, ARM64_INDEX_UNSIGNED, loop_counter, PPC_REG, PPCSTATE_OFF_SPR(SPR_CTR));
      common_arm64_movi2r(emit, reg_cycle_count, cycle_count_per_loop);
      common_arm64_sdiv(
            emit, WB, reg_downcount, reg_cycle_count);        /* WB = downcount / cycle_count */
      common_arm64_sub_imm(emit, WA, loop_counter, 1, false); /* WA = CTR - 1 */
      /* ^ Note that this CTR-1 implicitly handles the CTR == 0 case correctly. */
      common_arm64_cmp(emit, WB, WA);
      common_arm64_csel(emit, WA, WB, WA, CC_LO); /* WA = min(WB, WA) */

      /* WA now holds the amount of loops to execute minus 1, which is the amount we need to adjust
       * downcount, CTR, and Rb by to exit the loop construct with the right values in those
       * registers. */

      /* CTR -= WA */
      common_arm64_sub(emit, loop_counter, loop_counter, WA);
      common_arm64_str(
            emit, ARM64_INDEX_UNSIGNED, loop_counter, PPC_REG, PPCSTATE_OFF_SPR(SPR_CTR));

      /* downcount -= (WA * reg_cycle_count) */
      common_arm64_msub(emit, reg_downcount, WA, reg_cycle_count, reg_downcount);
      /* ^ Note that this cannot overflow because it's limited by (downcount/cycle_count). */
      common_arm64_str(emit, ARM64_INDEX_UNSIGNED, reg_downcount, PPC_REG, PPCSTATE_OFF(downcount));

      common_arm64_set_jump_target(emit, downcount_is_zero_or_negative);

      /* Load the loop_counter register with the amount of invalidations to execute. */
      common_arm64_add_imm(emit, loop_counter, WA, 1, false);
      arm64_rc_unlock_reg(gpr, reg_cycle_count);
      arm64_rc_unlock_reg(gpr, reg_downcount);
   }

   if (a)
      common_arm64_add(emit, effective_addr, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, b));
   else
      common_arm64_mov(emit, effective_addr, arm64_gpr_r(gpr, b));

   if (make_loop)
   {
      /* This is the best place to adjust Rb to what it should be since WA still has the
       * adjusted loop count and we're done reading from Rb. */
      common_arm64_add_opt(emit, arm64_gpr_r(gpr, b), arm64_gpr_r(gpr, b), WA,
            common_arm64_arith_option_shift(WA, ARM64_SHIFT_LSL, 5)); /* Rb += (WA * 32) */
   }

   physical_addr = arm64_rc_get_reg(gpr);

   /* Translate effective address to physical address. */
   loop_start = common_arm64_get_code_ptr(emit);
   if (jit->base.m_ppc_state->feature_flags & FEATURE_FLAG_MSR_IR)
   {
      bat_lookup_failed =
            bat_address_lookup(jit, physical_addr, effective_addr, WA, jit->base.m_mmu->ibat_table);
      common_arm64_bfi(emit, physical_addr, effective_addr, 0, PPC_BAT_INDEX_SHIFT);
      /* Check whether a JIT cache line needs to be invalidated. */
      common_arm64_lsr(emit, physical_addr, physical_addr,
            5 + 5); /* >> 5 for cache line size, >> 5 for width of bitset */
   }
   else
   {
      common_arm64_lsr(emit, physical_addr, effective_addr, 5 + 5);
   }

   common_arm64_movp2r(emit, common_arm64_encode_reg_to_64(WA), jit->base.blocks.valid_lines.words);
   common_arm64_ldr_reg(emit, physical_addr, common_arm64_encode_reg_to_64(WA),
         common_arm64_arith_option(common_arm64_encode_reg_to_64(physical_addr), true));

   common_arm64_lsr(emit, WA, effective_addr,
         5); /* mask sizeof cacheline, & 0x1f is the position within the bitset */

   common_arm64_lsrv(emit, physical_addr, physical_addr, WA); /* move current bit to bit 0 */

   bit_not_set = common_arm64_tbz(emit, physical_addr, 0);
   invalidate_needed = common_arm64_b(emit);
   common_arm64_set_jump_target(emit, bit_not_set);

   if (make_loop)
   {
      common_arm64_add_imm(emit, effective_addr, effective_addr, 32, false);
      common_arm64_subs_imm(emit, loop_counter, loop_counter, 1, false);
      common_arm64_b_cc_to(emit, CC_NEQ, loop_start);
   }

   jit_arm64_switch_to_far_code(jit);
   common_arm64_set_jump_target(emit, invalidate_needed);
   if (jit->base.m_ppc_state->feature_flags & FEATURE_FLAG_MSR_IR)
      common_arm64_set_jump_target(emit, bat_lookup_failed);

   gprs_to_push = arm64_rc_caller_saved_used(gpr);
   fprs_to_push = arm64_rc_caller_saved_used(fpr);
   gprs_to_push &= ~COMMON_BIT(common_arm64_decode_reg(effective_addr));
   gprs_to_push &= ~COMMON_BIT(common_arm64_decode_reg(physical_addr));
   gprs_to_push &= ~COMMON_BIT(common_arm64_decode_reg(WA));
   if (make_loop)
      gprs_to_push &= ~COMMON_BIT(common_arm64_decode_reg(loop_counter));

   common_arm64_abi_push_registers(emit, gprs_to_push);
   common_arm64_fp_abi_push_registers(emit, fprs_to_push, common_arm64_encode_reg_to_64(WA));

   /* For efficiency, effective_addr and loop_counter are already in W1 and W2 respectively */
   if (make_loop)
   {
      common_arm64_abi_call_function3(emit, (const void *)(&jiti_invalidate_icache_lines),
            common_arm64_arg_ptr(core_system_jit_interface(jit->base.m_system)),
            common_arm64_arg_reg(effective_addr), common_arm64_arg_reg(loop_counter));
   }
   else
   {
      common_arm64_abi_call_function2(emit, (const void *)(&jiti_invalidate_icache_line),
            common_arm64_arg_ptr(core_system_jit_interface(jit->base.m_system)),
            common_arm64_arg_reg(effective_addr));
   }

   common_arm64_fp_abi_pop_registers(emit, fprs_to_push, common_arm64_encode_reg_to_64(WA));
   common_arm64_abi_pop_registers(emit, gprs_to_push, 0);

   near_addr = common_arm64_b(emit);
   jit_arm64_switch_to_near_code(jit);
   common_arm64_set_jump_target(emit, near_addr);

   arm64_rc_unlock(gpr, COMMON_BIT(0) | COMMON_BIT(1));
   if (make_loop)
      arm64_rc_unlock(gpr, COMMON_BIT(2));
   arm64_rc_unlock_reg(gpr, physical_addr);
}

void jit_arm64_dcbt(jit_arm64_t *jit, UGeckoInstruction inst)
{
   jit_state_t *js = &jit->base.js;
   JIT_ARM64_DISABLE(bJITLoadStoreOff);

   /* Prefetch. Since we don't emulate the data cache, we don't need to do anything. */

   /* If a dcbst follows a dcbt, it probably isn't a case of dynamic code
    * modification, so don't bother invalidating the jit block cache.
    * This is important because invalidating the block cache when we don't
    * need to is terrible for performance.
    * (Invalidating the jit block cache on dcbst is a heuristic.) */
   if (jit_base_can_merge_next_instructions(&jit->base, 1) && js->op[1].inst.OPCD == 31
         && js->op[1].inst.SUBOP10 == 54 && js->op[1].inst.RA == inst.RA
         && js->op[1].inst.RB == inst.RB)
   {
      js->skipInstructions = 1;
   }
}

/* Branches where the address is below 0x8000'8000. Uses W30. */
static arm64_fixup_branch_t low_dcbz_hack(arm64_emitter_t *emit, ARM64Reg reg)
{
   common_arm64_cmpi2r(emit, reg, 0x80008000, ARM64_REG_W30);
   return common_arm64_b_cc(emit, CC_LT);
}

void jit_arm64_dcbz(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   int a = inst.RA;
   int b = inst.RB;
   const ARM64Reg addr_reg = ARM64_REG_W1;
   /* HACK: Don't clear any memory in the [0x8000'0000, 0x8000'8000) region. */
   arm64_fixup_branch_t end_dcbz_hack;
   bool using_dcbz_hack;
   /* An address the hack leaves alone emits no clear at all. */
   bool skip = false;

   JIT_ARM64_DISABLE(bJITLoadStoreOff);

   arm64_rc_lock(gpr, COMMON_BIT(1) | COMMON_BIT(30));
   if (!jit->base.jo.fastmem)
      arm64_rc_lock(gpr, COMMON_BIT(0));

   using_dcbz_hack = jit->base.m_low_dcbz_hack
         && !(arm64_gpr_is_imm(gpr, b) && (!a || arm64_gpr_is_imm(gpr, a)));

   if (a)
   {
      bool is_imm_a, is_imm_b;

      is_imm_a = arm64_gpr_is_imm(gpr, a);
      is_imm_b = arm64_gpr_is_imm(gpr, b);
      if (is_imm_a && is_imm_b)
      {
         /* full imm_addr */
         u32 imm_addr = arm64_gpr_imm(gpr, b) + arm64_gpr_imm(gpr, a);

         skip = jit->base.m_low_dcbz_hack && imm_addr >= 0x80000000 && imm_addr < 0x80008000;
         if (!skip)
            common_arm64_movi2r(emit, addr_reg, imm_addr & ~31);
      }
      else if (is_imm_a || is_imm_b)
      {
         /* Only one register is an immediate */
         ARM64Reg base = is_imm_a ? arm64_gpr_r(gpr, b) : arm64_gpr_r(gpr, a);
         u32 imm_offset = is_imm_a ? arm64_gpr_imm(gpr, a) : arm64_gpr_imm(gpr, b);

         common_arm64_addi2r(emit, addr_reg, base, imm_offset, addr_reg);
         if (jit->base.m_low_dcbz_hack)
            end_dcbz_hack = low_dcbz_hack(emit, addr_reg);
         common_arm64_and_imm(
               emit, addr_reg, addr_reg, common_arm64_logical_imm(~31, ARM64_GPR_B32));
      }
      else
      {
         /* Both are registers */
         common_arm64_add(emit, addr_reg, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, b));
         if (jit->base.m_low_dcbz_hack)
            end_dcbz_hack = low_dcbz_hack(emit, addr_reg);
         common_arm64_and_imm(
               emit, addr_reg, addr_reg, common_arm64_logical_imm(~31, ARM64_GPR_B32));
      }
   }
   else
   {
      /* RA isn't used, only RB */
      if (arm64_gpr_is_imm(gpr, b))
      {
         u32 imm_addr = arm64_gpr_imm(gpr, b);

         skip = jit->base.m_low_dcbz_hack && imm_addr >= 0x80000000 && imm_addr < 0x80008000;
         if (!skip)
            common_arm64_movi2r(emit, addr_reg, imm_addr & ~31);
      }
      else
      {
         if (jit->base.m_low_dcbz_hack)
            end_dcbz_hack = low_dcbz_hack(emit, arm64_gpr_r(gpr, b));
         common_arm64_and_imm(
               emit, addr_reg, arm64_gpr_r(gpr, b), common_arm64_logical_imm(~31, ARM64_GPR_B32));
      }
   }

   if (!skip)
   {
      u32 gprs_to_push = arm64_rc_caller_saved_used(gpr);
      u32 fprs_to_push = arm64_rc_caller_saved_used(fpr);

      gprs_to_push &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W1));
      if (!jit->base.jo.fastmem)
         gprs_to_push &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W0));

      jit_arm64_emit_backpatch_routine(jit, BACKPATCH_FLAG_ZERO_256, ARM64_ACCESS_AUTO,
            ARM64_REG_W1, common_arm64_encode_reg_to_64(addr_reg), gprs_to_push, fprs_to_push,
            false);

      if (using_dcbz_hack)
         common_arm64_set_jump_target(emit, end_dcbz_hack);
   }

   arm64_rc_unlock(gpr, COMMON_BIT(1) | COMMON_BIT(30));
   if (!jit->base.jo.fastmem)
      arm64_rc_unlock(gpr, COMMON_BIT(0));
}

void jit_arm64_eieio(jit_arm64_t *jit, UGeckoInstruction inst)
{
   jit_state_t *js = &jit->base.js;
   JIT_ARM64_DISABLE(bJITLoadStoreOff);

   /* optimizeGatherPipe generally postpones FIFO checks to the end of the JIT block,
    * which is generally safe. However postponing FIFO writes across eieio instructions
    * is incorrect (would crash NBA2K11 strap screen if we improve our FIFO detection). */
   if (jit->base.jo.optimizeGatherPipe && js->fifoBytesSinceCheck > 0)
      js->mustCheckFifo = true;
}
