// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/Jit64/RegCache/GPRRegCache.h"

#include <cinttypes>

#include "Common/x64Reg.h"
#include "Core/PowerPC/Jit64/Jit.h"
#include "Core/PowerPC/Jit64Common/Jit64PowerPCState.h"


GPRRegCache::GPRRegCache(Jit64& jit) : RegCache{jit, false}
{
}

bool GPRRegCache::IsImm(preg_t preg) const
{
  return const_prop_has(&m_jit.GetConstantPropagation(), preg);
}

u32 GPRRegCache::Imm32(preg_t preg) const
{
  ASSERT(const_prop_has(&m_jit.GetConstantPropagation(), preg));
  return const_prop_get(&m_jit.GetConstantPropagation(), preg);
}

s32 GPRRegCache::SImm32(preg_t preg) const
{
  ASSERT(const_prop_has(&m_jit.GetConstantPropagation(), preg));
  return const_prop_get(&m_jit.GetConstantPropagation(), preg);
}

x64_oparg_t GPRRegCache::R(preg_t preg) const
{
  if (m_regs[preg].IsInHostRegister())
  {
    return common_x64_r(m_regs[preg].GetHostRegister());
  }
  else if (const_prop_has(&m_jit.GetConstantPropagation(), preg))
  {
    return common_x64_imm32(const_prop_get(&m_jit.GetConstantPropagation(), preg));
  }
  else
  {
    ASSERT_MSG(DYNA_REC, m_regs[preg].IsInDefaultLocation(), "GPR %" PRIu64 " missing!", (u64)preg);
    return m_regs[preg].GetDefaultLocation();
  }
}

void GPRRegCache::StoreRegister(preg_t preg, const x64_oparg_t& new_loc,
                                IgnoreDiscardedRegisters ignore_discarded_registers)
{
  if (m_regs[preg].IsInHostRegister())
  {
    common_x64_mov(m_emitter, 32, new_loc, common_x64_r(m_regs[preg].GetHostRegister()));
  }
  else if (const_prop_has(&m_jit.GetConstantPropagation(), preg))
  {
    common_x64_mov(m_emitter, 32, new_loc,
                   common_x64_imm32(const_prop_get(&m_jit.GetConstantPropagation(), preg)));
  }
  else
  {
    ASSERT_MSG(DYNA_REC, ignore_discarded_registers != IgnoreDiscardedRegisters::No,
               "GPR %" PRIu64 " not in host register or constant propagation", (u64)preg);
  }
}

void GPRRegCache::LoadRegister(preg_t preg, X64Reg new_loc)
{
  const const_prop_t* constant_propagation = &m_jit.GetConstantPropagation();
  if (const_prop_has(constant_propagation, preg))
  {
    common_x64_mov(m_emitter, 32, common_x64_r(new_loc),
                   common_x64_imm32(const_prop_get(constant_propagation, preg)));
  }
  else
  {
    ASSERT_MSG(DYNA_REC, m_regs[preg].IsInDefaultLocation(),
               "GPR %" PRIu64 " not in default location", (u64)preg);
    common_x64_mov(m_emitter, 32, common_x64_r(new_loc), m_regs[preg].GetDefaultLocation());
  }
}

void GPRRegCache::DiscardImm(preg_t preg)
{
  const_prop_forget(&m_jit.GetConstantPropagation(), COMMON_BIT(preg));
}

x64_oparg_t GPRRegCache::GetDefaultLocation(preg_t preg) const
{
  return PPCSTATE_GPR(preg);
}

const X64Reg* GPRRegCache::GetAllocationOrder(size_t* count) const
{
  static constexpr X64Reg allocation_order[] = {
#ifdef _WIN32
      RSI, RDI, R13, R14, R15, R8,
      R9,  R10, R11, R12, RCX
#else
      R12, R13, R14, R15, RSI, RDI,
      R8,  R9,  R10, R11, RCX
#endif
  };
  *count = sizeof(allocation_order) / sizeof(allocation_order[0]);
  return allocation_order;
}

void GPRRegCache::SetImmediate32(preg_t preg, u32 imm_value, bool dirty)
{
  // "dirty" can be false to avoid redundantly flushing an immediate when
  // processing speculative constants.
  if (dirty)
    DiscardRegister(preg);
  const_prop_set(&m_jit.GetConstantPropagation(), preg, imm_value);
}

u32 GPRRegCache::GetRegUtilization() const
{
  return m_jit.js.op->gprWillBeRead | m_jit.js.op->gprWillBeWritten;
}

u32 GPRRegCache::CountRegsIn(preg_t preg, u32 lookahead) const
{
  u32 regs_used = 0;

  for (u32 i = 1; i < lookahead; i++)
  {
    u32 regs_in = m_jit.js.op[i].regsIn;
    regs_used |= regs_in;
    if (regs_in & COMMON_BIT(preg))
      return regs_used;
  }

  return regs_used;
}
