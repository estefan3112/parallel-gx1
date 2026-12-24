// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/Jit64/JitAsm.h"

#include <climits>
#include <utility>

#include "Common/CommonTypes.h"
#include "Common/JitRegister.h"
#include "Common/x64ABI.h"
#include "Common/x64Emitter.h"
#include "Core/Config/MainSettings.h"
#include "Core/CoreTiming.h"
#include "Core/HW/CPU.h"
#include "Core/HW/Memmap.h"
#include "Core/PowerPC/Jit64/Jit.h"
#include "Core/PowerPC/Jit64Common/Jit64PowerPCState.h"
#include "Core/System.h"


Jit64AsmRoutineManager::Jit64AsmRoutineManager(Jit64& jit) : CommonAsmRoutines(jit)
{
}

void Jit64AsmRoutineManager::Init()
{
  m_const_pool.Init(common_x64_block_alloc_child_code_space(&m_code, 4096), 4096);
  Generate();
  common_x64_block_write_protect(&m_code, true);
}

void Jit64AsmRoutineManager::Regenerate()
{
  common_x64_block_un_write_protect(&m_code, false);
  common_x64_block_reset_code_ptr(&m_code);
  Generate();
  common_x64_block_write_protect(&m_code, true);
}

// PLAN: no more block numbers - crazy opcodes just contain offset within
// dynarec buffer
// At this offset - 4, there is an int specifying the block number.

