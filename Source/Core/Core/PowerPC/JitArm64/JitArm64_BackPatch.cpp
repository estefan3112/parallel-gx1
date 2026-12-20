// Copyright 2014 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/JitArm64/Jit.h"

#include <cinttypes>
#include <cstddef>
#include <string>

#include "Common/Align.h"
#include "Common/BitSet.h"
#include "Common/CommonFuncs.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/MathUtil.h"
#include "Common/StringUtil.h"
#include "Common/Swap.h"

#include "Core/PowerPC/Gekko.h"
#include "Core/PowerPC/JitArm64/Jit_Util.h"
#include "Core/PowerPC/JitArmCommon/BackPatch.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"


void JitArm64::DoBacktrace(uintptr_t access_address, SContext* ctx)
{
  for (int i = 0; i < 30; i += 2)
  {
    ERROR_LOG(DYNA_REC, "R%d: %#018" PRIx64 "\tR%d: %#018" PRIx64, i,
              static_cast<u64>(ctx->CTX_REG(i)), i + 1, static_cast<u64>(ctx->CTX_REG(i + 1)));
  }

  ERROR_LOG(DYNA_REC, "R30: %#018" PRIx64 "\tSP: %#018" PRIx64, static_cast<u64>(ctx->CTX_LR),
            static_cast<u64>(ctx->CTX_SP));

  ERROR_LOG(DYNA_REC, "Access Address: %#018" PRIx64, (u64)access_address);
  ERROR_LOG(DYNA_REC, "PC: %#018" PRIx64, static_cast<u64>(ctx->CTX_PC));

  ERROR_LOG(DYNA_REC, "Memory Around PC");

  // the 64 bytes around PC, byte-swapped as one line, on the stack
  char pc_memory[4 * 4 * 8 + 1];
  size_t pc_memory_len = 0;
  for (u64 pc = (ctx->CTX_PC - 32); pc < (ctx->CTX_PC + 32); pc += 16)
  {
    snprintf(pc_memory + pc_memory_len, sizeof(pc_memory) - pc_memory_len, "%08x%08x%08x%08x",
             Common::swap32(*(u32*)pc), Common::swap32(*(u32*)(pc + 4)),
             Common::swap32(*(u32*)(pc + 8)), Common::swap32(*(u32*)(pc + 12)));
    pc_memory_len += 32;

    ERROR_LOG(DYNA_REC, "%#018" PRIx64 ": %08x %08x %08x %08x", (u64)pc, *(u32*)pc, *(u32*)(pc + 4),
              *(u32*)(pc + 8), *(u32*)(pc + 12));
  }

  ERROR_LOG(DYNA_REC, "Full block: %s", pc_memory);
}

