// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/Jit64Common/EmuCodeBlock.h"

#include <functional>

#include "Common/Assert.h"
#include "Common/CPUDetect.h"
#include "Common/FloatUtils.h"
#include "Common/Intrinsics.h"
#include "Common/Swap.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/Memmap.h"
#include "Core/PowerPC/Gekko.h"
#include "Core/PowerPC/Jit64/Jit.h"
#include "Core/PowerPC/Jit64Common/Jit64Constants.h"
#include "Core/PowerPC/Jit64Common/Jit64PowerPCState.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"


namespace
{
x64_oparg_t SwapImmediate(int access_size, const x64_oparg_t& reg_value)
{
  if (access_size == 32)
    return common_x64_imm32(Common::swap32(common_x64_oparg_imm32(reg_value)));

  if (access_size == 16)
    return common_x64_imm16(Common::swap16(common_x64_oparg_imm16(reg_value)));

  return common_x64_imm8(common_x64_oparg_imm8(reg_value));
}

x64_oparg_t FixImmediate(int access_size, x64_oparg_t arg)
{
  if (common_x64_oparg_is_imm(arg))
  {
    arg = access_size == 8  ? common_x64_oparg_as_imm8(arg) :
          access_size == 16 ? common_x64_oparg_as_imm16(arg) :
                              common_x64_oparg_as_imm32(arg);
  }
  return arg;
}
}  // Anonymous namespace

void EmuCodeBlock::MemoryExceptionCheck()
{
  // TODO: We really should untangle the trampolines, exception handlers and
  // memory checks.

  // If we are currently generating a trampoline for a failed fastmem
  // load/store, the trampoline generator will have stashed the exception
  // handler (that we previously generated after the fastmem instruction) in
  // trampolineExceptionHandler.
  auto& js = m_jit.js;
  if (js.generatingTrampoline)
  {
    if (js.trampolineExceptionHandler)
    {
      common_x64_test(&m_code.emit, 32, PPCSTATE(Exceptions), common_x64_imm32(EXCEPTION_DSI));
      common_x64_j_cc_to(&m_code.emit, CC_NZ, js.trampolineExceptionHandler);
    }
    return;
  }

  // If memcheck (ie: MMU) mode is enabled and we haven't generated an
  // exception handler for this instruction yet, we will generate an
  // exception check.
  if (m_jit.jo.memcheck && !js.fastmemLoadStore && !js.fixupExceptionHandler)
  {
    common_x64_test(&m_code.emit, 32, PPCSTATE(Exceptions), common_x64_imm32(EXCEPTION_DSI));
    js.exceptionHandler = common_x64_j_cc(&m_code.emit, CC_NZ, X64_JUMP_NEAR);
    js.fixupExceptionHandler = true;
  }
}

void EmuCodeBlock::SwitchToFarCode()
{
  m_near_code = m_code.emit.code;
  m_near_code_end = m_code.emit.code_end;
  m_near_code_write_failed = m_code.emit.write_failed;
  common_x64_block_set_code_ptr(&m_code, m_far_code.m_code.emit.code,
                                m_far_code.m_code.emit.code_end,
                                m_far_code.m_code.emit.write_failed);
}

void EmuCodeBlock::SwitchToNearCode()
{
  common_x64_block_set_code_ptr(&m_far_code.m_code, m_code.emit.code, m_code.emit.code_end,
                                m_code.emit.write_failed);
  common_x64_block_set_code_ptr(&m_code, m_near_code, m_near_code_end, m_near_code_write_failed);
}

void EmuCodeBlock::FlushPCBeforeSlowAccess()
{
  // PC is used by memory watchpoints (if enabled), profiling where to insert gather pipe
  // interrupt checks, and printing accurate PC locations in debug logs.
  common_x64_mov(&m_code.emit, 32, PPCSTATE(pc), common_x64_imm32(m_jit.js.compilerPC));
}

x64_fixup_branch_t EmuCodeBlock::BATAddressLookup(X64Reg addr, X64Reg tmp, const void* bat_table)
{
  common_x64_mov(&m_code.emit, 64, common_x64_r(tmp), common_x64_imm_ptr(bat_table));
  common_x64_shr(&m_code.emit, 32, common_x64_r(addr), common_x64_imm8(PowerPC::BAT_INDEX_SHIFT));
  common_x64_mov(&m_code.emit, 32, common_x64_r(addr), common_x64_mcomplex(tmp, addr, SCALE_4, 0));
  common_x64_bt(&m_code.emit, 32, common_x64_r(addr),
                common_x64_imm8(MathUtil::IntLog2(PowerPC::BAT_MAPPED_BIT)));

  return common_x64_j_cc(&m_code.emit, CC_NC,
                         m_far_code.Enabled() ? X64_JUMP_NEAR : X64_JUMP_SHORT);
}

x64_fixup_branch_t EmuCodeBlock::CheckIfSafeAddress(const x64_oparg_t& reg_value, X64Reg reg_addr,
                                                    BitSet32 registers_in_use)
{
  registers_in_use[reg_addr] = true;
  if (common_x64_oparg_is_simple_reg(reg_value))
    registers_in_use[common_x64_oparg_get_simple_reg(reg_value)] = true;

  // Get ourselves two free registers
  if (registers_in_use[RSCRATCH])
    common_x64_push_r(&m_code.emit, RSCRATCH);
  if (registers_in_use[RSCRATCH_EXTRA])
    common_x64_push_r(&m_code.emit, RSCRATCH_EXTRA);

  if (reg_addr != RSCRATCH_EXTRA)
    common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_r(reg_addr));

  // Perform lookup to see if we can use fast path.
  common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH),
                 common_x64_imm_ptr(m_jit.m_mmu.dbat_table));
  common_x64_shr(&m_code.emit, 32, common_x64_r(RSCRATCH_EXTRA),
                 common_x64_imm8(PowerPC::BAT_INDEX_SHIFT));
  common_x64_test(&m_code.emit, 32, common_x64_mcomplex(RSCRATCH, RSCRATCH_EXTRA, SCALE_4, 0),
                  common_x64_imm32(PowerPC::BAT_PHYSICAL_BIT));

  if (registers_in_use[RSCRATCH_EXTRA])
    common_x64_pop_r(&m_code.emit, RSCRATCH_EXTRA);
  if (registers_in_use[RSCRATCH])
    common_x64_pop_r(&m_code.emit, RSCRATCH);

  return common_x64_j_cc(&m_code.emit, CC_Z, m_far_code.Enabled() ? X64_JUMP_NEAR : X64_JUMP_SHORT);
}

