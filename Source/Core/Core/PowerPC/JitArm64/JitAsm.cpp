// Copyright 2014 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/JitArm64/Jit.h"

#include <bit>
#include <limits>
#include <utility>

#include "Common/Arm64Emitter.h"
#include "Common/CPUDetect.h"
#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Common/FloatUtils.h"
#include "Common/JitRegister.h"
#include "Common/MathUtil.h"

#include "Core/Config/MainSettings.h"
#include "Core/CoreTiming.h"
#include "Core/HW/CPU.h"
#include "Core/HW/Memmap.h"
#include "Core/PowerPC/Gekko.h"
#include "Core/PowerPC/JitCommon/JitAsmCommon.h"
#include "Core/PowerPC/JitCommon/JitCache.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"


void JitArm64::GenerateAsm()
{
  common_jit_page_write_enable_execute_disable(m_code.region);

  // This value is all of the callee saved registers that we are required to save.
  // According to the AACPS64 we need to save R19 ~ R30 and Q8 ~ Q15.
  const u32 ALL_CALLEE_SAVED = 0x7FF80000;
  const u32 ALL_CALLEE_SAVED_FPR = 0x0000FF00;
  u32 regs_to_save = ALL_CALLEE_SAVED;
  u32 regs_to_save_fpr = ALL_CALLEE_SAVED_FPR;
  enter_code = common_arm64_get_code_ptr(&m_code.emit);

  common_arm64_abi_push_registers(&m_code.emit, regs_to_save);
  common_arm64_fp_abi_push_registers(&m_code.emit, regs_to_save_fpr, ARM64_REG_X8);

  common_arm64_movp2r(&m_code.emit, PPC_REG, &m_ppc_state);

  // Store the stack pointer, so we can reset it if the BLR optimization fails.
  common_arm64_add_imm(&m_code.emit, ARM64_REG_X8, ARM64_REG_SP, 0, false);
  common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, ARM64_REG_X8, PPC_REG,
                   PPCSTATE_OFF(stored_stack_pointer));

  common_arm64_subi2r(&m_code.emit, ARM64_REG_X8, ARM64_REG_X8, BLR_STACK_BUDGET, ARM64_REG_X9);
  common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, ARM64_REG_X8, PPC_REG,
                   PPCSTATE_OFF(blr_stack_limit));

  // Push {nullptr; -1} as invalid destination on the stack.
  common_arm64_movi2r(&m_code.emit, ARM64_REG_X8, 0xFFFF'FFFF'FFFF'FFFF);
  common_arm64_stp(&m_code.emit, ARM64_INDEX_PRE, ARM64_REG_ZR, ARM64_REG_X8, ARM64_REG_SP, -16);

  // The PC will be loaded into DISPATCHER_PC after the call to CoreTiming::Advance().
  // Advance() does an exception check so we don't know what PC to use until afterwards.
  arm64_fixup_branch_t to_start_of_timing_slice = common_arm64_b(&m_code.emit);

  // If we align the dispatcher to a page then we can load its location with one ADRP instruction
  // do
  // {
  //   CoreTiming::Advance();  // <-- Checks for exceptions (changes PC)
  //   DISPATCHER_PC = PC;
  //   do
  //   {
  // dispatcher_no_check:
  //     ExecuteBlock(JitBase::Dispatch());
  // dispatcher:
  //   } while (m_ppc_state.downcount > 0);
  // do_timing:
  //   NPC = PC = DISPATCHER_PC;
  // } while (cpu_state(cpu) == CPU_STATE_RUNNING);
  common_arm64_align_code_page(&m_code.emit);
  dispatcher = common_arm64_get_code_ptr(&m_code.emit);
  WARN_LOG(DYNA_REC, "Dispatcher is %p", static_cast<const void*>(dispatcher));

  // Downcount Check
  // The result of slice decrementation should be in flags if somebody jumped here
  arm64_fixup_branch_t bail = common_arm64_b_cc(&m_code.emit, CC_LE);

  dispatcher_no_timing_check = common_arm64_get_code_ptr(&m_code.emit);

  cpu_manager_t* const cpu = &m_system.GetCPU();

  dispatcher_no_check = common_arm64_get_code_ptr(&m_code.emit);

  bool assembly_dispatcher = true;

  if (assembly_dispatcher)
  {
    if (GetBlockCache()->GetEntryPoints())
    {
      // Check if there is a block
      ARM64Reg feature_flags = ARM64_REG_W8;
      ARM64Reg pc_and_feature_flags = ARM64_REG_X9;
      ARM64Reg cache_base = ARM64_REG_X10;
      ARM64Reg block = ARM64_REG_X11;

      common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, feature_flags, PPC_REG,
                       PPCSTATE_OFF(feature_flags));
      common_arm64_movp2r(&m_code.emit, cache_base, GetBlockCache()->GetEntryPoints());
      // The entry points map is indexed by ((feature_flags << 30) | (pc >> 2)).
      // The map contains 8-byte pointers and that means we need to shift feature_flags
      // left by 33 bits and pc left by 1 bit to get the correct offset in the map.
      common_arm64_lsl(&m_code.emit, pc_and_feature_flags,
                       common_arm64_encode_reg_to_64(DISPATCHER_PC), 1);
      common_arm64_bfi(&m_code.emit, pc_and_feature_flags,
                       common_arm64_encode_reg_to_64(feature_flags), 33, 31);
      common_arm64_ldr_reg(&m_code.emit, block, cache_base,
                           common_arm64_arith_option(pc_and_feature_flags, false));

      arm64_fixup_branch_t not_found = common_arm64_cbz(&m_code.emit, block);
      common_arm64_br(&m_code.emit, block);
      common_arm64_set_jump_target(&m_code.emit, not_found);
    }
    else
    {
      ARM64Reg pc_masked = ARM64_REG_W8;
      ARM64Reg cache_base = ARM64_REG_X9;
      ARM64Reg block = ARM64_REG_X10;
      ARM64Reg pc = ARM64_REG_W11;
      ARM64Reg feature_flags = ARM64_REG_W12;
      ARM64Reg feature_flags_2 = ARM64_REG_W13;
      ARM64Reg entry = ARM64_REG_X14;

      // iCache[(address >> 2) & iCache_Mask];
      common_arm64_movp2r(&m_code.emit, cache_base, GetBlockCache()->GetFastBlockMapFallback());
      common_arm64_ubfx(&m_code.emit, pc_masked, DISPATCHER_PC, 2,
                        common_int_log2(JitBaseBlockCache::FAST_BLOCK_MAP_FALLBACK_ELEMENTS) - 2);
      common_arm64_ldr_reg(
          &m_code.emit, block, cache_base,
          common_arm64_arith_option(common_arm64_encode_reg_to_64(pc_masked), true));
      arm64_fixup_branch_t not_found = common_arm64_cbz(&m_code.emit, block);

      // b.effectiveAddress != addr || b.feature_flags != feature_flags
      static_assert(offsetof(JitBlockData, feature_flags) + 4 ==
                    offsetof(JitBlockData, effectiveAddress));
      common_arm64_ldp(&m_code.emit, ARM64_INDEX_SIGNED, feature_flags, pc, block,
                       offsetof(JitBlockData, feature_flags));
      common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, feature_flags_2, PPC_REG,
                       PPCSTATE_OFF(feature_flags));
      common_arm64_cmp(&m_code.emit, pc, DISPATCHER_PC);
      arm64_fixup_branch_t pc_mismatch = common_arm64_b_cc(&m_code.emit, CC_NEQ);

      common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, entry, block,
                       offsetof(JitBlockData, normalEntry));
      common_arm64_cmp(&m_code.emit, feature_flags, feature_flags_2);
      arm64_fixup_branch_t feature_flags_mismatch = common_arm64_b_cc(&m_code.emit, CC_NEQ);

      // return blocks[block_num].normalEntry;
      common_arm64_br(&m_code.emit, entry);

      common_arm64_set_jump_target(&m_code.emit, not_found);
      common_arm64_set_jump_target(&m_code.emit, pc_mismatch);
      common_arm64_set_jump_target(&m_code.emit, feature_flags_mismatch);
    }
  }

  common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, DISPATCHER_PC, PPC_REG, PPCSTATE_OFF(pc));

  // There is no point in calling the dispatcher in the fast lookup table
  // case, since the assembly dispatcher would already have found a block.
  if (!assembly_dispatcher || !GetBlockCache()->GetEntryPoints())
  {
    // Call C version of Dispatch().
    common_arm64_movp2r(&m_code.emit, ARM64_REG_X8, reinterpret_cast<void*>(&JitBase::Dispatch));
    common_arm64_movp2r(&m_code.emit, ARM64_REG_X0, static_cast<JitBase*>(this));
    common_arm64_blr(&m_code.emit, ARM64_REG_X8);

    arm64_fixup_branch_t no_block_available = common_arm64_cbz(&m_code.emit, ARM64_REG_X0);

    common_arm64_br(&m_code.emit, ARM64_REG_X0);

    common_arm64_set_jump_target(&m_code.emit, no_block_available);
  }

  // Call JIT
  ResetStack();
  common_arm64_abi_call_function2(&m_code.emit, (const void*)(&JitTrampoline),
                                  common_arm64_arg_ptr(static_cast<JitBase*>(this)),
                                  common_arm64_arg_reg(DISPATCHER_PC));

  common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, DISPATCHER_PC, PPC_REG, PPCSTATE_OFF(pc));

  // If jitting triggered an ISI exception, MSR.DR may have changed
  EmitUpdateMembase();

  // A block that was interpreted instead took its time from the downcount
  common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, ARM64_REG_W8, PPC_REG,
                   PPCSTATE_OFF(downcount));
  common_arm64_cmp_imm(&m_code.emit, ARM64_REG_W8, 0, false);
  common_arm64_b_to(&m_code.emit, dispatcher);

  common_arm64_set_jump_target(&m_code.emit, bail);
  do_timing = common_arm64_get_code_ptr(&m_code.emit);
  // Write the current PC out to PPCSTATE
  static_assert(PPCSTATE_OFF(pc) <= 252);
  static_assert(PPCSTATE_OFF(pc) + 4 == PPCSTATE_OFF(npc));
  common_arm64_stp(&m_code.emit, ARM64_INDEX_SIGNED, DISPATCHER_PC, DISPATCHER_PC, PPC_REG,
                   PPCSTATE_OFF(pc));

  // Check the state pointer to see if we are exiting
  // Gets checked on at the end of every slice
  common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, ARM64_REG_W8, ARM64_REG_X8,
                   common_arm64_movpage2r(&m_code.emit, ARM64_REG_X8, cpu_state_ptr(cpu)));
  static_assert(CPU_STATE_RUNNING == 0);
  arm64_fixup_branch_t exit = common_arm64_cbnz(&m_code.emit, ARM64_REG_W8);

  // A slice ends here: drop the BLR optimization's frames where the guest left too many, down to
  // the invalid destination pushed first
  arm64_fixup_branch_t in_budget = CheckBLRStack(ARM64_REG_X8);
  common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, ARM64_REG_X8, PPC_REG,
                   PPCSTATE_OFF(stored_stack_pointer));
  common_arm64_sub_imm(&m_code.emit, ARM64_REG_SP, ARM64_REG_X8, 16, false);
  common_arm64_set_jump_target(&m_code.emit, in_budget);

  common_arm64_set_jump_target(&m_code.emit, to_start_of_timing_slice);
  common_arm64_abi_call_function0(&m_code.emit, (const void*)(ct_global_advance));

  // When we've just entered the jit we need to update the membase
  // GlobalAdvance also checks exceptions after which we need to
  // update the membase so it makes sense to do this here.
  EmitUpdateMembase();

  // Load the PC back into DISPATCHER_PC (the exception handler might have changed it)
  common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, DISPATCHER_PC, PPC_REG, PPCSTATE_OFF(pc));

  // We can safely assume that downcount >= 1
  common_arm64_b_to(&m_code.emit, dispatcher_no_check);

  dispatcher_exit = common_arm64_get_code_ptr(&m_code.emit);
  common_arm64_set_jump_target(&m_code.emit, exit);

  // Reset the stack pointer, since the BLR optimization may have pushed things onto the stack
  // without popping them.
  common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, ARM64_REG_X8, PPC_REG,
                   PPCSTATE_OFF(stored_stack_pointer));
  common_arm64_add_imm(&m_code.emit, ARM64_REG_SP, ARM64_REG_X8, 0, false);

  common_arm64_fp_abi_pop_registers(&m_code.emit, regs_to_save_fpr, ARM64_REG_X8);
  common_arm64_abi_pop_registers(&m_code.emit, regs_to_save, 0);
  common_arm64_ret(&m_code.emit, ARM64_REG_X30);

  common_jit_register(enter_code, common_arm64_get_code_ptr(&m_code.emit), "JIT_Dispatcher");

  GenerateCommonAsm();

  common_arm64_flush_icache(&m_code.emit);
  common_jit_page_write_disable_execute_enable(m_code.region);
}

