// Copyright 2015 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/JitArm64/Jit.h"

#include <algorithm>

#include "Common/Arm64Emitter.h"
#include "Common/BitUtils.h"
#include "Common/CommonTypes.h"

#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/PowerPC/JitArm64/JitArm64_RegCache.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PPCTables.h"
#include "Core/PowerPC/PowerPC.h"


void JitArm64::lfXX(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITLoadStoreFloatingOff);

  u32 a = inst.RA, b = inst.RB;

  s32 offset = inst.SIMM_16;
  u32 flags = BackPatchInfo::FLAG_LOAD | BackPatchInfo::FLAG_FLOAT;
  bool update = false;
  s32 offset_reg = -1;

  switch (inst.OPCD)
  {
  case 31:
    switch (inst.SUBOP10)
    {
    case 567:  // lfsux
      flags |= BackPatchInfo::FLAG_SIZE_32;
      update = true;
      offset_reg = b;
      break;
    case 535:  // lfsx
      flags |= BackPatchInfo::FLAG_SIZE_32;
      offset_reg = b;
      break;
    case 631:  // lfdux
      flags |= BackPatchInfo::FLAG_SIZE_64;
      update = true;
      offset_reg = b;
      break;
    case 599:  // lfdx
      flags |= BackPatchInfo::FLAG_SIZE_64;
      offset_reg = b;
      break;
    }
    break;
  case 49:  // lfsu
    flags |= BackPatchInfo::FLAG_SIZE_32;
    update = true;
    break;
  case 48:  // lfs
    flags |= BackPatchInfo::FLAG_SIZE_32;
    break;
  case 51:  // lfdu
    flags |= BackPatchInfo::FLAG_SIZE_64;
    update = true;
    break;
  case 50:  // lfd
    flags |= BackPatchInfo::FLAG_SIZE_64;
    break;
  }

  u32 imm_addr = 0;
  bool is_immediate = false;

  const RegType type =
      (flags & BackPatchInfo::FLAG_SIZE_64) != 0 ? RegType::LowerPair : RegType::DuplicatedSingle;

  gpr.Lock(ARM64_REG_W1, ARM64_REG_W30);
  fpr.Lock(ARM64_REG_Q0);
  if (jo.memcheck || !jo.fastmem)
    gpr.Lock(ARM64_REG_W0);

  const ARM64Reg VD = fpr.RW(inst.FD, type, false);
  ARM64Reg addr_reg = ARM64_REG_W1;

  if (update)
  {
    // Always uses RA
    if (gpr.IsImm(a) && offset_reg == -1)
    {
      is_immediate = true;
      imm_addr = offset + gpr.GetImm(a);
    }
    else if (gpr.IsImm(a) && offset_reg != -1 && gpr.IsImm(offset_reg))
    {
      is_immediate = true;
      imm_addr = gpr.GetImm(a) + gpr.GetImm(offset_reg);
    }
    else
    {
      if (offset_reg == -1)
      {
        common_arm64_addi2r(&m_code.emit, addr_reg, gpr.R(a), offset, addr_reg);
      }
      else
      {
        common_arm64_add(&m_code.emit, addr_reg, gpr.R(offset_reg), gpr.R(a));
      }
    }
  }
  else
  {
    if (offset_reg == -1)
    {
      if (a && gpr.IsImm(a))
      {
        is_immediate = true;
        imm_addr = gpr.GetImm(a) + offset;
      }
      else if (a)
      {
        common_arm64_addi2r(&m_code.emit, addr_reg, gpr.R(a), offset, addr_reg);
      }
      else
      {
        is_immediate = true;
        imm_addr = offset;
      }
    }
    else
    {
      if (a && gpr.IsImm(a) && gpr.IsImm(offset_reg))
      {
        is_immediate = true;
        imm_addr = gpr.GetImm(a) + gpr.GetImm(offset_reg);
      }
      else if (!a && gpr.IsImm(offset_reg))
      {
        is_immediate = true;
        imm_addr = gpr.GetImm(offset_reg);
      }
      else if (a)
      {
        common_arm64_add(&m_code.emit, addr_reg, gpr.R(a), gpr.R(offset_reg));
      }
      else
      {
        common_arm64_mov(&m_code.emit, addr_reg, gpr.R(offset_reg));
      }
    }
  }

  ARM64Reg XA = common_arm64_encode_reg_to_64(addr_reg);

  if (is_immediate)
    common_arm64_movi2r(&m_code.emit, XA, imm_addr);

  const bool early_update = !jo.memcheck;
  if (update && early_update)
  {
    gpr.BindToRegister(a, false);
    common_arm64_mov(&m_code.emit, gpr.R(a), addr_reg);
  }

  u32 regs_in_use = gpr.GetCallerSavedUsed();
  u32 fprs_in_use = fpr.GetCallerSavedUsed();
  if (!update || early_update)
    regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W1));
  if (jo.memcheck || !jo.fastmem)
    regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W0));
  fprs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_Q0));
  if (!jo.memcheck)
    fprs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(VD));

  if (is_immediate &&
      mmu_is_optimizable_ram_address(&m_mmu, imm_addr, BackPatchInfo::GetFlagSize(flags)))
  {
    EmitBackpatchRoutine(flags, MemAccessMode::AlwaysFastAccess, VD, XA, regs_in_use, fprs_in_use);
  }
  else
  {
    EmitBackpatchRoutine(flags, MemAccessMode::Auto, VD, XA, regs_in_use, fprs_in_use);
  }

  const ARM64Reg VD_again = fpr.RW(inst.FD, type, true);
  ASSERT(VD == VD_again);

  if (update && !early_update)
  {
    gpr.BindToRegister(a, false);
    common_arm64_mov(&m_code.emit, gpr.R(a), addr_reg);
  }

  gpr.Unlock(ARM64_REG_W1, ARM64_REG_W30);
  fpr.Unlock(ARM64_REG_Q0);
  if (jo.memcheck || !jo.fastmem)
    gpr.Unlock(ARM64_REG_W0);
}

