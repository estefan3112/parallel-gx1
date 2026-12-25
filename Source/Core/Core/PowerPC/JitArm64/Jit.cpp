// Copyright 2014 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/JitArm64/Jit.h"

#include <retro_miscellaneous.h>

#include <cinttypes>
#include <cstdio>
#include <utility>

#include "Common/Arm64Emitter.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/MathUtil.h"
#include "Common/MsgHandler.h"
#include "Common/StringUtil.h"
#include "Common/Swap.h"

#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/HLE/HLE.h"
#include "Core/HW/CPU.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/Host.h"
#include "Core/PowerPC/Interpreter/Interpreter.h"
#include "Core/PowerPC/JitArm64/JitArm64_RegCache.h"
#include "Core/PowerPC/JitCommon/ConstantPropagation.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"
#include "Core/SystemC.h"

#ifdef __SWITCH__
// All of it is taken from the heap at once there
constexpr size_t CODE_SIZE_UNIT = 1024 * 1024 * 16;
#else
constexpr size_t CODE_SIZE_UNIT = 1024 * 1024 * 64;
#endif
constexpr size_t NEAR_CODE_SIZE = CODE_SIZE_UNIT;
// We use a bigger farcode size for JitArm64 than Jit64, because JitArm64 always emits farcode
// for the slow path of each loadstore instruction. Jit64 postpones emitting farcode until the
// farcode actually is needed, saving it from having to emit farcode for most instructions.
// TODO: Perhaps implement something similar to Jit64. But using more RAM isn't much of a problem.
constexpr size_t FAR_CODE_SIZE = CODE_SIZE_UNIT;
constexpr size_t TOTAL_CODE_SIZE = NEAR_CODE_SIZE * 2 + FAR_CODE_SIZE * 2;

JitArm64::JitArm64(Core::System& system)
{
  jit_base_construct(this, &system, CPU_CORE_JITARM64);
  routines = this;
  code_emitter = &m_code.emit;
}

JitArm64::~JitArm64()
{
  free_range_set_free(&m_free_ranges_near_0);
  free_range_set_free(&m_free_ranges_near_1);
  free_range_set_free(&m_free_ranges_far_0);
  free_range_set_free(&m_free_ranges_far_1);
  jit_base_destroy(this);
}

void JitArm64::Init()
{
  jit_base_init_fastmem_arena(this);

  jit_base_refresh_config(this);

  // We want the regions to be laid out in this order in memory:
  // m_far_code_0, m_near_code_0, m_near_code_1, m_far_code_1.
  // AddChildCodeSpace grabs space from the end of the parent region,
  // so we have to call AddChildCodeSpace in reverse order.
  common_arm64_block_alloc_code_space(&m_code, TOTAL_CODE_SIZE);
  common_arm64_block_add_child_code_space(&m_code, &m_far_code_1, FAR_CODE_SIZE);
  common_arm64_block_add_child_code_space(&m_code, &m_near_code_1, NEAR_CODE_SIZE);
  common_arm64_block_add_child_code_space(&m_code, &m_near_code_0, NEAR_CODE_SIZE);
  common_arm64_block_add_child_code_space(&m_code, &m_far_code_0, FAR_CODE_SIZE);
  ASSERT(m_far_code_0.emit.code_end == common_arm64_get_code_ptr(&m_near_code_0.emit));
  ASSERT(m_near_code_0.emit.code_end == common_arm64_get_code_ptr(&m_near_code_1.emit));
  ASSERT(m_near_code_1.emit.code_end == common_arm64_get_code_ptr(&m_far_code_1.emit));

  jo.optimizeGatherPipe = true;
  SetBlockLinkingEnabled(true);
  SetOptimizationEnabled(true);
  gpr.Init(this);
  fpr.Init(this);
  jit_blocks_init(&blocks);

  jit_base_init_blr_optimization(this);

  GenerateAsmAndResetFreeMemoryRanges();
}

void JitArm64::SetBlockLinkingEnabled(bool enabled)
{
  jo.enableBlocklink = enabled && !g_core_config.jit_no_block_linking;
}

void JitArm64::SetOptimizationEnabled(bool enabled)
{
  if (enabled)
  {
    analyzer.options |= PPC_ANALYST_CONDITIONAL_CONTINUE;
    analyzer.options |= PPC_ANALYST_CARRY_MERGE;
    analyzer.options |= PPC_ANALYST_BRANCH_FOLLOW;
  }
  else
  {
    analyzer.options &= ~PPC_ANALYST_CONDITIONAL_CONTINUE;
    analyzer.options &= ~PPC_ANALYST_CARRY_MERGE;
    analyzer.options &= ~PPC_ANALYST_BRANCH_FOLLOW;
  }
}

bool JitArm64::HandleFault(uintptr_t access_address, SContext* ctx)
{
  // Ifdef this since the exception handler runs on a separate thread on macOS (ARM)
#if !(defined(__APPLE__) && defined(_M_ARM_64))
  // We can't handle any fault from other threads.
  if (!core_is_cpu_thread())
  {
    ERROR_LOG(DYNA_REC, "Exception handler - Not on CPU thread");
    DoBacktrace(access_address, ctx);
    return false;
  }
#endif

  bool success = false;
  bool missing;

  // If the fault is in JIT code space, look for fastmem areas.
  if (common_arm64_block_is_in_space_or_child_space(&m_code, reinterpret_cast<u8*>(ctx->CTX_PC)))
  {
    auto& memory = m_system->GetMemory();
    if (mem_is_address_in_fastmem_area(&memory, reinterpret_cast<u8*>(access_address)))
    {
      const uintptr_t memory_base = reinterpret_cast<uintptr_t>(
          m_ppc_state->msr.DR ? memory.logical_base : memory.physical_base);

      if (access_address < memory_base || access_address >= memory_base + 0x1'0000'0000)
      {
        ERROR_LOG(DYNA_REC,
                  "JitArm64 address calculation overflowed. This should never happen! "
                  "PC %#018" PRIx64 ", access address %#018" PRIx64 ", memory base %#018" PRIx64
                  ", MSR.DR %u, mem_ptr %p, pbase %p, lbase %p",
                  static_cast<u64>(ctx->CTX_PC), static_cast<u64>(access_address),
                  static_cast<u64>(memory_base), static_cast<unsigned>(m_ppc_state->msr.DR),
                  static_cast<const void*>(m_ppc_state->mem_ptr),
                  static_cast<const void*>(memory.physical_base),
                  static_cast<const void*>(memory.logical_base));
      }
      // a page the game's page table maps, not mapped on the host yet: mapped now, the access
      // runs again and stays fast
      else if (m_ppc_state->msr.DR &&
               mmu_map_page_for_fastmem_fault(m_mmu, static_cast<u32>(access_address - memory_base),
                                              &missing))
      {
        success = true;
      }
      else
      {
        success = HandleFastmemFault(ctx);
      }
    }
  }

  if (!success)
  {
    ERROR_LOG(DYNA_REC, "Exception handler - Unhandled fault");
    DoBacktrace(access_address, ctx);
  }
  return success;
}

void JitArm64::ClearCache()
{
  m_fault_to_handler.clear();

  jit_blocks_clear(&blocks);
  jit_blocks_clear_ranges_to_free(&blocks);
  common_jit_page_write_enable_execute_disable(m_code.region);
  common_arm64_block_clear_code_space(&m_far_code_0);
  common_arm64_block_clear_code_space(&m_near_code_0);
  common_arm64_block_clear_code_space(&m_near_code_1);
  common_arm64_block_clear_code_space(&m_far_code_1);
  jit_base_refresh_config(this);

  GenerateAsmAndResetFreeMemoryRanges();
  common_jit_page_write_disable_execute_enable(m_code.region);
}

