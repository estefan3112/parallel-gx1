// Copyright 2015 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/JitArm64/Jit.h"

#include "Common/Arm64Emitter.h"
#include "Common/BitUtils.h"
#include "Common/CommonTypes.h"
#include "Common/StringUtil.h"

#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/PowerPC/Gekko.h"
#include "Core/PowerPC/JitArm64/JitArm64_RegCache.h"
#include "Core/PowerPC/PPCTables.h"
#include "Core/PowerPC/PowerPC.h"


void JitArm64::psq_lXX(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITLoadStorePairedOff);

  // If fastmem is enabled, the asm routines assume address translation is on.
  FALLBACK_IF(!js.assumeNoPairedQuantize && jo.fastmem &&
              !(m_ppc_state->feature_flags & FEATURE_FLAG_MSR_DR));

  // X30 is LR
  // X0 is a temporary
  // X1 is the address
  // X2 is the scale
  // Q0 is the return register
  // Q1 is a temporary
  const s32 offset = inst.SIMM_12;
  const bool indexed = inst.OPCD == 4;
  const bool update = inst.OPCD == 57 || (inst.OPCD == 4 && !!(inst.SUBOP6 & 32));
  const int i = indexed ? inst.Ix : inst.I;
  const int w = indexed ? inst.Wx : inst.W;

  gpr.Lock(ARM64_REG_W1, ARM64_REG_W30);
  fpr.Lock(ARM64_REG_Q0);
  if (!js.assumeNoPairedQuantize)
  {
    gpr.Lock(ARM64_REG_W0, ARM64_REG_W2, ARM64_REG_W3);
    fpr.Lock(ARM64_REG_Q1);
  }
  else if (jo.memcheck || !jo.fastmem)
  {
    gpr.Lock(ARM64_REG_W0);
  }

  constexpr ARM64Reg type_reg = ARM64_REG_W0;
  constexpr ARM64Reg addr_reg = ARM64_REG_W1;
  constexpr ARM64Reg scale_reg = ARM64_REG_W2;
  ARM64Reg VS = fpr.RW(inst.RS, RegType::Single, false);

  if (inst.RA || update)  // Always uses the register on update
  {
    if (indexed)
      common_arm64_add(&m_code.emit, addr_reg, gpr.R(inst.RA), gpr.R(inst.RB));
    else
      common_arm64_addi2r(&m_code.emit, addr_reg, gpr.R(inst.RA), offset, addr_reg);
  }
  else
  {
    if (indexed)
      common_arm64_mov(&m_code.emit, addr_reg, gpr.R(inst.RB));
    else
      common_arm64_movi2r(&m_code.emit, addr_reg, (u32)offset);
  }

  const bool early_update = !jo.memcheck;
  if (update && early_update)
  {
    gpr.BindToRegister(inst.RA, false);
    common_arm64_mov(&m_code.emit, gpr.R(inst.RA), addr_reg);
  }

  if (js.assumeNoPairedQuantize)
  {
    u32 gprs_in_use = gpr.GetCallerSavedUsed();
    u32 fprs_in_use = fpr.GetCallerSavedUsed();

    // Wipe the registers we are using as temporaries
    if (!update || early_update)
      gprs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W1));
    if (jo.memcheck || !jo.fastmem)
      gprs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W0));
    fprs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_Q0));
    if (!jo.memcheck)
      fprs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(VS));

    u32 flags = BackPatchInfo::FLAG_LOAD | BackPatchInfo::FLAG_FLOAT | BackPatchInfo::FLAG_SIZE_32;
    if (!w)
      flags |= BackPatchInfo::FLAG_PAIR;

    EmitBackpatchRoutine(flags, MemAccessMode::Auto, VS, common_arm64_encode_reg_to_64(addr_reg),
                         gprs_in_use, fprs_in_use);
  }
  else
  {
    common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, scale_reg, PPC_REG,
                     PPCSTATE_OFF_SPR(SPR_GQR0 + i));

    FlushPPCStateBeforeSlowAccess(ARM64_REG_W30);

    common_arm64_ubfm(&m_code.emit, type_reg, scale_reg, 16, 18);   // Type
    common_arm64_ubfm(&m_code.emit, scale_reg, scale_reg, 24, 29);  // Scale

    common_arm64_movp2r(&m_code.emit, ARM64_REG_X30,
                        w ? single_load_quantized : paired_load_quantized);
    common_arm64_ldr_reg(&m_code.emit, common_arm64_encode_reg_to_64(type_reg), ARM64_REG_X30,
                         common_arm64_arith_option(common_arm64_encode_reg_to_64(type_reg), true));
    common_arm64_blr(&m_code.emit, common_arm64_encode_reg_to_64(type_reg));

    WriteConditionalExceptionExit(EXCEPTION_DSI, ARM64_REG_W30, ARM64_REG_Q1);

    common_arm64_fp_orr(&m_code.emit, common_arm64_encode_reg_to_double(VS), ARM64_REG_D0,
                        ARM64_REG_D0);
  }

  if (w)
  {
    common_arm64_fp_fmov_imm(&m_code.emit, ARM64_REG_S0, 0x70);  // 1.0 as a Single
    common_arm64_fp_ins_elem(&m_code.emit, 32, VS, 1, ARM64_REG_Q0, 0);
  }

  const ARM64Reg VS_again = fpr.RW(inst.RS, RegType::Single, true);
  ASSERT(VS == VS_again);

  if (update && !early_update)
  {
    gpr.BindToRegister(inst.RA, false);
    common_arm64_mov(&m_code.emit, gpr.R(inst.RA), addr_reg);
  }

  gpr.Unlock(ARM64_REG_W1, ARM64_REG_W30);
  fpr.Unlock(ARM64_REG_Q0);
  if (!js.assumeNoPairedQuantize)
  {
    gpr.Unlock(ARM64_REG_W0, ARM64_REG_W2, ARM64_REG_W3);
    fpr.Unlock(ARM64_REG_Q1);
  }
  else if (jo.memcheck || !jo.fastmem)
  {
    gpr.Unlock(ARM64_REG_W0);
  }
}