void EmuCodeBlock::UnsafeWriteRegToReg(x64_oparg_t reg_value, X64Reg reg_addr, int accessSize,
                                       s32 offset, bool swap, x64_mov_info_t* info)
{
  if (info)
  {
    info->address = m_code.emit.code;
    info->non_atomic_swap_store = false;
  }

  x64_oparg_t dest = common_x64_mcomplex(RMEM, reg_addr, SCALE_1, offset);
  if (common_x64_oparg_is_imm(reg_value))
  {
    if (swap)
      reg_value = SwapImmediate(accessSize, reg_value);
    common_x64_mov(&m_code.emit, accessSize, dest, reg_value);
  }
  else if (swap)
  {
    common_x64_swap_and_store(&m_code.emit, accessSize, dest,
                              common_x64_oparg_get_simple_reg(reg_value), info);
  }
  else
  {
    common_x64_mov(&m_code.emit, accessSize, dest, reg_value);
  }
}

void EmuCodeBlock::UnsafeWriteRegToReg(X64Reg reg_value, X64Reg reg_addr, int accessSize,
                                       s32 offset, bool swap, x64_mov_info_t* info)
{
  UnsafeWriteRegToReg(common_x64_r(reg_value), reg_addr, accessSize, offset, swap, info);
}

bool EmuCodeBlock::UnsafeLoadToReg(X64Reg reg_value, x64_oparg_t opAddress, int accessSize,
                                   s32 offset, bool signExtend, x64_mov_info_t* info)
{
  bool offsetAddedToAddress = false;
  x64_oparg_t memOperand = {};
  if (common_x64_oparg_is_simple_reg(opAddress))
  {
    // Deal with potential wraparound.  (This is just a heuristic, and it would
    // be more correct to actually mirror the first page at the end, but the
    // only case where it probably actually matters is JitIL turning adds into
    // offsets with the wrong sign, so whatever.  Since the original code
    // *could* try to wrap an address around, however, this is the correct
    // place to address the issue.)
    if ((u32)offset >= 0x1000)
    {
      // This method can potentially clobber the address if it shares a register
      // with the load target. In this case we can just subtract offset from the
      // register (see Jit64 for this implementation).
      offsetAddedToAddress = (reg_value == common_x64_oparg_get_simple_reg(opAddress));

      common_x64_lea(&m_code.emit, 32, reg_value,
                     common_x64_mdisp(common_x64_oparg_get_simple_reg(opAddress), offset));
      opAddress = common_x64_r(reg_value);
      offset = 0;
    }
    memOperand =
        common_x64_mcomplex(RMEM, common_x64_oparg_get_simple_reg(opAddress), SCALE_1, offset);
  }
  else if (common_x64_oparg_is_imm(opAddress))
  {
    common_x64_mov(&m_code.emit, 32, common_x64_r(reg_value),
                   common_x64_imm32((u32)(common_x64_oparg_imm32(opAddress) + offset)));
    memOperand = common_x64_mreg_sum(RMEM, reg_value);
  }
  else
  {
    common_x64_mov(&m_code.emit, 32, common_x64_r(reg_value), opAddress);
    memOperand = common_x64_mcomplex(RMEM, reg_value, SCALE_1, offset);
  }

  common_x64_load_and_swap(&m_code.emit, accessSize, reg_value, memOperand, signExtend, info);
  return offsetAddedToAddress;
}

// The load from a MMIO register into dst_reg, extended to 32 bits: a constant, a load from the
// register's backing memory, or a call to its read function.
template <typename T, typename M>
static void MMIOLoad(Core::System* system, x64_emitter_t* emit, BitSet32 registers_in_use,
                     X64Reg dst_reg, u32 address, bool sign_extend, const M& m)
{
  const int sbits = 8 * sizeof(T);
  const u32 all_ones = (1ULL << sbits) - 1;

  switch (m.kind)
  {
  case MMIO_HANDLER_CONSTANT:
  {
    // In practice it would be better to avoid using a register for this, but it would require
    // refactoring a lot of JIT code.
    u32 value = m.value;
    if (sign_extend && sbits < 32 && (value & (1u << (sbits - 1))))
      value |= ~all_ones;
    common_x64_mov(emit, 32, common_x64_r(dst_reg), common_x64_imm32(value));
    return;
  }
  case MMIO_HANDLER_DIRECT:
    common_x64_mov(emit, 64, common_x64_r(RSCRATCH), common_x64_imm_ptr(m.ptr));
    // If we do not need to mask, we can do the sign extend while loading from memory. If masking
    // is required, we have to first zero extend, then mask, then sign extend if needed (1 instr
    // vs. 2/3).
    if ((all_ones & m.mask) == all_ones)
    {
      if (sign_extend)
        common_x64_movsx(emit, 32, sbits, dst_reg, common_x64_mat_r(RSCRATCH));
      else
        common_x64_movzx(emit, 32, sbits, dst_reg, common_x64_mat_r(RSCRATCH));
    }
    else
    {
      common_x64_movzx(emit, 32, sbits, dst_reg, common_x64_mat_r(RSCRATCH));
      common_x64_and(emit, 32, common_x64_r(dst_reg), common_x64_imm32(m.mask));
      if (sign_extend)
        common_x64_movsx(emit, 32, sbits, dst_reg, common_x64_r(dst_reg));
    }
    return;
  default:
    common_x64_abi_push_registers_and_adjust_stack(emit, registers_in_use.m_val, 0, 0);
    common_x64_abi_call_function_ppc(emit, (const void*)m.fn, system,
                                     reinterpret_cast<const void*>(m.ctx), address);
    common_x64_abi_pop_registers_and_adjust_stack(emit, registers_in_use.m_val, 0, 0);
    if (sign_extend)
      common_x64_movsx(emit, 32, sbits, dst_reg, common_x64_r(ABI_RETURN));
    else
      common_x64_movzx(emit, 32, sbits, dst_reg, common_x64_r(ABI_RETURN));
    return;
  }
}

void EmuCodeBlock::MMIOLoadToReg(mmio_mapping_t* mmio, X64Reg reg_value, BitSet32 registers_in_use,
                                 u32 address, int access_size, bool sign_extend)
{
  switch (access_size)
  {
  case 8:
    MMIOLoad<u8>(&m_jit.m_system, &m_code.emit, registers_in_use, reg_value, address, sign_extend,
                 *mmio_read8_method(mmio, address));
    break;
  case 16:
    MMIOLoad<u16>(&m_jit.m_system, &m_code.emit, registers_in_use, reg_value, address, sign_extend,
                  *mmio_read16_method(mmio, address));
    break;
  case 32:
    MMIOLoad<u32>(&m_jit.m_system, &m_code.emit, registers_in_use, reg_value, address, sign_extend,
                  *mmio_read32_method(mmio, address));
    break;
  }
}

