// Copyright 2014 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/JitArm64/Jit.h"

#include <bit>

#include "Common/Arm64Emitter.h"
#include "Common/BitUtils.h"
#include "Common/CommonTypes.h"
#include "Common/MathUtil.h"

#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/HW/DSP.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/Memmap.h"
#include "Core/PowerPC/JitArm64/JitArm64_RegCache.h"
#include "Core/PowerPC/JitArm64/Jit_Util.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PPCTables.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"


void JitArm64::SafeLoadToReg(u32 dest, s32 addr, s32 offsetReg, u32 flags, s32 offset, bool update)
{
  // We want to make sure to not get LR as a temp register
  gpr.Lock(ARM64_REG_W1, ARM64_REG_W30);
  if (jo.memcheck || !jo.fastmem)
    gpr.Lock(ARM64_REG_W0);

  gpr.BindToRegister(dest, dest == (u32)addr || dest == (u32)offsetReg, false);
  ARM64Reg dest_reg = gpr.R(dest);
  ARM64Reg up_reg = ARM64_REG_INVALID_REG;
  ARM64Reg off_reg = ARM64_REG_INVALID_REG;

  if (addr != -1 && !gpr.IsImm(addr))
    up_reg = gpr.R(addr);

  if (offsetReg != -1 && !gpr.IsImm(offsetReg))
    off_reg = gpr.R(offsetReg);

  ARM64Reg addr_reg = ARM64_REG_W1;
  u32 imm_addr = 0;
  bool is_immediate = false;

  if (offsetReg == -1)
  {
    if (addr != -1)
    {
      if (gpr.IsImm(addr))
      {
        is_immediate = true;
        imm_addr = gpr.GetImm(addr) + offset;
      }
      else
      {
        common_arm64_addi2r(&m_code.emit, addr_reg, up_reg, offset, addr_reg);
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
      if (gpr.IsImm(addr) && gpr.IsImm(offsetReg))
      {
        is_immediate = true;
        imm_addr = gpr.GetImm(addr) + gpr.GetImm(offsetReg);
      }
      else if (gpr.IsImm(addr) && !gpr.IsImm(offsetReg))
      {
        u32 reg_offset = gpr.GetImm(addr);
        common_arm64_addi2r(&m_code.emit, addr_reg, off_reg, reg_offset, addr_reg);
      }
      else if (!gpr.IsImm(addr) && gpr.IsImm(offsetReg))
      {
        u32 reg_offset = gpr.GetImm(offsetReg);
        common_arm64_addi2r(&m_code.emit, addr_reg, up_reg, reg_offset, addr_reg);
      }
      else
      {
        common_arm64_add(&m_code.emit, addr_reg, up_reg, off_reg);
      }
    }
    else
    {
      if (gpr.IsImm(offsetReg))
      {
        is_immediate = true;
        imm_addr = gpr.GetImm(offsetReg);
      }
      else
      {
        common_arm64_mov(&m_code.emit, addr_reg, off_reg);
      }
    }
  }

  ARM64Reg XA = common_arm64_encode_reg_to_64(addr_reg);

  bool addr_reg_set = !is_immediate;
  const auto set_addr_reg_if_needed = [&] {
    if (!addr_reg_set)
      common_arm64_movi2r(&m_code.emit, XA, imm_addr);
  };

  const bool early_update = !jo.memcheck && dest != static_cast<u32>(addr);
  if (update && early_update)
  {
    gpr.BindToRegister(addr, false);
    set_addr_reg_if_needed();
    common_arm64_mov(&m_code.emit, gpr.R(addr), addr_reg);
  }

  u32 regs_in_use = gpr.GetCallerSavedUsed();
  u32 fprs_in_use = fpr.GetCallerSavedUsed();
  if (!update || early_update)
    regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W1));
  if (jo.memcheck || !jo.fastmem)
    regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W0));
  if (!jo.memcheck)
    regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(dest_reg));

  u32 access_size = BackPatchInfo::GetFlagSize(flags);
  u32 mmio_address = 0;
  if (is_immediate)
    mmio_address = mmu_is_optimizable_mmio_access(&m_mmu, imm_addr, access_size);

  if (is_immediate && mmu_is_optimizable_ram_address(&m_mmu, imm_addr, access_size))
  {
    set_addr_reg_if_needed();
    EmitBackpatchRoutine(flags, MemAccessMode::AlwaysFastAccess, dest_reg, XA, regs_in_use,
                         fprs_in_use);
  }
  else if (mmio_address)
  {
    regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W1));
    regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W30));
    regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(dest_reg));
    MMIOLoadToReg(m_system, m_system.GetMemory().mmio_mapping, &m_code.emit, regs_in_use,
                  fprs_in_use, dest_reg, mmio_address, flags);
    addr_reg_set = false;
  }
  else
  {
    set_addr_reg_if_needed();
    EmitBackpatchRoutine(flags, MemAccessMode::Auto, dest_reg, XA, regs_in_use, fprs_in_use);
  }

  gpr.BindToRegister(dest, false, true);
  ASSERT(dest_reg == gpr.R(dest));

  if (update && !early_update)
  {
    gpr.BindToRegister(addr, false);
    set_addr_reg_if_needed();
    common_arm64_mov(&m_code.emit, gpr.R(addr), addr_reg);
  }

  gpr.Unlock(ARM64_REG_W1, ARM64_REG_W30);
  if (jo.memcheck || !jo.fastmem)
    gpr.Unlock(ARM64_REG_W0);
}

