// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/Jit64/Jit.h"

#include "Common/BitUtils.h"
#include "Common/CommonTypes.h"
#include "Common/x64Emitter.h"
#include "Core/PowerPC/Jit64/RegCache/JitRegCache.h"
#include "Core/PowerPC/Jit64Common/Jit64Constants.h"


// TODO: Add peephole optimizations for multiple consecutive lfd/lfs/stfd/stfs since they are so
// common,
// and pshufb could help a lot.

void Jit64::lfXXX(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITLoadStoreFloatingOff);
  bool indexed = inst.OPCD == 31;
  bool update = indexed ? !!(inst.SUBOP10 & 0x20) : !!(inst.OPCD & 1);
  bool single = indexed ? !(inst.SUBOP10 & 0x40) : !(inst.OPCD & 2);
  update &= indexed || (inst.SIMM_16 != 0);

  int d = inst.RD;
  int a = inst.RA;
  int b = inst.RB;

  FALLBACK_IF(!indexed && !a);

  s32 offset = 0;
  RCOpArg addr = gpr.Bind(a, update ? RCMode::ReadWrite : RCMode::Read);
  RegCache::Realize(addr);

  if (update && jo.memcheck)
  {
    common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH2), addr);
    addr = RCOpArg::R(RSCRATCH2);
  }
  if (indexed)
  {
    RCOpArg Rb = gpr.Use(b, RCMode::Read);
    RegCache::Realize(Rb);
    if (update)
    {
      common_x64_add(&m_code.emit, 32, addr, Rb);
    }
    else
    {
      common_x64_mov_sum(&m_code.emit, 32, RSCRATCH2, a ? addr.Location() : common_x64_imm32(0),
                         Rb);
      addr = RCOpArg::R(RSCRATCH2);
    }
  }
  else
  {
    if (update)
      common_x64_add(&m_code.emit, 32, addr, common_x64_imm32((s32)(s16)inst.SIMM_16));
    else
      offset = (s16)inst.SIMM_16;
  }

  RCMode Rd_mode = !single ? RCMode::ReadWrite : RCMode::Write;
  RCX64Reg Rd = jo.memcheck && single ? fpr.RevertableBind(d, Rd_mode) : fpr.Bind(d, Rd_mode);
  RegCache::Realize(Rd);
  u32 registersInUse = CallerSavedRegistersInUse();
  if (update && jo.memcheck)
    registersInUse |= COMMON_BIT(RSCRATCH2);
  jit64_safe_load_to_reg(this, RSCRATCH, addr, single ? 32 : 64, offset, registersInUse, false, 0);

  if (single)
  {
    jit64_convert_single_to_double(this, Rd, RSCRATCH, true);
  }
  else
  {
    common_x64_movq_xmm_rm(&m_code.emit, XMM0, common_x64_r(RSCRATCH));
    common_x64_movsd_rm(&m_code.emit, Rd, common_x64_r(XMM0));
  }
  if (update && jo.memcheck)
  {
    RCX64Reg Ra = gpr.Bind(a, RCMode::Write);
    RegCache::Realize(Ra);
    common_x64_mov(&m_code.emit, 32, Ra, addr);
  }
}

void Jit64::stfXXX(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITLoadStoreFloatingOff);
  bool indexed = inst.OPCD == 31;
  bool update = indexed ? !!(inst.SUBOP10 & 0x20) : !!(inst.OPCD & 1);
  bool single = indexed ? !(inst.SUBOP10 & 0x40) : !(inst.OPCD & 2);
  update &= indexed || (inst.SIMM_16 != 0);

  int s = inst.RS;
  int a = inst.RA;
  int b = inst.RB;
  s32 imm = (s16)inst.SIMM_16;
  int accessSize = single ? 32 : 64;

  FALLBACK_IF(update && jo.memcheck && indexed && a == b);

  if (single)
  {
    if ((js.fpr_is_store_safe & COMMON_BIT(s)) && (js.op->fprIsSingle & COMMON_BIT(s)))
    {
      RCOpArg Rs = fpr.Use(s, RCMode::Read);
      RegCache::Realize(Rs);
      common_x64_cvtsd2ss(&m_code.emit, XMM0, Rs);
      common_x64_movd_xmm_mr(&m_code.emit, common_x64_r(RSCRATCH), XMM0);
    }
    else
    {
      RCX64Reg Rs = fpr.Bind(s, RCMode::Read);
      RegCache::Realize(Rs);
      common_x64_movapd_rm(&m_code.emit, XMM0, Rs);
      common_x64_call(&m_code.emit, routines->cdts);
    }
  }
  else
  {
    RCOpArg Rs = fpr.Use(s, RCMode::Read);
    RegCache::Realize(Rs);
    if (Rs.IsSimpleReg())
      common_x64_movq_xmm_mr(&m_code.emit, common_x64_r(RSCRATCH), Rs.GetSimpleReg());
    else
      common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH), Rs);
  }

  if (!indexed && (!a || gpr.IsImm(a)))
  {
    u32 addr = (a ? gpr.Imm32(a) : 0) + imm;
    bool exception = jit64_write_to_const_address(this, accessSize, common_x64_r(RSCRATCH), addr,
                                                  CallerSavedRegistersInUse(), update);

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
    return;
  }

  s32 offset = 0;
  RCOpArg Ra = update ? gpr.Bind(a, RCMode::ReadWrite) : gpr.Use(a, RCMode::Read);
  RegCache::Realize(Ra);
  if (indexed)
  {
    RCOpArg Rb = gpr.Use(b, RCMode::Read);
    RegCache::Realize(Rb);
    common_x64_mov_sum(&m_code.emit, 32, RSCRATCH2, a ? Ra.Location() : common_x64_imm32(0), Rb);
  }
  else
  {
    if (update)
    {
      common_x64_mov_sum(&m_code.emit, 32, RSCRATCH2, Ra, common_x64_imm32(imm));
    }
    else
    {
      offset = imm;
      common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH2), Ra);
    }
  }

  u32 registersInUse = CallerSavedRegistersInUse();
  // We need to save the (usually scratch) address register for the update.
  if (update)
    registersInUse |= COMMON_BIT(RSCRATCH2);

  jit64_safe_write_reg_to_reg(this, common_x64_r(RSCRATCH), RSCRATCH2, accessSize, offset,
                              registersInUse, 0);

  if (update)
    common_x64_mov(&m_code.emit, 32, Ra, common_x64_r(RSCRATCH2));
}

// This one is a little bit weird; it stores the low 32 bits of a double without converting it
void Jit64::stfiwx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITLoadStoreFloatingOff);

  int s = inst.RS;
  int a = inst.RA;
  int b = inst.RB;

  RCOpArg Ra = a ? gpr.Use(a, RCMode::Read) : RCOpArg::Imm32(0);
  RCOpArg Rb = gpr.Use(b, RCMode::Read);
  RCOpArg Rs = fpr.Use(s, RCMode::Read);
  RegCache::Realize(Ra, Rb, Rs);

  common_x64_mov_sum(&m_code.emit, 32, RSCRATCH2, Ra, Rb);

  if (Rs.IsSimpleReg())
    common_x64_movd_xmm_mr(&m_code.emit, common_x64_r(RSCRATCH), Rs.GetSimpleReg());
  else
    common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), Rs);
  jit64_safe_write_reg_to_reg(this, common_x64_r(RSCRATCH), RSCRATCH2, 32, 0,
                              CallerSavedRegistersInUse(), 0);
}