void EmuCodeBlock::SafeLoadToReg(X64Reg reg_value, const x64_oparg_t& opAddress, int accessSize,
                                 s32 offset, BitSet32 registersInUse, bool signExtend, int flags)
{
  bool force_slow_access = (flags & SAFE_LOADSTORE_FORCE_SLOW_ACCESS) != 0;

  auto& js = m_jit.js;
  registersInUse[reg_value] = false;
  if (m_jit.jo.fastmem && !(flags & (SAFE_LOADSTORE_NO_FASTMEM | SAFE_LOADSTORE_NO_UPDATE_PC)) &&
      !force_slow_access)
  {
    u8* backpatchStart = m_code.emit.code;
    x64_mov_info_t mov;
    bool offsetAddedToAddress =
        UnsafeLoadToReg(reg_value, opAddress, accessSize, offset, signExtend, &mov);
    TrampolineInfo& info = *back_patch_infos_get(&m_back_patch_info, mov.address);
    info.pc = js.compilerPC;
    info.nonAtomicSwapStoreSrc =
        mov.non_atomic_swap_store ? mov.non_atomic_swap_store_src : INVALID_REG;
    info.start = backpatchStart;
    info.trampoline = nullptr;
    info.read = true;
    info.op_reg = reg_value;
    info.op_arg = opAddress;
    info.offsetAddedToAddress = offsetAddedToAddress;
    info.accessSize = accessSize >> 3;
    info.offset = offset;
    info.registersInUse = registersInUse;
    info.flags = flags;
    info.signExtend = signExtend;
    ptrdiff_t padding = BACKPATCH_SIZE - (common_x64_get_code_ptr(&m_code.emit) - backpatchStart);
    if (padding > 0)
    {
      common_x64_nop(&m_code.emit, padding);
    }
    info.len = static_cast<u16>(common_x64_get_code_ptr(&m_code.emit) - info.start);

    js.fastmemLoadStore = mov.address;
    return;
  }

  if (common_x64_oparg_is_imm(opAddress))
  {
    u32 address = common_x64_oparg_imm32(opAddress) + offset;
    SafeLoadToRegImmediate(reg_value, address, accessSize, registersInUse, signExtend);
    return;
  }

  ASSERT_MSG(DYNA_REC, common_x64_oparg_is_simple_reg(opAddress),
             "Incorrect use of SafeLoadToReg (address isn't register or immediate)");
  X64Reg reg_addr = common_x64_oparg_get_simple_reg(opAddress);
  if (offset)
  {
    reg_addr = RSCRATCH;
    common_x64_lea(&m_code.emit, 32, RSCRATCH,
                   common_x64_mdisp(common_x64_oparg_get_simple_reg(opAddress), offset));
  }

  x64_fixup_branch_t exit;
  const bool dr_set =
      (flags & SAFE_LOADSTORE_DR_ON) || (m_jit.m_ppc_state.feature_flags & FEATURE_FLAG_MSR_DR);
  const bool fast_check_address =
      !force_slow_access && dr_set && m_jit.jo.fastmem_arena && !m_jit.m_ppc_state.m_enable_dcache;
  if (fast_check_address)
  {
    x64_fixup_branch_t slow = CheckIfSafeAddress(common_x64_r(reg_value), reg_addr, registersInUse);
    UnsafeLoadToReg(reg_value, common_x64_r(reg_addr), accessSize, 0, signExtend);
    if (m_far_code.Enabled())
      SwitchToFarCode();
    else
      exit = common_x64_j(&m_code.emit, X64_JUMP_NEAR);
    common_x64_set_jump_target(&m_code.emit, slow);
  }

  // In the case of Jit64AsmCommon routines, the state we want to store here isn't known
  // when compiling the routine, so the caller has to store it themselves.
  if (!(flags & SAFE_LOADSTORE_NO_UPDATE_PC))
  {
    FlushPCBeforeSlowAccess();
  }

  size_t rsp_alignment = (flags & SAFE_LOADSTORE_NO_PROLOG) ? 8 : 0;
  common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, registersInUse.m_val, rsp_alignment,
                                                 0);
  switch (accessSize)
  {
  case 64:
    common_x64_abi_call_function_pr(&m_code.emit, (const void*)mmu_read_u64_from_jit, &m_jit.m_mmu,
                                    reg_addr);
    break;
  case 32:
    common_x64_abi_call_function_pr(&m_code.emit, (const void*)mmu_read_u32_from_jit, &m_jit.m_mmu,
                                    reg_addr);
    break;
  case 16:
    common_x64_abi_call_function_pr(&m_code.emit, (const void*)mmu_read_u16_from_jit, &m_jit.m_mmu,
                                    reg_addr);
    break;
  case 8:
    common_x64_abi_call_function_pr(&m_code.emit, (const void*)mmu_read_u8_from_jit, &m_jit.m_mmu,
                                    reg_addr);
    break;
  }
  common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, registersInUse.m_val, rsp_alignment,
                                                0);

  MemoryExceptionCheck();
  if (signExtend && accessSize < 32)
  {
    // Need to sign extend values coming from the Read_U* functions.
    common_x64_movsx(&m_code.emit, 32, accessSize, reg_value, common_x64_r(ABI_RETURN));
  }
  else if (reg_value != ABI_RETURN)
  {
    common_x64_movzx(&m_code.emit, 64, accessSize, reg_value, common_x64_r(ABI_RETURN));
  }

  if (fast_check_address)
  {
    if (m_far_code.Enabled())
    {
      exit = common_x64_j(&m_code.emit, X64_JUMP_NEAR);
      SwitchToNearCode();
    }
    common_x64_set_jump_target(&m_code.emit, exit);
  }
}