void JitArm64::SafeStoreFromReg(s32 dest, u32 value, s32 regOffset, u32 flags, s32 offset,
                                bool update)
{
  // We want to make sure to not get LR as a temp register
  gpr.Lock(ARM64_REG_W1, ARM64_REG_W2, ARM64_REG_W30);
  if (!jo.fastmem)
    gpr.Lock(ARM64_REG_W0);

  // Don't materialize zero.
  ARM64Reg RS = gpr.IsImm(value, 0) ? ARM64_REG_WZR : gpr.R(value);

  ARM64Reg reg_dest = ARM64_REG_INVALID_REG;
  ARM64Reg reg_off = ARM64_REG_INVALID_REG;

  if (regOffset != -1 && !gpr.IsImm(regOffset))
    reg_off = gpr.R(regOffset);
  if (dest != -1 && !gpr.IsImm(dest))
    reg_dest = gpr.R(dest);

  ARM64Reg addr_reg = ARM64_REG_W2;

  u32 imm_addr = 0;
  bool is_immediate = false;

  if (regOffset == -1)
  {
    if (dest != -1)
    {
      if (gpr.IsImm(dest))
      {
        is_immediate = true;
        imm_addr = gpr.GetImm(dest) + offset;
      }
      else
      {
        common_arm64_addi2r(&m_code.emit, addr_reg, reg_dest, offset, addr_reg);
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
      if (gpr.IsImm(dest) && gpr.IsImm(regOffset))
      {
        is_immediate = true;
        imm_addr = gpr.GetImm(dest) + gpr.GetImm(regOffset);
      }
      else if (gpr.IsImm(dest) && !gpr.IsImm(regOffset))
      {
        u32 reg_offset = gpr.GetImm(dest);
        common_arm64_addi2r(&m_code.emit, addr_reg, reg_off, reg_offset, addr_reg);
      }
      else if (!gpr.IsImm(dest) && gpr.IsImm(regOffset))
      {
        u32 reg_offset = gpr.GetImm(regOffset);
        common_arm64_addi2r(&m_code.emit, addr_reg, reg_dest, reg_offset, addr_reg);
      }
      else
      {
        common_arm64_add(&m_code.emit, addr_reg, reg_dest, reg_off);
      }
    }
    else
    {
      if (gpr.IsImm(regOffset))
      {
        is_immediate = true;
        imm_addr = gpr.GetImm(regOffset);
      }
      else
      {
        common_arm64_mov(&m_code.emit, addr_reg, reg_off);
      }
    }
  }

  ARM64Reg XA = common_arm64_encode_reg_to_64(addr_reg);

  bool addr_reg_set = !is_immediate;
  const auto set_addr_reg_if_needed = [&] {
    if (!addr_reg_set)
      common_arm64_movi2r(&m_code.emit, XA, imm_addr);
  };

  const bool early_update = !jo.memcheck && value != static_cast<u32>(dest);
  if (update && early_update)
  {
    gpr.BindToRegister(dest, false);
    set_addr_reg_if_needed();
    common_arm64_mov(&m_code.emit, gpr.R(dest), addr_reg);
  }

  u32 regs_in_use = gpr.GetCallerSavedUsed();
  u32 fprs_in_use = fpr.GetCallerSavedUsed();
  regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W1));
  if (!update || early_update)
    regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W2));
  if (!jo.fastmem)
    regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W0));

  u32 access_size = BackPatchInfo::GetFlagSize(flags);
  u32 mmio_address = 0;
  if (is_immediate)
    mmio_address = mmu_is_optimizable_mmio_access(&m_mmu, imm_addr, access_size);

  if (is_immediate && jo.optimizeGatherPipe &&
      mmu_is_optimizable_gather_pipe_write(&m_mmu, imm_addr))
  {
    int accessSize;
    if (flags & BackPatchInfo::FLAG_SIZE_32)
      accessSize = 32;
    else if (flags & BackPatchInfo::FLAG_SIZE_16)
      accessSize = 16;
    else
      accessSize = 8;

    common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, ARM64_REG_X2, PPC_REG,
                     PPCSTATE_OFF(gather_pipe_ptr));

    ARM64Reg temp = ARM64_REG_W1;
    temp = ByteswapBeforeStore(&m_code.emit, temp, RS, flags, true);

    if (accessSize == 32)
      common_arm64_str(&m_code.emit, ARM64_INDEX_POST, temp, ARM64_REG_X2, 4);
    else if (accessSize == 16)
      common_arm64_strh(&m_code.emit, ARM64_INDEX_POST, temp, ARM64_REG_X2, 2);
    else
      common_arm64_strb(&m_code.emit, ARM64_INDEX_POST, temp, ARM64_REG_X2, 1);

    common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, ARM64_REG_X2, PPC_REG,
                     PPCSTATE_OFF(gather_pipe_ptr));

    js.fifoBytesSinceCheck += accessSize >> 3;
  }
  else if (is_immediate && mmu_is_optimizable_ram_address(&m_mmu, imm_addr, access_size))
  {
    set_addr_reg_if_needed();
    EmitBackpatchRoutine(flags, MemAccessMode::AlwaysFastAccess, RS, XA, regs_in_use, fprs_in_use);
  }
  else if (mmio_address)
  {
    regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W1));
    regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W2));
    regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W30));
    MMIOWriteRegToAddr(m_system, m_system.GetMemory().mmio_mapping, &m_code.emit, regs_in_use,
                       fprs_in_use, RS, mmio_address, flags);
    addr_reg_set = false;
  }
  else
  {
    set_addr_reg_if_needed();
    EmitBackpatchRoutine(flags, MemAccessMode::Auto, RS, XA, regs_in_use, fprs_in_use);
  }

  if (update && !early_update)
  {
    gpr.BindToRegister(dest, false);
    set_addr_reg_if_needed();
    common_arm64_mov(&m_code.emit, gpr.R(dest), addr_reg);
  }

  gpr.Unlock(ARM64_REG_W1, ARM64_REG_W2, ARM64_REG_W30);
  if (!jo.fastmem)
    gpr.Unlock(ARM64_REG_W0);
}