void JitArm64::GenerateCommonAsm()
{
  GetAsmRoutines()->fres = common_arm64_get_code_ptr(&m_code.emit);
  GenerateFres();
  common_jit_register(GetAsmRoutines()->fres, common_arm64_get_code_ptr(&m_code.emit), "JIT_fres");

  GetAsmRoutines()->frsqrte = common_arm64_get_code_ptr(&m_code.emit);
  GenerateFrsqrte();
  common_jit_register(GetAsmRoutines()->frsqrte, common_arm64_get_code_ptr(&m_code.emit),
                      "JIT_frsqrte");

  GetAsmRoutines()->cdts = common_arm64_get_code_ptr(&m_code.emit);
  GenerateConvertDoubleToSingle();
  common_jit_register(GetAsmRoutines()->cdts, common_arm64_get_code_ptr(&m_code.emit), "JIT_cdts");

  GetAsmRoutines()->cstd = common_arm64_get_code_ptr(&m_code.emit);
  GenerateConvertSingleToDouble();
  common_jit_register(GetAsmRoutines()->cstd, common_arm64_get_code_ptr(&m_code.emit), "JIT_cstd");

  GetAsmRoutines()->fprf_single = common_arm64_get_code_ptr(&m_code.emit);
  GenerateFPRF(true);
  GetAsmRoutines()->fprf_double = common_arm64_get_code_ptr(&m_code.emit);
  GenerateFPRF(false);
  common_jit_register(GetAsmRoutines()->fprf_single, common_arm64_get_code_ptr(&m_code.emit),
                      "JIT_FPRF");

  GetAsmRoutines()->fmadds_eft = common_arm64_get_code_ptr(&m_code.emit);
  GenerateFmaddsEft();
  common_jit_register(GetAsmRoutines()->fmadds_eft, common_arm64_get_code_ptr(&m_code.emit),
                      "JIT_fmadds_eft");

  GetAsmRoutines()->ps_madd_eft = common_arm64_get_code_ptr(&m_code.emit);
  GeneratePsMaddEft();
  common_jit_register(GetAsmRoutines()->ps_madd_eft, common_arm64_get_code_ptr(&m_code.emit),
                      "JIT_ps_madd_eft");

  GenerateQuantizedLoads();
  GenerateQuantizedStores();
}

// Input: X1 contains input, and D0 contains result of running the input through AArch64 FRECPE.
// Output in X0 and memory (PPCState). Clobbers X0-X4 and flags.
void JitArm64::GenerateFres()
{
  // The idea behind this implementation: AArch64's frecpe instruction calculates the exponent and
  // sign the same way as PowerPC's fresx does. For the special inputs zero, NaN and infinity,
  // even the mantissa matches. But the mantissa does not match for most other inputs, so in the
  // normal case we calculate the mantissa using the table-based algorithm from the interpreter.

  common_arm64_ubfx(&m_code.emit, ARM64_REG_X2, ARM64_REG_X1, 52, 11);  // Grab the exponent
  common_arm64_fp_fmov(&m_code.emit, ARM64_REG_X0, ARM64_REG_D0, false);
  common_arm64_and_imm(&m_code.emit, ARM64_REG_X3, ARM64_REG_X1,
                       common_arm64_logical_imm(COMMON_DOUBLE_SIGN, ARM64_GPR_B64));
  common_arm64_cmp_imm(&m_code.emit, ARM64_REG_X2, 895, false);
  arm64_fixup_branch_t small_exponent = common_arm64_b_cc(&m_code.emit, CCFlags::CC_LO);

  common_arm64_cmp_imm(&m_code.emit, ARM64_REG_X2, 1148, false);
  arm64_fixup_branch_t large_exponent = common_arm64_b_cc(&m_code.emit, CCFlags::CC_HI);

  common_arm64_ubfx(&m_code.emit, ARM64_REG_X2, ARM64_REG_X1, 47,
                    5);  // Grab upper part of mantissa
  common_arm64_movp2r(&m_code.emit, ARM64_REG_X3, (const void*)&common_fres_expected);
  common_arm64_add_opt(&m_code.emit, ARM64_REG_X2, ARM64_REG_X3, ARM64_REG_X2,
                       common_arm64_arith_option_shift(ARM64_REG_X2, ARM64_SHIFT_LSL, 3));
  common_arm64_ubfx(&m_code.emit, ARM64_REG_X1, ARM64_REG_X1, 37,
                    10);  // Grab lower part of mantissa
  common_arm64_ldp(&m_code.emit, ARM64_INDEX_SIGNED, ARM64_REG_W2, ARM64_REG_W3, ARM64_REG_X2, 0);
  common_arm64_movi2r(&m_code.emit, ARM64_REG_W4, 1);
  common_arm64_madd(&m_code.emit, ARM64_REG_W1, ARM64_REG_W3, ARM64_REG_W1, ARM64_REG_W4);
  common_arm64_sub_opt(&m_code.emit, ARM64_REG_W1, ARM64_REG_W2, ARM64_REG_W1,
                       common_arm64_arith_option_shift(ARM64_REG_W1, ARM64_SHIFT_LSR, 1));
  common_arm64_and_imm(
      &m_code.emit, ARM64_REG_X0, ARM64_REG_X0,
      common_arm64_logical_imm(COMMON_DOUBLE_SIGN | COMMON_DOUBLE_EXP, ARM64_GPR_B64));
  common_arm64_orr_opt(&m_code.emit, ARM64_REG_X0, ARM64_REG_X0, ARM64_REG_X1,
                       common_arm64_arith_option_shift(ARM64_REG_X1, ARM64_SHIFT_LSL, 29));
  common_arm64_ret(&m_code.emit, ARM64_REG_X30);

  common_arm64_set_jump_target(&m_code.emit, small_exponent);
  common_arm64_tst_imm(
      &m_code.emit, ARM64_REG_X1,
      common_arm64_logical_imm(COMMON_DOUBLE_EXP | COMMON_DOUBLE_FRAC, ARM64_GPR_B64));
  arm64_fixup_branch_t zero = common_arm64_b_cc(&m_code.emit, CCFlags::CC_EQ);
  common_arm64_movi2r(&m_code.emit, ARM64_REG_X4,
                      std::bit_cast<u64>(static_cast<double>(std::numeric_limits<float>::max())));
  common_arm64_orr(&m_code.emit, ARM64_REG_X0, ARM64_REG_X3, ARM64_REG_X4);
  common_arm64_ret(&m_code.emit, ARM64_REG_X30);

  common_arm64_set_jump_target(&m_code.emit, zero);
  common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, ARM64_REG_W4, PPC_REG, PPCSTATE_OFF(fpscr));
  arm64_fixup_branch_t skip_set_zx = common_arm64_tbnz(&m_code.emit, ARM64_REG_W4, 26);
  common_arm64_orri2r(&m_code.emit, ARM64_REG_W4, ARM64_REG_W4, FPSCR_FX | FPSCR_ZX, ARM64_REG_W2);
  common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, ARM64_REG_W4, PPC_REG, PPCSTATE_OFF(fpscr));
  common_arm64_set_jump_target(&m_code.emit, skip_set_zx);
  common_arm64_ret(&m_code.emit, ARM64_REG_X30);

  common_arm64_set_jump_target(&m_code.emit, large_exponent);
  common_arm64_cmp_imm(&m_code.emit, ARM64_REG_X2, 0x7FF, false);
  common_arm64_csel(&m_code.emit, ARM64_REG_X0, ARM64_REG_X0, ARM64_REG_X3, CCFlags::CC_EQ);
  common_arm64_ret(&m_code.emit, ARM64_REG_X30);
}