void JitArm64::psq_stXX(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITLoadStorePairedOff);

  // If fastmem is enabled, the asm routines assume address translation is on.
  FALLBACK_IF(!js.assumeNoPairedQuantize && jo.fastmem &&
              !(m_ppc_state->feature_flags & FEATURE_FLAG_MSR_DR));

  // X30 is LR
  // X0 is a temporary
  // X1 is the scale
  // X2 is the address
  // Q0 is the store register

  const s32 offset = inst.SIMM_12;
  const bool indexed = inst.OPCD == 4;
  const bool update = inst.OPCD == 61 || (inst.OPCD == 4 && !!(inst.SUBOP6 & 32));
  const int i = indexed ? inst.Ix : inst.I;
  const int w = indexed ? inst.Wx : inst.W;

  fpr.Lock(ARM64_REG_Q0);
  if (!js.assumeNoPairedQuantize)
    fpr.Lock(ARM64_REG_Q1);

  const bool have_single = fpr.IsSingle(inst.RS);

  Arm64FPRCache::ScopedARM64Reg VS =
      fpr.R(inst.RS, have_single ? RegType::Single : RegType::Register);

  if (js.assumeNoPairedQuantize)
  {
    if (!have_single)
    {
      auto single_reg = fpr.GetScopedReg();

      if (w)
        common_arm64_fp_fcvt(&m_code.emit, 32, 64, common_arm64_encode_reg_to_double(single_reg),
                             common_arm64_encode_reg_to_double(VS));
      else
        common_arm64_fp_fcvtn(&m_code.emit, 32, common_arm64_encode_reg_to_double(single_reg),
                              common_arm64_encode_reg_to_double(VS));

      VS = std::move(single_reg);
    }
  }
  else
  {
    if (have_single)
    {
      common_arm64_fp_orr(&m_code.emit, ARM64_REG_D0, VS, VS);
    }
    else
    {
      if (w)
        common_arm64_fp_fcvt(&m_code.emit, 32, 64, ARM64_REG_D0, VS);
      else
        common_arm64_fp_fcvtn(&m_code.emit, 32, ARM64_REG_D0, VS);
    }
  }

  gpr.Lock(ARM64_REG_W1, ARM64_REG_W2, ARM64_REG_W30);
  if (!js.assumeNoPairedQuantize || !jo.fastmem)
    gpr.Lock(ARM64_REG_W0);
  if (!js.assumeNoPairedQuantize && !jo.fastmem)
    gpr.Lock(ARM64_REG_W3);

  constexpr ARM64Reg type_reg = ARM64_REG_W0;
  constexpr ARM64Reg scale_reg = ARM64_REG_W1;
  constexpr ARM64Reg addr_reg = ARM64_REG_W2;

  if (inst.RA || update)  // Always uses the register on update
  {
    if (indexed)
      common_arm64_add(&m_code.emit, addr_reg, gpr.R(inst.RA), gpr.R(inst.RB));
    else
      common_arm64_addi2r(&m_code.emit, addr_reg, gpr.R(inst.RA), offset, addr_reg);
  }
  else
  {
    if (indexed)
      common_arm64_mov(&m_code.emit, addr_reg, gpr.R(inst.RB));
    else
      common_arm64_movi2r(&m_code.emit, addr_reg, (u32)offset);
  }

  const bool early_update = !jo.memcheck;
  if (update && early_update)
  {
    gpr.BindToRegister(inst.RA, false);
    common_arm64_mov(&m_code.emit, gpr.R(inst.RA), addr_reg);
  }

  if (js.assumeNoPairedQuantize)
  {
    u32 gprs_in_use = gpr.GetCallerSavedUsed();
    u32 fprs_in_use = fpr.GetCallerSavedUsed();

    // Wipe the registers we are using as temporaries
    gprs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W1));
    if (!update || early_update)
      gprs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W2));
    if (!jo.fastmem)
      gprs_in_use &= ~COMMON_BIT(common_arm64_decode_reg(ARM64_REG_W0));

    u32 flags = BackPatchInfo::FLAG_STORE | BackPatchInfo::FLAG_FLOAT | BackPatchInfo::FLAG_SIZE_32;
    if (!w)
      flags |= BackPatchInfo::FLAG_PAIR;

    EmitBackpatchRoutine(flags, MemAccessMode::Auto, VS, common_arm64_encode_reg_to_64(addr_reg),
                         gprs_in_use, fprs_in_use);
  }
  else
  {
    common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, scale_reg, PPC_REG,
                     PPCSTATE_OFF_SPR(SPR_GQR0 + i));

    FlushPPCStateBeforeSlowAccess(ARM64_REG_W30);

    common_arm64_ubfm(&m_code.emit, type_reg, scale_reg, 0, 2);    // Type
    common_arm64_ubfm(&m_code.emit, scale_reg, scale_reg, 8, 13);  // Scale

    common_arm64_movp2r(&m_code.emit, ARM64_REG_X30,
                        w ? single_store_quantized : paired_store_quantized);
    common_arm64_ldr_reg(&m_code.emit, common_arm64_encode_reg_to_64(type_reg), ARM64_REG_X30,
                         common_arm64_arith_option(common_arm64_encode_reg_to_64(type_reg), true));
    common_arm64_blr(&m_code.emit, common_arm64_encode_reg_to_64(type_reg));

    WriteConditionalExceptionExit(EXCEPTION_DSI, ARM64_REG_W30, ARM64_REG_Q1);
  }

  if (update && !early_update)
  {
    gpr.BindToRegister(inst.RA, false);
    common_arm64_mov(&m_code.emit, gpr.R(inst.RA), addr_reg);
  }

  gpr.Unlock(ARM64_REG_W1, ARM64_REG_W2, ARM64_REG_W30);
  fpr.Unlock(ARM64_REG_Q0);
  if (!js.assumeNoPairedQuantize || !jo.fastmem)
    gpr.Unlock(ARM64_REG_W0);
  if (!js.assumeNoPairedQuantize && !jo.fastmem)
    gpr.Unlock(ARM64_REG_W3);
  if (!js.assumeNoPairedQuantize)
    fpr.Unlock(ARM64_REG_Q1);
}