arm64_fixup_branch_t JitArm64::BATAddressLookup(ARM64Reg addr_out, ARM64Reg addr_in, ARM64Reg tmp,
                                                const void* bat_table)
{
  tmp = common_arm64_encode_reg_to_64(tmp);

  common_arm64_movp2r(&m_code.emit, tmp, bat_table);
  common_arm64_lsr(&m_code.emit, addr_out, addr_in, PowerPC::BAT_INDEX_SHIFT);
  common_arm64_ldr_reg(&m_code.emit, addr_out, tmp, common_arm64_arith_option(addr_out, true));
  arm64_fixup_branch_t pass =
      common_arm64_tbnz(&m_code.emit, addr_out, common_int_log2(PowerPC::BAT_MAPPED_BIT));
  arm64_fixup_branch_t fail = common_arm64_b(&m_code.emit);
  common_arm64_set_jump_target(&m_code.emit, pass);
  return fail;
}

arm64_fixup_branch_t JitArm64::CheckIfSafeAddress(ARM64Reg addr, ARM64Reg tmp1, ARM64Reg tmp2)
{
  tmp2 = common_arm64_encode_reg_to_64(tmp2);

  common_arm64_movp2r(&m_code.emit, tmp2, m_mmu.dbat_table);
  common_arm64_lsr(&m_code.emit, tmp1, addr, PowerPC::BAT_INDEX_SHIFT);
  common_arm64_ldr_reg(&m_code.emit, tmp1, tmp2, common_arm64_arith_option(tmp1, true));
  arm64_fixup_branch_t pass =
      common_arm64_tbnz(&m_code.emit, tmp1, common_int_log2(PowerPC::BAT_PHYSICAL_BIT));
  arm64_fixup_branch_t fail = common_arm64_b(&m_code.emit);
  common_arm64_set_jump_target(&m_code.emit, pass);
  return fail;
}

void JitArm64::lXX(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITLoadStoreOff);

  u32 a = inst.RA, b = inst.RB, d = inst.RD;
  s32 offset = inst.SIMM_16;
  s32 offsetReg = -1;
  u32 flags = BackPatchInfo::FLAG_LOAD;
  bool update = false;

  switch (inst.OPCD)
  {
  case 31:
    offsetReg = b;
    switch (inst.SUBOP10)
    {
    case 55:  // lwzux
      update = true;
      [[fallthrough]];
    case 23:  // lwzx
      flags |= BackPatchInfo::FLAG_SIZE_32;
      break;
    case 119:  // lbzux
      update = true;
      [[fallthrough]];
    case 87:  // lbzx
      flags |= BackPatchInfo::FLAG_SIZE_8;
      break;
    case 311:  // lhzux
      update = true;
      [[fallthrough]];
    case 279:  // lhzx
      flags |= BackPatchInfo::FLAG_SIZE_16;
      break;
    case 375:  // lhaux
      update = true;
      [[fallthrough]];
    case 343:  // lhax
      flags |= BackPatchInfo::FLAG_EXTEND | BackPatchInfo::FLAG_SIZE_16;
      break;
    case 534:  // lwbrx
      flags |= BackPatchInfo::FLAG_REVERSE | BackPatchInfo::FLAG_SIZE_32;
      break;
    case 790:  // lhbrx
      flags |= BackPatchInfo::FLAG_REVERSE | BackPatchInfo::FLAG_SIZE_16;
      break;
    }
    break;
  case 33:  // lwzu
    update = true;
    [[fallthrough]];
  case 32:  // lwz
    flags |= BackPatchInfo::FLAG_SIZE_32;
    break;
  case 35:  // lbzu
    update = true;
    [[fallthrough]];
  case 34:  // lbz
    flags |= BackPatchInfo::FLAG_SIZE_8;
    break;
  case 41:  // lhzu
    update = true;
    [[fallthrough]];
  case 40:  // lhz
    flags |= BackPatchInfo::FLAG_SIZE_16;
    break;
  case 43:  // lhau
    update = true;
    [[fallthrough]];
  case 42:  // lha
    flags |= BackPatchInfo::FLAG_EXTEND | BackPatchInfo::FLAG_SIZE_16;
    break;
  }

  SafeLoadToReg(d, update ? a : (a ? a : -1), offsetReg, flags, offset, update);
}