// Input: X1 contains input, and D0 contains result of running the input through AArch64 FRSQRTE.
// Output in X0 and memory (PPCState). Clobbers X0-X3 and flags.
void JitArm64::GenerateFrsqrte()
{
  // The idea behind this implementation: AArch64's frsqrte instruction calculates the exponent and
  // sign the same way as PowerPC's frsqrtex does. For the special inputs zero, negative, NaN and
  // inf, even the mantissa matches. But the mantissa does not match for most other inputs, so in
  // the normal case we calculate the mantissa using the table-based algorithm from the interpreter.

  common_arm64_lsl(&m_code.emit, ARM64_REG_X2, ARM64_REG_X1, 1);
  common_arm64_fp_fmov(&m_code.emit, ARM64_REG_X0, ARM64_REG_D0, false);
  common_arm64_cls(&m_code.emit, ARM64_REG_X3, ARM64_REG_X2);
  common_arm64_tst_imm(&m_code.emit, ARM64_REG_X1,
                       common_arm64_logical_imm(COMMON_DOUBLE_SIGN, ARM64_GPR_B64));
  common_arm64_ccmp_imm(&m_code.emit, ARM64_REG_X3, COMMON_DOUBLE_EXP_WIDTH - 1, 0b0010,
                        CCFlags::CC_EQ);
  arm64_fixup_branch_t not_positive_normal = common_arm64_b_cc(&m_code.emit, CCFlags::CC_HS);

  const u8* positive_normal = common_arm64_get_code_ptr(&m_code.emit);
  common_arm64_ubfx(&m_code.emit, ARM64_REG_X2, ARM64_REG_X1, 48, 5);
  common_arm64_movp2r(&m_code.emit, ARM64_REG_X3, (const void*)&common_frsqrte_expected);
  common_arm64_add_opt(&m_code.emit, ARM64_REG_X2, ARM64_REG_X3, ARM64_REG_X2,
                       common_arm64_arith_option_shift(ARM64_REG_X2, ARM64_SHIFT_LSL, 3));
  common_arm64_ldp(&m_code.emit, ARM64_INDEX_SIGNED, ARM64_REG_W3, ARM64_REG_W2, ARM64_REG_X2, 0);
  common_arm64_ubfx(&m_code.emit, ARM64_REG_X1, ARM64_REG_X1, 37, 11);
  common_arm64_and_imm(
      &m_code.emit, ARM64_REG_X0, ARM64_REG_X0,
      common_arm64_logical_imm(COMMON_DOUBLE_SIGN | COMMON_DOUBLE_EXP, ARM64_GPR_B64));
  common_arm64_madd(&m_code.emit, ARM64_REG_W1, ARM64_REG_W1, ARM64_REG_W2, ARM64_REG_W3);
  common_arm64_orr_opt(&m_code.emit, ARM64_REG_X0, ARM64_REG_X0, ARM64_REG_X1,
                       common_arm64_arith_option_shift(ARM64_REG_X1, ARM64_SHIFT_LSL, 26));
  common_arm64_ret(&m_code.emit, ARM64_REG_X30);

  common_arm64_set_jump_target(&m_code.emit, not_positive_normal);
  common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, ARM64_REG_W3, PPC_REG, PPCSTATE_OFF(fpscr));
  arm64_fixup_branch_t not_positive_normal_not_zero = common_arm64_cbnz(&m_code.emit, ARM64_REG_X2);

  // Zero
  arm64_fixup_branch_t skip_set_zx = common_arm64_tbnz(&m_code.emit, ARM64_REG_W3, 26);
  common_arm64_orri2r(&m_code.emit, ARM64_REG_W3, ARM64_REG_W3, FPSCR_FX | FPSCR_ZX, ARM64_REG_W2);
  const u8* store_fpscr = common_arm64_get_code_ptr(&m_code.emit);
  common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, ARM64_REG_W3, PPC_REG, PPCSTATE_OFF(fpscr));
  common_arm64_set_jump_target(&m_code.emit, skip_set_zx);
  const u8* done = common_arm64_get_code_ptr(&m_code.emit);
  common_arm64_ret(&m_code.emit, ARM64_REG_X30);

  common_arm64_set_jump_target(&m_code.emit, not_positive_normal_not_zero);
  arm64_fixup_branch_t nan_or_inf = common_arm64_tbnz(&m_code.emit, ARM64_REG_X1, 62);
  arm64_fixup_branch_t negative = common_arm64_tbnz(&m_code.emit, ARM64_REG_X1, 63);

  // "Normalize" denormal values.
  // The simplified calculation used here results in the upper 11 bits being incorrect,
  // but that's fine, because the code we jump to never reads those bits.
  common_arm64_clz(&m_code.emit, ARM64_REG_X3, ARM64_REG_X1);
  common_arm64_lslv(&m_code.emit, ARM64_REG_X1, ARM64_REG_X1, ARM64_REG_X3);
  common_arm64_lsr(&m_code.emit, ARM64_REG_X1, ARM64_REG_X1, 11);
  common_arm64_bfi(&m_code.emit, ARM64_REG_X1, ARM64_REG_X3, 52, 12);
  common_arm64_b_to(&m_code.emit, positive_normal);

  common_arm64_set_jump_target(&m_code.emit, nan_or_inf);
  common_arm64_movi2r(&m_code.emit, ARM64_REG_X2,
                      std::bit_cast<u64>(-std::numeric_limits<double>::infinity()));
  common_arm64_cmp(&m_code.emit, ARM64_REG_X1, ARM64_REG_X2);
  common_arm64_b_cc_to(&m_code.emit, CCFlags::CC_NEQ, done);

  common_arm64_set_jump_target(&m_code.emit, negative);
  common_arm64_tbnz_to(&m_code.emit, ARM64_REG_W3, 9, done);
  common_arm64_orri2r(&m_code.emit, ARM64_REG_W3, ARM64_REG_W3, FPSCR_FX | FPSCR_VXSQRT,
                      ARM64_REG_W2);
  common_arm64_b_to(&m_code.emit, store_fpscr);
}

