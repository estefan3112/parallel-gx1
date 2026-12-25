// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// TODO(ector): Tons of pshufb optimization of the loads/stores, for SSSE3+, possibly SSE4, only.
// Should give a very noticeable speed boost to paired single heavy code.

#include "Core/PowerPC/Jit64/Jit.h"

#include "Common/Assert.h"
#include "Common/BitUtils.h"
#include "Common/CPUDetect.h"
#include "Common/CommonTypes.h"
#include "Common/MsgHandler.h"
#include "Common/x64ABI.h"
#include "Common/x64Emitter.h"

#include "Core/CoreTiming.h"
#include "Core/HW/CPU.h"
#include "Core/HW/Memmap.h"
#include "Core/PowerPC/Jit64/RegCache/JitRegCache.h"
#include "Core/PowerPC/Jit64Common/Jit64PowerPCState.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"


void Jit64::lXXx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITLoadStoreOff);

  int a = inst.RA, b = inst.RB, d = inst.RD;

  // Skip disabled JIT instructions
  FALLBACK_IF(bJITLoadStorelbzxOff && (inst.OPCD == 31) && (inst.SUBOP10 == 87));
  FALLBACK_IF(bJITLoadStorelXzOff && ((inst.OPCD == 34) || (inst.OPCD == 40) || (inst.OPCD == 32)));
  FALLBACK_IF(bJITLoadStorelwzOff && (inst.OPCD == 32));

  // Determine memory access size and sign extend
  int accessSize = 0;
  bool signExtend = false;
  bool byte_reversed = false;
  switch (inst.OPCD)
  {
  case 32:  // lwz
  case 33:  // lwzu
    accessSize = 32;
    signExtend = false;
    break;

  case 34:  // lbz
  case 35:  // lbzu
    accessSize = 8;
    signExtend = false;
    break;

  case 40:  // lhz
  case 41:  // lhzu
    accessSize = 16;
    signExtend = false;
    break;

  case 42:  // lha
  case 43:  // lhau
    accessSize = 16;
    signExtend = true;
    break;

  case 31:
    switch (inst.SUBOP10)
    {
    case 534:  // lwbrx
      byte_reversed = true;
      [[fallthrough]];
    case 23:  // lwzx
    case 55:  // lwzux
      accessSize = 32;
      signExtend = false;
      break;

    case 87:   // lbzx
    case 119:  // lbzux
      accessSize = 8;
      signExtend = false;
      break;
    case 790:  // lhbrx
      byte_reversed = true;
      [[fallthrough]];
    case 279:  // lhzx
    case 311:  // lhzux
      accessSize = 16;
      signExtend = false;
      break;

    case 343:  // lhax
    case 375:  // lhaux
      accessSize = 16;
      signExtend = true;
      break;

    default:
      PanicAlert("Invalid instruction");
    }
    break;

  default:
    PanicAlert("Invalid instruction");
  }

  // PowerPC has no 8-bit sign extended load, but x86 does, so merge extsb with the load if we find
  // it.
  if (jit_base_can_merge_next_instructions(this, 1) && accessSize == 8 &&
      js.op[1].inst.OPCD == 31 && js.op[1].inst.SUBOP10 == 954 && js.op[1].inst.RS == inst.RD &&
      js.op[1].inst.RA == inst.RD && !js.op[1].inst.Rc)
  {
    js.downcountAmount++;
    js.skipInstructions = 1;
    signExtend = true;
  }

  // Determine whether this instruction updates inst.RA
  bool update;
  if (inst.OPCD == 31)
    update = ((inst.SUBOP10 & 0x20) != 0) && (!gpr.IsImm(b) || gpr.Imm32(b) != 0);
  else
    update = ((inst.OPCD & 1) != 0) && inst.SIMM_16 != 0;

  // Determine whether this instruction indexes with inst.RB
  const bool indexed = inst.OPCD == 31;

  bool storeAddress = false;
  s32 loadOffset = 0;

  // Prepare result
  RCX64Reg Rd = jo.memcheck ? gpr.RevertableBind(d, RCMode::Write) : gpr.Bind(d, RCMode::Write);

  // Prepare address operand
  RCOpArg opAddress;
  if (!update && !a)
  {
    if (indexed)
    {
      opAddress = gpr.BindOrImm(b, RCMode::Read);
    }
    else
    {
      opAddress = RCOpArg::Imm32((u32)(s32)inst.SIMM_16);
    }
  }
  else if (update && ((a == 0) || (d == a)))
  {
    PanicAlert("Invalid instruction");
  }
  else
  {
    if (!indexed && gpr.IsImm(a) && !jo.memcheck)
    {
      u32 val = gpr.Imm32(a) + inst.SIMM_16;
      opAddress = RCOpArg::Imm32(val);
      if (update)
        gpr.SetImmediate32(a, val);
    }
    else if (indexed && gpr.IsImm(a) && gpr.IsImm(b) && !jo.memcheck)
    {
      u32 val = gpr.Imm32(a) + gpr.Imm32(b);
      opAddress = RCOpArg::Imm32(val);
      if (update)
        gpr.SetImmediate32(a, val);
    }
    else
    {
      // If we're using reg+reg mode and b is an immediate, pretend we're using constant offset mode
      const bool use_constant_offset = !indexed || gpr.IsImm(b);

      s32 offset = 0;
      if (use_constant_offset)
        offset = indexed ? gpr.SImm32(b) : (s32)inst.SIMM_16;

      RCOpArg Rb = use_constant_offset ? RCOpArg{} : gpr.Use(b, RCMode::Read);

      // Depending on whether we have an immediate and/or update, find the optimum way to calculate
      // the load address.
      if ((update || use_constant_offset) && !jo.memcheck)
      {
        opAddress = gpr.Bind(a, update ? RCMode::ReadWrite : RCMode::Read);
        RegCache::Realize(opAddress, Rb);

        if (!use_constant_offset)
          common_x64_add(&m_code.emit, 32, opAddress, Rb);
        else if (update)
          common_x64_add(&m_code.emit, 32, opAddress, common_x64_imm32((u32)offset));
        else
          loadOffset = offset;
      }
      else
      {
        storeAddress = true;
        // In this case we need an extra temporary register.
        opAddress = RCOpArg::R(RSCRATCH2);
        RCOpArg Ra = gpr.Use(a, RCMode::Read);
        RegCache::Realize(opAddress, Ra, Rb);

        if (use_constant_offset)
          common_x64_mov_sum(&m_code.emit, 32, RSCRATCH2, Ra, common_x64_imm32((u32)offset));
        else
          common_x64_mov_sum(&m_code.emit, 32, RSCRATCH2, Ra, Rb);
      }
    }
  }

  RCX64Reg Ra = (update && storeAddress) ? gpr.Bind(a, RCMode::ReadWrite) : RCX64Reg{};
  RegCache::Realize(opAddress, Ra, Rd);

  u32 registersInUse = CallerSavedRegistersInUse();
  // We need to save the (usually scratch) address register for the update.
  if (update && storeAddress)
    registersInUse |= COMMON_BIT(RSCRATCH2);

  jit64_safe_load_to_reg(this, Rd, opAddress, accessSize, loadOffset, registersInUse, signExtend,
                         0);

  if (update && storeAddress)
    common_x64_mov(&m_code.emit, 32, Ra, opAddress);

  // TODO: support no-swap in SafeLoadToReg instead
  if (byte_reversed)
    common_x64_bswap(&m_code.emit, accessSize, Rd);
}