void EmuCodeBlock::SafeLoadToRegImmediate(X64Reg reg_value, u32 address, int accessSize,
                                          BitSet32 registersInUse, bool signExtend)
{
  // If the address is known to be RAM, just load it directly.
  if (m_jit.jo.fastmem_arena && mmu_is_optimizable_ram_address(&m_jit.m_mmu, address, accessSize))
  {
    UnsafeLoadToReg(reg_value, common_x64_imm32(address), accessSize, 0, signExtend);
    return;
  }

  // If the address maps to an MMIO register, inline MMIO read code.
  u32 mmioAddress = mmu_is_optimizable_mmio_access(&m_jit.m_mmu, address, accessSize);
  if (accessSize != 64 && mmioAddress)
  {
    auto& memory = m_jit.m_system.GetMemory();
    MMIOLoadToReg(memory.mmio_mapping, reg_value, registersInUse, mmioAddress, accessSize,
                  signExtend);
    return;
  }

  FlushPCBeforeSlowAccess();

  // Fall back to general-case code.
  common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, registersInUse.m_val, 0, 0);
  switch (accessSize)
  {
  case 64:
    common_x64_abi_call_function_pc(&m_code.emit, (const void*)mmu_read_u64_from_jit, &m_jit.m_mmu,
                                    address);
    break;
  case 32:
    common_x64_abi_call_function_pc(&m_code.emit, (const void*)mmu_read_u32_from_jit, &m_jit.m_mmu,
                                    address);
    break;
  case 16:
    common_x64_abi_call_function_pc(&m_code.emit, (const void*)mmu_read_u16_from_jit, &m_jit.m_mmu,
                                    address);
    break;
  case 8:
    common_x64_abi_call_function_pc(&m_code.emit, (const void*)mmu_read_u8_from_jit, &m_jit.m_mmu,
                                    address);
    break;
  }
  common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, registersInUse.m_val, 0, 0);

  MemoryExceptionCheck();
  if (signExtend && accessSize < 32)
  {
    // Need to sign extend values coming from the Read_U* functions.
    common_x64_movsx(&m_code.emit, 32, accessSize, reg_value, common_x64_r(ABI_RETURN));
  }
  else if (reg_value != ABI_RETURN)
  {
    common_x64_movzx(&m_code.emit, 64, accessSize, reg_value, common_x64_r(ABI_RETURN));
  }
}

void EmuCodeBlock::SafeWriteRegToReg(x64_oparg_t reg_value, X64Reg reg_addr, int accessSize,
                                     s32 offset, BitSet32 registersInUse, int flags)
{
  bool swap = !(flags & SAFE_LOADSTORE_NO_SWAP);
  bool force_slow_access = (flags & SAFE_LOADSTORE_FORCE_SLOW_ACCESS) != 0;

  // set the correct immediate format
  reg_value = FixImmediate(accessSize, reg_value);

  auto& js = m_jit.js;
  if (m_jit.jo.fastmem && !(flags & (SAFE_LOADSTORE_NO_FASTMEM | SAFE_LOADSTORE_NO_UPDATE_PC)) &&
      !force_slow_access)
  {
    u8* backpatchStart = m_code.emit.code;
    x64_mov_info_t mov;
    UnsafeWriteRegToReg(reg_value, reg_addr, accessSize, offset, swap, &mov);
    TrampolineInfo& info = *back_patch_infos_get(&m_back_patch_info, mov.address);
    info.pc = js.compilerPC;
    info.nonAtomicSwapStoreSrc =
        mov.non_atomic_swap_store ? mov.non_atomic_swap_store_src : INVALID_REG;
    info.start = backpatchStart;
    info.trampoline = nullptr;
    info.read = false;
    info.op_arg = reg_value;
    info.op_reg = reg_addr;
    info.offsetAddedToAddress = false;
    info.accessSize = accessSize >> 3;
    info.offset = offset;
    info.registersInUse = registersInUse;
    info.flags = flags;
    ptrdiff_t padding = BACKPATCH_SIZE - (common_x64_get_code_ptr(&m_code.emit) - backpatchStart);
    if (padding > 0)
    {
      common_x64_nop(&m_code.emit, padding);
    }
    info.len = static_cast<u16>(common_x64_get_code_ptr(&m_code.emit) - info.start);

    js.fastmemLoadStore = mov.address;

    return;
  }

  if (offset)
  {
    if (flags & SAFE_LOADSTORE_CLOBBER_RSCRATCH_INSTEAD_OF_ADDR)
    {
      common_x64_lea(&m_code.emit, 32, RSCRATCH, common_x64_mdisp(reg_addr, (u32)offset));
      reg_addr = RSCRATCH;
    }
    else
    {
      common_x64_add(&m_code.emit, 32, common_x64_r(reg_addr), common_x64_imm32((u32)offset));
    }
  }

  x64_fixup_branch_t exit;
  const bool dr_set =
      (flags & SAFE_LOADSTORE_DR_ON) || (m_jit.m_ppc_state.feature_flags & FEATURE_FLAG_MSR_DR);
  const bool fast_check_address =
      !force_slow_access && dr_set && m_jit.jo.fastmem_arena && !m_jit.m_ppc_state.m_enable_dcache;
  if (fast_check_address)
  {
    x64_fixup_branch_t slow = CheckIfSafeAddress(reg_value, reg_addr, registersInUse);
    UnsafeWriteRegToReg(reg_value, reg_addr, accessSize, 0, swap);
    if (m_far_code.Enabled())
      SwitchToFarCode();
    else
      exit = common_x64_j(&m_code.emit, X64_JUMP_NEAR);
    common_x64_set_jump_target(&m_code.emit, slow);
  }

  // In the case of Jit64AsmCommon routines, the state we want to store here isn't known
  // when compiling the routine, so the caller has to store it themselves.
  if (!(flags & SAFE_LOADSTORE_NO_UPDATE_PC))
  {
    FlushPCBeforeSlowAccess();
  }

  size_t rsp_alignment = (flags & SAFE_LOADSTORE_NO_PROLOG) ? 8 : 0;
  common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, registersInUse.m_val, rsp_alignment,
                                                 0);

  // If the input is an immediate, we need to put it in a register.
  X64Reg reg;
  if (common_x64_oparg_is_imm(reg_value))
  {
    reg = reg_addr == ABI_PARAM1 ? RSCRATCH : ABI_PARAM1;
    common_x64_mov(&m_code.emit, accessSize, common_x64_r(reg), reg_value);
  }
  else
  {
    reg = common_x64_oparg_get_simple_reg(reg_value);
  }

  switch (accessSize)
  {
  case 64:
    common_x64_abi_call_function_prr(
        &m_code.emit, (const void*)(swap ? mmu_write_u64_from_jit : mmu_write_u64_swap_from_jit),
        &m_jit.m_mmu, reg, reg_addr);
    break;
  case 32:
    common_x64_abi_call_function_prr(
        &m_code.emit, (const void*)(swap ? mmu_write_u32_from_jit : mmu_write_u32_swap_from_jit),
        &m_jit.m_mmu, reg, reg_addr);
    break;
  case 16:
    common_x64_abi_call_function_prr(
        &m_code.emit, (const void*)(swap ? mmu_write_u16_from_jit : mmu_write_u16_swap_from_jit),
        &m_jit.m_mmu, reg, reg_addr);
    break;
  case 8:
    common_x64_abi_call_function_prr(&m_code.emit, (const void*)mmu_write_u8_from_jit, &m_jit.m_mmu,
                                     reg, reg_addr);
    break;
  }
  common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, registersInUse.m_val, rsp_alignment,
                                                0);

  MemoryExceptionCheck();

  if (fast_check_address)
  {
    if (m_far_code.Enabled())
    {
      exit = common_x64_j(&m_code.emit, X64_JUMP_NEAR);
      SwitchToNearCode();
    }
    common_x64_set_jump_target(&m_code.emit, exit);
  }
}