void JitArm64::stX(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITLoadStoreOff);

  u32 a = inst.RA, b = inst.RB, s = inst.RS;
  s32 offset = inst.SIMM_16;
  s32 regOffset = -1;
  u32 flags = BackPatchInfo::FLAG_STORE;
  bool update = false;
  switch (inst.OPCD)
  {
  case 31:
    regOffset = b;
    switch (inst.SUBOP10)
    {
    case 183:  // stwux
      update = true;
      [[fallthrough]];
    case 151:  // stwx
      flags |= BackPatchInfo::FLAG_SIZE_32;
      break;
    case 247:  // stbux
      update = true;
      [[fallthrough]];
    case 215:  // stbx
      flags |= BackPatchInfo::FLAG_SIZE_8;
      break;
    case 439:  // sthux
      update = true;
      [[fallthrough]];
    case 407:  // sthx
      flags |= BackPatchInfo::FLAG_SIZE_16;
      break;
    case 662:  // stwbrx
      flags |= BackPatchInfo::FLAG_REVERSE | BackPatchInfo::FLAG_SIZE_32;
      break;
    case 918:  // sthbrx
      flags |= BackPatchInfo::FLAG_REVERSE | BackPatchInfo::FLAG_SIZE_16;
      break;
    }
    break;
  case 37:  // stwu
    update = true;
    [[fallthrough]];
  case 36:  // stw
    flags |= BackPatchInfo::FLAG_SIZE_32;
    break;
  case 39:  // stbu
    update = true;
    [[fallthrough]];
  case 38:  // stb
    flags |= BackPatchInfo::FLAG_SIZE_8;
    break;
  case 45:  // sthu
    update = true;
    [[fallthrough]];
  case 44:  // sth
    flags |= BackPatchInfo::FLAG_SIZE_16;
    break;
  }

  SafeStoreFromReg(update ? a : (a ? a : -1), s, regOffset, flags, offset, update);
}

void JitArm64::lmw(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITLoadStoreOff);

  u32 a = inst.RA, d = inst.RD;
  s32 offset = inst.SIMM_16;

  gpr.Lock(ARM64_REG_W1, ARM64_REG_W30);
  if (jo.memcheck || !jo.fastmem)
    gpr.Lock(ARM64_REG_W0);

  // MMU games make use of a >= d despite this being invalid according to the PEM.
  // If a >= d occurs, we must make sure to not re-read rA after starting doing the loads.
  ARM64Reg addr_reg = ARM64_REG_W1;
  bool a_is_addr_base_reg = false;
  if (!a)
    common_arm64_movi2r(&m_code.emit, addr_reg, offset);
  else if (gpr.IsImm(a))
    common_arm64_movi2r(&m_code.emit, addr_reg, gpr.GetImm(a) + offset);
  else if (a < d && offset + (31 - d) * 4 < 0x1000)
    a_is_addr_base_reg = true;
  else
    common_arm64_addi2r(&m_code.emit, addr_reg, gpr.R(a), offset, addr_reg);

  Arm64RegCache::ScopedARM64Reg addr_base_reg;
  if (!a_is_addr_base_reg)
  {
    addr_base_reg = gpr.GetScopedReg();
    common_arm64_mov(&m_code.emit, addr_base_reg, addr_reg);
  }

  u32 gprs_to_discard = 0;
  if (!jo.memcheck)
  {
    gprs_to_discard = js.op->gprDiscardable;
    if (gprs_to_discard & COMMON_BIT(a))
    {
      if (a_is_addr_base_reg)
        gprs_to_discard &= ~COMMON_BIT(a);
      else if (a < d)
        gpr.DiscardRegisters(COMMON_BIT(a));
    }
  }

  u32 gprs_to_undirty = ~js.op->gprWillBeWritten & (0xFFFFFFFFU << d);

  u32 gprs_to_flush = ~(js.op->gprWillBeWritten | js.op->gprWillBeRead);
  if (a_is_addr_base_reg)
    gprs_to_flush &= ~COMMON_BIT(a);

  // TODO: This doesn't handle rollback on DSI correctly
  constexpr u32 flags = BackPatchInfo::FLAG_LOAD | BackPatchInfo::FLAG_SIZE_32;
  for (u32 i = d; i < 32; i++)
  {
    gpr.BindToRegister(i, false, false);
    ARM64Reg dest_reg = gpr.R(i);

    if (a_is_addr_base_reg)
      common_arm64_addi2r(&m_code.emit, addr_reg, gpr.R(a), offset + (i - d) * 4,
                          ARM64_REG_INVALID_REG);
    else if (i != d)
      common_arm64_addi2r(&m_code.emit, addr_reg, addr_base_reg, (i - d) * 4,
                          ARM64_REG_INVALID_REG);

    u32 regs_in_use = gpr.GetCallerSavedUsed();
    u32 fprs_in_use = fpr.GetCallerSavedUsed();
    regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(addr_reg));
    if (jo.memcheck || !jo.fastmem)
      regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W0));
    if (!jo.memcheck)
      regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(dest_reg));

    EmitBackpatchRoutine(flags, MemAccessMode::Auto, dest_reg,
                         common_arm64_encode_reg_to_64(addr_reg), regs_in_use, fprs_in_use);

    gpr.BindToRegister(i, false, true);
    ASSERT(dest_reg == gpr.R(i));

    // To reduce register pressure and to avoid getting a pipeline-unfriendly long run of stores
    // after this instruction, flush registers that would be flushed after this instruction anyway.
    //
    // We try to store two registers at a time when possible to let the register cache use STP.
    if (gprs_to_discard & COMMON_BIT(i))
    {
      gpr.DiscardRegisters(COMMON_BIT(i));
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

      gpr.FlushRegisters(gprs_to_undirty_this_time, FlushMode::Undirty, ARM64_REG_INVALID_REG);
      gpr.FlushRegisters(gprs_to_undirty_this_time & gprs_to_flush, FlushMode::Full,
                         ARM64_REG_INVALID_REG);
      gprs_to_undirty &= ~gprs_to_undirty_this_time;
    }
  }

  gpr.Unlock(ARM64_REG_W1, ARM64_REG_W30);
  if (jo.memcheck || !jo.fastmem)
    gpr.Unlock(ARM64_REG_W0);
}