void Jit64::dcbx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITLoadStoreOff);
  FALLBACK_IF(m_accurate_cpu_cache_enabled);

  // Check if the next instructions match a known looping pattern:
  // - dcbx rX
  // - addi rX,rX,32
  // - bdnz+ -8
  const bool make_loop =
      inst.RA == 0 && inst.RB != 0 && jit_base_can_merge_next_instructions(this, 2) &&
      (js.op[1].inst.hex & 0xfc00'ffff) == 0x38000020 && js.op[1].inst.RA_6 == inst.RB &&
      js.op[1].inst.RD_2 == inst.RB && js.op[2].inst.hex == 0x4200fff8;

  RCOpArg Ra = inst.RA ? gpr.Use(inst.RA, RCMode::Read) : RCOpArg::Imm32(0);
  RCX64Reg Rb = gpr.Bind(inst.RB, make_loop ? RCMode::ReadWrite : RCMode::Read);
  RegCache::Realize(Ra, Rb);

  RCX64Reg loop_counter;
  if (make_loop)
  {
    // We'll execute somewhere between one single cacheline invalidation and however many are needed
    // to reduce the downcount to zero, never exceeding the amount requested by the game.
    // To stay consistent with the rest of the code we adjust the involved registers (CTR and Rb)
    // by the amount of cache lines we invalidate minus one -- since we'll run the regular addi and
    // bdnz afterwards! So if we invalidate a single cache line, we don't adjust the registers at
    // all, if we invalidate 2 cachelines we adjust the registers by one step, and so on.

    RCX64Reg reg_cycle_count = gpr.Scratch();
    RCX64Reg reg_downcount = gpr.Scratch();
    loop_counter = gpr.Scratch();
    RegCache::Realize(reg_cycle_count, reg_downcount, loop_counter);

    // This must be true in order for us to pick up the DIV results and not trash any data.
    static_assert(RSCRATCH == EAX && RSCRATCH2 == EDX);

    // Alright, now figure out how many loops we want to do.
    const u8 cycle_count_per_loop =
        js.op[0].opinfo->num_cycles + js.op[1].opinfo->num_cycles + js.op[2].opinfo->num_cycles;

    // This is both setting the adjusted loop count to 0 for the downcount <= 0 case and clearing
    // the upper bits for the DIV instruction in the downcount > 0 case.
    common_x64_xor(&m_code.emit, 32, common_x64_r(RSCRATCH2), common_x64_r(RSCRATCH2));

    common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), PPCSTATE(downcount));
    common_x64_test(&m_code.emit, 32, common_x64_r(RSCRATCH),
                    common_x64_r(RSCRATCH));  // if (downcount <= 0)
    x64_fixup_branch_t downcount_is_zero_or_negative =
        common_x64_j_cc(&m_code.emit, CC_LE, X64_JUMP_SHORT);  // only do 1 invalidation; else:
    common_x64_mov(&m_code.emit, 32, common_x64_r(loop_counter), PPCSTATE_CTR);
    common_x64_mov(&m_code.emit, 32, common_x64_r(reg_downcount), common_x64_r(RSCRATCH));
    common_x64_mov(&m_code.emit, 32, common_x64_r(reg_cycle_count),
                   common_x64_imm32(cycle_count_per_loop));
    common_x64_div(&m_code.emit, 32,
                   common_x64_r(reg_cycle_count));  // RSCRATCH = downcount / cycle_count
    common_x64_lea(&m_code.emit, 32, RSCRATCH2,
                   common_x64_mdisp(loop_counter, -1));  // RSCRATCH2 = CTR - 1
    // ^ Note that this CTR-1 implicitly handles the CTR == 0 case correctly.
    common_x64_cmp(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH2));
    common_x64_cmovcc(&m_code.emit, 32, RSCRATCH2, common_x64_r(RSCRATCH),
                      CC_B);  // RSCRATCH2 = min(RSCRATCH, RSCRATCH2)

    // RSCRATCH2 now holds the amount of loops to execute minus 1, which is the amount we need to
    // adjust downcount, CTR, and Rb by to exit the loop construct with the right values in those
    // registers.
    common_x64_sub(&m_code.emit, 32, common_x64_r(loop_counter), common_x64_r(RSCRATCH2));
    common_x64_mov(&m_code.emit, 32, PPCSTATE_CTR, common_x64_r(loop_counter));  // CTR -= RSCRATCH2
    common_x64_imul_r(&m_code.emit, 32, reg_cycle_count, common_x64_r(RSCRATCH2));
    // ^ Note that this cannot overflow because it's limited by (downcount/cycle_count).
    common_x64_sub(&m_code.emit, 32, common_x64_r(reg_downcount), common_x64_r(reg_cycle_count));
    common_x64_mov(&m_code.emit, 32, PPCSTATE(downcount),
                   common_x64_r(reg_downcount));  // downcount -= (RSCRATCH2 * reg_cycle_count)

    common_x64_set_jump_target(&m_code.emit, downcount_is_zero_or_negative);

    // Load the loop_counter register with the amount of invalidations to execute.
    common_x64_lea(&m_code.emit, 32, loop_counter, common_x64_mdisp(RSCRATCH2, 1));
  }

  X64Reg effective_address = RSCRATCH;
  common_x64_mov_sum(&m_code.emit, 32, effective_address, Ra, Rb);

  if (make_loop)
  {
    // This is the best place to adjust Rb to what it should be since RSCRATCH2 still has the
    // adjusted loop count and we're done reading from Rb.
    common_x64_shl(&m_code.emit, 32, common_x64_r(RSCRATCH2), common_x64_imm8(5));
    common_x64_add(&m_code.emit, 32, common_x64_r(Rb),
                   common_x64_r(RSCRATCH2));  // Rb += (RSCRATCH2 * 32)
  }

  X64Reg tmp = RSCRATCH2;
  RCX64Reg addr = gpr.Scratch();
  RegCache::Realize(addr);

  x64_fixup_branch_t bat_lookup_failed;
  const u8* loop_start = common_x64_get_code_ptr(&m_code.emit);
  common_x64_mov(&m_code.emit, 32, common_x64_r(addr), common_x64_r(effective_address));
  if (m_ppc_state->feature_flags & FEATURE_FLAG_MSR_IR)
  {
    // Translate effective address to physical address.
    bat_lookup_failed = jit64_bat_address_lookup(this, addr, tmp, m_mmu->ibat_table);
    common_x64_mov(&m_code.emit, 32, common_x64_r(tmp), common_x64_r(effective_address));
    common_x64_and(&m_code.emit, 32, common_x64_r(tmp), common_x64_imm32(PPC_BAT_PAGE_SIZE - 1));
    common_x64_and(&m_code.emit, 32, common_x64_r(addr),
                   common_x64_imm32(~(PPC_BAT_PAGE_SIZE - 1)));
    common_x64_or(&m_code.emit, 32, common_x64_r(addr), common_x64_r(tmp));
  }

  // Check whether a JIT cache line needs to be invalidated.
  common_x64_shr(&m_code.emit, 32, common_x64_r(addr),
                 common_x64_imm8(5 + 5));  // >> 5 for cache line size, >> 5 for width of bitset
  common_x64_mov(&m_code.emit, 64, common_x64_r(tmp), common_x64_imm_ptr(blocks.valid_lines.words));
  common_x64_mov(&m_code.emit, 32, common_x64_r(addr), common_x64_mcomplex(tmp, addr, SCALE_4, 0));
  common_x64_mov(&m_code.emit, 32, common_x64_r(tmp), common_x64_r(effective_address));
  common_x64_shr(&m_code.emit, 32, common_x64_r(tmp), common_x64_imm8(5));
  common_x64_bt(&m_code.emit, 32, common_x64_r(addr), common_x64_r(tmp));
  x64_fixup_branch_t invalidate_needed = common_x64_j_cc(&m_code.emit, CC_C, X64_JUMP_NEAR);

  if (make_loop)
  {
    common_x64_add(&m_code.emit, 32, common_x64_r(effective_address), common_x64_imm8(32));
    common_x64_sub(&m_code.emit, 32, common_x64_r(loop_counter), common_x64_imm8(1));
    common_x64_j_cc_to(&m_code.emit, CC_NZ, loop_start);
  }

  jit64_switch_to_far_code(this);
  common_x64_set_jump_target(&m_code.emit, invalidate_needed);
  if (m_ppc_state->feature_flags & FEATURE_FLAG_MSR_IR)
    common_x64_set_jump_target(&m_code.emit, bat_lookup_failed);

  u32 registersInUse = CallerSavedRegistersInUse();
  registersInUse &= ~COMMON_BIT(X64Reg(tmp));
  registersInUse &= ~COMMON_BIT(X64Reg(effective_address));
  registersInUse &= ~COMMON_BIT(X64Reg(addr));
  if (make_loop)
    registersInUse &= ~COMMON_BIT(X64Reg(loop_counter));
  common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, registersInUse, 0, 0);
  if (make_loop)
  {
    common_x64_abi_call_function_prr(&m_code.emit, (const void*)jiti_invalidate_icache_lines,
                                     m_system->GetJitInterface(), effective_address, loop_counter);
  }
  else
  {
    common_x64_abi_call_function_pr(&m_code.emit, (const void*)jiti_invalidate_icache_line,
                                    m_system->GetJitInterface(), effective_address);
  }
  common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, registersInUse, 0, 0);
  jit64_reset_stack(&m_code.emit);

  x64_fixup_branch_t done = common_x64_j(&m_code.emit, X64_JUMP_NEAR);
  jit64_switch_to_near_code(this);
  common_x64_set_jump_target(&m_code.emit, done);
}