void JitArm64::EmitBackpatchRoutine(u32 flags, MemAccessMode mode, ARM64Reg RS, ARM64Reg addr,
                                    BitSet32 gprs_to_push, BitSet32 fprs_to_push,
                                    bool emitting_routine)
{
  const u32 access_size = BackPatchInfo::GetFlagSize(flags);

  if (m_accurate_cpu_cache_enabled)
    mode = MemAccessMode::AlwaysSlowAccess;

  const bool emit_fast_access = mode != MemAccessMode::AlwaysSlowAccess;
  const bool emit_slow_access = mode != MemAccessMode::AlwaysFastAccess;

  bool in_far_code = false;
  const u8* fast_access_start = common_arm64_get_code_ptr(&m_code.emit);
  arm64_fixup_branch_t slow_access_fixup;
  bool has_slow_access_fixup = false;

  if (emit_fast_access)
  {
    ARM64Reg memory_base = MEM_REG;
    ARM64Reg memory_offset = addr;

    if (!jo.fastmem)
    {
      const ARM64Reg temp = emitting_routine ? ARM64_REG_W3 : ARM64_REG_W30;

      memory_base = common_arm64_encode_reg_to_64(temp);
      memory_offset = ARM64_REG_W0;

      common_arm64_lsr(&m_code.emit, temp, addr, PowerPC::BAT_INDEX_SHIFT);
      common_arm64_ldr_reg(&m_code.emit, memory_base, MEM_REG,
                           common_arm64_arith_option(temp, true));

      if (emit_slow_access)
      {
        arm64_fixup_branch_t pass = common_arm64_cbnz(&m_code.emit, memory_base);
        slow_access_fixup = common_arm64_b(&m_code.emit);
        has_slow_access_fixup = true;
        common_arm64_set_jump_target(&m_code.emit, pass);
      }

      common_arm64_and_imm(&m_code.emit, memory_offset, addr,
                           common_arm64_logical_imm(PowerPC::BAT_PAGE_SIZE - 1, ARM64_GPR_B64));
    }
    else if (emit_slow_access && emitting_routine)
    {
      const ARM64Reg temp1 = flags & BackPatchInfo::FLAG_STORE ? ARM64_REG_W1 : ARM64_REG_W3;
      const ARM64Reg temp2 = ARM64_REG_W0;

      slow_access_fixup = CheckIfSafeAddress(addr, temp1, temp2);
      has_slow_access_fixup = true;
    }

    if ((flags & BackPatchInfo::FLAG_STORE) && (flags & BackPatchInfo::FLAG_FLOAT))
    {
      ARM64Reg temp = ARM64_REG_D0;
      temp = ByteswapBeforeStore(&m_code.emit, temp, common_arm64_encode_reg_to_double(RS), flags,
                                 true);

      common_arm64_fp_str_reg(&m_code.emit, access_size, temp, memory_base,
                              common_arm64_arith_option(memory_offset, false));
    }
    else if ((flags & BackPatchInfo::FLAG_LOAD) && (flags & BackPatchInfo::FLAG_FLOAT))
    {
      common_arm64_fp_ldr_reg(&m_code.emit, access_size, common_arm64_encode_reg_to_double(RS),
                              memory_base, common_arm64_arith_option(memory_offset, false));

      ByteswapAfterLoad(&m_code.emit, common_arm64_encode_reg_to_double(RS),
                        common_arm64_encode_reg_to_double(RS), flags, true, false);
    }
    else if (flags & BackPatchInfo::FLAG_STORE)
    {
      ARM64Reg temp = ARM64_REG_W1;
      temp = ByteswapBeforeStore(&m_code.emit, temp, RS, flags, true);

      if (flags & BackPatchInfo::FLAG_SIZE_32)
        common_arm64_str_reg(&m_code.emit, temp, memory_base,
                             common_arm64_arith_option(memory_offset, false));
      else if (flags & BackPatchInfo::FLAG_SIZE_16)
        common_arm64_strh_reg(&m_code.emit, temp, memory_base,
                              common_arm64_arith_option(memory_offset, false));
      else
        common_arm64_strb_reg(&m_code.emit, temp, memory_base,
                              common_arm64_arith_option(memory_offset, false));
    }
    else if (flags & BackPatchInfo::FLAG_ZERO_256)
    {
      // This literally only stores 32bytes of zeros to the target address
      ARM64Reg temp = ARM64_REG_X30;
      common_arm64_add(&m_code.emit, temp, memory_base, memory_offset);
      common_arm64_stp(&m_code.emit, ARM64_INDEX_SIGNED, ARM64_REG_ZR, ARM64_REG_ZR, temp, 0);
      common_arm64_stp(&m_code.emit, ARM64_INDEX_SIGNED, ARM64_REG_ZR, ARM64_REG_ZR, temp, 16);
    }
    else
    {
      if (flags & BackPatchInfo::FLAG_SIZE_32)
        common_arm64_ldr_reg(&m_code.emit, RS, memory_base,
                             common_arm64_arith_option(memory_offset, false));
      else if (flags & BackPatchInfo::FLAG_SIZE_16)
        common_arm64_ldrh_reg(&m_code.emit, RS, memory_base,
                              common_arm64_arith_option(memory_offset, false));
      else if (flags & BackPatchInfo::FLAG_SIZE_8)
        common_arm64_ldrb_reg(&m_code.emit, RS, memory_base,
                              common_arm64_arith_option(memory_offset, false));

      ByteswapAfterLoad(&m_code.emit, RS, RS, flags, true, false);
    }
  }
  const u8* fast_access_end = common_arm64_get_code_ptr(&m_code.emit);

  if (emit_slow_access)
  {
    const bool memcheck = jo.memcheck && !emitting_routine;

    if (emit_fast_access)
    {
      in_far_code = true;
      SwitchToFarCode();

      if (jo.fastmem && !emitting_routine)
      {
        FastmemArea* fastmem_area = &m_fault_to_handler[fast_access_end];
        fastmem_area->fast_access_code = fast_access_start;
        fastmem_area->slow_access_code = common_arm64_get_code_ptr(&m_code.emit);
      }
    }

    if (has_slow_access_fixup)
      common_arm64_set_jump_target(&m_code.emit, slow_access_fixup);

    const ARM64Reg temp_gpr = ARM64_REG_W1;
    const int temp_gpr_index = common_arm64_decode_reg(temp_gpr);
    const ARM64Reg temp_fpr = fprs_to_push[0] ? ARM64_REG_INVALID_REG : ARM64_REG_Q0;

    BitSet32 gprs_to_push_early = {};
    if (memcheck)
      gprs_to_push_early[temp_gpr_index] = true;
    if (flags & BackPatchInfo::FLAG_LOAD)
      gprs_to_push_early[0] = true;

    // If we're already pushing one register in the first PushRegisters call, we can push a
    // second one for free. Let's do so, since it might save one instruction in the second
    // PushRegisters call. (Do not do this for caller-saved registers which may be in the register
    // cache, or WriteConditionalExceptionExit won't be able to flush the register cache correctly!)
    if ((gprs_to_push & gprs_to_push_early).Count() & 1)
      gprs_to_push_early[30] = true;

    common_arm64_abi_push_registers(&m_code.emit, (gprs_to_push & gprs_to_push_early).m_val);
    common_arm64_abi_push_registers(&m_code.emit, (gprs_to_push & ~gprs_to_push_early).m_val);
    common_arm64_fp_abi_push_registers(&m_code.emit, fprs_to_push.m_val, ARM64_REG_X30);

    // In the case of JitAsm routines, the state we want to store here isn't known
    // when compiling the routine, so the caller has to store it themselves.
    if (!emitting_routine)
      FlushPPCStateBeforeSlowAccess(ARM64_REG_W30);

    if (flags & BackPatchInfo::FLAG_STORE)
    {
      ARM64Reg src_reg = RS;
      const ARM64Reg dst_reg = access_size == 64 ? ARM64_REG_X1 : ARM64_REG_W1;

      if (flags & BackPatchInfo::FLAG_FLOAT)
      {
        if (access_size == 64)
          common_arm64_fp_fmov(&m_code.emit, dst_reg, common_arm64_encode_reg_to_double(RS), false);
        else
          common_arm64_fp_fmov(&m_code.emit, dst_reg, common_arm64_encode_reg_to_single(RS), false);

        src_reg = dst_reg;
      }

      if (flags & BackPatchInfo::FLAG_PAIR)
      {
        // Compensate for the Write_ functions swapping the whole write instead of each pair
        SwapPairs(&m_code.emit, dst_reg, src_reg, flags);
        src_reg = dst_reg;
      }

      const bool reverse = (flags & BackPatchInfo::FLAG_REVERSE) != 0;

      if (access_size == 64)
      {
        common_arm64_abi_call_function3(
            &m_code.emit,
            (const void*)(reverse ? &mmu_write_u64_swap_from_jit : &mmu_write_u64_from_jit),
            common_arm64_arg_ptr(&m_mmu), common_arm64_arg_reg(src_reg),
            common_arm64_arg_reg(ARM64_REG_W2));
      }
      else if (access_size == 32)
      {
        common_arm64_abi_call_function3(
            &m_code.emit,
            (const void*)(reverse ? &mmu_write_u32_swap_from_jit : &mmu_write_u32_from_jit),
            common_arm64_arg_ptr(&m_mmu), common_arm64_arg_reg(src_reg),
            common_arm64_arg_reg(ARM64_REG_W2));
      }
      else if (access_size == 16)
      {
        common_arm64_abi_call_function3(
            &m_code.emit,
            (const void*)(reverse ? &mmu_write_u16_swap_from_jit : &mmu_write_u16_from_jit),
            common_arm64_arg_ptr(&m_mmu), common_arm64_arg_reg(src_reg),
            common_arm64_arg_reg(ARM64_REG_W2));
      }
      else
      {
        common_arm64_abi_call_function3(&m_code.emit, (const void*)(&mmu_write_u8_from_jit),
                                        common_arm64_arg_ptr(&m_mmu), common_arm64_arg_reg(src_reg),
                                        common_arm64_arg_reg(ARM64_REG_W2));
      }
    }
    else if (flags & BackPatchInfo::FLAG_ZERO_256)
    {
      common_arm64_abi_call_function2(&m_code.emit, (const void*)(&mmu_clear_dcache_line_from_jit),
                                      common_arm64_arg_ptr(&m_mmu),
                                      common_arm64_arg_reg(ARM64_REG_W1));
    }
    else
    {
      if (access_size == 64)
        common_arm64_abi_call_function2(&m_code.emit, (const void*)(&mmu_read_u64_from_jit),
                                        common_arm64_arg_ptr(&m_mmu),
                                        common_arm64_arg_reg(ARM64_REG_W1));
      else if (access_size == 32)
        common_arm64_abi_call_function2(&m_code.emit, (const void*)(&mmu_read_u32_from_jit),
                                        common_arm64_arg_ptr(&m_mmu),
                                        common_arm64_arg_reg(ARM64_REG_W1));
      else if (access_size == 16)
        common_arm64_abi_call_function2(&m_code.emit, (const void*)(&mmu_read_u16_from_jit),
                                        common_arm64_arg_ptr(&m_mmu),
                                        common_arm64_arg_reg(ARM64_REG_W1));
      else
        common_arm64_abi_call_function2(&m_code.emit, (const void*)(&mmu_read_u8_from_jit),
                                        common_arm64_arg_ptr(&m_mmu),
                                        common_arm64_arg_reg(ARM64_REG_W1));
    }

    common_arm64_fp_abi_pop_registers(&m_code.emit, fprs_to_push.m_val, ARM64_REG_X30);
    common_arm64_abi_pop_registers(&m_code.emit, (gprs_to_push & ~gprs_to_push_early).m_val, 0);

    if (memcheck)
    {
      const u64 early_push_count = (gprs_to_push & gprs_to_push_early).Count();
      const u64 early_push_size = Common::AlignUp(early_push_count, 2) * 8;

      WriteConditionalExceptionExit(EXCEPTION_DSI, temp_gpr, temp_fpr, early_push_size);
    }

    if (flags & BackPatchInfo::FLAG_LOAD)
    {
      ARM64Reg src_reg = access_size == 64 ? ARM64_REG_X0 : ARM64_REG_W0;

      if (flags & BackPatchInfo::FLAG_PAIR)
      {
        // Compensate for the Read_ functions swapping the whole read instead of each pair
        const ARM64Reg dst_reg = flags & BackPatchInfo::FLAG_FLOAT ? src_reg : RS;
        SwapPairs(&m_code.emit, dst_reg, src_reg, flags);
        src_reg = dst_reg;
      }

      if (flags & BackPatchInfo::FLAG_FLOAT)
      {
        if (access_size == 64)
          common_arm64_fp_fmov(&m_code.emit, common_arm64_encode_reg_to_double(RS), src_reg, false);
        else
          common_arm64_fp_fmov(&m_code.emit, common_arm64_encode_reg_to_single(RS), src_reg, false);

        src_reg = RS;
      }

      ByteswapAfterLoad(&m_code.emit, RS, src_reg, flags, false, false);
    }

    common_arm64_abi_pop_registers(&m_code.emit, (gprs_to_push & gprs_to_push_early).m_val, 0);
  }

  if (in_far_code)
  {
    if (has_slow_access_fixup)
    {
      arm64_fixup_branch_t done = common_arm64_b(&m_code.emit);
      SwitchToNearCode();
      common_arm64_set_jump_target(&m_code.emit, done);
    }
    else
    {
      common_arm64_ret(&m_code.emit, ARM64_REG_X30);
      SwitchToNearCode();
    }
  }
}