void JitArm64::stmw(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITLoadStoreOff);

  u32 a = inst.RA, s = inst.RS;
  s32 offset = inst.SIMM_16;

  gpr.Lock(ARM64_REG_W1, ARM64_REG_W2, ARM64_REG_W30);
  if (!jo.fastmem)
    gpr.Lock(ARM64_REG_W0);

  ARM64Reg addr_reg = ARM64_REG_W2;
  bool a_is_addr_base_reg = false;
  if (!a)
    common_arm64_movi2r(&m_code.emit, addr_reg, offset);
  else if (gpr.IsImm(a))
    common_arm64_movi2r(&m_code.emit, addr_reg, gpr.GetImm(a) + offset);
  else if (offset + (31 - s) * 4 < 0x1000)
    a_is_addr_base_reg = true;
  else
    common_arm64_addi2r(&m_code.emit, addr_reg, gpr.R(a), offset, addr_reg);

  Arm64GPRCache::ScopedARM64Reg addr_base_reg;
  if (!a_is_addr_base_reg)
  {
    addr_base_reg = gpr.GetScopedReg();
    common_arm64_mov(&m_code.emit, addr_base_reg, addr_reg);
  }

  u32 gprs_to_discard = 0;
  if (!jo.memcheck)
  {
    gprs_to_discard = js.op->gprDiscardable;
    if (gprs_to_discard & COMMON_BIT(a))
    {
      if (a_is_addr_base_reg)
        gprs_to_discard &= ~COMMON_BIT(a);
      else if (a < s)
        gpr.DiscardRegisters(COMMON_BIT(a));
    }
  }

  const u32 gprs_to_flush = ~(js.op->gprWillBeRead | js.op->gprWillBeWritten);

  // TODO: This doesn't handle rollback on DSI correctly
  constexpr u32 flags = BackPatchInfo::FLAG_STORE | BackPatchInfo::FLAG_SIZE_32;
  for (u32 i = s; i < 32; i++)
  {
    ARM64Reg src_reg = gpr.R(i);

    if (a_is_addr_base_reg)
      common_arm64_addi2r(&m_code.emit, addr_reg, gpr.R(a), offset + (i - s) * 4,
                          ARM64_REG_INVALID_REG);
    else if (i != s)
      common_arm64_addi2r(&m_code.emit, addr_reg, addr_base_reg, (i - s) * 4,
                          ARM64_REG_INVALID_REG);

    u32 regs_in_use = gpr.GetCallerSavedUsed();
    u32 fprs_in_use = fpr.GetCallerSavedUsed();
    regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W1));
    regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(addr_reg));
    if (!jo.fastmem)
      regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W0));

    EmitBackpatchRoutine(flags, MemAccessMode::Auto, src_reg,
                         common_arm64_encode_reg_to_64(addr_reg), regs_in_use, fprs_in_use);

    // To reduce register pressure, flush registers that would be flushed after this instruction
    // anyway.
    if (gprs_to_discard & COMMON_BIT(i))
      gpr.DiscardRegisters(COMMON_BIT(i));
    else if (gprs_to_flush & COMMON_BIT(i))
      gpr.FlushRegisters(COMMON_BIT(i), FlushMode::Full, ARM64_REG_INVALID_REG);
  }

  gpr.Unlock(ARM64_REG_W1, ARM64_REG_W2, ARM64_REG_W30);
  if (!jo.fastmem)
    gpr.Unlock(ARM64_REG_W0);
}

