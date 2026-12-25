/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/JitArm64/Jit.h"

#include "Common/Align.h"
#include "Common/MathUtil.h"
#include "Core/PowerPC/JitArm64/Jit_Util.h"
#include "Core/PowerPC/MMU.h"

void jit_arm64_emit_backpatch_routine(jit_arm64_t *jit, u32 flags, enum arm64_access_mode mode,
      ARM64Reg RS, ARM64Reg addr, u32 gprs_to_push, u32 fprs_to_push, bool emitting_routine)
{
   arm64_emitter_t *emit = &jit->code.emit;
   const u32 access_size = backpatch_flag_size(flags);

   bool emit_fast_access, emit_slow_access;
   bool in_far_code = false;
   const u8 *fast_access_start;
   arm64_fixup_branch_t slow_access_fixup;
   bool has_slow_access_fixup = false;
   const u8 *fast_access_end;

   if (jit->base.m_accurate_cpu_cache_enabled)
      mode = ARM64_ACCESS_ALWAYS_SLOW;

   emit_fast_access = mode != ARM64_ACCESS_ALWAYS_SLOW;
   emit_slow_access = mode != ARM64_ACCESS_ALWAYS_FAST;

   fast_access_start = common_arm64_get_code_ptr(emit);

   if (emit_fast_access)
   {
      ARM64Reg memory_base = MEM_REG;
      ARM64Reg memory_offset = addr;

      if (!jit->base.jo.fastmem)
      {
         const ARM64Reg temp = emitting_routine ? ARM64_REG_W3 : ARM64_REG_W30;

         memory_base = common_arm64_encode_reg_to_64(temp);
         memory_offset = ARM64_REG_W0;

         common_arm64_lsr(emit, temp, addr, PPC_BAT_INDEX_SHIFT);
         common_arm64_ldr_reg(emit, memory_base, MEM_REG, common_arm64_arith_option(temp, true));

         if (emit_slow_access)
         {
            arm64_fixup_branch_t pass = common_arm64_cbnz(emit, memory_base);

            slow_access_fixup = common_arm64_b(emit);
            has_slow_access_fixup = true;
            common_arm64_set_jump_target(emit, pass);
         }

         common_arm64_and_imm(emit, memory_offset, addr,
               common_arm64_logical_imm(PPC_BAT_PAGE_SIZE - 1, ARM64_GPR_B64));
      }
      else if (emit_slow_access && emitting_routine)
      {
         const ARM64Reg temp1 = flags & BACKPATCH_FLAG_STORE ? ARM64_REG_W1 : ARM64_REG_W3;
         const ARM64Reg temp2 = ARM64_REG_W0;

         slow_access_fixup = jit_arm64_check_if_safe_address(jit, addr, temp1, temp2);
         has_slow_access_fixup = true;
      }

      if ((flags & BACKPATCH_FLAG_STORE) && (flags & BACKPATCH_FLAG_FLOAT))
      {
         ARM64Reg temp = ARM64_REG_D0;

         temp = jit_arm64_byteswap_before_store(
               emit, temp, common_arm64_encode_reg_to_double(RS), flags, true);

         common_arm64_fp_str_reg(emit, access_size, temp, memory_base,
               common_arm64_arith_option(memory_offset, false));
      }
      else if ((flags & BACKPATCH_FLAG_LOAD) && (flags & BACKPATCH_FLAG_FLOAT))
      {
         common_arm64_fp_ldr_reg(emit, access_size, common_arm64_encode_reg_to_double(RS),
               memory_base, common_arm64_arith_option(memory_offset, false));

         jit_arm64_byteswap_after_load(emit, common_arm64_encode_reg_to_double(RS),
               common_arm64_encode_reg_to_double(RS), flags, true, false);
      }
      else if (flags & BACKPATCH_FLAG_STORE)
      {
         ARM64Reg temp = ARM64_REG_W1;

         temp = jit_arm64_byteswap_before_store(emit, temp, RS, flags, true);

         if (flags & BACKPATCH_FLAG_SIZE_32)
            common_arm64_str_reg(
                  emit, temp, memory_base, common_arm64_arith_option(memory_offset, false));
         else if (flags & BACKPATCH_FLAG_SIZE_16)
            common_arm64_strh_reg(
                  emit, temp, memory_base, common_arm64_arith_option(memory_offset, false));
         else
            common_arm64_strb_reg(
                  emit, temp, memory_base, common_arm64_arith_option(memory_offset, false));
      }
      else if (flags & BACKPATCH_FLAG_ZERO_256)
      {
         /* This literally only stores 32bytes of zeros to the target address */
         ARM64Reg temp = ARM64_REG_X30;

         common_arm64_add(emit, temp, memory_base, memory_offset);
         common_arm64_stp(emit, ARM64_INDEX_SIGNED, ARM64_REG_ZR, ARM64_REG_ZR, temp, 0);
         common_arm64_stp(emit, ARM64_INDEX_SIGNED, ARM64_REG_ZR, ARM64_REG_ZR, temp, 16);
      }
      else
      {
         if (flags & BACKPATCH_FLAG_SIZE_32)
            common_arm64_ldr_reg(
                  emit, RS, memory_base, common_arm64_arith_option(memory_offset, false));
         else if (flags & BACKPATCH_FLAG_SIZE_16)
            common_arm64_ldrh_reg(
                  emit, RS, memory_base, common_arm64_arith_option(memory_offset, false));
         else if (flags & BACKPATCH_FLAG_SIZE_8)
            common_arm64_ldrb_reg(
                  emit, RS, memory_base, common_arm64_arith_option(memory_offset, false));

         jit_arm64_byteswap_after_load(emit, RS, RS, flags, true, false);
      }
   }
   fast_access_end = common_arm64_get_code_ptr(emit);

   if (emit_slow_access)
   {
      const bool memcheck = jit->base.jo.memcheck && !emitting_routine;

      const ARM64Reg temp_gpr = ARM64_REG_W1;
      int temp_gpr_index;
      const ARM64Reg temp_fpr =
            (fprs_to_push & COMMON_BIT(0)) ? ARM64_REG_INVALID_REG : ARM64_REG_Q0;
      u32 gprs_to_push_early = 0;

      if (emit_fast_access)
      {
         in_far_code = true;
         jit_arm64_switch_to_far_code(jit);

         if (jit->base.jo.fastmem && !emitting_routine)
         {
            arm64_fastmem_site_t *site =
                  arm64_fastmem_sites_get(&jit->fastmem_sites, fast_access_end);

            if (site)
            {
               site->slow_access_code = common_arm64_get_code_ptr(emit);
               site->length = (u32)(fast_access_end - fast_access_start);
            }
         }
      }

      if (has_slow_access_fixup)
         common_arm64_set_jump_target(emit, slow_access_fixup);

      temp_gpr_index = common_arm64_decode_reg(temp_gpr);

      if (memcheck)
         gprs_to_push_early |= COMMON_BIT(temp_gpr_index);
      if (flags & BACKPATCH_FLAG_LOAD)
         gprs_to_push_early |= COMMON_BIT(0);

      /* If we're already pushing one register in the first PushRegisters call, we can push a
       * second one for free. Let's do so, since it might save one instruction in the second
       * PushRegisters call. (Do not do this for caller-saved registers which may be in the register
       * cache, or WriteConditionalExceptionExit won't be able to flush the register cache
       * correctly!) */
      if (common_popcount32(gprs_to_push & gprs_to_push_early) & 1)
         gprs_to_push_early |= COMMON_BIT(30);

      common_arm64_abi_push_registers(emit, gprs_to_push & gprs_to_push_early);
      common_arm64_abi_push_registers(emit, gprs_to_push & ~gprs_to_push_early);
      common_arm64_fp_abi_push_registers(emit, fprs_to_push, ARM64_REG_X30);

      /* In the case of JitAsm routines, the state we want to store here isn't known
       * when compiling the routine, so the caller has to store it themselves. */
      if (!emitting_routine)
         jit_arm64_flush_ppc_state_before_slow_access(jit, ARM64_REG_W30);

      if (flags & BACKPATCH_FLAG_STORE)
      {
         ARM64Reg src_reg = RS;
         const ARM64Reg dst_reg = access_size == 64 ? ARM64_REG_X1 : ARM64_REG_W1;

         const bool reverse = (flags & BACKPATCH_FLAG_REVERSE) != 0;

         if (flags & BACKPATCH_FLAG_FLOAT)
         {
            if (access_size == 64)
               common_arm64_fp_fmov(emit, dst_reg, common_arm64_encode_reg_to_double(RS), false);
            else
               common_arm64_fp_fmov(emit, dst_reg, common_arm64_encode_reg_to_single(RS), false);

            src_reg = dst_reg;
         }

         if (flags & BACKPATCH_FLAG_PAIR)
         {
            /* Compensate for the Write_ functions swapping the whole write instead of each pair */
            jit_arm64_swap_pairs(emit, dst_reg, src_reg, flags);
            src_reg = dst_reg;
         }

         if (access_size == 64)
         {
            common_arm64_abi_call_function3(emit,
                  (const void *)(reverse ? &mmu_write_u64_swap : &mmu_write_u64),
                  common_arm64_arg_ptr(jit->base.m_mmu), common_arm64_arg_reg(src_reg),
                  common_arm64_arg_reg(ARM64_REG_W2));
         }
         else if (access_size == 32)
         {
            common_arm64_abi_call_function3(emit,
                  (const void *)(reverse ? &mmu_write_u32_swap : &mmu_write_u32),
                  common_arm64_arg_ptr(jit->base.m_mmu), common_arm64_arg_reg(src_reg),
                  common_arm64_arg_reg(ARM64_REG_W2));
         }
         else if (access_size == 16)
         {
            common_arm64_abi_call_function3(emit,
                  (const void *)(reverse ? &mmu_write_u16_swap : &mmu_write_u16),
                  common_arm64_arg_ptr(jit->base.m_mmu), common_arm64_arg_reg(src_reg),
                  common_arm64_arg_reg(ARM64_REG_W2));
         }
         else
         {
            common_arm64_abi_call_function3(emit, (const void *)(&mmu_write_u8),
                  common_arm64_arg_ptr(jit->base.m_mmu), common_arm64_arg_reg(src_reg),
                  common_arm64_arg_reg(ARM64_REG_W2));
         }
      }
      else if (flags & BACKPATCH_FLAG_ZERO_256)
      {
         common_arm64_abi_call_function2(emit, (const void *)(&mmu_clear_dcache_line),
               common_arm64_arg_ptr(jit->base.m_mmu), common_arm64_arg_reg(ARM64_REG_W1));
      }
      else
      {
         if (access_size == 64)
            common_arm64_abi_call_function2(emit, (const void *)(&mmu_read_u64),
                  common_arm64_arg_ptr(jit->base.m_mmu), common_arm64_arg_reg(ARM64_REG_W1));
         else if (access_size == 32)
            common_arm64_abi_call_function2(emit, (const void *)(&mmu_read_u32),
                  common_arm64_arg_ptr(jit->base.m_mmu), common_arm64_arg_reg(ARM64_REG_W1));
         else if (access_size == 16)
            common_arm64_abi_call_function2(emit, (const void *)(&mmu_read_u16),
                  common_arm64_arg_ptr(jit->base.m_mmu), common_arm64_arg_reg(ARM64_REG_W1));
         else
            common_arm64_abi_call_function2(emit, (const void *)(&mmu_read_u8),
                  common_arm64_arg_ptr(jit->base.m_mmu), common_arm64_arg_reg(ARM64_REG_W1));
      }

      common_arm64_fp_abi_pop_registers(emit, fprs_to_push, ARM64_REG_X30);
      common_arm64_abi_pop_registers(emit, gprs_to_push & ~gprs_to_push_early, 0);

      if (memcheck)
      {
         const u64 early_push_count = common_popcount32(gprs_to_push & gprs_to_push_early);
         const u64 early_push_size = common_align_up_u64(early_push_count, 2) * 8;

         jit_arm64_write_conditional_exception_exit_with(
               jit, EXCEPTION_DSI, temp_gpr, temp_fpr, early_push_size);
      }

      if (flags & BACKPATCH_FLAG_LOAD)
      {
         ARM64Reg src_reg = access_size == 64 ? ARM64_REG_X0 : ARM64_REG_W0;

         if (flags & BACKPATCH_FLAG_PAIR)
         {
            /* Compensate for the Read_ functions swapping the whole read instead of each pair */
            const ARM64Reg dst_reg = flags & BACKPATCH_FLAG_FLOAT ? src_reg : RS;

            jit_arm64_swap_pairs(emit, dst_reg, src_reg, flags);
            src_reg = dst_reg;
         }

         if (flags & BACKPATCH_FLAG_FLOAT)
         {
            if (access_size == 64)
               common_arm64_fp_fmov(emit, common_arm64_encode_reg_to_double(RS), src_reg, false);
            else
               common_arm64_fp_fmov(emit, common_arm64_encode_reg_to_single(RS), src_reg, false);

            src_reg = RS;
         }

         jit_arm64_byteswap_after_load(emit, RS, src_reg, flags, false, false);
      }

      common_arm64_abi_pop_registers(emit, gprs_to_push & gprs_to_push_early, 0);
   }

   if (in_far_code)
   {
      if (has_slow_access_fixup)
      {
         arm64_fixup_branch_t done = common_arm64_b(emit);

         jit_arm64_switch_to_near_code(jit);
         common_arm64_set_jump_target(emit, done);
      }
      else
      {
         common_arm64_ret(emit, ARM64_REG_X30);
         jit_arm64_switch_to_near_code(jit);
      }
   }
}

void jit_arm64_flush_ppc_state_before_slow_access(jit_arm64_t *jit, ARM64Reg temp_gpr)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   /* PC is used for profiling where to insert gather pipe
    * interrupt checks, and printing accurate PC locations in debug logs. */
   common_arm64_movi2r(emit, temp_gpr, js->compilerPC);
   common_arm64_str(emit, ARM64_INDEX_UNSIGNED, temp_gpr, PPC_REG, PPCSTATE_OFF(pc));
}