void JitArm64::GenerateAsmAndResetFreeMemoryRanges()
{
  common_arm64_block_set_code_ptr(&m_code, m_near_code_1.emit.code, m_near_code_1.emit.code_end,
                                  false);
  common_arm64_block_set_code_ptr(&m_far_code, m_far_code_1.emit.code, m_far_code_1.emit.code_end,
                                  false);

  const u8* routines_near_start = common_arm64_get_code_ptr(&m_code.emit);
  const u8* routines_far_start = common_arm64_get_code_ptr(&m_far_code.emit);

  GenerateAsm();

  const u8* routines_near_end = common_arm64_get_code_ptr(&m_code.emit);
  const u8* routines_far_end = common_arm64_get_code_ptr(&m_far_code.emit);

  ResetFreeMemoryRanges(routines_near_end - routines_near_start,
                        routines_far_end - routines_far_start);

}

void JitArm64::FreeRanges()
{
  // Check if any code blocks have been freed in the block cache and transfer this information to
  // the local rangesets to allow overwriting them with new code.
  size_t range;
  for (range = 0; range < blocks.free_near.count; range++)
  {
    u8* const from = blocks.free_near.data[range].from;
    u8* const to = blocks.free_near.data[range].to;
    const auto first_fastmem_area = m_fault_to_handler.upper_bound(from);
    auto last_fastmem_area = first_fastmem_area;
    const auto end = m_fault_to_handler.end();
    while (last_fastmem_area != end && last_fastmem_area->first <= to)
      ++last_fastmem_area;
    m_fault_to_handler.erase(first_fastmem_area, last_fastmem_area);

    if (from < m_near_code_0.emit.code_end)
      free_range_set_insert(&m_free_ranges_near_0, from, to);
    else
      free_range_set_insert(&m_free_ranges_near_1, from, to);
  }
  for (range = 0; range < blocks.free_far.count; range++)
  {
    u8* const from = blocks.free_far.data[range].from;
    u8* const to = blocks.free_far.data[range].to;
    if (from < m_far_code_0.emit.code_end)
      free_range_set_insert(&m_free_ranges_far_0, from, to);
    else
      free_range_set_insert(&m_free_ranges_far_1, from, to);
  }
  jit_blocks_clear_ranges_to_free(&blocks);
}

void JitArm64::ResetFreeMemoryRanges(size_t routines_near_size, size_t routines_far_size)
{
  // Set the near and far code regions as unused.
  free_range_set_clear(&m_free_ranges_far_0);
  free_range_set_insert(&m_free_ranges_far_0, m_far_code_0.emit.code + routines_near_size,
                        m_far_code_0.emit.code_end);
  free_range_set_clear(&m_free_ranges_near_0);
  free_range_set_insert(&m_free_ranges_near_0, m_near_code_0.emit.code,
                        m_near_code_0.emit.code_end);
  free_range_set_clear(&m_free_ranges_near_1);
  free_range_set_insert(&m_free_ranges_near_1, m_near_code_1.emit.code + routines_near_size,
                        m_near_code_1.emit.code_end);
  free_range_set_clear(&m_free_ranges_far_1);
  free_range_set_insert(&m_free_ranges_far_1, m_far_code_1.emit.code + routines_far_size,
                        m_far_code_1.emit.code_end);
}

void JitArm64::Shutdown()
{
  auto& memory = m_system->GetMemory();
  mem_shutdown_fastmem_arena(&memory);
  common_arm64_block_free_code_space(&m_code);
  jit_blocks_shutdown(&blocks);
}

void JitArm64::FallBackToInterpreter(UGeckoInstruction inst)
{
  FlushCarry();
  gpr.Flush(FlushMode::Full, ARM64_REG_INVALID_REG, IgnoreDiscardedRegisters::Yes);
  fpr.Flush(FlushMode::Full, ARM64_REG_INVALID_REG, IgnoreDiscardedRegisters::Yes);

  if (js.op->canEndBlock)
  {
    // also flush the program counter
    auto WA = gpr.GetScopedReg();
    common_arm64_movi2r(&m_code.emit, WA, js.compilerPC);
    common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(pc));
    common_arm64_add_imm(&m_code.emit, WA, WA, 4, false);
    common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(npc));
  }

  interp_instruction_t instr = ppc_get_op_info(inst)->interpret;
  common_arm64_abi_call_function2(&m_code.emit, (const void*)(instr),
                                  common_arm64_arg_ptr(m_system->GetInterpreter()),
                                  common_arm64_arg_imm32(inst.hex));

  // If the instruction wrote to any registers which were marked as discarded,
  // we must mark them as no longer discarded
  gpr.ResetRegisters(js.op->regsOut);
  fpr.ResetRegisters(ppc_code_op_fregs_out(js.op));
  gpr.ResetCRRegisters(js.op->crOut);

  // We must also update constant propagation
  m_constant_propagation.ClearGPRs(js.op->regsOut);

  if (js.op->opinfo->flags & FL_SET_MSR)
    EmitUpdateMembase();

  if (js.op->canEndBlock)
  {
    if (js.isLastInstruction)
    {
      auto WA = gpr.GetScopedReg();
      common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(npc));
      WriteExceptionExit(WA);
    }
    else
    {
      // only exit if ppcstate.npc was changed
      auto WA = gpr.GetScopedReg();
      common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(npc));
      {
        auto WB = gpr.GetScopedReg();
        common_arm64_movi2r(&m_code.emit, WB, js.compilerPC + 4);
        common_arm64_cmp(&m_code.emit, WB, WA);
      }
      arm64_fixup_branch_t c = common_arm64_b_cc(&m_code.emit, CC_EQ);
      WriteExceptionExit(WA);
      common_arm64_set_jump_target(&m_code.emit, c);
    }
  }
  else if (jit_base_should_handle_fp_exception(this, js.op))
  {
    WriteConditionalExceptionExit(EXCEPTION_PROGRAM);
  }

  if (jo.memcheck && (js.op->opinfo->flags & FL_LOADSTORE))
  {
    WriteConditionalExceptionExit(EXCEPTION_DSI);
  }
}

void JitArm64::HLEFunction(u32 hook_index)
{
  FlushCarry();
  gpr.Flush(FlushMode::Full, ARM64_REG_INVALID_REG);
  fpr.Flush(FlushMode::Full, ARM64_REG_INVALID_REG);

  common_arm64_abi_call_function1(&m_code.emit, (const void*)(&hle_execute),
                                  common_arm64_arg_imm32(hook_index));
}

void JitArm64::DoNothing(UGeckoInstruction inst)
{
  // Yup, just don't do anything.
}

void JitArm64::Cleanup()
{
  if (jo.optimizeGatherPipe && js.fifoBytesSinceCheck > 0)
  {
    static_assert(PPCSTATE_OFF(gather_pipe_ptr) <= 504);
    static_assert(PPCSTATE_OFF(gather_pipe_ptr) + 8 == PPCSTATE_OFF(gather_pipe_base_ptr));
    common_arm64_ldp(&m_code.emit, ARM64_INDEX_SIGNED, ARM64_REG_X0, ARM64_REG_X1, PPC_REG,
                     PPCSTATE_OFF(gather_pipe_ptr));
    common_arm64_sub(&m_code.emit, ARM64_REG_X0, ARM64_REG_X0, ARM64_REG_X1);
    common_arm64_cmp_imm(&m_code.emit, ARM64_REG_X0, GATHER_PIPE_SIZE, false);
    arm64_fixup_branch_t exit = common_arm64_b_cc(&m_code.emit, CC_LT);
    common_arm64_abi_call_function1(&m_code.emit, (const void*)(&gp_fifo_update_gather_pipe),
                                    common_arm64_arg_ptr(&m_system->GetGPFifo()));
    common_arm64_set_jump_target(&m_code.emit, exit);
  }

  if (m_ppc_state->feature_flags & FEATURE_FLAG_PERFMON)
  {
    common_arm64_abi_call_function4(
        &m_code.emit, (const void*)(&ppc_update_performance_monitor),
        common_arm64_arg_imm32(js.downcountAmount), common_arm64_arg_imm32(js.numLoadStoreInst),
        common_arm64_arg_imm32(js.numFloatingPointInst), common_arm64_arg_ptr(m_ppc_state));
  }
}