void Jit64::dcbt(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITLoadStoreOff);

  // Prefetch. Since we don't emulate the data cache, we don't need to do anything.

  // If a dcbst follows a dcbt, it probably isn't a case of dynamic code
  // modification, so don't bother invalidating the jit block cache.
  // This is important because invalidating the block cache when we don't
  // need to is terrible for performance.
  // (Invalidating the jit block cache on dcbst is a heuristic.)
  if (jit_base_can_merge_next_instructions(this, 1) && js.op[1].inst.OPCD == 31 &&
      js.op[1].inst.SUBOP10 == 54 && js.op[1].inst.RA == inst.RA && js.op[1].inst.RB == inst.RB)
  {
    js.skipInstructions = 1;
  }
}

// Zero cache line.
void Jit64::dcbz(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITLoadStoreOff);

  int a = inst.RA;
  int b = inst.RB;

  {
    RCOpArg Ra = a ? gpr.Use(a, RCMode::Read) : RCOpArg::Imm32(0);
    RCOpArg Rb = gpr.Use(b, RCMode::Read);
    RegCache::Realize(Ra, Rb);

    common_x64_mov_sum(&m_code.emit, 32, RSCRATCH, Ra, Rb);
    common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(~31));
  }

  x64_fixup_branch_t end_dcbz_hack;
  if (m_low_dcbz_hack)
  {
    // HACK: Don't clear any memory in the [0x8000'0000, 0x8000'8000) region.
    common_x64_cmp(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(0x8000'8000));
    end_dcbz_hack = common_x64_j_cc(&m_code.emit, CC_L, X64_JUMP_SHORT);
  }

  bool emit_fast_path = (m_ppc_state->feature_flags & FEATURE_FLAG_MSR_DR) && jo.fastmem_arena &&
                        !m_accurate_cpu_cache_enabled;

  if (emit_fast_path)
  {
    // Perform lookup to see if we can use fast path.
    common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH2),
                   common_x64_imm_ptr(m_mmu->dbat_table));
    common_x64_push_r(&m_code.emit, RSCRATCH);
    common_x64_shr(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(PPC_BAT_INDEX_SHIFT));
    common_x64_test(&m_code.emit, 32, common_x64_mcomplex(RSCRATCH2, RSCRATCH, SCALE_4, 0),
                    common_x64_imm32(PPC_BAT_PHYSICAL_BIT));
    common_x64_pop_r(&m_code.emit, RSCRATCH);
    x64_fixup_branch_t slow = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_NEAR);

    // Fast path: compute full address, then zero out 32 bytes of memory.
    if (cpu_info.bAVX)
    {
      common_x64_vxorps(&m_code.emit, XMM0, XMM0, common_x64_r(XMM0));
      common_x64_vmovaps(&m_code.emit, common_x64_mcomplex(RMEM, RSCRATCH, SCALE_1, 0), YMM0);
      common_x64_vzeroupper(&m_code.emit);
    }
    else
    {
      common_x64_xorps(&m_code.emit, XMM0, common_x64_r(XMM0));
      common_x64_movaps_mr(&m_code.emit, common_x64_mcomplex(RMEM, RSCRATCH, SCALE_1, 0), XMM0);
      common_x64_movaps_mr(&m_code.emit, common_x64_mcomplex(RMEM, RSCRATCH, SCALE_1, 16), XMM0);
    }

    // Slow path: call the general-case code.
    jit64_switch_to_far_code(this);
    common_x64_set_jump_target(&m_code.emit, slow);
  }
  jit64_flush_pc(this);
  u32 registersInUse = CallerSavedRegistersInUse();
  common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, registersInUse, 0, 0);
  common_x64_abi_call_function_pr(&m_code.emit, (const void*)mmu_clear_dcache_line, m_mmu,
                                  RSCRATCH);
  common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, registersInUse, 0, 0);

  if (emit_fast_path)
  {
    x64_fixup_branch_t end_far_code = common_x64_j(&m_code.emit, X64_JUMP_NEAR);
    jit64_switch_to_near_code(this);
    common_x64_set_jump_target(&m_code.emit, end_far_code);
  }

  if (m_low_dcbz_hack)
    common_x64_set_jump_target(&m_code.emit, end_dcbz_hack);
}