void JitArm64::dcbx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITLoadStoreOff);
  FALLBACK_IF(m_accurate_cpu_cache_enabled);

  u32 a = inst.RA, b = inst.RB;

  // Check if the next instructions match a known looping pattern:
  // - dcbx rX
  // - addi rX,rX,32
  // - bdnz+ -8
  const bool make_loop = a == 0 && b != 0 && CanMergeNextInstructions(2) &&
                         (js.op[1].inst.hex & 0xfc00'ffff) == 0x38000020 &&
                         js.op[1].inst.RA_6 == b && js.op[1].inst.RD_2 == b &&
                         js.op[2].inst.hex == 0x4200fff8;

  constexpr ARM64Reg WA = ARM64_REG_W0, WB = ARM64_REG_W1, loop_counter = ARM64_REG_W2;
  // Be careful, loop_counter is only locked when make_loop == true.
  gpr.Lock(WA, WB);

  if (make_loop)
  {
    gpr.Lock(loop_counter);
    gpr.BindToRegister(b, true);

    // We'll execute somewhere between one single cacheline invalidation and however many are needed
    // to reduce the downcount to zero, never exceeding the amount requested by the game.
    // To stay consistent with the rest of the code we adjust the involved registers (CTR and Rb)
    // by the amount of cache lines we invalidate minus one -- since we'll run the regular addi and
    // bdnz afterwards! So if we invalidate a single cache line, we don't adjust the registers at
    // all, if we invalidate 2 cachelines we adjust the registers by one step, and so on.

    const auto reg_cycle_count = gpr.GetScopedReg();
    const auto reg_downcount = gpr.GetScopedReg();

    // Figure out how many loops we want to do.
    const u8 cycle_count_per_loop =
        js.op[0].opinfo->num_cycles + js.op[1].opinfo->num_cycles + js.op[2].opinfo->num_cycles;

    common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, reg_downcount, PPC_REG,
                     PPCSTATE_OFF(downcount));
    common_arm64_movi2r(&m_code.emit, WA, 0);
    common_arm64_cmp_imm(&m_code.emit, reg_downcount, 0, false);  // if (downcount <= 0)
    arm64_fixup_branch_t downcount_is_zero_or_negative =
        common_arm64_b_cc(&m_code.emit, CCFlags::CC_LE);  // only do 1 invalidation; else:
    common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, loop_counter, PPC_REG,
                     PPCSTATE_OFF_SPR(SPR_CTR));
    common_arm64_movi2r(&m_code.emit, reg_cycle_count, cycle_count_per_loop);
    common_arm64_sdiv(&m_code.emit, WB, reg_downcount,
                      reg_cycle_count);                              // WB = downcount / cycle_count
    common_arm64_sub_imm(&m_code.emit, WA, loop_counter, 1, false);  // WA = CTR - 1
    // ^ Note that this CTR-1 implicitly handles the CTR == 0 case correctly.
    common_arm64_cmp(&m_code.emit, WB, WA);
    common_arm64_csel(&m_code.emit, WA, WB, WA, CCFlags::CC_LO);  // WA = min(WB, WA)

    // WA now holds the amount of loops to execute minus 1, which is the amount we need to adjust
    // downcount, CTR, and Rb by to exit the loop construct with the right values in those
    // registers.

    // CTR -= WA
    common_arm64_sub(&m_code.emit, loop_counter, loop_counter, WA);
    common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, loop_counter, PPC_REG,
                     PPCSTATE_OFF_SPR(SPR_CTR));

    // downcount -= (WA * reg_cycle_count)
    common_arm64_msub(&m_code.emit, reg_downcount, WA, reg_cycle_count, reg_downcount);
    // ^ Note that this cannot overflow because it's limited by (downcount/cycle_count).
    common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, reg_downcount, PPC_REG,
                     PPCSTATE_OFF(downcount));

    common_arm64_set_jump_target(&m_code.emit, downcount_is_zero_or_negative);

    // Load the loop_counter register with the amount of invalidations to execute.
    common_arm64_add_imm(&m_code.emit, loop_counter, WA, 1, false);
  }

  constexpr ARM64Reg effective_addr = WB;

  if (a)
    common_arm64_add(&m_code.emit, effective_addr, gpr.R(a), gpr.R(b));
  else
    common_arm64_mov(&m_code.emit, effective_addr, gpr.R(b));

  if (make_loop)
  {
    // This is the best place to adjust Rb to what it should be since WA still has the
    // adjusted loop count and we're done reading from Rb.
    common_arm64_add_opt(
        &m_code.emit, gpr.R(b), gpr.R(b), WA,
        common_arm64_arith_option_shift(WA, ARM64_SHIFT_LSL, 5));  // Rb += (WA * 32)
  }

  auto physical_addr = gpr.GetScopedReg();

  // Translate effective address to physical address.
  const u8* loop_start = common_arm64_get_code_ptr(&m_code.emit);
  arm64_fixup_branch_t bat_lookup_failed;
  if (m_ppc_state.feature_flags & FEATURE_FLAG_MSR_IR)
  {
    bat_lookup_failed = BATAddressLookup(physical_addr, effective_addr, WA, m_mmu.ibat_table);
    common_arm64_bfi(&m_code.emit, physical_addr, effective_addr, 0, PowerPC::BAT_INDEX_SHIFT);
    // Check whether a JIT cache line needs to be invalidated.
    common_arm64_lsr(&m_code.emit, physical_addr, physical_addr,
                     5 + 5);  // >> 5 for cache line size, >> 5 for width of bitset
  }
  else
  {
    common_arm64_lsr(&m_code.emit, physical_addr, effective_addr, 5 + 5);
  }

  common_arm64_movp2r(&m_code.emit, common_arm64_encode_reg_to_64(WA),
                      GetBlockCache()->GetBlockBitSet());
  common_arm64_ldr_reg(
      &m_code.emit, physical_addr, common_arm64_encode_reg_to_64(WA),
      common_arm64_arith_option(common_arm64_encode_reg_to_64(physical_addr), true));

  common_arm64_lsr(&m_code.emit, WA, effective_addr,
                   5);  // mask sizeof cacheline, & 0x1f is the position within the bitset

  common_arm64_lsrv(&m_code.emit, physical_addr, physical_addr, WA);  // move current bit to bit 0

  arm64_fixup_branch_t bit_not_set = common_arm64_tbz(&m_code.emit, physical_addr, 0);
  arm64_fixup_branch_t invalidate_needed = common_arm64_b(&m_code.emit);
  common_arm64_set_jump_target(&m_code.emit, bit_not_set);

  if (make_loop)
  {
    common_arm64_add_imm(&m_code.emit, effective_addr, effective_addr, 32, false);
    common_arm64_subs_imm(&m_code.emit, loop_counter, loop_counter, 1, false);
    common_arm64_b_cc_to(&m_code.emit, CCFlags::CC_NEQ, loop_start);
  }

  SwitchToFarCode();
  common_arm64_set_jump_target(&m_code.emit, invalidate_needed);
  if (m_ppc_state.feature_flags & FEATURE_FLAG_MSR_IR)
    common_arm64_set_jump_target(&m_code.emit, bat_lookup_failed);

  u32 gprs_to_push = gpr.GetCallerSavedUsed();
  u32 fprs_to_push = fpr.GetCallerSavedUsed();
  gprs_to_push &= ~COMMON_BIT(common_arm64_decode_reg(effective_addr));
  gprs_to_push &= ~COMMON_BIT(common_arm64_decode_reg(physical_addr));
  gprs_to_push &= ~COMMON_BIT(common_arm64_decode_reg(WA));
  if (make_loop)
    gprs_to_push &= ~COMMON_BIT(common_arm64_decode_reg(loop_counter));

  common_arm64_abi_push_registers(&m_code.emit, gprs_to_push);
  common_arm64_fp_abi_push_registers(&m_code.emit, fprs_to_push, common_arm64_encode_reg_to_64(WA));

  // For efficiency, effective_addr and loop_counter are already in W1 and W2 respectively
  if (make_loop)
  {
    common_arm64_abi_call_function3(&m_code.emit, (const void*)(&jiti_invalidate_icache_lines),
                                    common_arm64_arg_ptr(m_system.GetJitInterface()),
                                    common_arm64_arg_reg(effective_addr),
                                    common_arm64_arg_reg(loop_counter));
  }
  else
  {
    common_arm64_abi_call_function2(&m_code.emit, (const void*)(&jiti_invalidate_icache_line),
                                    common_arm64_arg_ptr(m_system.GetJitInterface()),
                                    common_arm64_arg_reg(effective_addr));
  }

  common_arm64_fp_abi_pop_registers(&m_code.emit, fprs_to_push, common_arm64_encode_reg_to_64(WA));
  common_arm64_abi_pop_registers(&m_code.emit, gprs_to_push, 0);

  arm64_fixup_branch_t near_addr = common_arm64_b(&m_code.emit);
  SwitchToNearCode();
  common_arm64_set_jump_target(&m_code.emit, near_addr);

  gpr.Unlock(WA, WB);
  if (make_loop)
    gpr.Unlock(loop_counter);
}