// Input in X0, output in W1, clobbers X0-X3 and flags.
void JitArm64::GenerateConvertDoubleToSingle()
{
  common_arm64_ubfx(&m_code.emit, ARM64_REG_X2, ARM64_REG_X0, 52, 11);
  common_arm64_lsr(&m_code.emit, ARM64_REG_X1, ARM64_REG_X0, 32);
  common_arm64_sub_imm(&m_code.emit, ARM64_REG_W3, ARM64_REG_W2, 874, false);
  common_arm64_cmp_imm(&m_code.emit, ARM64_REG_W3, 896 - 874, false);
  arm64_fixup_branch_t denormal = common_arm64_b_cc(&m_code.emit, CCFlags::CC_LS);

  common_arm64_bfxil(&m_code.emit, ARM64_REG_X1, ARM64_REG_X0, 29, 30);
  common_arm64_ret(&m_code.emit, ARM64_REG_X30);

  common_arm64_set_jump_target(&m_code.emit, denormal);
  common_arm64_lsr(&m_code.emit, ARM64_REG_X3, ARM64_REG_X0, 21);
  common_arm64_movz(&m_code.emit, ARM64_REG_X0, 905, ARM64_SHIFT_AMOUNT_0);
  common_arm64_orr_imm(&m_code.emit, ARM64_REG_W3, ARM64_REG_W3,
                       common_arm64_logical_imm(0x80000000, ARM64_GPR_B32));
  common_arm64_sub(&m_code.emit, ARM64_REG_W2, ARM64_REG_W0, ARM64_REG_W2);
  common_arm64_lsrv(&m_code.emit, ARM64_REG_W2, ARM64_REG_W3, ARM64_REG_W2);
  common_arm64_and_imm(&m_code.emit, ARM64_REG_X3, ARM64_REG_X1,
                       common_arm64_logical_imm(0x80000000, ARM64_GPR_B64));
  common_arm64_orr(&m_code.emit, ARM64_REG_X1, ARM64_REG_X3, ARM64_REG_X2);
  common_arm64_ret(&m_code.emit, ARM64_REG_X30);
}

// Input in W0, output in X1, clobbers X0-X4 and flags.
void JitArm64::GenerateConvertSingleToDouble()
{
  common_arm64_ubfx(&m_code.emit, ARM64_REG_W1, ARM64_REG_W0, 23, 8);
  arm64_fixup_branch_t normal_or_nan = common_arm64_cbnz(&m_code.emit, ARM64_REG_W1);

  common_arm64_and_imm(&m_code.emit, ARM64_REG_W1, ARM64_REG_W0,
                       common_arm64_logical_imm(0x007fffff, ARM64_GPR_B32));
  arm64_fixup_branch_t denormal = common_arm64_cbnz(&m_code.emit, ARM64_REG_W1);

  // Zero
  common_arm64_lsl(&m_code.emit, ARM64_REG_X1, ARM64_REG_X0, 32);
  common_arm64_ret(&m_code.emit, ARM64_REG_X30);

  common_arm64_set_jump_target(&m_code.emit, denormal);
  common_arm64_and_imm(&m_code.emit, ARM64_REG_W2, ARM64_REG_W0,
                       common_arm64_logical_imm(0x80000000, ARM64_GPR_B32));
  common_arm64_clz(&m_code.emit, ARM64_REG_X3, ARM64_REG_X1);
  common_arm64_lsl(&m_code.emit, ARM64_REG_X2, ARM64_REG_X2, 32);
  common_arm64_orr_imm(&m_code.emit, ARM64_REG_X4, ARM64_REG_X3,
                       common_arm64_logical_imm(0xffffffffffffffc0, ARM64_GPR_B64));
  common_arm64_sub_opt(&m_code.emit, ARM64_REG_X2, ARM64_REG_X2, ARM64_REG_X3,
                       common_arm64_arith_option_shift(ARM64_REG_X3, ARM64_SHIFT_LSL, 52));
  common_arm64_add_imm(&m_code.emit, ARM64_REG_X3, ARM64_REG_X4, 23, false);
  common_arm64_lslv(&m_code.emit, ARM64_REG_X1, ARM64_REG_X1, ARM64_REG_X3);
  common_arm64_bfi(&m_code.emit, ARM64_REG_X2, ARM64_REG_X1, 30, 22);
  common_arm64_movi2r(&m_code.emit, ARM64_REG_X1, 0x3a90000000000000);
  common_arm64_add(&m_code.emit, ARM64_REG_X1, ARM64_REG_X2, ARM64_REG_X1);
  common_arm64_ret(&m_code.emit, ARM64_REG_X30);

  common_arm64_set_jump_target(&m_code.emit, normal_or_nan);
  common_arm64_and_imm(&m_code.emit, ARM64_REG_W2, ARM64_REG_W0,
                       common_arm64_logical_imm(0x40000000, ARM64_GPR_B32));
  common_arm64_cmp_imm(&m_code.emit, ARM64_REG_W1, 0xff, false);
  common_arm64_cset(&m_code.emit, ARM64_REG_W4, CCFlags::CC_NEQ);
  common_arm64_and_imm(&m_code.emit, ARM64_REG_W3, ARM64_REG_W0,
                       common_arm64_logical_imm(0xc0000000, ARM64_GPR_B32));
  common_arm64_eor_opt(&m_code.emit, ARM64_REG_W2, ARM64_REG_W4, ARM64_REG_W2,
                       common_arm64_arith_option_shift(ARM64_REG_W2, ARM64_SHIFT_LSR, 30));
  common_arm64_movi2r(&m_code.emit, ARM64_REG_X1, 0x3800000000000000);
  common_arm64_and_imm(&m_code.emit, ARM64_REG_W4, ARM64_REG_W0,
                       common_arm64_logical_imm(0x3fffffff, ARM64_GPR_B32));
  common_arm64_lsl(&m_code.emit, ARM64_REG_X3, ARM64_REG_X3, 32);
  common_arm64_cmp_imm(&m_code.emit, ARM64_REG_W2, 0, false);
  common_arm64_csel(&m_code.emit, ARM64_REG_X1, ARM64_REG_X1, ARM64_REG_ZR, CCFlags::CC_NEQ);
  common_arm64_bfi(&m_code.emit, ARM64_REG_X3, ARM64_REG_X4, 29, 30);
  common_arm64_orr(&m_code.emit, ARM64_REG_X1, ARM64_REG_X3, ARM64_REG_X1);
  common_arm64_ret(&m_code.emit, ARM64_REG_X30);
}

// Input in X0. Outputs to memory (PPCState). Clobbers X0-X4 and flags.
void JitArm64::GenerateFPRF(bool single)
{
  const ARM64Reg input_reg = (single ? common_arm64_encode_reg_to_32(ARM64_REG_W0) :
                                       common_arm64_encode_reg_to_64(ARM64_REG_W0));
  const ARM64Reg cls_reg = (single ? common_arm64_encode_reg_to_32(ARM64_REG_W2) :
                                     common_arm64_encode_reg_to_64(ARM64_REG_W2));

  constexpr ARM64Reg fprf_reg = ARM64_REG_W3;
  constexpr ARM64Reg fpscr_reg = ARM64_REG_W4;

  const int input_size = single ? 32 : 64;
  const int input_exp_size = single ? COMMON_FLOAT_EXP_WIDTH : COMMON_DOUBLE_EXP_WIDTH;
  const u64 input_frac_mask = single ? COMMON_FLOAT_FRAC : COMMON_DOUBLE_FRAC;
  constexpr u32 output_sign_mask = 0xC;

  // First of all, start the load of the old FPSCR value, in case it takes a while
  common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, fpscr_reg, PPC_REG, PPCSTATE_OFF(fpscr));

  common_arm64_cmp_imm(
      &m_code.emit, input_reg, 0,
      false);  // Grab sign bit (conveniently the same bit for floats as for integers)
  common_arm64_lsl(&m_code.emit, cls_reg, input_reg, 1);
  arm64_fixup_branch_t not_zero = common_arm64_cbnz(&m_code.emit, cls_reg);

  // exp == 0 && frac == 0
  common_arm64_movi2r(&m_code.emit, ARM64_REG_W3, PPC_FPCLASS_PZ);
  common_arm64_movi2r(&m_code.emit, ARM64_REG_W1, PPC_FPCLASS_NZ);
  common_arm64_csel(&m_code.emit, fprf_reg, ARM64_REG_W1, ARM64_REG_W3, CCFlags::CC_LT);

  const u8* write_fprf_and_ret = common_arm64_get_code_ptr(&m_code.emit);
  common_arm64_bfi(&m_code.emit, fpscr_reg, fprf_reg, FPRF_SHIFT, FPRF_WIDTH);
  common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, fpscr_reg, PPC_REG, PPCSTATE_OFF(fpscr));
  common_arm64_ret(&m_code.emit, ARM64_REG_X30);

  // exp != 0 || frac != 0
  common_arm64_set_jump_target(&m_code.emit, not_zero);
  common_arm64_cls(&m_code.emit, cls_reg, cls_reg);

  // All branches except the zero branch handle the sign in the same way.
  // Perform that handling before branching further
  common_arm64_movi2r(&m_code.emit, ARM64_REG_W3, PPC_FPCLASS_PN);
  common_arm64_movi2r(&m_code.emit, ARM64_REG_W1, PPC_FPCLASS_NN);
  common_arm64_csel(&m_code.emit, fprf_reg, ARM64_REG_W1, ARM64_REG_W3, CCFlags::CC_LT);

  common_arm64_cmp_imm(&m_code.emit, cls_reg, input_exp_size - 1, false);
  common_arm64_b_cc_to(&m_code.emit, CCFlags::CC_LO,
                       write_fprf_and_ret);  // Branch if input is normal

  // exp == EXP_MASK || (exp == 0 && frac != 0)
  arm64_fixup_branch_t nan_or_inf = common_arm64_tbnz(&m_code.emit, input_reg, input_size - 2);

  // exp == 0 && frac != 0
  common_arm64_orr_imm(&m_code.emit, fprf_reg, fprf_reg,
                       common_arm64_logical_imm(PPC_FPCLASS_PD & ~output_sign_mask, ARM64_GPR_B32));
  common_arm64_b_to(&m_code.emit, write_fprf_and_ret);

  // exp == EXP_MASK
  common_arm64_set_jump_target(&m_code.emit, nan_or_inf);
  common_arm64_movi2r(&m_code.emit, ARM64_REG_W2, PPC_FPCLASS_QNAN);
  common_arm64_orr_imm(
      &m_code.emit, ARM64_REG_W1, fprf_reg,
      common_arm64_logical_imm(PPC_FPCLASS_PINF & ~output_sign_mask, ARM64_GPR_B32));
  common_arm64_tst_imm(
      &m_code.emit, input_reg,
      common_arm64_logical_imm(input_frac_mask, single ? ARM64_GPR_B32 : ARM64_GPR_B64));
  common_arm64_csel(&m_code.emit, fprf_reg, ARM64_REG_W1, ARM64_REG_W2, CCFlags::CC_EQ);
  common_arm64_b_to(&m_code.emit, write_fprf_and_ret);
}