void EmuCodeBlock::SafeWriteRegToReg(X64Reg reg_value, X64Reg reg_addr, int accessSize, s32 offset,
                                     BitSet32 registersInUse, int flags)
{
  SafeWriteRegToReg(common_x64_r(reg_value), reg_addr, accessSize, offset, registersInUse, flags);
}

bool EmuCodeBlock::WriteClobbersRegValue(int accessSize, bool swap)
{
  return swap && !cpu_info.bMOVBE && accessSize > 8;
}

bool EmuCodeBlock::WriteToConstAddress(int accessSize, x64_oparg_t arg, u32 address,
                                       BitSet32 registersInUse, bool update)
{
  arg = FixImmediate(accessSize, arg);

  // If we already know the address through constant folding, we can do some
  // fun tricks...
  if (m_jit.jo.optimizeGatherPipe && mmu_is_optimizable_gather_pipe_write(&m_jit.m_mmu, address))
  {
    X64Reg arg_reg = RSCRATCH;

    // With movbe, we can store inplace without temporary register
    if (common_x64_oparg_is_simple_reg(arg) && cpu_info.bMOVBE)
      arg_reg = common_x64_oparg_get_simple_reg(arg);

    if (!common_x64_oparg_is_simple_reg_eq(arg, arg_reg))
      common_x64_mov(&m_code.emit, accessSize, common_x64_r(arg_reg), arg);

    // And store it in the gather pipe
    common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH2), PPCSTATE(gather_pipe_ptr));
    common_x64_swap_and_store(&m_code.emit, accessSize, common_x64_mat_r(RSCRATCH2), arg_reg,
                              nullptr);
    common_x64_add(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(accessSize >> 3));
    common_x64_mov(&m_code.emit, 64, PPCSTATE(gather_pipe_ptr), common_x64_r(RSCRATCH2));

    m_jit.js.fifoBytesSinceCheck += accessSize >> 3;
    return false;
  }
  else if (m_jit.jo.fastmem_arena &&
           mmu_is_optimizable_ram_address(&m_jit.m_mmu, address, accessSize))
  {
    WriteToConstRamAddress(accessSize, arg, address);
    return false;
  }
  else if (!update && m_jit.jo.fastmem && (m_jit.m_ppc_state.feature_flags & FEATURE_FLAG_MSR_DR) &&
           !(m_jit.m_mmu.dbat_table[address >> PowerPC::BAT_INDEX_SHIFT] & PowerPC::BAT_MAPPED_BIT))
  {
    // An address the page table translates: fastmem, as for one in a register, the fault
    // handler mapping its page or sending the access to its slow path.
    if (!common_x64_oparg_is_imm(arg) && (!common_x64_oparg_is_simple_reg(arg) ||
                                          (WriteClobbersRegValue(accessSize, true) &&
                                           !common_x64_oparg_is_simple_reg_eq(arg, RSCRATCH))))
    {
      common_x64_mov(&m_code.emit, accessSize, common_x64_r(RSCRATCH), arg);
      arg = common_x64_r(RSCRATCH);
    }
    common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH2), common_x64_imm32(address));
    SafeWriteRegToReg(arg, RSCRATCH2, accessSize, 0, registersInUse);
    return true;
  }
  else
  {
    FlushPCBeforeSlowAccess();

    common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, registersInUse.m_val, 0, 0);
    switch (accessSize)
    {
    case 64:
      common_x64_abi_call_function_pac(&m_code.emit, 64, (const void*)mmu_write_u64_from_jit,
                                       &m_jit.m_mmu, arg, address);
      break;
    case 32:
      common_x64_abi_call_function_pac(&m_code.emit, 32, (const void*)mmu_write_u32_from_jit,
                                       &m_jit.m_mmu, arg, address);
      break;
    case 16:
      common_x64_abi_call_function_pac(&m_code.emit, 16, (const void*)mmu_write_u16_from_jit,
                                       &m_jit.m_mmu, arg, address);
      break;
    case 8:
      common_x64_abi_call_function_pac(&m_code.emit, 8, (const void*)mmu_write_u8_from_jit,
                                       &m_jit.m_mmu, arg, address);
      break;
    }
    common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, registersInUse.m_val, 0, 0);
    return true;
  }
}

void EmuCodeBlock::WriteToConstRamAddress(int accessSize, x64_oparg_t arg, u32 address, bool swap)
{
  X64Reg reg;
  if (common_x64_oparg_is_imm(arg))
  {
    arg = SwapImmediate(accessSize, arg);
    common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(address));
    common_x64_mov(&m_code.emit, accessSize, common_x64_mreg_sum(RMEM, RSCRATCH), arg);
    return;
  }

  if (!common_x64_oparg_is_simple_reg(arg) ||
      (!cpu_info.bMOVBE && swap && common_x64_oparg_get_simple_reg(arg) != RSCRATCH))
  {
    common_x64_mov(&m_code.emit, accessSize, common_x64_r(RSCRATCH), arg);
    reg = RSCRATCH;
  }
  else
  {
    reg = common_x64_oparg_get_simple_reg(arg);
  }

  common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH2), common_x64_imm32(address));
  if (swap)
    common_x64_swap_and_store(&m_code.emit, accessSize, common_x64_mreg_sum(RMEM, RSCRATCH2), reg,
                              nullptr);
  else
    common_x64_mov(&m_code.emit, accessSize, common_x64_mreg_sum(RMEM, RSCRATCH2),
                   common_x64_r(reg));
}