void JitArm64::DoDownCount()
{
  common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, ARM64_REG_W0, PPC_REG,
                   PPCSTATE_OFF(downcount));
  common_arm64_subsi2r(&m_code.emit, ARM64_REG_W0, ARM64_REG_W0, js.downcountAmount, ARM64_REG_W1);
  common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, ARM64_REG_W0, PPC_REG,
                   PPCSTATE_OFF(downcount));
}

void JitArm64::ResetStack()
{
  if (!m_enable_blr_optimization)
    return;

  common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, ARM64_REG_X0, PPC_REG,
                   PPCSTATE_OFF(stored_stack_pointer));
  common_arm64_add_imm(&m_code.emit, ARM64_REG_SP, ARM64_REG_X0, 0, false);
}

// Branches while the guest's unreturned calls are within the budget. Overwrites the flags.
arm64_fixup_branch_t JitArm64::CheckBLRStack(ARM64Reg scratch)
{
  common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, scratch, PPC_REG,
                   PPCSTATE_OFF(blr_stack_limit));
  common_arm64_cmp_opt(&m_code.emit, ARM64_REG_SP, scratch,
                       common_arm64_arith_option_extend(scratch, ARM64_EXTEND_UXTX, 0));
  return common_arm64_b_cc(&m_code.emit, CC_CS);
}

// Past the budget, drops the frames and goes to the destination (DISPATCHER_PC already, when
// nullptr) through the dispatcher
void JitArm64::WriteDeepCallExit(const u32* destination)
{
  arm64_fixup_branch_t in_budget = CheckBLRStack(ARM64_REG_X0);
  const bool switch_to_far_code = !IsInFarCode();
  if (switch_to_far_code)
  {
    arm64_fixup_branch_t too_deep = common_arm64_b(&m_code.emit);
    SwitchToFarCode();
    common_arm64_set_jump_target(&m_code.emit, too_deep);
  }
  ResetStack();
  if (destination)
    common_arm64_movi2r(&m_code.emit, DISPATCHER_PC, *destination);
  DoDownCount();
  common_arm64_b_to(&m_code.emit, dispatcher);
  if (switch_to_far_code)
    SwitchToNearCode();
  common_arm64_set_jump_target(&m_code.emit, in_budget);
}

void JitArm64::IntializeSpeculativeConstants()
{
  // If the block depends on an input register which looks like a gather pipe or MMIO related
  // constant, guess that it is actually a constant input, and specialize the block based on this
  // assumption. This happens when there are branches in code writing to the gather pipe, but only
  // the first block loads the constant.
  // Insert a check at the start of the block to verify that the value is actually constant.
  // This can save a lot of backpatching and optimize gather pipe writes in more places.
  const u8* fail = nullptr;
  for (u32 left = code_block.gpr_inputs; left != 0; left &= left - 1)
  {
    const u32 i = compat_ctz(left);
    u32 compile_time_value = m_ppc_state->gpr[i];
    if (mmu_is_optimizable_gather_pipe_write(m_mmu, compile_time_value) ||
        mmu_is_optimizable_gather_pipe_write(m_mmu, compile_time_value - 0x8000) ||
        compile_time_value == 0xCC000000)
    {
      if (!fail)
      {
        SwitchToFarCode();
        fail = common_arm64_get_code_ptr(&m_code.emit);
        common_arm64_movi2r(&m_code.emit, DISPATCHER_PC, js.blockStart);
        common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, DISPATCHER_PC, PPC_REG,
                         PPCSTATE_OFF(pc));
        common_arm64_abi_call_function2(
            &m_code.emit, (const void*)(&jiti_compile_exception_check),
            common_arm64_arg_ptr(m_system->GetJitInterface()),
            common_arm64_arg_imm32(static_cast<u32>(JITI_EXCEPTION_SPECULATIVE_CONSTANTS)));
        common_arm64_b_to(&m_code.emit, dispatcher_no_check);
        SwitchToNearCode();
      }

      {
        auto tmp = gpr.GetScopedReg();
        ARM64Reg value = gpr.R(i);
        common_arm64_movi2r(&m_code.emit, tmp, compile_time_value);
        common_arm64_cmp(&m_code.emit, value, tmp);
      }

      arm64_fixup_branch_t no_fail = common_arm64_b_cc(&m_code.emit, CCFlags::CC_EQ);
      common_arm64_b_to(&m_code.emit, fail);
      common_arm64_set_jump_target(&m_code.emit, no_fail);

      gpr.SetImmediate(i, compile_time_value, true);
    }
  }
}

void JitArm64::EmitUpdateMembase()
{
  common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, MEM_REG, PPC_REG, PPCSTATE_OFF(mem_ptr));
}

void JitArm64::MSRUpdated(u32 msr)
{
  // Update mem_ptr
  auto& memory = m_system->GetMemory();
  common_arm64_movp2r(&m_code.emit, MEM_REG,
                      (msr >> MSR_DR_SHIFT & 1) ?
                          (jo.fastmem ? memory.logical_base : memory.logical_page_mappings_base) :
                          (jo.fastmem ? memory.physical_base : memory.physical_page_mappings_base));
  common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, MEM_REG, PPC_REG, PPCSTATE_OFF(mem_ptr));

  // Update feature_flags
  static_assert(MSR_DR_SHIFT == 4);
  static_assert(MSR_IR_SHIFT == 5);
  static_assert(FEATURE_FLAG_MSR_DR == 1 << 0);
  static_assert(FEATURE_FLAG_MSR_IR == 1 << 1);
  const u32 other_feature_flags = m_ppc_state->feature_flags & ~0x3;
  const u32 feature_flags = other_feature_flags | ((msr >> 4) & 0x3);
  if (feature_flags == 0)
  {
    common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, ARM64_REG_WZR, PPC_REG,
                     PPCSTATE_OFF(feature_flags));
  }
  else
  {
    auto WA = gpr.GetScopedReg();
    common_arm64_movi2r(&m_code.emit, WA, feature_flags);
    common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(feature_flags));
  }

  // Call PageTableUpdatedFromJit if needed
  if (msr >> MSR_DR_SHIFT & 1)
  {
    gpr.Flush(FlushMode::Full, ARM64_REG_INVALID_REG);
    fpr.Flush(FlushMode::Full, ARM64_REG_INVALID_REG);

    auto WA = gpr.GetScopedReg();

    static_assert(PPCSTATE_OFF(pagetable_update_pending) < 0x1000);
    common_arm64_ldrb(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG,
                      PPCSTATE_OFF(pagetable_update_pending));
    arm64_fixup_branch_t update_not_pending = common_arm64_cbz(&m_code.emit, WA);
    common_arm64_abi_call_function1(&m_code.emit, (const void*)(&mmu_page_table_updated),
                                    common_arm64_arg_ptr(&m_system->GetMMU()));
    common_arm64_set_jump_target(&m_code.emit, update_not_pending);
  }
}