// Inputs:
// D0: Result with potentially incorrect rounding
// D1: First error term
// D2: Second error term, negated
//
// Outputs result with corrected rounding in D0. Clobbers X0-X1, D1, and flags.
void JitArm64::GenerateFmaddsEft()
{
  // Check if D0 is an even tie, i.e. check (input & 0x1fffffff) == 0x10000000
  common_arm64_fp_fmov(&m_code.emit, ARM64_REG_X0, ARM64_REG_D0, false);
  common_arm64_movi2r(&m_code.emit, ARM64_REG_W1, 0x80000000);
  common_arm64_cmp_opt(&m_code.emit, ARM64_REG_W1, ARM64_REG_W0,
                       common_arm64_arith_option_shift(ARM64_REG_W0, ARM64_SHIFT_LSL, 3));
  arm64_fixup_branch_t even_tie = common_arm64_b_cc(&m_code.emit, CCFlags::CC_EQ);

  const u8* ret = common_arm64_get_code_ptr(&m_code.emit);
  common_arm64_ret(&m_code.emit, ARM64_REG_X30);

  // Check if the error is 0
  common_arm64_set_jump_target(&m_code.emit, even_tie);
  common_arm64_fp_fsub(&m_code.emit, ARM64_REG_D1, ARM64_REG_D1, ARM64_REG_D2);
  common_arm64_fp_fcmp_zero(&m_code.emit, ARM64_REG_D1);
  common_arm64_b_cc_to(&m_code.emit, CCFlags::CC_EQ, ret);

  // Round D0 up or down
  common_arm64_movz(&m_code.emit, ARM64_REG_X1, 1, ARM64_SHIFT_AMOUNT_0);
  common_arm64_cneg(&m_code.emit, ARM64_REG_X1, ARM64_REG_X1, CCFlags::CC_LT);
  common_arm64_cmp_imm(&m_code.emit, ARM64_REG_X0, 0, false);
  common_arm64_cneg(&m_code.emit, ARM64_REG_X1, ARM64_REG_X1, CCFlags::CC_LT);
  common_arm64_add(&m_code.emit, ARM64_REG_X0, ARM64_REG_X0, ARM64_REG_X1);
  common_arm64_fp_fmov(&m_code.emit, ARM64_REG_D0, ARM64_REG_X0, false);
  common_arm64_ret(&m_code.emit, ARM64_REG_X30);
}