void JitArm64::dcbt(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITLoadStoreOff);

  // Prefetch. Since we don't emulate the data cache, we don't need to do anything.

  // If a dcbst follows a dcbt, it probably isn't a case of dynamic code
  // modification, so don't bother invalidating the jit block cache.
  // This is important because invalidating the block cache when we don't
  // need to is terrible for performance.
  // (Invalidating the jit block cache on dcbst is a heuristic.)
  if (CanMergeNextInstructions(1) && js.op[1].inst.OPCD == 31 && js.op[1].inst.SUBOP10 == 54 &&
      js.op[1].inst.RA == inst.RA && js.op[1].inst.RB == inst.RB)
  {
    js.skipInstructions = 1;
  }
}

void JitArm64::dcbz(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITLoadStoreOff);

  int a = inst.RA, b = inst.RB;

  gpr.Lock(ARM64_REG_W1, ARM64_REG_W30);
  if (!jo.fastmem)
    gpr.Lock(ARM64_REG_W0);

  constexpr ARM64Reg addr_reg = ARM64_REG_W1;
  constexpr ARM64Reg temp_reg = ARM64_REG_W30;

  // HACK: Don't clear any memory in the [0x8000'0000, 0x8000'8000) region.
  arm64_fixup_branch_t end_dcbz_hack;
  bool using_dcbz_hack = false;
  // An address the hack leaves alone emits no clear at all.
  bool skip = false;
  const auto emit_low_dcbz_hack = [&](ARM64Reg reg) {
    if (m_low_dcbz_hack)
    {
      common_arm64_cmpi2r(&m_code.emit, reg, 0x8000'8000, temp_reg);
      end_dcbz_hack = common_arm64_b_cc(&m_code.emit, CCFlags::CC_LT);
      using_dcbz_hack = true;
    }
  };

  if (a)
  {
    bool is_imm_a, is_imm_b;
    is_imm_a = gpr.IsImm(a);
    is_imm_b = gpr.IsImm(b);
    if (is_imm_a && is_imm_b)
    {
      // full imm_addr
      u32 imm_addr = gpr.GetImm(b) + gpr.GetImm(a);
      skip = m_low_dcbz_hack && imm_addr >= 0x8000'0000 && imm_addr < 0x8000'8000;
      if (!skip)
        common_arm64_movi2r(&m_code.emit, addr_reg, imm_addr & ~31);
    }
    else if (is_imm_a || is_imm_b)
    {
      // Only one register is an immediate
      ARM64Reg base = is_imm_a ? gpr.R(b) : gpr.R(a);
      u32 imm_offset = is_imm_a ? gpr.GetImm(a) : gpr.GetImm(b);
      common_arm64_addi2r(&m_code.emit, addr_reg, base, imm_offset, addr_reg);
      emit_low_dcbz_hack(addr_reg);
      common_arm64_and_imm(&m_code.emit, addr_reg, addr_reg,
                           common_arm64_logical_imm(~31, ARM64_GPR_B32));
    }
    else
    {
      // Both are registers
      common_arm64_add(&m_code.emit, addr_reg, gpr.R(a), gpr.R(b));
      emit_low_dcbz_hack(addr_reg);
      common_arm64_and_imm(&m_code.emit, addr_reg, addr_reg,
                           common_arm64_logical_imm(~31, ARM64_GPR_B32));
    }
  }
  else
  {
    // RA isn't used, only RB
    if (gpr.IsImm(b))
    {
      u32 imm_addr = gpr.GetImm(b);
      skip = m_low_dcbz_hack && imm_addr >= 0x8000'0000 && imm_addr < 0x8000'8000;
      if (!skip)
        common_arm64_movi2r(&m_code.emit, addr_reg, imm_addr & ~31);
    }
    else
    {
      emit_low_dcbz_hack(gpr.R(b));
      common_arm64_and_imm(&m_code.emit, addr_reg, gpr.R(b),
                           common_arm64_logical_imm(~31, ARM64_GPR_B32));
    }
  }

  if (!skip)
  {
    u32 gprs_to_push = gpr.GetCallerSavedUsed();
    u32 fprs_to_push = fpr.GetCallerSavedUsed();
    gprs_to_push &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W1));
    if (!jo.fastmem)
      gprs_to_push &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W0));

    EmitBackpatchRoutine(BackPatchInfo::FLAG_ZERO_256, MemAccessMode::Auto, ARM64_REG_W1,
                         common_arm64_encode_reg_to_64(addr_reg), gprs_to_push, fprs_to_push);

    if (using_dcbz_hack)
      common_arm64_set_jump_target(&m_code.emit, end_dcbz_hack);
  }

  gpr.Unlock(ARM64_REG_W1, ARM64_REG_W30);
  if (!jo.fastmem)
    gpr.Unlock(ARM64_REG_W0);
}

void JitArm64::eieio(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITLoadStoreOff);

  // optimizeGatherPipe generally postpones FIFO checks to the end of the JIT block,
  // which is generally safe. However postponing FIFO writes across eieio instructions
  // is incorrect (would crash NBA2K11 strap screen if we improve our FIFO detection).
  if (jo.optimizeGatherPipe && js.fifoBytesSinceCheck > 0)
    js.mustCheckFifo = true;
}