void Jit64::stX(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITLoadStoreOff);

  int s = inst.RS;
  int a = inst.RA;
  s32 offset = (s32)(s16)inst.SIMM_16;
  bool update = (inst.OPCD & 1) && offset;

  if (!a && update)
    PanicAlert("Invalid stX");

  int accessSize;
  switch (inst.OPCD & ~1)
  {
  case 36:  // stw
    accessSize = 32;
    break;
  case 44:  // sth
    accessSize = 16;
    break;
  case 38:  // stb
    accessSize = 8;
    break;
  default:
    ASSERT_MSG(DYNA_REC, 0, "stX: Invalid access size.");
    return;
  }

  // If we already know the address of the write
  if (!a || gpr.IsImm(a))
  {
    const u32 addr = (a ? gpr.Imm32(a) : 0) + offset;
    const bool exception = [&] {
      RCOpArg Rs = gpr.Use(s, RCMode::Read);
      RegCache::Realize(Rs);
      return jit64_write_to_const_address(this, accessSize, Rs, addr, CallerSavedRegistersInUse(),
                                          update);
    }();
    if (update)
    {
      if (!jo.memcheck || !exception)
      {
        gpr.SetImmediate32(a, addr);
      }
      else
      {
        RCOpArg Ra = gpr.RevertableBind(a, RCMode::Write);
        RegCache::Realize(Ra);
        jit64_memory_exception_check(this);
        common_x64_mov(&m_code.emit, 32, Ra, common_x64_imm32(addr));
      }
    }
  }
  else
  {
    RCX64Reg Ra = gpr.Bind(a, update ? RCMode::ReadWrite : RCMode::Read);
    RCOpArg reg_value;
    if (jit64_write_clobbers_reg_value(accessSize, /* swap */ true))
    {
      if (gpr.IsImm(s))
      {
        reg_value = RCOpArg::Imm32(gpr.Imm32(s));
      }
      else
      {
        RCOpArg Rs = gpr.Use(s, RCMode::Read);
        RegCache::Realize(Rs);
        reg_value = RCOpArg::R(RSCRATCH2);
        common_x64_mov(&m_code.emit, 32, reg_value, Rs);
      }
    }
    else
    {
      reg_value = gpr.BindOrImm(s, RCMode::Read);
    }
    RegCache::Realize(Ra, reg_value);
    jit64_safe_write_reg_to_reg(this, reg_value, Ra, accessSize, offset,
                                CallerSavedRegistersInUse(),
                                SAFE_LOADSTORE_CLOBBER_RSCRATCH_INSTEAD_OF_ADDR);

    if (update)
      common_x64_add(&m_code.emit, 32, Ra, common_x64_imm32((u32)offset));
  }
}