void JitArm64::FlushPPCStateBeforeSlowAccess(ARM64Reg temp_gpr)
{
  // PC is used for profiling where to insert gather pipe
  // interrupt checks, and printing accurate PC locations in debug logs.
  common_arm64_movi2r(&m_code.emit, temp_gpr, js.compilerPC);
  common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, temp_gpr, PPC_REG, PPCSTATE_OFF(pc));
}

bool JitArm64::HandleFastmemFault(SContext* ctx)
{
  const u8* pc = reinterpret_cast<const u8*>(ctx->CTX_PC);
  auto slow_handler_iter = m_fault_to_handler.upper_bound(pc);

  // no fastmem area found
  if (slow_handler_iter == m_fault_to_handler.end())
    return false;

  const u8* fastmem_area_start = slow_handler_iter->second.fast_access_code;
  const u8* fastmem_area_end = slow_handler_iter->first;

  // no overlapping fastmem area found
  if (pc < fastmem_area_start)
    return false;

  const Common::ScopedJITPageWriteAndNoExecute enable_jit_page_writes(m_code.region);
  arm64_emitter_t emitter =
      common_arm64_emitter(const_cast<u8*>(fastmem_area_start), const_cast<u8*>(fastmem_area_end));

  emitter.writable_region_diff = m_code.writable_region_diff;

  common_arm64_bl_to(&emitter, slow_handler_iter->second.slow_access_code);

  while (common_arm64_get_code_ptr(&emitter) < fastmem_area_end)
    common_arm64_nop(&emitter);

  m_fault_to_handler.erase(slow_handler_iter);

  common_arm64_flush_icache(&emitter);

  ctx->CTX_PC = reinterpret_cast<std::uintptr_t>(fastmem_area_start);
  return true;
}