void EmuCodeBlock::JitGetAndClearCAOV(bool oe)
{
  if (oe)
    common_x64_and(&m_code.emit, 8, PPCSTATE(xer_so_ov),
                   common_x64_imm8(~XER_OV_MASK));  // XER.OV = 0
  common_x64_shr(&m_code.emit, 8, PPCSTATE(xer_ca),
                 common_x64_imm8(1));  // carry = XER.CA, XER.CA = 0
}

void EmuCodeBlock::JitSetCA()
{
  common_x64_mov(&m_code.emit, 8, PPCSTATE(xer_ca), common_x64_imm8(1));  // XER.CA = 1
}

// Some testing shows CA is set roughly ~1/3 of the time (relative to clears), so
// branchless calculation of CA is probably faster in general.
void EmuCodeBlock::JitSetCAIf(CCFlags conditionCode)
{
  common_x64_setcc(&m_code.emit, conditionCode, PPCSTATE(xer_ca));
}

void EmuCodeBlock::JitClearCA()
{
  common_x64_mov(&m_code.emit, 8, PPCSTATE(xer_ca), common_x64_imm8(0));
}

// Abstract between AVX and SSE: automatically handle 3-operand instructions
void EmuCodeBlock::avx_op(u8 op_prefix, u16 op, X64Reg regOp, const x64_oparg_t& arg1,
                          const x64_oparg_t& arg2, bool packed, bool reversible, X64Reg scratch)
{
  if (common_x64_oparg_is_simple_reg_eq(arg1, regOp))
  {
    common_x64_write_sse_op(&m_code.emit, op_prefix, op, regOp, arg2, 0);
  }
  else if (reversible && common_x64_oparg_is_simple_reg_eq(arg2, regOp))
  {
    common_x64_write_sse_op(&m_code.emit, op_prefix, op, regOp, arg1, 0);
  }
  else if (cpu_info.bAVX && common_x64_oparg_is_simple_reg(arg1))
  {
    common_x64_write_avx_op(&m_code.emit, op_prefix, op, regOp,
                            common_x64_oparg_get_simple_reg(arg1), arg2, 0, 0);
  }
  else if (cpu_info.bAVX && reversible && common_x64_oparg_is_simple_reg(arg2))
  {
    common_x64_write_avx_op(&m_code.emit, op_prefix, op, regOp,
                            common_x64_oparg_get_simple_reg(arg2), arg1, 0, 0);
  }
  else if (!common_x64_oparg_is_simple_reg_eq(arg2, regOp))
  {
    if (packed)
      common_x64_movapd_rm(&m_code.emit, regOp, arg1);
    else
      common_x64_movsd_rm(&m_code.emit, regOp, arg1);
    common_x64_write_sse_op(&m_code.emit, op_prefix, op, regOp,
                            common_x64_oparg_equals(arg1, arg2) ? common_x64_r(regOp) : arg2, 0);
  }
  else if (reversible && !common_x64_oparg_is_simple_reg_eq(arg1, regOp))
  {
    if (packed)
      common_x64_movapd_rm(&m_code.emit, regOp, arg2);
    else
      common_x64_movsd_rm(&m_code.emit, regOp, arg2);
    common_x64_write_sse_op(&m_code.emit, op_prefix, op, regOp,
                            common_x64_oparg_equals(arg1, arg2) ? common_x64_r(regOp) : arg1, 0);
  }
  else
  {
    // The ugly case: Not reversible, and we have regOp == arg2 without AVX or with arg1 == memory
    if (!common_x64_oparg_is_simple_reg_eq(arg1, scratch))
      common_x64_movapd_rm(&m_code.emit, scratch, arg1);
    if (cpu_info.bAVX)
    {
      common_x64_write_avx_op(&m_code.emit, op_prefix, op, regOp, scratch, arg2, 0, 0);
    }
    else
    {
      common_x64_write_sse_op(&m_code.emit, op_prefix, op, scratch, arg2, 0);
      if (packed)
        common_x64_movapd_rm(&m_code.emit, regOp, common_x64_r(scratch));
      else
        common_x64_movsd_rm(&m_code.emit, regOp, common_x64_r(scratch));
    }
  }
}

// Abstract between AVX and SSE: automatically handle 3-operand instructions
void EmuCodeBlock::avx_op(void (*avxOp)(x64_emitter_t*, X64Reg, X64Reg, x64_oparg_t, u8),
                          void (*sseOp)(x64_emitter_t*, X64Reg, x64_oparg_t, u8), X64Reg regOp,
                          const x64_oparg_t& arg1, const x64_oparg_t& arg2, u8 imm, X64Reg scratch)
{
  if (common_x64_oparg_is_simple_reg_eq(arg1, regOp))
  {
    sseOp(&m_code.emit, regOp, arg2, imm);
  }
  else if (cpu_info.bAVX && common_x64_oparg_is_simple_reg(arg1))
  {
    avxOp(&m_code.emit, regOp, common_x64_oparg_get_simple_reg(arg1), arg2, imm);
  }
  else if (!common_x64_oparg_is_simple_reg_eq(arg2, regOp))
  {
    common_x64_movapd_rm(&m_code.emit, regOp, arg1);
    sseOp(&m_code.emit, regOp, common_x64_oparg_equals(arg1, arg2) ? common_x64_r(regOp) : arg2,
          imm);
  }
  else
  {
    // The ugly case: regOp == arg2 without AVX, or with arg1 == memory
    if (!common_x64_oparg_is_simple_reg_eq(arg1, scratch))
      common_x64_movapd_rm(&m_code.emit, scratch, arg1);
    if (cpu_info.bAVX)
    {
      avxOp(&m_code.emit, regOp, scratch, arg2, imm);
    }
    else
    {
      sseOp(&m_code.emit, scratch, arg2, imm);
      if (regOp != scratch)
        common_x64_movapd_rm(&m_code.emit, regOp, common_x64_r(scratch));
    }
  }
}

// Abstract between AVX and SSE: automatically handle 3-operand instructions
void EmuCodeBlock::avx_op(void (*avxOp)(x64_emitter_t*, X64Reg, X64Reg, u8),
                          void (*sseOp)(x64_emitter_t*, X64Reg, u8), X64Reg regOp1, X64Reg regOp2,
                          u8 imm)
{
  if (regOp1 == regOp2)
  {
    sseOp(&m_code.emit, regOp1, imm);
  }
  else if (cpu_info.bAVX)
  {
    avxOp(&m_code.emit, regOp1, regOp2, imm);
  }
  else
  {
    common_x64_movapd_rm(&m_code.emit, regOp1, common_x64_r(regOp2));
    sseOp(&m_code.emit, regOp1, imm);
  }
}