void Jit64::stXx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITLoadStoreOff);

  int a = inst.RA, b = inst.RB, s = inst.RS;
  bool update = !!(inst.SUBOP10 & 32);
  bool byte_reverse = !!(inst.SUBOP10 & 512);
  FALLBACK_IF(!a || (update && a == s) || (update && jo.memcheck && a == b));

  int accessSize;
  switch (inst.SUBOP10 & ~32)
  {
  case 151:
  case 662:
    accessSize = 32;
    break;
  case 407:
  case 918:
    accessSize = 16;
    break;
  case 215:
    accessSize = 8;
    break;
  default:
    PanicAlert("stXx: invalid access size");
    accessSize = 0;
    break;
  }

  const bool does_clobber = jit64_write_clobbers_reg_value(accessSize, /* swap */ !byte_reverse);

  RCOpArg Ra = update ? gpr.Bind(a, RCMode::ReadWrite) : gpr.Use(a, RCMode::Read);
  RCOpArg Rb = gpr.Use(b, RCMode::Read);
  RCOpArg Rs = does_clobber ?
                   (gpr.IsImm(s) ? RCOpArg::Imm32(gpr.Imm32(s)) : gpr.Use(s, RCMode::Read)) :
                   gpr.BindOrImm(s, RCMode::Read);
  RegCache::Realize(Ra, Rb, Rs);

  common_x64_mov_sum(&m_code.emit, 32, RSCRATCH2, Ra, Rb);

  if (!Rs.IsImm() && does_clobber)
  {
    common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), Rs);
    Rs = RCOpArg::R(RSCRATCH);
  }
  u32 registersInUse = CallerSavedRegistersInUse();
  if (update)
    registersInUse |= COMMON_BIT(RSCRATCH2);
  jit64_safe_write_reg_to_reg(this, Rs, RSCRATCH2, accessSize, 0, registersInUse,
                              byte_reverse ? SAFE_LOADSTORE_NO_SWAP : 0);

  if (update)
    common_x64_mov(&m_code.emit, 32, Ra, common_x64_r(RSCRATCH2));
}