void JitArm64::stfXX(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITLoadStoreFloatingOff);

  u32 a = inst.RA, b = inst.RB;

  bool want_single = false;
  s32 offset = inst.SIMM_16;
  u32 flags = BackPatchInfo::FLAG_STORE | BackPatchInfo::FLAG_FLOAT;
  bool update = false;
  s32 offset_reg = -1;

  switch (inst.OPCD)
  {
  case 31:
    switch (inst.SUBOP10)
    {
    case 663:  // stfsx
      want_single = true;
      flags |= BackPatchInfo::FLAG_SIZE_32;
      offset_reg = b;
      break;
    case 695:  // stfsux
      want_single = true;
      flags |= BackPatchInfo::FLAG_SIZE_32;
      update = true;
      offset_reg = b;
      break;
    case 727:  // stfdx
      flags |= BackPatchInfo::FLAG_SIZE_64;
      offset_reg = b;
      break;
    case 759:  // stfdux
      flags |= BackPatchInfo::FLAG_SIZE_64;
      update = true;
      offset_reg = b;
      break;
    case 983:  // stfiwx
      // This instruction writes the lower 32 bits of a double. want_single must be false
      flags |= BackPatchInfo::FLAG_SIZE_32;
      offset_reg = b;
      break;
    }
    break;
  case 53:  // stfsu
    want_single = true;
    flags |= BackPatchInfo::FLAG_SIZE_32;
    update = true;
    break;
  case 52:  // stfs
    want_single = true;
    flags |= BackPatchInfo::FLAG_SIZE_32;
    break;
  case 55:  // stfdu
    flags |= BackPatchInfo::FLAG_SIZE_64;
    update = true;
    break;
  case 54:  // stfd
    flags |= BackPatchInfo::FLAG_SIZE_64;
    break;
  }

  u32 imm_addr = 0;
  bool is_immediate = false;

  fpr.Lock(ARM64_REG_Q0);

  const bool have_single = fpr.IsSingle(inst.FS, true);

  Arm64FPRCache::ScopedARM64Reg V0 =
      fpr.R(inst.FS, want_single && have_single ? RegType::LowerPairSingle : RegType::LowerPair);

  if (want_single && !have_single)
  {
    auto single_reg = fpr.GetScopedReg();
    ConvertDoubleToSingleLower(inst.FS, single_reg, V0);
    V0 = std::move(single_reg);
  }

  gpr.Lock(ARM64_REG_W1, ARM64_REG_W2, ARM64_REG_W30);
  if (!jo.fastmem)
    gpr.Lock(ARM64_REG_W0);

  ARM64Reg addr_reg = ARM64_REG_W2;

  if (update)
  {
    // Always uses RA
    if (gpr.IsImm(a) && offset_reg == -1)
    {
      is_immediate = true;
      imm_addr = offset + gpr.GetImm(a);
    }
    else if (gpr.IsImm(a) && offset_reg != -1 && gpr.IsImm(offset_reg))
    {
      is_immediate = true;
      imm_addr = gpr.GetImm(a) + gpr.GetImm(offset_reg);
    }
    else
    {
      if (offset_reg == -1)
      {
        common_arm64_addi2r(&m_code.emit, addr_reg, gpr.R(a), offset, addr_reg);
      }
      else
      {
        common_arm64_add(&m_code.emit, addr_reg, gpr.R(offset_reg), gpr.R(a));
      }
    }
  }
  else
  {
    if (offset_reg == -1)
    {
      if (a && gpr.IsImm(a))
      {
        is_immediate = true;
        imm_addr = gpr.GetImm(a) + offset;
      }
      else if (a)
      {
        common_arm64_addi2r(&m_code.emit, addr_reg, gpr.R(a), offset, addr_reg);
      }
      else
      {
        is_immediate = true;
        imm_addr = offset;
      }
    }
    else
    {
      if (a && gpr.IsImm(a) && gpr.IsImm(offset_reg))
      {
        is_immediate = true;
        imm_addr = gpr.GetImm(a) + gpr.GetImm(offset_reg);
      }
      else if (!a && gpr.IsImm(offset_reg))
      {
        is_immediate = true;
        imm_addr = gpr.GetImm(offset_reg);
      }
      else if (a)
      {
        common_arm64_add(&m_code.emit, addr_reg, gpr.R(a), gpr.R(offset_reg));
      }
      else
      {
        common_arm64_mov(&m_code.emit, addr_reg, gpr.R(offset_reg));
      }
    }
  }

  ARM64Reg XA = common_arm64_encode_reg_to_64(addr_reg);

  bool addr_reg_set = !is_immediate;
  const auto set_addr_reg_if_needed = [&] {
    if (!addr_reg_set)
      common_arm64_movi2r(&m_code.emit, XA, imm_addr);
  };

  const bool early_update = !jo.memcheck;
  if (update && early_update)
  {
    gpr.BindToRegister(a, false);
    set_addr_reg_if_needed();
    common_arm64_mov(&m_code.emit, gpr.R(a), addr_reg);
  }

  u32 regs_in_use = gpr.GetCallerSavedUsed();
  u32 fprs_in_use = fpr.GetCallerSavedUsed();
  regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W1));
  if (!update || early_update)
    regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W2));
  if (!jo.fastmem)
    regs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W0));
  fprs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_Q0));

  if (is_immediate)
  {
    if (jo.optimizeGatherPipe && mmu_is_optimizable_gather_pipe_write(&m_mmu, imm_addr))
    {
      int accessSize;
      if (flags & BackPatchInfo::FLAG_SIZE_64)
        accessSize = 64;
      else
        accessSize = 32;

      common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, ARM64_REG_X2, PPC_REG,
                       PPCSTATE_OFF(gather_pipe_ptr));

      if (flags & BackPatchInfo::FLAG_SIZE_64)
        common_arm64_fp_rev64(&m_code.emit, 8, ARM64_REG_Q0, V0);
      else if (flags & BackPatchInfo::FLAG_SIZE_32)
        common_arm64_fp_rev32(&m_code.emit, 8, ARM64_REG_D0, V0);

      common_arm64_fp_str(&m_code.emit, accessSize, ARM64_INDEX_POST,
                          accessSize == 64 ? ARM64_REG_Q0 : ARM64_REG_D0, ARM64_REG_X2,
                          accessSize >> 3);

      common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, ARM64_REG_X2, PPC_REG,
                       PPCSTATE_OFF(gather_pipe_ptr));
      js.fifoBytesSinceCheck += accessSize >> 3;
    }
    else if (mmu_is_optimizable_ram_address(&m_mmu, imm_addr, BackPatchInfo::GetFlagSize(flags)))
    {
      set_addr_reg_if_needed();
      EmitBackpatchRoutine(flags, MemAccessMode::AlwaysFastAccess, V0, XA, regs_in_use,
                           fprs_in_use);
    }
    else
    {
      set_addr_reg_if_needed();
      EmitBackpatchRoutine(flags, MemAccessMode::AlwaysSlowAccess, V0, XA, regs_in_use,
                           fprs_in_use);
    }
  }
  else
  {
    set_addr_reg_if_needed();
    EmitBackpatchRoutine(flags, MemAccessMode::Auto, V0, XA, regs_in_use, fprs_in_use);
  }

  if (update && !early_update)
  {
    gpr.BindToRegister(a, false);
    set_addr_reg_if_needed();
    common_arm64_mov(&m_code.emit, gpr.R(a), addr_reg);
  }

  gpr.Unlock(ARM64_REG_W1, ARM64_REG_W2, ARM64_REG_W30);
  fpr.Unlock(ARM64_REG_Q0);
  if (!jo.fastmem)
    gpr.Unlock(ARM64_REG_W0);
}