alignas(16) static const u64 psMantissaTruncate[2] = {0xFFFFFFFFF8000000ULL, 0xFFFFFFFFF8000000ULL};
alignas(16) static const u64 psRoundBit[2] = {0x8000000, 0x8000000};

// Emulate the odd truncation/rounding that the PowerPC does on the RHS operand before
// a single precision multiply. To be precise, it drops the low 28 bits of the mantissa,
// rounding to nearest as it does.
// It needs a temp, so let the caller pass that in.
void EmuCodeBlock::Force25BitPrecision(X64Reg output, const x64_oparg_t& input, X64Reg tmp)
{
  if (m_jit.jo.accurateSinglePrecision)
  {
    DEBUG_ASSERT(output != tmp);
    // mantissa = (mantissa & ~0xFFFFFFF) + ((mantissa & (1ULL << 27)) << 1);
    if (common_x64_oparg_is_simple_reg(input) && !common_x64_oparg_is_simple_reg_eq(input, tmp) &&
        cpu_info.bAVX)
    {
      common_x64_vpand(&m_code.emit, tmp, common_x64_oparg_get_simple_reg(input),
                       MConst(psRoundBit));
      common_x64_vpand(&m_code.emit, output, common_x64_oparg_get_simple_reg(input),
                       MConst(psMantissaTruncate));
      common_x64_paddq(&m_code.emit, output, common_x64_r(tmp));
    }
    else
    {
      if (!common_x64_oparg_is_simple_reg_eq(input, output))
        common_x64_movapd_rm(&m_code.emit, output, input);
      avx_op(0x66, 0xDB /* PAND */, tmp, common_x64_r(output), MConst(psRoundBit), true, true);
      common_x64_pand(&m_code.emit, output, MConst(psMantissaTruncate));
      common_x64_paddq(&m_code.emit, output, common_x64_r(tmp));
    }
  }
  else if (!common_x64_oparg_is_simple_reg_eq(input, output))
  {
    common_x64_movapd_rm(&m_code.emit, output, input);
  }
}

alignas(16) static const __m128i double_qnan_bit = _mm_set_epi64x(0xffffffffffffffff,
                                                                  0xfff7ffffffffffff);

// Converting single->double is a bit easier because all single denormals are double normals.
void EmuCodeBlock::ConvertSingleToDouble(X64Reg dst, X64Reg src, bool src_is_gpr)
{
  X64Reg gprsrc = src_is_gpr ? src : RSCRATCH;
  if (src_is_gpr)
  {
    common_x64_movd_xmm_rm(&m_code.emit, dst, common_x64_r(src));
  }
  else
  {
    if (dst != src)
      common_x64_movaps_rm(&m_code.emit, dst, common_x64_r(src));
    common_x64_movd_xmm_mr(&m_code.emit, common_x64_r(RSCRATCH), src);
  }

  common_x64_ucomiss(&m_code.emit, dst, common_x64_r(dst));
  common_x64_cvtss2sd(&m_code.emit, dst, common_x64_r(dst));
  x64_fixup_branch_t nanConversion = common_x64_j_cc(&m_code.emit, CC_P, X64_JUMP_NEAR);

  SwitchToFarCode();
  common_x64_set_jump_target(&m_code.emit, nanConversion);
  common_x64_test(&m_code.emit, 32, common_x64_r(gprsrc), common_x64_imm32(0x00400000));
  x64_fixup_branch_t continue1 = common_x64_j_cc(&m_code.emit, CC_NZ, X64_JUMP_NEAR);
  common_x64_andpd(&m_code.emit, dst, MConst(double_qnan_bit));
  x64_fixup_branch_t continue2 = common_x64_j(&m_code.emit, X64_JUMP_NEAR);
  SwitchToNearCode();

  common_x64_set_jump_target(&m_code.emit, continue1);
  common_x64_set_jump_target(&m_code.emit, continue2);
  common_x64_movddup(&m_code.emit, dst, common_x64_r(dst));
}

alignas(16) static const u64 psDoubleExp[2] = {COMMON_DOUBLE_EXP, 0};
alignas(16) static const u64 psDoubleFrac[2] = {COMMON_DOUBLE_FRAC, 0};
alignas(16) static const u64 psDoubleNoSign[2] = {~COMMON_DOUBLE_SIGN, 0};

alignas(16) static const u32 psFloatExp[4] = {COMMON_FLOAT_EXP, 0, 0, 0};
alignas(16) static const u32 psFloatFrac[4] = {COMMON_FLOAT_FRAC, 0, 0, 0};
alignas(16) static const u32 psFloatNoSign[4] = {~COMMON_FLOAT_SIGN, 0, 0, 0};