// A few games use these heavily in video codecs.
void Jit64::lmw(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITLoadStoreOff);

  int a = inst.RA, d = inst.RD;

  // TODO: This doesn't handle rollback on DSI correctly
  {
    RCOpArg Ra = a ? gpr.Use(a, RCMode::Read) : RCOpArg::Imm32(0);
    RegCache::Realize(Ra);
    common_x64_mov_sum(&m_code.emit, 32, RSCRATCH2, Ra, common_x64_imm32((u32)(s32)inst.SIMM_16));
  }
  for (int i = d; i < 32; i++)
  {
    jit64_safe_load_to_reg(this, RSCRATCH, common_x64_r(RSCRATCH2), 32, (i - d) * 4,
                           CallerSavedRegistersInUse() | COMMON_BIT(RSCRATCH2), false, 0);
    RCOpArg Ri = gpr.Bind(i, RCMode::Write);
    RegCache::Realize(Ri);
    common_x64_mov(&m_code.emit, 32, Ri, common_x64_r(RSCRATCH));
  }
}

void Jit64::stmw(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITLoadStoreOff);

  int a = inst.RA, d = inst.RD;

  // TODO: This doesn't handle rollback on DSI correctly
  for (int i = d; i < 32; i++)
  {
    RCOpArg Ra = a ? gpr.Use(a, RCMode::Read) : RCOpArg::Imm32(0);
    RCOpArg Ri = gpr.Use(i, RCMode::Read);
    RegCache::Realize(Ra, Ri);

    if (Ra.IsZero())
      common_x64_xor(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH));
    else
      common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), Ra);
    if (!Ri.IsImm())
    {
      common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH2), Ri);
      Ri = RCOpArg::R(RSCRATCH2);
    }
    jit64_safe_write_reg_to_reg(this, Ri, RSCRATCH, 32, (i - d) * 4 + (u32)(s32)inst.SIMM_16,
                                CallerSavedRegistersInUse(), 0);
  }
}

void Jit64::eieio(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITLoadStoreOff);

  // optimizeGatherPipe generally postpones FIFO checks to the end of the JIT block,
  // which is generally safe. However postponing FIFO writes across eieio instructions
  // is incorrect (would crash NBA2K11 strap screen if we improve our FIFO detection).
  if (jo.optimizeGatherPipe && js.fifoBytesSinceCheck > 0)
    js.mustCheckFifo = true;
}