void Jit64AsmRoutineManager::Generate()
{
  enter_code = common_x64_align_code16(&m_code.emit);
  // We need to own the beginning of RSP, so we do an extra stack adjustment
  // for the shadow region before calls in this function.  This call will
  // waste a bit of space for a second shadow, but whatever.
  common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, ABI_ALL_CALLEE_SAVED, 8,
                                                 /*frame*/ 16);

  auto& ppc_state = m_jit.m_ppc_state;

  // Two statically allocated registers.
  // MOV(64, R(RMEM), Imm64((u64)Memory::physical_base));
  common_x64_mov(&m_code.emit, 64, common_x64_r(RPPCSTATE),
                 common_x64_imm64((u64)&ppc_state + 0x80));

  common_x64_mov(&m_code.emit, 64, PPCSTATE(stored_stack_pointer), common_x64_r(RSP));
  common_x64_lea(&m_code.emit, 64, RSCRATCH,
                 common_x64_mdisp(RSP, -static_cast<int>(JitBase::BLR_STACK_BUDGET)));
  common_x64_mov(&m_code.emit, 64, PPCSTATE(blr_stack_limit), common_x64_r(RSCRATCH));

  // something that can't pass the BLR test
  common_x64_mov(&m_code.emit, 64, common_x64_mdisp(RSP, 8), common_x64_imm32((u32)-1));

  // A slice ends here: drop the BLR optimization's frames where the guest left too many
  const u8* outerLoop = common_x64_get_code_ptr(&m_code.emit);
  common_x64_cmp(&m_code.emit, 64, common_x64_r(RSP), PPCSTATE(blr_stack_limit));
  x64_fixup_branch_t in_budget = common_x64_j_cc(&m_code.emit, CC_AE, X64_JUMP_SHORT);
  ResetStack(&m_code.emit);
  common_x64_set_jump_target(&m_code.emit, in_budget);
  common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, 0, 0, 0);
  common_x64_abi_call_function(&m_code.emit, (const void*)ct_global_advance);
  common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, 0, 0, 0);

  // When we've just entered the jit we need to update the membase
  // GlobalAdvance also checks exceptions after which we need to
  // update the membase so it makes sense to do this here.
  common_x64_mov(&m_code.emit, 64, common_x64_r(RMEM), PPCSTATE(mem_ptr));

  // skip the sync and compare first time
  x64_fixup_branch_t skipToRealDispatch = common_x64_j(&m_code.emit, X64_JUMP_SHORT);

  dispatcher_mispredicted_blr = common_x64_get_code_ptr(&m_code.emit);
  common_x64_and(&m_code.emit, 32, PPCSTATE(pc), common_x64_imm32(0xFFFFFFFC));

  ResetStack(&m_code.emit);

  common_x64_sub(&m_code.emit, 32, PPCSTATE(downcount), common_x64_r(RSCRATCH2));

  dispatcher = common_x64_get_code_ptr(&m_code.emit);

  // Expected result of SUB(32, PPCSTATE(downcount), Imm32(block_cycles)) is in RFLAGS.
  // Branch if downcount is <= 0 (signed).
  x64_fixup_branch_t bail = common_x64_j_cc(&m_code.emit, CC_LE, X64_JUMP_NEAR);

  dispatcher_no_timing_check = common_x64_get_code_ptr(&m_code.emit);

  auto& system = m_jit.m_system;

  common_x64_set_jump_target(&m_code.emit, skipToRealDispatch);

  dispatcher_no_check = common_x64_get_code_ptr(&m_code.emit);

  // The following is a translation of JitBaseBlockCache::Dispatch into assembly.
  const bool assembly_dispatcher = true;
  if (assembly_dispatcher)
  {
    if (m_jit.GetBlockCache()->GetEntryPoints())
    {
      common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH2), PPCSTATE(feature_flags));
      common_x64_shl(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(32));

      common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH_EXTRA), PPCSTATE(pc));
      common_x64_or(&m_code.emit, 64, common_x64_r(RSCRATCH_EXTRA), common_x64_r(RSCRATCH2));

      u64 icache = reinterpret_cast<u64>(m_jit.GetBlockCache()->GetEntryPoints());
      common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_imm64(icache));
      // The entry points map is indexed by ((feature_flags << 30) | (pc >> 2)).
      // The map contains 8-byte pointers and that means we need to shift feature_flags
      // left by 33 bits and pc left by 1 bit to get the correct offset in the map.
      common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH),
                     common_x64_mcomplex(RSCRATCH2, RSCRATCH_EXTRA, SCALE_2, 0));
    }
    else
    {
      // Fast block number lookup.
      // ((PC >> 2) & mask) * sizeof(JitBlock*) = (PC & (mask << 2)) * 2
      common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), PPCSTATE(pc));
      // Keep a copy for later.
      common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_r(RSCRATCH));
      u64 icache = reinterpret_cast<u64>(m_jit.GetBlockCache()->GetFastBlockMapFallback());
      common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH),
                     common_x64_imm32(JitBaseBlockCache::FAST_BLOCK_MAP_FALLBACK_MASK << 2));
      if (icache <= INT_MAX)
      {
        common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH),
                       common_x64_mscaled(RSCRATCH, SCALE_2, static_cast<s32>(icache)));
      }
      else
      {
        common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_imm64(icache));
        common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH),
                       common_x64_mcomplex(RSCRATCH2, RSCRATCH, SCALE_2, 0));
      }
    }

    // Check if we found a block.
    common_x64_test(&m_code.emit, 64, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH));
    x64_fixup_branch_t not_found = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_SHORT);
    x64_fixup_branch_t state_mismatch;

    if (!m_jit.GetBlockCache()->GetEntryPoints())
    {
      // Check block.feature_flags.
      common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH2), PPCSTATE(feature_flags));
      // Also check the block.effectiveAddress. RSCRATCH_EXTRA still has the PC.
      common_x64_shl(&m_code.emit, 64, common_x64_r(RSCRATCH_EXTRA), common_x64_imm8(32));
      common_x64_or(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_r(RSCRATCH_EXTRA));

      static_assert(offsetof(JitBlockData, feature_flags) + 4 ==
                    offsetof(JitBlockData, effectiveAddress));

      common_x64_cmp(
          &m_code.emit, 64, common_x64_r(RSCRATCH2),
          common_x64_mdisp(RSCRATCH, static_cast<s32>(offsetof(JitBlockData, feature_flags))));

      state_mismatch = common_x64_j_cc(&m_code.emit, CC_NE, X64_JUMP_SHORT);
      // Success; branch to the block we found.
      common_x64_jmpptr(
          &m_code.emit,
          common_x64_mdisp(RSCRATCH, static_cast<s32>(offsetof(JitBlockData, normalEntry))));
    }
    else
    {
      // Success; branch to the block we found.
      common_x64_jmpptr(&m_code.emit, common_x64_r(RSCRATCH));
    }

    common_x64_set_jump_target(&m_code.emit, not_found);
    if (!m_jit.GetBlockCache()->GetEntryPoints())
    {
      common_x64_set_jump_target(&m_code.emit, state_mismatch);
    }

    // Failure, fallback to the C++ dispatcher for calling the JIT.
  }

  // There is no point in calling the dispatcher in the fast lookup table
  // case, since the assembly dispatcher would already have found a block.
  if (!assembly_dispatcher || !m_jit.GetBlockCache()->GetEntryPoints())
  {
    // Ok, no block, let's call the slow dispatcher
    common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, 0, 0, 0);
    common_x64_mov(&m_code.emit, 64, common_x64_r(ABI_PARAM1),
                   common_x64_imm64(reinterpret_cast<u64>(static_cast<JitBase*>(&m_jit))));
    common_x64_abi_call_function(&m_code.emit, (const void*)(JitBase::Dispatch));
    common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, 0, 0, 0);

    common_x64_test(&m_code.emit, 64, common_x64_r(ABI_RETURN), common_x64_r(ABI_RETURN));
    x64_fixup_branch_t no_block_available = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_SHORT);

    // Jump to the block
    common_x64_jmpptr(&m_code.emit, common_x64_r(ABI_RETURN));

    common_x64_set_jump_target(&m_code.emit, no_block_available);
  }

  // We reset the stack because Jit might clear the code cache.
  ResetStack(&m_code.emit);

  common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, 0, 0, 0);
  common_x64_mov(&m_code.emit, 64, common_x64_r(ABI_PARAM1),
                 common_x64_imm64(reinterpret_cast<u64>(static_cast<JitBase*>(&m_jit))));
  common_x64_mov(&m_code.emit, 32, common_x64_r(ABI_PARAM2), PPCSTATE(pc));
  common_x64_abi_call_function(&m_code.emit, (const void*)JitTrampoline);
  common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, 0, 0, 0);

  // If jitting triggered an ISI exception, MSR.DR may have changed
  common_x64_mov(&m_code.emit, 64, common_x64_r(RMEM), PPCSTATE(mem_ptr));

  // A block that was interpreted instead took its time from the downcount
  common_x64_cmp(&m_code.emit, 32, PPCSTATE(downcount), common_x64_imm32(0));
  common_x64_jmp(&m_code.emit, dispatcher, false);

  common_x64_set_jump_target(&m_code.emit, bail);
  do_timing = common_x64_get_code_ptr(&m_code.emit);

  // make sure npc contains the next pc (needed for exception checking in CoreTiming::Advance)
  common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), PPCSTATE(pc));
  common_x64_mov(&m_code.emit, 32, PPCSTATE(npc), common_x64_r(RSCRATCH));

  // Check the state pointer to see if we are exiting
  // Gets checked on at the end of every slice
  common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH),
                 common_x64_imm_ptr(cpu_state_ptr(&system.GetCPU())));
  common_x64_cmp(&m_code.emit, 32, common_x64_mat_r(RSCRATCH), common_x64_imm32(CPU_STATE_RUNNING));
  common_x64_j_cc_to(&m_code.emit, CC_E, outerLoop);

  // Landing pad for drec space
  dispatcher_exit = common_x64_get_code_ptr(&m_code.emit);
  // Reset the stack pointer, since the BLR optimization may have pushed things onto the stack
  // without popping them.
  ResetStack(&m_code.emit);

  common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, ABI_ALL_CALLEE_SAVED, 8, 16);
  common_x64_ret(&m_code.emit);

  common_jit_register(enter_code, common_x64_get_code_ptr(&m_code.emit), "JIT_Loop");

  GenerateCommon();
}

void Jit64AsmRoutineManager::ResetStack(x64_emitter_t* emit)
{
  common_x64_mov(emit, 64, common_x64_r(RSP), PPCSTATE(stored_stack_pointer));
}

void Jit64AsmRoutineManager::GenerateCommon()
{
  frsqrte = common_x64_align_code4(&m_code.emit);
  GenFrsqrte();
  fres = common_x64_align_code4(&m_code.emit);
  GenFres();
  mfcr = common_x64_align_code4(&m_code.emit);
  GenMfcr();
  cdts = common_x64_align_code4(&m_code.emit);
  GenConvertDoubleToSingle();
  fmadds_eft = common_x64_align_code4(&m_code.emit);
  GenerateFmaddsEft();
  ps_madd_eft = common_x64_align_code4(&m_code.emit);
  GeneratePsMaddEft();

  GenQuantizedLoads();
  GenQuantizedSingleLoads();
  GenQuantizedStores();
  GenQuantizedSingleStores();
}