void JitArm64::MSRUpdated(ARM64Reg msr)
{
  auto WA = gpr.GetScopedReg();
  ARM64Reg XA = common_arm64_encode_reg_to_64(WA);

  // Update mem_ptr
  auto& memory = m_system->GetMemory();
  common_arm64_movp2r(&m_code.emit, MEM_REG,
                      jo.fastmem ? memory.logical_base : memory.logical_page_mappings_base);
  common_arm64_movp2r(&m_code.emit, XA,
                      jo.fastmem ? memory.physical_base : memory.physical_page_mappings_base);
  common_arm64_tst_imm(&m_code.emit, msr,
                       common_arm64_logical_imm(1ULL << MSR_DR_SHIFT, ARM64_GPR_B32));
  common_arm64_csel(&m_code.emit, MEM_REG, MEM_REG, XA, CCFlags::CC_NEQ);
  common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, MEM_REG, PPC_REG, PPCSTATE_OFF(mem_ptr));

  // Update feature_flags
  static_assert(MSR_DR_SHIFT == 4);
  static_assert(MSR_IR_SHIFT == 5);
  static_assert(FEATURE_FLAG_MSR_DR == 1 << 0);
  static_assert(FEATURE_FLAG_MSR_IR == 1 << 1);
  const u32 other_feature_flags = m_ppc_state->feature_flags & ~0x3;
  common_arm64_ubfx(&m_code.emit, WA, msr, 4, 2);
  if (other_feature_flags != 0)
    common_arm64_orr_imm(&m_code.emit, WA, WA,
                         common_arm64_logical_imm(other_feature_flags, ARM64_GPR_B32));
  common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(feature_flags));

  // Call PageTableUpdatedFromJit if needed
  common_arm64_mov(&m_code.emit, WA, msr);
  gpr.Flush(FlushMode::Full, ARM64_REG_INVALID_REG);
  fpr.Flush(FlushMode::Full, ARM64_REG_INVALID_REG);
  arm64_fixup_branch_t dr_unset = common_arm64_tbz(&m_code.emit, WA, u8(MSR_DR_SHIFT));
  static_assert(PPCSTATE_OFF(pagetable_update_pending) < 0x1000);
  common_arm64_ldrb(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG,
                    PPCSTATE_OFF(pagetable_update_pending));
  arm64_fixup_branch_t update_not_pending = common_arm64_cbz(&m_code.emit, WA);
  common_arm64_abi_call_function1(&m_code.emit, (const void*)(&mmu_page_table_updated),
                                  common_arm64_arg_ptr(&m_system->GetMMU()));
  common_arm64_set_jump_target(&m_code.emit, update_not_pending);
  common_arm64_set_jump_target(&m_code.emit, dr_unset);
}

void JitArm64::WriteExit(u32 destination, bool LK, u32 exit_address_after_return,
                         ARM64Reg exit_address_after_return_reg)
{
  Cleanup();

  LK &= m_enable_blr_optimization;

  if (LK && m_check_blr_stack)
    WriteDeepCallExit(&destination);

  DoDownCount();

  const u8* host_address_after_return = nullptr;
  if (LK)
  {
    // Push {ARM_PC (64-bit); PPC_PC (32-bit); feature_flags (32-bit)} on the stack
    ARM64Reg reg_to_push = ARM64_REG_X1;
    const u64 feature_flags = m_ppc_state->feature_flags;
    if (exit_address_after_return_reg == ARM64_REG_INVALID_REG)
    {
      common_arm64_movi2r(&m_code.emit, ARM64_REG_X1,
                          feature_flags << 32 | exit_address_after_return);
    }
    else if (feature_flags == 0)
    {
      reg_to_push = common_arm64_encode_reg_to_64(exit_address_after_return_reg);
    }
    else
    {
      common_arm64_orri2r(&m_code.emit, ARM64_REG_X1,
                          common_arm64_encode_reg_to_64(exit_address_after_return_reg),
                          feature_flags << 32, ARM64_REG_X1);
    }
    constexpr s32 adr_offset = JIT_ARM64_LINK_SIZE + sizeof(u32) * 2;
    host_address_after_return = common_arm64_get_code_ptr(&m_code.emit) + adr_offset;
    common_arm64_adr(&m_code.emit, ARM64_REG_X0, adr_offset);
    common_arm64_stp(&m_code.emit, ARM64_INDEX_PRE, ARM64_REG_X0, reg_to_push, ARM64_REG_SP, -16);
  }

  constexpr size_t primary_farcode_size = 3 * sizeof(u32);
  const bool switch_to_far_code = !IsInFarCode();
  const u8* primary_farcode_addr;
  if (switch_to_far_code)
  {
    SwitchToFarCode();
    primary_farcode_addr = common_arm64_get_code_ptr(&m_code.emit);
    SwitchToNearCode();
  }
  else
  {
    primary_farcode_addr = common_arm64_get_code_ptr(&m_code.emit) + JIT_ARM64_LINK_SIZE +
                           (LK ? JIT_ARM64_LINK_SIZE : 0);
  }
  const u8* return_farcode_addr = primary_farcode_addr + primary_farcode_size;

  jit_block_t* b = js.curBlock;
  jit_exit_t exit = {};
  exit.address = destination;
  exit.code = m_code.emit.code;
  exit.linked = false;
  exit.call = LK;
  exit.far_code = primary_farcode_addr;
  jit_blocks_add_exit(&blocks, b, &exit);

  jit_arm64_emit_link(this, &m_code.emit, &exit, nullptr);

  if (LK)
  {
    DEBUG_ASSERT(common_arm64_get_code_ptr(&m_code.emit) == host_address_after_return ||
                 m_code.emit.write_failed);

    // Write the regular exit node after the return.
    exit.address = exit_address_after_return;
    exit.code = m_code.emit.code;
    exit.linked = false;
    exit.call = false;
    exit.far_code = return_farcode_addr;
    jit_blocks_add_exit(&blocks, b, &exit);

    jit_arm64_emit_link(this, &m_code.emit, &exit, nullptr);
  }

  if (switch_to_far_code)
    SwitchToFarCode();
  DEBUG_ASSERT(common_arm64_get_code_ptr(&m_code.emit) == primary_farcode_addr ||
               m_code.emit.write_failed);
  common_arm64_movi2r(&m_code.emit, DISPATCHER_PC, destination);
  if (LK)
    common_arm64_bl_to(&m_code.emit, GetAsmRoutines()->do_timing);
  else
    common_arm64_b_to(&m_code.emit, GetAsmRoutines()->do_timing);

  if (LK)
  {
    if (common_arm64_get_code_ptr(&m_code.emit) == return_farcode_addr - sizeof(u32))
      common_arm64_brk(&m_code.emit, 101);
    DEBUG_ASSERT(common_arm64_get_code_ptr(&m_code.emit) == return_farcode_addr ||
                 m_code.emit.write_failed);
    common_arm64_movi2r(&m_code.emit, DISPATCHER_PC, exit_address_after_return);
    common_arm64_b_to(&m_code.emit, GetAsmRoutines()->do_timing);
  }

  if (switch_to_far_code)
    SwitchToNearCode();
}

void JitArm64::WriteExit(ARM64Reg dest, bool LK, u32 exit_address_after_return,
                         ARM64Reg exit_address_after_return_reg)
{
  if (dest != DISPATCHER_PC)
    common_arm64_mov(&m_code.emit, DISPATCHER_PC, dest);

  Cleanup();

  LK &= m_enable_blr_optimization;

  if (LK && m_check_blr_stack)
    WriteDeepCallExit(nullptr);

  DoDownCount();

  if (!LK)
  {
    common_arm64_b_to(&m_code.emit, dispatcher);
  }
  else
  {
    // Push {ARM_PC (64-bit); PPC_PC (32-bit); feature_flags (32-bit)} on the stack
    ARM64Reg reg_to_push = ARM64_REG_X1;
    const u64 feature_flags = m_ppc_state->feature_flags;
    if (exit_address_after_return_reg == ARM64_REG_INVALID_REG)
    {
      common_arm64_movi2r(&m_code.emit, ARM64_REG_X1,
                          feature_flags << 32 | exit_address_after_return);
    }
    else if (feature_flags == 0)
    {
      reg_to_push = common_arm64_encode_reg_to_64(exit_address_after_return_reg);
    }
    else
    {
      common_arm64_orri2r(&m_code.emit, ARM64_REG_X1,
                          common_arm64_encode_reg_to_64(exit_address_after_return_reg),
                          feature_flags << 32, ARM64_REG_X1);
    }
    constexpr s32 adr_offset = sizeof(u32) * 3;
    const u8* host_address_after_return = common_arm64_get_code_ptr(&m_code.emit) + adr_offset;
    common_arm64_adr(&m_code.emit, ARM64_REG_X0, adr_offset);
    common_arm64_stp(&m_code.emit, ARM64_INDEX_PRE, ARM64_REG_X0, reg_to_push, ARM64_REG_SP, -16);

    common_arm64_bl_to(&m_code.emit, dispatcher);
    DEBUG_ASSERT(common_arm64_get_code_ptr(&m_code.emit) == host_address_after_return ||
                 m_code.emit.write_failed);

    // Write the regular exit node after the return.
    jit_block_t* b = js.curBlock;
    jit_exit_t exit = {};
    exit.address = exit_address_after_return;
    exit.code = m_code.emit.code;
    exit.linked = false;
    exit.call = false;
    const bool switch_to_far_code = !IsInFarCode();
    if (switch_to_far_code)
    {
      SwitchToFarCode();
      exit.far_code = common_arm64_get_code_ptr(&m_code.emit);
      SwitchToNearCode();
    }
    else
    {
      exit.far_code = common_arm64_get_code_ptr(&m_code.emit) + JIT_ARM64_LINK_SIZE;
    }
    jit_blocks_add_exit(&blocks, b, &exit);

    jit_arm64_emit_link(this, &m_code.emit, &exit, nullptr);

    if (switch_to_far_code)
      SwitchToFarCode();
    common_arm64_movi2r(&m_code.emit, DISPATCHER_PC, exit_address_after_return);
    common_arm64_b_to(&m_code.emit, GetAsmRoutines()->do_timing);
    if (switch_to_far_code)
      SwitchToNearCode();
  }
}