// Inputs:
// Q0: Results with potentially incorrect rounding
// Q1: First error terms
// Q2: Second error terms, negated
//
// Outputs results with corrected rounding in Q0. Clobbers X0, Q1-Q4, and flags.
void JitArm64::GeneratePsMaddEft()
{
  // Check if Q0 has an even tie, i.e. check (input & 0x1fffffff) == 0x10000000
  common_arm64_movi2r(&m_code.emit, ARM64_REG_X0, 0x8000'0000'0000'0000);
  common_arm64_fp_shl_v(&m_code.emit, 64, ARM64_REG_Q3, ARM64_REG_Q0, 35);
  common_arm64_fp_dup(&m_code.emit, 64, ARM64_REG_Q4, ARM64_REG_X0);
  common_arm64_fp_cmeq(&m_code.emit, 64, ARM64_REG_Q3, ARM64_REG_Q3, ARM64_REG_Q4);

  // Just for performance, exit early if there is no even tie
  common_arm64_fp_xtn(&m_code.emit, 32, ARM64_REG_D4, ARM64_REG_Q3);
  arm64_fixup_branch_t even_tie;
  if (cpu_info.bAFP)
  {
    common_arm64_fp_fcmp_zero(&m_code.emit, ARM64_REG_D4);
    even_tie = common_arm64_b_cc(&m_code.emit, CCFlags::CC_NEQ);
  }
  else
  {
    // If we don't have AFP and the emulated software has NI set, subnormals will compare equal to
    // zero, so we can't use FCMP unless we were to put some shuffle instruction before it.
    // FMOV is a little slower than FCMP, but it's faster than adding an extra instruction.
    common_arm64_fp_fmov(&m_code.emit, ARM64_REG_X0, ARM64_REG_D4, false);
    even_tie = common_arm64_cbnz(&m_code.emit, ARM64_REG_X0);
  }
  common_arm64_ret(&m_code.emit, ARM64_REG_X30);
  common_arm64_set_jump_target(&m_code.emit, even_tie);

  // Check if the error is zero
  common_arm64_fp_fsub_v(&m_code.emit, 64, ARM64_REG_Q1, ARM64_REG_Q1, ARM64_REG_Q2);
  common_arm64_movz(&m_code.emit, ARM64_REG_X0, 1, ARM64_SHIFT_AMOUNT_0);
  common_arm64_fp_fcmeq_zero(&m_code.emit, 64, ARM64_REG_Q2, ARM64_REG_Q1);

  // Store -1 or 1 in Q1 depending on whether we're rounding down or up
  common_arm64_fp_eor(&m_code.emit, ARM64_REG_Q1, ARM64_REG_Q1, ARM64_REG_Q0);
  common_arm64_fp_dup(&m_code.emit, 64, ARM64_REG_Q4, ARM64_REG_X0);
  common_arm64_fp_sshr(&m_code.emit, 64, ARM64_REG_Q1, ARM64_REG_Q1, 63);
  common_arm64_fp_orr(&m_code.emit, ARM64_REG_Q1, ARM64_REG_Q1, ARM64_REG_Q4);

  // Round the elements that have both a non-zero error and an even tie
  common_arm64_fp_bic(&m_code.emit, ARM64_REG_Q2, ARM64_REG_Q3, ARM64_REG_Q2);
  common_arm64_fp_and(&m_code.emit, ARM64_REG_Q1, ARM64_REG_Q1, ARM64_REG_Q2);
  common_arm64_fp_add_v(&m_code.emit, 64, ARM64_REG_Q0, ARM64_REG_Q0, ARM64_REG_Q1);
  common_arm64_ret(&m_code.emit, ARM64_REG_X30);
}

void JitArm64::GenerateQuantizedLoads()
{
  // X0 is a temporary
  // X1 is the address
  // X2 is the scale
  // X3 is a temporary (used in EmitBackpatchRoutine)
  // X30 is LR
  // Q0 is the return
  // Q1 is a temporary
  ARM64Reg temp_reg = ARM64_REG_X0;
  ARM64Reg addr_reg = ARM64_REG_X1;
  ARM64Reg scale_reg = ARM64_REG_X2;
  u32 gprs_to_push = ARM64_CALLER_SAVED_GPRS & ~(COMMON_BIT(0) | COMMON_BIT(3));
  if (!jo.memcheck)
    gprs_to_push &= ~COMMON_BIT(1);
  u32 fprs_to_push = ~(COMMON_BIT(0) | COMMON_BIT(1));

  const u8* start = common_arm64_get_code_ptr(&m_code.emit);
  const u8* loadPairedIllegal = common_arm64_get_code_ptr(&m_code.emit);
  common_arm64_brk(&m_code.emit, 100);
  const u8* loadPairedFloatTwo = common_arm64_get_code_ptr(&m_code.emit);
  {
    constexpr u32 flags = BackPatchInfo::FLAG_LOAD | BackPatchInfo::FLAG_FLOAT |
                          BackPatchInfo::FLAG_PAIR | BackPatchInfo::FLAG_SIZE_32;

    EmitBackpatchRoutine(flags, MemAccessMode::Auto, ARM64_REG_D0, addr_reg,
                         gprs_to_push & ~COMMON_BIT(common_arm64_decode_reg(scale_reg)),
                         fprs_to_push, true);

    common_arm64_ret(&m_code.emit, ARM64_REG_X30);
  }
  const u8* loadPairedU8Two = common_arm64_get_code_ptr(&m_code.emit);
  {
    constexpr u32 flags = BackPatchInfo::FLAG_LOAD | BackPatchInfo::FLAG_FLOAT |
                          BackPatchInfo::FLAG_PAIR | BackPatchInfo::FLAG_SIZE_8;

    EmitBackpatchRoutine(flags, MemAccessMode::Auto, ARM64_REG_D0, addr_reg, gprs_to_push,
                         fprs_to_push, true);

    common_arm64_fp_uxtl(&m_code.emit, 8, ARM64_REG_D0, ARM64_REG_D0);
    common_arm64_fp_uxtl(&m_code.emit, 16, ARM64_REG_D0, ARM64_REG_D0);
    common_arm64_fp_ucvtf_v(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0);

    const s32 load_offset = common_arm64_movpage2r(&m_code.emit, ARM64_REG_X0, &m_dequantizeTableS);
    common_arm64_add_opt(&m_code.emit, scale_reg, ARM64_REG_X0, scale_reg,
                         common_arm64_arith_option_shift(scale_reg, ARM64_SHIFT_LSL, 3));
    common_arm64_fp_ldr(&m_code.emit, 32, ARM64_INDEX_UNSIGNED, ARM64_REG_D1, scale_reg,
                        load_offset);
    common_arm64_fp_fmul_v_elem(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0, ARM64_REG_D1, 0);
    common_arm64_ret(&m_code.emit, ARM64_REG_X30);
  }
  const u8* loadPairedS8Two = common_arm64_get_code_ptr(&m_code.emit);
  {
    constexpr u32 flags = BackPatchInfo::FLAG_LOAD | BackPatchInfo::FLAG_FLOAT |
                          BackPatchInfo::FLAG_PAIR | BackPatchInfo::FLAG_SIZE_8;

    EmitBackpatchRoutine(flags, MemAccessMode::Auto, ARM64_REG_D0, addr_reg, gprs_to_push,
                         fprs_to_push, true);

    common_arm64_fp_sxtl(&m_code.emit, 8, ARM64_REG_D0, ARM64_REG_D0);
    common_arm64_fp_sxtl(&m_code.emit, 16, ARM64_REG_D0, ARM64_REG_D0);
    common_arm64_fp_scvtf_v(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0);

    const s32 load_offset = common_arm64_movpage2r(&m_code.emit, temp_reg, &m_dequantizeTableS);
    common_arm64_add_opt(&m_code.emit, scale_reg, temp_reg, scale_reg,
                         common_arm64_arith_option_shift(scale_reg, ARM64_SHIFT_LSL, 3));
    common_arm64_fp_ldr(&m_code.emit, 32, ARM64_INDEX_UNSIGNED, ARM64_REG_D1, scale_reg,
                        load_offset);
    common_arm64_fp_fmul_v_elem(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0, ARM64_REG_D1, 0);
    common_arm64_ret(&m_code.emit, ARM64_REG_X30);
  }
  const u8* loadPairedU16Two = common_arm64_get_code_ptr(&m_code.emit);
  {
    constexpr u32 flags = BackPatchInfo::FLAG_LOAD | BackPatchInfo::FLAG_FLOAT |
                          BackPatchInfo::FLAG_PAIR | BackPatchInfo::FLAG_SIZE_16;

    EmitBackpatchRoutine(flags, MemAccessMode::Auto, ARM64_REG_D0, addr_reg, gprs_to_push,
                         fprs_to_push, true);

    common_arm64_fp_uxtl(&m_code.emit, 16, ARM64_REG_D0, ARM64_REG_D0);
    common_arm64_fp_ucvtf_v(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0);

    const s32 load_offset = common_arm64_movpage2r(&m_code.emit, temp_reg, &m_dequantizeTableS);
    common_arm64_add_opt(&m_code.emit, scale_reg, temp_reg, scale_reg,
                         common_arm64_arith_option_shift(scale_reg, ARM64_SHIFT_LSL, 3));
    common_arm64_fp_ldr(&m_code.emit, 32, ARM64_INDEX_UNSIGNED, ARM64_REG_D1, scale_reg,
                        load_offset);
    common_arm64_fp_fmul_v_elem(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0, ARM64_REG_D1, 0);
    common_arm64_ret(&m_code.emit, ARM64_REG_X30);
  }
  const u8* loadPairedS16Two = common_arm64_get_code_ptr(&m_code.emit);
  {
    constexpr u32 flags = BackPatchInfo::FLAG_LOAD | BackPatchInfo::FLAG_FLOAT |
                          BackPatchInfo::FLAG_PAIR | BackPatchInfo::FLAG_SIZE_16;

    EmitBackpatchRoutine(flags, MemAccessMode::Auto, ARM64_REG_D0, addr_reg, gprs_to_push,
                         fprs_to_push, true);

    common_arm64_fp_sxtl(&m_code.emit, 16, ARM64_REG_D0, ARM64_REG_D0);
    common_arm64_fp_scvtf_v(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0);

    const s32 load_offset = common_arm64_movpage2r(&m_code.emit, temp_reg, &m_dequantizeTableS);
    common_arm64_add_opt(&m_code.emit, scale_reg, temp_reg, scale_reg,
                         common_arm64_arith_option_shift(scale_reg, ARM64_SHIFT_LSL, 3));
    common_arm64_fp_ldr(&m_code.emit, 32, ARM64_INDEX_UNSIGNED, ARM64_REG_D1, scale_reg,
                        load_offset);
    common_arm64_fp_fmul_v_elem(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0, ARM64_REG_D1, 0);
    common_arm64_ret(&m_code.emit, ARM64_REG_X30);
  }

  const u8* loadPairedFloatOne = common_arm64_get_code_ptr(&m_code.emit);
  {
    constexpr u32 flags =
        BackPatchInfo::FLAG_LOAD | BackPatchInfo::FLAG_FLOAT | BackPatchInfo::FLAG_SIZE_32;

    EmitBackpatchRoutine(flags, MemAccessMode::Auto, ARM64_REG_D0, addr_reg,
                         gprs_to_push & ~COMMON_BIT(common_arm64_decode_reg(scale_reg)),
                         fprs_to_push, true);

    common_arm64_ret(&m_code.emit, ARM64_REG_X30);
  }
  const u8* loadPairedU8One = common_arm64_get_code_ptr(&m_code.emit);
  {
    constexpr u32 flags =
        BackPatchInfo::FLAG_LOAD | BackPatchInfo::FLAG_FLOAT | BackPatchInfo::FLAG_SIZE_8;

    EmitBackpatchRoutine(flags, MemAccessMode::Auto, ARM64_REG_D0, addr_reg, gprs_to_push,
                         fprs_to_push, true);

    common_arm64_fp_uxtl(&m_code.emit, 8, ARM64_REG_D0, ARM64_REG_D0);
    common_arm64_fp_uxtl(&m_code.emit, 16, ARM64_REG_D0, ARM64_REG_D0);
    common_arm64_fp_ucvtf_v(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0);

    const s32 load_offset = common_arm64_movpage2r(&m_code.emit, temp_reg, &m_dequantizeTableS);
    common_arm64_add_opt(&m_code.emit, scale_reg, temp_reg, scale_reg,
                         common_arm64_arith_option_shift(scale_reg, ARM64_SHIFT_LSL, 3));
    common_arm64_fp_ldr(&m_code.emit, 32, ARM64_INDEX_UNSIGNED, ARM64_REG_D1, scale_reg,
                        load_offset);
    common_arm64_fp_fmul_v_elem(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0, ARM64_REG_D1, 0);
    common_arm64_ret(&m_code.emit, ARM64_REG_X30);
  }
  const u8* loadPairedS8One = common_arm64_get_code_ptr(&m_code.emit);
  {
    constexpr u32 flags =
        BackPatchInfo::FLAG_LOAD | BackPatchInfo::FLAG_FLOAT | BackPatchInfo::FLAG_SIZE_8;

    EmitBackpatchRoutine(flags, MemAccessMode::Auto, ARM64_REG_D0, addr_reg, gprs_to_push,
                         fprs_to_push, true);

    common_arm64_fp_sxtl(&m_code.emit, 8, ARM64_REG_D0, ARM64_REG_D0);
    common_arm64_fp_sxtl(&m_code.emit, 16, ARM64_REG_D0, ARM64_REG_D0);
    common_arm64_fp_scvtf_v(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0);

    const s32 load_offset = common_arm64_movpage2r(&m_code.emit, temp_reg, &m_dequantizeTableS);
    common_arm64_add_opt(&m_code.emit, scale_reg, temp_reg, scale_reg,
                         common_arm64_arith_option_shift(scale_reg, ARM64_SHIFT_LSL, 3));
    common_arm64_fp_ldr(&m_code.emit, 32, ARM64_INDEX_UNSIGNED, ARM64_REG_D1, scale_reg,
                        load_offset);
    common_arm64_fp_fmul_v_elem(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0, ARM64_REG_D1, 0);
    common_arm64_ret(&m_code.emit, ARM64_REG_X30);
  }
  const u8* loadPairedU16One = common_arm64_get_code_ptr(&m_code.emit);
  {
    constexpr u32 flags =
        BackPatchInfo::FLAG_LOAD | BackPatchInfo::FLAG_FLOAT | BackPatchInfo::FLAG_SIZE_16;

    EmitBackpatchRoutine(flags, MemAccessMode::Auto, ARM64_REG_D0, addr_reg, gprs_to_push,
                         fprs_to_push, true);

    common_arm64_fp_uxtl(&m_code.emit, 16, ARM64_REG_D0, ARM64_REG_D0);
    common_arm64_fp_ucvtf_v(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0);

    const s32 load_offset = common_arm64_movpage2r(&m_code.emit, temp_reg, &m_dequantizeTableS);
    common_arm64_add_opt(&m_code.emit, scale_reg, temp_reg, scale_reg,
                         common_arm64_arith_option_shift(scale_reg, ARM64_SHIFT_LSL, 3));
    common_arm64_fp_ldr(&m_code.emit, 32, ARM64_INDEX_UNSIGNED, ARM64_REG_D1, scale_reg,
                        load_offset);
    common_arm64_fp_fmul_v_elem(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0, ARM64_REG_D1, 0);
    common_arm64_ret(&m_code.emit, ARM64_REG_X30);
  }
  const u8* loadPairedS16One = common_arm64_get_code_ptr(&m_code.emit);
  {
    constexpr u32 flags =
        BackPatchInfo::FLAG_LOAD | BackPatchInfo::FLAG_FLOAT | BackPatchInfo::FLAG_SIZE_16;

    EmitBackpatchRoutine(flags, MemAccessMode::Auto, ARM64_REG_D0, addr_reg, gprs_to_push,
                         fprs_to_push, true);

    common_arm64_fp_sxtl(&m_code.emit, 16, ARM64_REG_D0, ARM64_REG_D0);
    common_arm64_fp_scvtf_v(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0);

    const s32 load_offset = common_arm64_movpage2r(&m_code.emit, temp_reg, &m_dequantizeTableS);
    common_arm64_add_opt(&m_code.emit, scale_reg, temp_reg, scale_reg,
                         common_arm64_arith_option_shift(scale_reg, ARM64_SHIFT_LSL, 3));
    common_arm64_fp_ldr(&m_code.emit, 32, ARM64_INDEX_UNSIGNED, ARM64_REG_D1, scale_reg,
                        load_offset);
    common_arm64_fp_fmul_v_elem(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0, ARM64_REG_D1, 0);
    common_arm64_ret(&m_code.emit, ARM64_REG_X30);
  }

  common_jit_register(start, common_arm64_get_code_ptr(&m_code.emit), "JIT_QuantizedLoad");

  paired_load_quantized = reinterpret_cast<const u8**>(common_arm64_align_code16(&m_code.emit) +
                                                       m_code.writable_region_diff);
  common_arm64_reserve_code_space(&m_code.emit, 8 * sizeof(u8*));

  paired_load_quantized[0] = loadPairedFloatTwo;
  paired_load_quantized[1] = loadPairedIllegal;
  paired_load_quantized[2] = loadPairedIllegal;
  paired_load_quantized[3] = loadPairedIllegal;
  paired_load_quantized[4] = loadPairedU8Two;
  paired_load_quantized[5] = loadPairedU16Two;
  paired_load_quantized[6] = loadPairedS8Two;
  paired_load_quantized[7] = loadPairedS16Two;

  single_load_quantized = reinterpret_cast<const u8**>(common_arm64_align_code16(&m_code.emit) +
                                                       m_code.writable_region_diff);
  common_arm64_reserve_code_space(&m_code.emit, 8 * sizeof(u8*));

  single_load_quantized[0] = loadPairedFloatOne;
  single_load_quantized[1] = loadPairedIllegal;
  single_load_quantized[2] = loadPairedIllegal;
  single_load_quantized[3] = loadPairedIllegal;
  single_load_quantized[4] = loadPairedU8One;
  single_load_quantized[5] = loadPairedU16One;
  single_load_quantized[6] = loadPairedS8One;
  single_load_quantized[7] = loadPairedS16One;
}

void JitArm64::GenerateQuantizedStores()
{
  // X0 is a temporary
  // X1 is the scale
  // X2 is the address
  // X3 is a temporary if jo.fastmem is false (used in EmitBackpatchRoutine)
  // X30 is LR
  // Q0 is the register
  // Q1 is a temporary
  ARM64Reg temp_reg = ARM64_REG_X0;
  ARM64Reg scale_reg = ARM64_REG_X1;
  ARM64Reg addr_reg = ARM64_REG_X2;
  u32 gprs_to_push = ARM64_CALLER_SAVED_GPRS & ~(COMMON_BIT(0) | COMMON_BIT(1));
  if (!jo.memcheck)
    gprs_to_push &= ~COMMON_BIT(2);
  if (!jo.fastmem)
    gprs_to_push &= ~COMMON_BIT(3);
  u32 fprs_to_push = ~(COMMON_BIT(0) | COMMON_BIT(1));

  const u8* start = common_arm64_get_code_ptr(&m_code.emit);
  const u8* storePairedIllegal = common_arm64_get_code_ptr(&m_code.emit);
  common_arm64_brk(&m_code.emit, 0x101);
  const u8* storePairedFloat = common_arm64_get_code_ptr(&m_code.emit);
  {
    constexpr u32 flags = BackPatchInfo::FLAG_STORE | BackPatchInfo::FLAG_FLOAT |
                          BackPatchInfo::FLAG_PAIR | BackPatchInfo::FLAG_SIZE_32;

    EmitBackpatchRoutine(flags, MemAccessMode::Auto, ARM64_REG_D0, addr_reg, gprs_to_push,
                         fprs_to_push, true);

    common_arm64_ret(&m_code.emit, ARM64_REG_X30);
  }
  const u8* storePairedU8 = common_arm64_get_code_ptr(&m_code.emit);
  {
    const s32 load_offset = common_arm64_movpage2r(&m_code.emit, temp_reg, &m_quantizeTableS);
    common_arm64_add_opt(&m_code.emit, scale_reg, temp_reg, scale_reg,
                         common_arm64_arith_option_shift(scale_reg, ARM64_SHIFT_LSL, 3));
    common_arm64_fp_ldr(&m_code.emit, 32, ARM64_INDEX_UNSIGNED, ARM64_REG_D1, scale_reg,
                        load_offset);
    common_arm64_fp_fmul_v_elem(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0, ARM64_REG_D1, 0);

    common_arm64_fp_fcvtzu(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0);
    common_arm64_fp_uqxtn(&m_code.emit, 16, ARM64_REG_D0, ARM64_REG_D0);
    common_arm64_fp_uqxtn(&m_code.emit, 8, ARM64_REG_D0, ARM64_REG_D0);

    constexpr u32 flags = BackPatchInfo::FLAG_STORE | BackPatchInfo::FLAG_FLOAT |
                          BackPatchInfo::FLAG_PAIR | BackPatchInfo::FLAG_SIZE_8;

    EmitBackpatchRoutine(flags, MemAccessMode::Auto, ARM64_REG_D0, addr_reg, gprs_to_push,
                         fprs_to_push, true);

    common_arm64_ret(&m_code.emit, ARM64_REG_X30);
  }
  const u8* storePairedS8 = common_arm64_get_code_ptr(&m_code.emit);
  {
    const s32 load_offset = common_arm64_movpage2r(&m_code.emit, temp_reg, &m_quantizeTableS);
    common_arm64_add_opt(&m_code.emit, scale_reg, temp_reg, scale_reg,
                         common_arm64_arith_option_shift(scale_reg, ARM64_SHIFT_LSL, 3));
    common_arm64_fp_ldr(&m_code.emit, 32, ARM64_INDEX_UNSIGNED, ARM64_REG_D1, scale_reg,
                        load_offset);
    common_arm64_fp_fmul_v_elem(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0, ARM64_REG_D1, 0);

    common_arm64_fp_fcvtzs(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0);
    common_arm64_fp_sqxtn(&m_code.emit, 16, ARM64_REG_D0, ARM64_REG_D0);
    common_arm64_fp_sqxtn(&m_code.emit, 8, ARM64_REG_D0, ARM64_REG_D0);

    constexpr u32 flags = BackPatchInfo::FLAG_STORE | BackPatchInfo::FLAG_FLOAT |
                          BackPatchInfo::FLAG_PAIR | BackPatchInfo::FLAG_SIZE_8;

    EmitBackpatchRoutine(flags, MemAccessMode::Auto, ARM64_REG_D0, addr_reg, gprs_to_push,
                         fprs_to_push, true);

    common_arm64_ret(&m_code.emit, ARM64_REG_X30);
  }
  const u8* storePairedU16 = common_arm64_get_code_ptr(&m_code.emit);
  {
    const s32 load_offset = common_arm64_movpage2r(&m_code.emit, temp_reg, &m_quantizeTableS);
    common_arm64_add_opt(&m_code.emit, scale_reg, temp_reg, scale_reg,
                         common_arm64_arith_option_shift(scale_reg, ARM64_SHIFT_LSL, 3));
    common_arm64_fp_ldr(&m_code.emit, 32, ARM64_INDEX_UNSIGNED, ARM64_REG_D1, scale_reg,
                        load_offset);
    common_arm64_fp_fmul_v_elem(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0, ARM64_REG_D1, 0);

    common_arm64_fp_fcvtzu(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0);
    common_arm64_fp_uqxtn(&m_code.emit, 16, ARM64_REG_D0, ARM64_REG_D0);

    constexpr u32 flags = BackPatchInfo::FLAG_STORE | BackPatchInfo::FLAG_FLOAT |
                          BackPatchInfo::FLAG_PAIR | BackPatchInfo::FLAG_SIZE_16;

    EmitBackpatchRoutine(flags, MemAccessMode::Auto, ARM64_REG_D0, addr_reg, gprs_to_push,
                         fprs_to_push, true);

    common_arm64_ret(&m_code.emit, ARM64_REG_X30);
  }
  const u8* storePairedS16 =
      common_arm64_get_code_ptr(&m_code.emit);  // Used by Viewtiful Joe's intro movie
  {
    const s32 load_offset = common_arm64_movpage2r(&m_code.emit, temp_reg, &m_quantizeTableS);
    common_arm64_add_opt(&m_code.emit, scale_reg, temp_reg, scale_reg,
                         common_arm64_arith_option_shift(scale_reg, ARM64_SHIFT_LSL, 3));
    common_arm64_fp_ldr(&m_code.emit, 32, ARM64_INDEX_UNSIGNED, ARM64_REG_D1, scale_reg,
                        load_offset);
    common_arm64_fp_fmul_v_elem(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0, ARM64_REG_D1, 0);

    common_arm64_fp_fcvtzs(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0);
    common_arm64_fp_sqxtn(&m_code.emit, 16, ARM64_REG_D0, ARM64_REG_D0);

    constexpr u32 flags = BackPatchInfo::FLAG_STORE | BackPatchInfo::FLAG_FLOAT |
                          BackPatchInfo::FLAG_PAIR | BackPatchInfo::FLAG_SIZE_16;

    EmitBackpatchRoutine(flags, MemAccessMode::Auto, ARM64_REG_D0, addr_reg, gprs_to_push,
                         fprs_to_push, true);

    common_arm64_ret(&m_code.emit, ARM64_REG_X30);
  }

  const u8* storeSingleFloat = common_arm64_get_code_ptr(&m_code.emit);
  {
    constexpr u32 flags =
        BackPatchInfo::FLAG_STORE | BackPatchInfo::FLAG_FLOAT | BackPatchInfo::FLAG_SIZE_32;

    EmitBackpatchRoutine(flags, MemAccessMode::Auto, ARM64_REG_D0, addr_reg, gprs_to_push,
                         fprs_to_push, true);

    common_arm64_ret(&m_code.emit, ARM64_REG_X30);
  }
  const u8* storeSingleU8 = common_arm64_get_code_ptr(&m_code.emit);  // Used by MKWii
  {
    const s32 load_offset = common_arm64_movpage2r(&m_code.emit, temp_reg, &m_quantizeTableS);
    common_arm64_add_opt(&m_code.emit, scale_reg, temp_reg, scale_reg,
                         common_arm64_arith_option_shift(scale_reg, ARM64_SHIFT_LSL, 3));
    common_arm64_fp_ldr(&m_code.emit, 32, ARM64_INDEX_UNSIGNED, ARM64_REG_D1, scale_reg,
                        load_offset);
    common_arm64_fp_fmul_v(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0, ARM64_REG_D1);

    common_arm64_fp_fcvtzu(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0);
    common_arm64_fp_uqxtn(&m_code.emit, 16, ARM64_REG_D0, ARM64_REG_D0);
    common_arm64_fp_uqxtn(&m_code.emit, 8, ARM64_REG_D0, ARM64_REG_D0);

    constexpr u32 flags =
        BackPatchInfo::FLAG_STORE | BackPatchInfo::FLAG_FLOAT | BackPatchInfo::FLAG_SIZE_8;

    EmitBackpatchRoutine(flags, MemAccessMode::Auto, ARM64_REG_D0, addr_reg, gprs_to_push,
                         fprs_to_push, true);

    common_arm64_ret(&m_code.emit, ARM64_REG_X30);
  }
  const u8* storeSingleS8 = common_arm64_get_code_ptr(&m_code.emit);
  {
    const s32 load_offset = common_arm64_movpage2r(&m_code.emit, temp_reg, &m_quantizeTableS);
    common_arm64_add_opt(&m_code.emit, scale_reg, temp_reg, scale_reg,
                         common_arm64_arith_option_shift(scale_reg, ARM64_SHIFT_LSL, 3));
    common_arm64_fp_ldr(&m_code.emit, 32, ARM64_INDEX_UNSIGNED, ARM64_REG_D1, scale_reg,
                        load_offset);
    common_arm64_fp_fmul_v(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0, ARM64_REG_D1);

    common_arm64_fp_fcvtzs(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0);
    common_arm64_fp_sqxtn(&m_code.emit, 16, ARM64_REG_D0, ARM64_REG_D0);
    common_arm64_fp_sqxtn(&m_code.emit, 8, ARM64_REG_D0, ARM64_REG_D0);

    constexpr u32 flags =
        BackPatchInfo::FLAG_STORE | BackPatchInfo::FLAG_FLOAT | BackPatchInfo::FLAG_SIZE_8;

    EmitBackpatchRoutine(flags, MemAccessMode::Auto, ARM64_REG_D0, addr_reg, gprs_to_push,
                         fprs_to_push, true);

    common_arm64_ret(&m_code.emit, ARM64_REG_X30);
  }
  const u8* storeSingleU16 = common_arm64_get_code_ptr(&m_code.emit);  // Used by MKWii
  {
    const s32 load_offset = common_arm64_movpage2r(&m_code.emit, temp_reg, &m_quantizeTableS);
    common_arm64_add_opt(&m_code.emit, scale_reg, temp_reg, scale_reg,
                         common_arm64_arith_option_shift(scale_reg, ARM64_SHIFT_LSL, 3));
    common_arm64_fp_ldr(&m_code.emit, 32, ARM64_INDEX_UNSIGNED, ARM64_REG_D1, scale_reg,
                        load_offset);
    common_arm64_fp_fmul_v(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0, ARM64_REG_D1);

    common_arm64_fp_fcvtzu(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0);
    common_arm64_fp_uqxtn(&m_code.emit, 16, ARM64_REG_D0, ARM64_REG_D0);

    constexpr u32 flags =
        BackPatchInfo::FLAG_STORE | BackPatchInfo::FLAG_FLOAT | BackPatchInfo::FLAG_SIZE_16;

    EmitBackpatchRoutine(flags, MemAccessMode::Auto, ARM64_REG_D0, addr_reg, gprs_to_push,
                         fprs_to_push, true);

    common_arm64_ret(&m_code.emit, ARM64_REG_X30);
  }
  const u8* storeSingleS16 = common_arm64_get_code_ptr(&m_code.emit);
  {
    const s32 load_offset = common_arm64_movpage2r(&m_code.emit, temp_reg, &m_quantizeTableS);
    common_arm64_add_opt(&m_code.emit, scale_reg, temp_reg, scale_reg,
                         common_arm64_arith_option_shift(scale_reg, ARM64_SHIFT_LSL, 3));
    common_arm64_fp_ldr(&m_code.emit, 32, ARM64_INDEX_UNSIGNED, ARM64_REG_D1, scale_reg,
                        load_offset);
    common_arm64_fp_fmul_v(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0, ARM64_REG_D1);

    common_arm64_fp_fcvtzs(&m_code.emit, 32, ARM64_REG_D0, ARM64_REG_D0);
    common_arm64_fp_sqxtn(&m_code.emit, 16, ARM64_REG_D0, ARM64_REG_D0);

    constexpr u32 flags =
        BackPatchInfo::FLAG_STORE | BackPatchInfo::FLAG_FLOAT | BackPatchInfo::FLAG_SIZE_16;

    EmitBackpatchRoutine(flags, MemAccessMode::Auto, ARM64_REG_D0, addr_reg, gprs_to_push,
                         fprs_to_push, true);

    common_arm64_ret(&m_code.emit, ARM64_REG_X30);
  }

  common_jit_register(start, common_arm64_get_code_ptr(&m_code.emit), "JIT_QuantizedStore");

  paired_store_quantized = reinterpret_cast<const u8**>(common_arm64_align_code16(&m_code.emit) +
                                                        m_code.writable_region_diff);
  common_arm64_reserve_code_space(&m_code.emit, 8 * sizeof(u8*));

  paired_store_quantized[0] = storePairedFloat;
  paired_store_quantized[1] = storePairedIllegal;
  paired_store_quantized[2] = storePairedIllegal;
  paired_store_quantized[3] = storePairedIllegal;
  paired_store_quantized[4] = storePairedU8;
  paired_store_quantized[5] = storePairedU16;
  paired_store_quantized[6] = storePairedS8;
  paired_store_quantized[7] = storePairedS16;

  single_store_quantized = reinterpret_cast<const u8**>(common_arm64_align_code16(&m_code.emit) +
                                                        m_code.writable_region_diff);
  common_arm64_reserve_code_space(&m_code.emit, 8 * sizeof(u8*));

  single_store_quantized[0] = storeSingleFloat;
  single_store_quantized[1] = storePairedIllegal;
  single_store_quantized[2] = storePairedIllegal;
  single_store_quantized[3] = storePairedIllegal;
  single_store_quantized[4] = storeSingleU8;
  single_store_quantized[5] = storeSingleU16;
  single_store_quantized[6] = storeSingleS8;
  single_store_quantized[7] = storeSingleS16;
}