// TODO: it might be faster to handle FPRF in the same way as CR is currently handled for integer,
// storing the result of each floating point op and calculating it when needed. This is trickier
// than for integers though, because there's 32 possible FPRF bit combinations but only 9 categories
// of floating point values. Fortunately, PPCAnalyzer can optimize out a large portion of FPRF
// calculations, so maybe this isn't quite that necessary.
void EmuCodeBlock::SetFPRF(X64Reg xmm, bool single)
{
  const int input_size = single ? 32 : 64;

  common_x64_and(&m_code.emit, 32, PPCSTATE(fpscr), common_x64_imm32(~FPRF_MASK));

  x64_fixup_branch_t continue1, continue2, continue3, continue4;
  if (cpu_info.bSSE4_1)
  {
    common_x64_movq_xmm_mr(&m_code.emit, common_x64_r(RSCRATCH), xmm);
    // Get the sign bit; almost all the branches need it.
    common_x64_shr(&m_code.emit, input_size, common_x64_r(RSCRATCH),
                   common_x64_imm8(input_size - 1));
    if (single)
      common_x64_ptest(&m_code.emit, xmm, MConst(psFloatExp));
    else
      common_x64_ptest(&m_code.emit, xmm, MConst(psDoubleExp));
    x64_fixup_branch_t maxExponent = common_x64_j_cc(&m_code.emit, CC_C, X64_JUMP_SHORT);
    x64_fixup_branch_t zeroExponent = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_SHORT);

    // Nice normalized number: sign ? PPC_FPCLASS_NN : PPC_FPCLASS_PN;
    common_x64_lea(&m_code.emit, 32, RSCRATCH,
                   common_x64_mscaled(RSCRATCH, PPC_FPCLASS_NN - PPC_FPCLASS_PN, PPC_FPCLASS_PN));
    continue1 = common_x64_j(&m_code.emit, X64_JUMP_SHORT);

    common_x64_set_jump_target(&m_code.emit, maxExponent);
    if (single)
      common_x64_ptest(&m_code.emit, xmm, MConst(psFloatFrac));
    else
      common_x64_ptest(&m_code.emit, xmm, MConst(psDoubleFrac));
    x64_fixup_branch_t notNAN = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_SHORT);

    // Max exponent + mantissa: PPC_FPCLASS_QNAN
    common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(PPC_FPCLASS_QNAN));
    continue2 = common_x64_j(&m_code.emit, X64_JUMP_SHORT);

    // Max exponent + no mantissa: sign ? PPC_FPCLASS_NINF : PPC_FPCLASS_PINF;
    common_x64_set_jump_target(&m_code.emit, notNAN);
    common_x64_lea(
        &m_code.emit, 32, RSCRATCH,
        common_x64_mscaled(RSCRATCH, PPC_FPCLASS_NINF - PPC_FPCLASS_PINF, PPC_FPCLASS_PINF));
    continue3 = common_x64_j(&m_code.emit, X64_JUMP_SHORT);

    common_x64_set_jump_target(&m_code.emit, zeroExponent);
    if (single)
      common_x64_ptest(&m_code.emit, xmm, MConst(psFloatNoSign));
    else
      common_x64_ptest(&m_code.emit, xmm, MConst(psDoubleNoSign));
    x64_fixup_branch_t zero = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_SHORT);

    // No exponent + mantissa: sign ? PPC_FPCLASS_ND : PPC_FPCLASS_PD;
    common_x64_lea(&m_code.emit, 32, RSCRATCH,
                   common_x64_mscaled(RSCRATCH, PPC_FPCLASS_ND - PPC_FPCLASS_PD, PPC_FPCLASS_PD));
    continue4 = common_x64_j(&m_code.emit, X64_JUMP_SHORT);

    // Zero: sign ? PPC_FPCLASS_NZ : PPC_FPCLASS_PZ;
    common_x64_set_jump_target(&m_code.emit, zero);
    common_x64_shl(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(4));
    common_x64_add(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(PPC_FPCLASS_PZ));
  }
  else
  {
    common_x64_movq_xmm_mr(&m_code.emit, common_x64_r(RSCRATCH), xmm);
    if (single)
      common_x64_test(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(COMMON_FLOAT_EXP));
    else
      common_x64_test(&m_code.emit, 64, common_x64_r(RSCRATCH), MConst(psDoubleExp));
    x64_fixup_branch_t zeroExponent = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_SHORT);

    if (single)
    {
      common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH),
                     common_x64_imm32(~COMMON_FLOAT_SIGN));
      common_x64_cmp(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(COMMON_FLOAT_EXP));
    }
    else
    {
      common_x64_and(&m_code.emit, 64, common_x64_r(RSCRATCH), MConst(psDoubleNoSign));
      common_x64_cmp(&m_code.emit, 64, common_x64_r(RSCRATCH), MConst(psDoubleExp));
    }
    x64_fixup_branch_t nan = common_x64_j_cc(
        &m_code.emit, CC_G,
        X64_JUMP_SHORT);  // This works because if the sign bit is set, RSCRATCH is negative
    x64_fixup_branch_t infinity = common_x64_j_cc(&m_code.emit, CC_E, X64_JUMP_SHORT);

    common_x64_movq_xmm_mr(&m_code.emit, common_x64_r(RSCRATCH), xmm);
    common_x64_shr(&m_code.emit, input_size, common_x64_r(RSCRATCH),
                   common_x64_imm8(input_size - 1));
    common_x64_lea(&m_code.emit, 32, RSCRATCH,
                   common_x64_mscaled(RSCRATCH, PPC_FPCLASS_NN - PPC_FPCLASS_PN, PPC_FPCLASS_PN));
    continue1 = common_x64_j(&m_code.emit, X64_JUMP_SHORT);

    common_x64_set_jump_target(&m_code.emit, nan);
    common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(PPC_FPCLASS_QNAN));
    continue2 = common_x64_j(&m_code.emit, X64_JUMP_SHORT);

    common_x64_set_jump_target(&m_code.emit, infinity);
    common_x64_movq_xmm_mr(&m_code.emit, common_x64_r(RSCRATCH), xmm);
    common_x64_shr(&m_code.emit, input_size, common_x64_r(RSCRATCH),
                   common_x64_imm8(input_size - 1));
    common_x64_lea(
        &m_code.emit, 32, RSCRATCH,
        common_x64_mscaled(RSCRATCH, PPC_FPCLASS_NINF - PPC_FPCLASS_PINF, PPC_FPCLASS_PINF));
    continue3 = common_x64_j(&m_code.emit, X64_JUMP_SHORT);

    common_x64_set_jump_target(&m_code.emit, zeroExponent);
    if (single)
      common_x64_test(&m_code.emit, input_size, common_x64_r(RSCRATCH),
                      common_x64_imm32(~COMMON_FLOAT_SIGN));
    else
      common_x64_test(&m_code.emit, input_size, common_x64_r(RSCRATCH), MConst(psDoubleNoSign));
    x64_fixup_branch_t zero = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_SHORT);

    common_x64_shr(&m_code.emit, input_size, common_x64_r(RSCRATCH),
                   common_x64_imm8(input_size - 1));
    common_x64_lea(&m_code.emit, 32, RSCRATCH,
                   common_x64_mscaled(RSCRATCH, PPC_FPCLASS_ND - PPC_FPCLASS_PD, PPC_FPCLASS_PD));
    continue4 = common_x64_j(&m_code.emit, X64_JUMP_SHORT);

    common_x64_set_jump_target(&m_code.emit, zero);
    common_x64_shr(&m_code.emit, input_size, common_x64_r(RSCRATCH),
                   common_x64_imm8(input_size - 1));
    common_x64_shl(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(4));
    common_x64_add(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(PPC_FPCLASS_PZ));
  }

  common_x64_set_jump_target(&m_code.emit, continue1);
  common_x64_set_jump_target(&m_code.emit, continue2);
  common_x64_set_jump_target(&m_code.emit, continue3);
  common_x64_set_jump_target(&m_code.emit, continue4);
  common_x64_shl(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(FPRF_SHIFT));
  common_x64_or(&m_code.emit, 32, PPCSTATE(fpscr), common_x64_r(RSCRATCH));
}

void EmuCodeBlock::Clear()
{
  back_patch_infos_clear(&m_back_patch_info);
  exception_handlers_clear(&m_exception_handler_at_loc);
}