void JitArm64::FakeLKExit(u32 exit_address_after_return, ARM64Reg exit_address_after_return_reg)
{
  if (!m_enable_blr_optimization)
    return;

  // We may need to fake the BLR stack on inlined CALL instructions.
  // Else we can't return to this location any more.
  if (exit_address_after_return_reg != ARM64_REG_W30)
  {
    // Do not lock W30 if it is the same as the exit address register, since
    // it's already locked. It'll only get clobbered at the BL (below) where
    // we do not need its value anymore.
    // NOTE: This means W30 won't contain the return address anymore after this
    // function has been called!
    gpr.Lock(ARM64_REG_W30);
  }

  const u8* host_address_after_return;
  arm64_fixup_branch_t too_deep;
  {
    // Push {ARM_PC (64-bit); PPC_PC (32-bit); feature_flags (32-bit)} on the stack
    Arm64RegCache::ScopedARM64Reg after_reg;
    ARM64Reg reg_to_push;
    const u64 feature_flags = m_ppc_state->feature_flags;
    if (exit_address_after_return_reg == ARM64_REG_INVALID_REG)
    {
      after_reg = gpr.GetScopedReg();
      reg_to_push = common_arm64_encode_reg_to_64(after_reg);
      common_arm64_movi2r(&m_code.emit, reg_to_push,
                          feature_flags << 32 | exit_address_after_return);
    }
    else if (feature_flags == 0)
    {
      reg_to_push = common_arm64_encode_reg_to_64(exit_address_after_return_reg);
    }
    else
    {
      after_reg = gpr.GetScopedReg();
      reg_to_push = common_arm64_encode_reg_to_64(after_reg);
      common_arm64_orri2r(&m_code.emit, reg_to_push,
                          common_arm64_encode_reg_to_64(exit_address_after_return_reg),
                          feature_flags << 32, reg_to_push);
    }

    auto code_reg = gpr.GetScopedReg();
    // Past the budget no frame is made: the return goes through the dispatcher.
    if (m_check_blr_stack)
    {
      arm64_fixup_branch_t in_budget = CheckBLRStack(common_arm64_encode_reg_to_64(code_reg));
      too_deep = common_arm64_b(&m_code.emit);
      common_arm64_set_jump_target(&m_code.emit, in_budget);
    }
    constexpr s32 adr_offset = sizeof(u32) * 3;
    host_address_after_return = common_arm64_get_code_ptr(&m_code.emit) + adr_offset;
    common_arm64_adr(&m_code.emit, common_arm64_encode_reg_to_64(code_reg), adr_offset);
    common_arm64_stp(&m_code.emit, ARM64_INDEX_PRE, common_arm64_encode_reg_to_64(code_reg),
                     reg_to_push, ARM64_REG_SP, -16);
  }

  arm64_fixup_branch_t skip_exit = common_arm64_bl(&m_code.emit);
  DEBUG_ASSERT(common_arm64_get_code_ptr(&m_code.emit) == host_address_after_return ||
               m_code.emit.write_failed);
  if (exit_address_after_return_reg != ARM64_REG_W30)
  {
    gpr.Unlock(ARM64_REG_W30);
  }

  // Write the regular exit node after the return.
  jit_block_t* b = js.curBlock;
  jit_exit_t exit = {};
  exit.address = exit_address_after_return;
  exit.code = m_code.emit.code;
  exit.linked = false;
  exit.call = false;
  const bool switch_to_far_code = !IsInFarCode();
  if (switch_to_far_code)
  {
    SwitchToFarCode();
    exit.far_code = common_arm64_get_code_ptr(&m_code.emit);
    SwitchToNearCode();
  }
  else
  {
    exit.far_code = common_arm64_get_code_ptr(&m_code.emit) + JIT_ARM64_LINK_SIZE;
  }
  jit_blocks_add_exit(&blocks, b, &exit);

  jit_arm64_emit_link(this, &m_code.emit, &exit, nullptr);

  if (switch_to_far_code)
    SwitchToFarCode();
  common_arm64_movi2r(&m_code.emit, DISPATCHER_PC, exit_address_after_return);
  common_arm64_b_to(&m_code.emit, GetAsmRoutines()->do_timing);
  if (switch_to_far_code)
    SwitchToNearCode();

  common_arm64_set_jump_target(&m_code.emit, skip_exit);
  if (m_check_blr_stack)
    common_arm64_set_jump_target(&m_code.emit, too_deep);
}

void JitArm64::WriteBLRExit(ARM64Reg dest)
{
  if (!m_enable_blr_optimization)
  {
    WriteExit(dest);
    return;
  }

  if (dest != DISPATCHER_PC)
    common_arm64_mov(&m_code.emit, DISPATCHER_PC, dest);

  Cleanup();

  // Check if {PPC_PC, feature_flags} matches the current state, then RET to ARM_PC.
  common_arm64_ldp(&m_code.emit, ARM64_INDEX_POST, ARM64_REG_X2, ARM64_REG_X1, ARM64_REG_SP, 16);
  const u64 feature_flags = m_ppc_state->feature_flags;
  if (feature_flags == 0)
  {
    common_arm64_cmp(&m_code.emit, ARM64_REG_X1, common_arm64_encode_reg_to_64(DISPATCHER_PC));
  }
  else
  {
    common_arm64_orri2r(&m_code.emit, ARM64_REG_X0, common_arm64_encode_reg_to_64(DISPATCHER_PC),
                        feature_flags << 32, ARM64_REG_X0);
    common_arm64_cmp(&m_code.emit, ARM64_REG_X1, ARM64_REG_X0);
  }
  arm64_fixup_branch_t no_match = common_arm64_b_cc(&m_code.emit, CC_NEQ);

  DoDownCount();  // overwrites X0 + X1

  common_arm64_ret(&m_code.emit, ARM64_REG_X2);

  common_arm64_set_jump_target(&m_code.emit, no_match);

  ResetStack();

  DoDownCount();

  common_arm64_b_to(&m_code.emit, dispatcher);
}

void JitArm64::WriteExceptionExit(u32 destination, bool only_external, bool always_exception)
{
  common_arm64_movi2r(&m_code.emit, DISPATCHER_PC, destination);
  WriteExceptionExit(DISPATCHER_PC, only_external, always_exception);
}

void JitArm64::WriteExceptionExit(ARM64Reg dest, bool only_external, bool always_exception)
{
  if (dest != DISPATCHER_PC)
    common_arm64_mov(&m_code.emit, DISPATCHER_PC, dest);

  Cleanup();

  arm64_fixup_branch_t no_exceptions;
  if (!always_exception)
  {
    common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, ARM64_REG_W30, PPC_REG,
                     PPCSTATE_OFF(Exceptions));
    no_exceptions = common_arm64_cbz(&m_code.emit, ARM64_REG_W30);
  }

  static_assert(PPCSTATE_OFF(pc) <= 252);
  static_assert(PPCSTATE_OFF(pc) + 4 == PPCSTATE_OFF(npc));
  common_arm64_stp(&m_code.emit, ARM64_INDEX_SIGNED, DISPATCHER_PC, DISPATCHER_PC, PPC_REG,
                   PPCSTATE_OFF(pc));

  const auto f = only_external ? &ppc_check_external_exceptions : &ppc_check_exceptions;
  common_arm64_abi_call_function1(&m_code.emit, (const void*)(f),
                                  common_arm64_arg_ptr(m_system->GetPowerPC()));

  EmitUpdateMembase();

  common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, DISPATCHER_PC, PPC_REG, PPCSTATE_OFF(npc));

  if (!always_exception)
    common_arm64_set_jump_target(&m_code.emit, no_exceptions);

  DoDownCount();

  common_arm64_b_to(&m_code.emit, dispatcher);
}

void JitArm64::WriteConditionalExceptionExit(int exception, u64 increment_sp_on_exit)
{
  auto WA = gpr.GetScopedReg();
  WriteConditionalExceptionExit(exception, WA, ARM64_REG_INVALID_REG, increment_sp_on_exit);
}

void JitArm64::WriteConditionalExceptionExit(int exception, ARM64Reg temp_gpr, ARM64Reg temp_fpr,
                                             u64 increment_sp_on_exit)
{
  common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, temp_gpr, PPC_REG, PPCSTATE_OFF(Exceptions));
  arm64_fixup_branch_t no_exception =
      common_arm64_tbz(&m_code.emit, temp_gpr, common_int_log2(exception));

  const bool switch_to_far_code = !IsInFarCode();

  if (switch_to_far_code)
  {
    arm64_fixup_branch_t handle_exception = common_arm64_b(&m_code.emit);
    SwitchToFarCode();
    common_arm64_set_jump_target(&m_code.emit, handle_exception);
  }

  if (increment_sp_on_exit != 0)
    common_arm64_addi2r(&m_code.emit, ARM64_REG_SP, ARM64_REG_SP, increment_sp_on_exit, temp_gpr);

  gpr.Flush(FlushMode::MaintainState, temp_gpr);
  fpr.Flush(FlushMode::MaintainState, temp_fpr);

  WriteExceptionExit(js.compilerPC, false, true);

  if (switch_to_far_code)
    SwitchToNearCode();

  common_arm64_set_jump_target(&m_code.emit, no_exception);
}

bool JitArm64::HandleFunctionHooking(u32 address)
{
  u32 hook_index;
  const enum hle_hook_type type =
      hle_try_replace_function(m_ppc_symbol_db, address, PPC_CORE_MODE_JIT, &hook_index);
  if (type == HLE_HOOK_NONE)
    return false;

  HLEFunction(hook_index);

  if (type != HLE_HOOK_REPLACE)
    return false;

  common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, DISPATCHER_PC, PPC_REG, PPCSTATE_OFF(npc));
  js.downcountAmount += code_block.num_cycles;
  WriteExit(DISPATCHER_PC);
  return true;
}

void JitArm64::DumpCode(const u8* start, const u8* end)
{
  WARN_LOG(DYNA_REC, "Code dump from %p to %p:", static_cast<const void*>(start),
           static_cast<const void*>(end));
  // a line of up to 16 words at a time, on the stack
  for (const u8* line = start; line < end; line += 16 * sizeof(u32))
  {
    char text[16 * 8 + 1];
    size_t len = 0;
    for (const u8* code = line; code < end && code < line + 16 * sizeof(u32); code += sizeof(u32))
    {
      snprintf(text + len, sizeof(text) - len, "%08x", common_read_be32(code));
      len += 8;
    }
    text[len] = '\0';
    WARN_LOG(DYNA_REC, "%s", text);
  }
}

void JitArm64::Run()
{
  jiti_update_membase(m_system->GetJitInterface());

  CompiledCode pExecAddr = (CompiledCode)enter_code;
  pExecAddr();
}

void JitArm64::SingleStep()
{
  jiti_update_membase(m_system->GetJitInterface());

  CompiledCode pExecAddr = (CompiledCode)enter_code;
  pExecAddr();
}

void JitArm64::Jit(u32 em_address)
{
  if (em_address == m_no_space_address)
    jit_base_interpret_block(this, em_address);
  else
    Jit(em_address, true);
}

void JitArm64::Jit(u32 em_address, bool clear_cache_and_retry_on_failure)
{
  if (g_core_config.jit_no_block_cache)
    ClearCache();
  FreeRanges();

  common_jit_page_write_enable_execute_disable(m_code.region);
  JitWritingPages(em_address, clear_cache_and_retry_on_failure);
  common_jit_page_write_disable_execute_enable(m_code.region);
}

void JitArm64::JitWritingPages(u32 em_address, bool clear_cache_and_retry_on_failure)
{
  if (!g_core_config.jit_no_block_cache &&
      jit_blocks_resume(&blocks, em_address, m_ppc_state->feature_flags))
  {
    return;
  }

  std::size_t block_size = JIT_CODE_BUFFER_SIZE;

  // Analyze the block, collect all instructions it is made of (including inlining,
  // if that is enabled), reorder instructions for optimal performance, and join joinable
  // instructions.
  const u32 nextPC = ppc_analyze_block(&analyzer, em_address, &code_block, m_code_buffer, block_size);

  if (code_block.memory_exception)
  {
    // Address of instruction could not be translated
    m_ppc_state->npc = nextPC;
    m_ppc_state->Exceptions |= EXCEPTION_ISI;
    ppc_check_exceptions(m_system->GetPowerPC());
    jiti_update_membase(m_system->GetJitInterface());
    WARN_LOG(POWERPC, "ISI exception at %#010x", nextPC);
    return;
  }

  const int code_region_index = SetEmitterStateToFreeCodeRegion();
  if (code_region_index >= 0)
  {
    u8* near_start = m_code.emit.code;
    u8* far_start = m_far_code.emit.code;

    jit_block_t* b = jit_blocks_allocate(&blocks, em_address);
    if (DoJit(em_address, b, nextPC))
    {
      // Code generation succeeded.

      // Mark the memory regions that this code block uses as used in the local rangesets.
      u8* near_end = m_code.emit.code;
      if (near_start != near_end)
      {
        free_range_set_erase(code_region_index == 0 ? &m_free_ranges_near_0 : &m_free_ranges_near_1,
                             near_start, near_end);
      }
      u8* far_end = m_far_code.emit.code;
      if (far_start != far_end)
      {
        free_range_set_erase(code_region_index == 0 ? &m_free_ranges_far_0 : &m_free_ranges_far_1,
                             far_start, far_end);
      }

      // Store the used memory regions in the block so we know what to mark as unused when the
      // block gets invalidated.
      b->near_begin = near_start;
      b->near_end = near_end;
      b->far_begin = far_start;
      b->far_end = far_end;

      jit_blocks_finalize(&blocks, b, jo.enableBlocklink, &code_block, m_code_buffer);

      return;
    }
    jit_blocks_abandon(&blocks, b);
  }

  if (clear_cache_and_retry_on_failure)
  {
    // Code generation failed due to not enough free space in either the near or far code regions.
    // Clear the entire JIT cache and retry.
    WARN_LOG(DYNA_REC, "flushing code caches, please report if this happens a lot");
    ClearCache();
    Jit(em_address, false);
    return;
  }

  // With the whole cache free this block does not fit: it runs without being compiled
  jit_base_interpret_block(this, em_address);
}

int JitArm64::SetEmitterStateToFreeCodeRegion()
{
  // Find some large free memory blocks and set code emitters to point at them. If we can't find
  // free blocks, return -1 instead, which will trigger a JIT cache clear.
  const free_range_t free_near_0 = free_range_set_largest(&m_free_ranges_near_0);
  const free_range_t free_near_1 = free_range_set_largest(&m_free_ranges_near_1);
  const free_range_t free_far_0 = free_range_set_largest(&m_free_ranges_far_0);
  const free_range_t free_far_1 = free_range_set_largest(&m_free_ranges_far_1);

  const size_t free_near_1_size = free_near_1.to - free_near_1.from;
  const size_t free_far_1_size = free_far_1.to - free_far_1.from;
  const size_t free_1_smallest_size = MIN(free_near_1_size, free_far_1_size);

  if (free_1_smallest_size >= 1024 * 1024)
  {
    // Don't use region 0 unless region 1 is getting full. This improves cache friendliness.
    common_arm64_block_set_code_ptr(&m_code, free_near_1.from, free_near_1.to, false);
    common_arm64_block_set_code_ptr(&m_far_code, free_far_1.from, free_far_1.to, false);
    return 1;
  }

  const size_t free_near_0_size = free_near_0.to - free_near_0.from;
  const size_t free_far_0_size = free_far_0.to - free_far_0.from;
  const size_t free_0_smallest_size = MIN(free_near_0_size, free_far_0_size);

  if (free_0_smallest_size == 0 && free_1_smallest_size == 0)
  {
    if (free_near_0_size == 0 && free_near_1_size == 0)
      WARN_LOG(DYNA_REC, "Failed to find free memory region in near code regions.");
    else if (free_far_0_size == 0 && free_far_1_size == 0)
      WARN_LOG(DYNA_REC, "Failed to find free memory region in far code regions.");
    return -1;
  }

  if (free_0_smallest_size > free_1_smallest_size)
  {
    common_arm64_block_set_code_ptr(&m_code, free_near_0.from, free_near_0.to, false);
    common_arm64_block_set_code_ptr(&m_far_code, free_far_0.from, free_far_0.to, false);
    return 0;
  }
  else
  {
    common_arm64_block_set_code_ptr(&m_code, free_near_1.from, free_near_1.to, false);
    common_arm64_block_set_code_ptr(&m_far_code, free_far_1.from, free_far_1.to, false);
    return 1;
  }
}

bool JitArm64::DoJit(u32 em_address, jit_block_t* b, u32 nextPC)
{
  js.isLastInstruction = false;
  js.firstFPInstructionFound = false;
  js.assumeNoPairedQuantize = false;
  js.blockStart = em_address;
  js.fifoBytesSinceCheck = 0;
  js.mustCheckFifo = false;
  js.downcountAmount = 0;
  js.skipInstructions = 0;
  js.curBlock = b;
  js.carryFlag = JIT_CARRY_IN_PPC_STATE;
  js.numLoadStoreInst = 0;
  js.numFloatingPointInst = 0;

  b->normal_entry = m_code.emit.code;

  // one GQR and no more
  if (code_block.gqr_used != 0 && !(code_block.gqr_used & (code_block.gqr_used - 1)) &&
      !address_set_contains(&js.pairedQuantizeAddresses, js.blockStart))
  {
    int gqr = compat_ctz(code_block.gqr_used);
    if (!(code_block.gqr_modified & COMMON_BIT(gqr)) && !GQR(*m_ppc_state, gqr))
    {
      common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, ARM64_REG_W0, PPC_REG,
                       PPCSTATE_OFF_SPR(SPR_GQR0 + gqr));
      arm64_fixup_branch_t no_fail = common_arm64_cbz(&m_code.emit, ARM64_REG_W0);
      arm64_fixup_branch_t fail = common_arm64_b(&m_code.emit);
      SwitchToFarCode();
      common_arm64_set_jump_target(&m_code.emit, fail);
      common_arm64_movi2r(&m_code.emit, DISPATCHER_PC, js.blockStart);
      common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, DISPATCHER_PC, PPC_REG,
                       PPCSTATE_OFF(pc));
      common_arm64_abi_call_function2(
          &m_code.emit, (const void*)(&jiti_compile_exception_check),
          common_arm64_arg_ptr(m_system->GetJitInterface()),
          common_arm64_arg_imm32(static_cast<u32>(JITI_EXCEPTION_PAIRED_QUANTIZE)));
      common_arm64_b_to(&m_code.emit, dispatcher_no_check);
      SwitchToNearCode();
      common_arm64_set_jump_target(&m_code.emit, no_fail);
      js.assumeNoPairedQuantize = true;
    }
  }

  m_constant_propagation.Clear();

  if (!address_set_contains(&js.noSpeculativeConstantsAddresses, js.blockStart))
  {
    IntializeSpeculativeConstants();
  }

  // Translate instructions
  for (u32 i = 0; i < code_block.num_instructions; i++)
  {
    ppc_code_op_t& op = m_code_buffer[i];

    js.compilerPC = op.address;
    js.op = &op;
    js.fpr_is_store_safe = op.fprIsStoreSafeBeforeInst;
    js.instructionsLeft = (code_block.num_instructions - 1) - i;
    const ppc_op_info_t* opinfo = op.opinfo;
    js.downcountAmount += opinfo->num_cycles;
    js.isLastInstruction = i == (code_block.num_instructions - 1);

    // Skip calling UpdateLastUsed for lmw/stmw - it usually hurts more than it helps
    if (op.inst.OPCD != 46 && op.inst.OPCD != 47)
      gpr.UpdateLastUsed(op.regsIn | op.regsOut);

    u32 fpr_used = op.fregsIn;
    if (op.fregOut >= 0)
      fpr_used |= COMMON_BIT(op.fregOut);
    fpr.UpdateLastUsed(fpr_used);

    if (i != 0)
    {
      // Gather pipe writes using a non-immediate address are discovered by profiling.
      const u32 prev_address = m_code_buffer[i - 1].address;
      bool gatherPipeIntCheck = address_set_contains(&js.fifoWriteAddresses, prev_address);
      if (gatherPipeIntCheck)
        js.curBlock->learned_fifo = true;

      if (jo.optimizeGatherPipe &&
          (js.fifoBytesSinceCheck >= GATHER_PIPE_SIZE || js.mustCheckFifo))
      {
        js.fifoBytesSinceCheck = 0;
        js.mustCheckFifo = false;

        gpr.Lock(ARM64_REG_W30);
        u32 regs_in_use = gpr.GetCallerSavedUsed();
        u32 fprs_in_use = fpr.GetCallerSavedUsed();
        regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W30));

        common_arm64_abi_push_registers(&m_code.emit, regs_in_use);
        common_arm64_fp_abi_push_registers(&m_code.emit, fprs_in_use, ARM64_REG_X30);
        common_arm64_abi_call_function1(&m_code.emit,
                                        (const void*)(&gp_fifo_fast_check_gather_pipe),
                                        common_arm64_arg_ptr(&m_system->GetGPFifo()));
        common_arm64_fp_abi_pop_registers(&m_code.emit, fprs_in_use, ARM64_REG_X30);
        common_arm64_abi_pop_registers(&m_code.emit, regs_in_use, 0);

        gpr.Unlock(ARM64_REG_W30);
        gatherPipeIntCheck = true;
      }
      // Gather pipe writes can generate an exception; add an exception check.
      // TODO: This doesn't really match hardware; the CP interrupt is
      // asynchronous.
      if (jo.optimizeGatherPipe && gatherPipeIntCheck)
      {
        auto WA = gpr.GetScopedReg();
        ARM64Reg XA = common_arm64_encode_reg_to_64(WA);

        common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(Exceptions));
        arm64_fixup_branch_t no_ext_exception =
            common_arm64_tbz(&m_code.emit, WA, common_int_log2(EXCEPTION_EXTERNAL_INT));
        arm64_fixup_branch_t exception = common_arm64_b(&m_code.emit);
        SwitchToFarCode();
        const u8* done_here = common_arm64_get_code_ptr(&m_code.emit);
        arm64_fixup_branch_t exit = common_arm64_b(&m_code.emit);
        common_arm64_set_jump_target(&m_code.emit, exception);
        common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(msr));
        common_arm64_tbz_to(&m_code.emit, WA, 15, done_here);  // MSR.EE
        common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, XA,
                         common_arm64_movpage2r(
                             &m_code.emit, XA, &m_system->GetProcessorInterface().interrupt_cause));
        const u32 cause_mask = PI_INT_CAUSE_CP | PI_INT_CAUSE_PE_TOKEN | PI_INT_CAUSE_PE_FINISH;
        common_arm64_tst_imm(&m_code.emit, WA, common_arm64_logical_imm(cause_mask, ARM64_GPR_B32));
        common_arm64_b_cc_to(&m_code.emit, CC_EQ, done_here);

        gpr.Flush(FlushMode::MaintainState, WA);
        fpr.Flush(FlushMode::MaintainState, ARM64_REG_INVALID_REG);
        WriteExceptionExit(js.compilerPC, true, true);
        SwitchToNearCode();
        common_arm64_set_jump_target(&m_code.emit, no_ext_exception);
        common_arm64_set_jump_target(&m_code.emit, exit);
      }
    }

    if (HandleFunctionHooking(op.address))
      break;

    if (!op.skip)
    {
      if ((opinfo->flags & FL_USE_FPU) && !js.firstFPInstructionFound)
      {
        arm64_fixup_branch_t b1;
        // This instruction uses FPU - needs to add FP exception bailout
        {
          auto WA = gpr.GetScopedReg();
          common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(msr));
          b1 = common_arm64_tbnz(&m_code.emit, WA, 13);  // Test FP enabled bit

          arm64_fixup_branch_t far_addr = common_arm64_b(&m_code.emit);
          SwitchToFarCode();
          common_arm64_set_jump_target(&m_code.emit, far_addr);

          gpr.Flush(FlushMode::MaintainState, WA);
          fpr.Flush(FlushMode::MaintainState, ARM64_REG_INVALID_REG);

          common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG,
                           PPCSTATE_OFF(Exceptions));
          common_arm64_orr_imm(&m_code.emit, WA, WA,
                               common_arm64_logical_imm(EXCEPTION_FPU_UNAVAILABLE, ARM64_GPR_B32));
          common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG,
                           PPCSTATE_OFF(Exceptions));
        }

        WriteExceptionExit(js.compilerPC, false, true);

        SwitchToNearCode();

        common_arm64_set_jump_target(&m_code.emit, b1);

        js.firstFPInstructionFound = true;
      }

      if (bJITRegisterCacheOff)
      {
        FlushCarry();
        gpr.Flush(FlushMode::Full, ARM64_REG_INVALID_REG);
        fpr.Flush(FlushMode::Full, ARM64_REG_INVALID_REG);
        m_constant_propagation.Clear();

        CompileInstruction(op);
      }
      else
      {
        const JitCommon::ConstantPropagationResult constant_propagation_result =
            m_constant_propagation.EvaluateInstruction(op.inst, opinfo->flags);

        if (!constant_propagation_result.instruction_fully_executed)
          CompileInstruction(op);

        m_constant_propagation.Apply(constant_propagation_result);

        if (constant_propagation_result.gpr >= 0)
        {
          // Mark the GPR as dirty in the register cache
          gpr.SetImmediate(constant_propagation_result.gpr, constant_propagation_result.gpr_value);
        }

        if (constant_propagation_result.instruction_fully_executed)
        {
          if (constant_propagation_result.carry != JitCommon::FlagWrite::Unwritten)
            ComputeCarry(constant_propagation_result.carry == JitCommon::FlagWrite::Set);

          if (constant_propagation_result.overflow != JitCommon::FlagWrite::Unwritten)
            GenerateConstantOverflow(constant_propagation_result.overflow ==
                                     JitCommon::FlagWrite::Set);

          if (constant_propagation_result.compute_rc)
            ComputeRC0(constant_propagation_result.gpr_value);
        }
      }

      js.fpr_is_store_safe = op.fprIsStoreSafeAfterInst;

      if (!jit_base_can_merge_next_instructions(this, 1) || js.op[1].opinfo->type != PPC_OP_INTEGER)
        FlushCarry();

      // If we have a register that will never be used again, discard or flush it.
      if (!bJITRegisterCacheOff)
      {
        gpr.DiscardRegisters(op.gprDiscardable);
        fpr.DiscardRegisters(op.fprDiscardable);
        gpr.DiscardCRRegisters(op.crDiscardable);
      }
      gpr.FlushRegisters(~(op.gprWillBeRead | op.gprWillBeWritten) & (op.regsIn | op.regsOut),
                         FlushMode::Full);
      fpr.FlushRegisters(~(op.fprWillBeRead | op.fprWillBeWritten) &
                             (op.fregsIn | ppc_code_op_fregs_out(&op)),
                         FlushMode::Full);
      gpr.FlushCRRegisters(~(op.crWillBeRead | op.crWillBeWritten) & (op.crIn | op.crOut),
                           FlushMode::Full);
      gpr.FlushRegisters(~op.gprWillBeWritten & op.regsOut, FlushMode::Undirty);
      fpr.FlushRegisters(~op.fprWillBeWritten & ppc_code_op_fregs_out(&op), FlushMode::Undirty);
      gpr.FlushCRRegisters(~op.crWillBeWritten & op.crOut, FlushMode::Undirty);

      if (opinfo->flags & FL_LOADSTORE)
        ++js.numLoadStoreInst;

      if (opinfo->flags & FL_USE_FPU)
        ++js.numFloatingPointInst;
    }

    i += js.skipInstructions;
    js.skipInstructions = 0;
  }

  if (code_block.broken)
  {
    gpr.Flush(FlushMode::Full, ARM64_REG_INVALID_REG);
    fpr.Flush(FlushMode::Full, ARM64_REG_INVALID_REG);
    WriteExit(nextPC);
  }

  if (m_code.emit.write_failed || m_far_code.emit.write_failed)
  {
    if (m_code.emit.write_failed)
      WARN_LOG(DYNA_REC, "JIT ran out of space in near code region during code generation.");
    if (m_far_code.emit.write_failed)
      WARN_LOG(DYNA_REC, "JIT ran out of space in far code region during code generation.");

    return false;
  }

  common_arm64_flush_icache(&m_code.emit);
  common_arm64_flush_icache(&m_far_code.emit);

  return true;
}

/* ---- For JitBase.h */

jit_base_t* jit_arm64_create(core_system_t* system)
{
  return new JitArm64(*system);
}

void jit_arm64_destroy(jit_base_t* jit)
{
  delete static_cast<JitArm64*>(jit);
}

void jit_arm64_init(jit_base_t* jit)
{
  static_cast<JitArm64*>(jit)->Init();
}

void jit_arm64_shutdown(jit_base_t* jit)
{
  static_cast<JitArm64*>(jit)->Shutdown();
}

void jit_arm64_clear_cache(jit_base_t* jit)
{
  static_cast<JitArm64*>(jit)->ClearCache();
}

void jit_arm64_run(jit_base_t* jit)
{
  static_cast<JitArm64*>(jit)->Run();
}

void jit_arm64_single_step(jit_base_t* jit)
{
  static_cast<JitArm64*>(jit)->SingleStep();
}

void jit_arm64_compile(jit_base_t* jit, u32 em_address)
{
  static_cast<JitArm64*>(jit)->Jit(em_address);
}

bool jit_arm64_handle_fault(jit_base_t* jit, uintptr_t access_address, void* context)
{
  return static_cast<JitArm64*>(jit)->HandleFault(access_address, static_cast<SContext*>(context));
}
