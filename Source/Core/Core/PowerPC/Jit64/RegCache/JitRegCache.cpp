// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/Jit64/RegCache/JitRegCache.h"

#include <algorithm>
#include <cinttypes>
#include <cmath>
#include <cstring>
#include <limits>
#include <type_traits>
#include <utility>

#include "Common/Assert.h"
#include "Common/BitUtils.h"
#include "Common/CommonTypes.h"
#include "Common/x64Emitter.h"
#include "Core/PowerPC/Jit64/Jit.h"
#include "Core/PowerPC/Jit64/RegCache/CachedReg.h"
#include "Core/PowerPC/Jit64/RegCache/FPURegCache.h"
#include "Core/PowerPC/Jit64/RegCache/GPRRegCache.h"
#include "Core/PowerPC/Jit64/RegCache/RCMode.h"

using namespace PowerPC;

RCOpArg RCOpArg::Imm32(u32 imm)
{
  return RCOpArg{imm};
}

RCOpArg RCOpArg::R(X64Reg xr)
{
  return RCOpArg{xr};
}

RCOpArg::RCOpArg() = default;

RCOpArg::RCOpArg(u32 imm) : rc(nullptr), kind(RCKind::Imm), value(imm)
{
}

RCOpArg::RCOpArg(X64Reg xr) : rc(nullptr), kind(RCKind::XReg), value(xr)
{
}

RCOpArg::RCOpArg(RegCache* rc_, preg_t preg) : rc(rc_), kind(RCKind::PReg), value(preg)
{
  rc->Lock(preg);
}

RCOpArg::~RCOpArg()
{
  Unlock();
}

RCOpArg::RCOpArg(RCOpArg&& other) noexcept : rc(other.rc), kind(other.kind), value(other.value)
{
  other.rc = nullptr;
  other.kind = RCKind::None;
}

RCOpArg& RCOpArg::operator=(RCOpArg&& other) noexcept
{
  Unlock();
  rc = other.rc;
  kind = other.kind;
  value = other.value;
  other.rc = nullptr;
  other.kind = RCKind::None;
  return *this;
}

RCOpArg::RCOpArg(RCX64Reg&& other) noexcept : rc(other.rc), kind(other.kind), value(other.value)
{
  other.rc = nullptr;
  other.kind = RCKind::None;
}

RCOpArg& RCOpArg::operator=(RCX64Reg&& other) noexcept
{
  Unlock();
  rc = other.rc;
  kind = other.kind;
  value = other.value;
  other.rc = nullptr;
  other.kind = RCKind::None;
  return *this;
}

void RCOpArg::Realize()
{
  if (kind == RCKind::PReg)
    rc->Realize(value);
}

x64_oparg_t RCOpArg::Location() const
{
  switch (kind)
  {
  case RCKind::PReg:
    ASSERT(rc->IsRealized(value));
    return rc->R(value);
  case RCKind::XReg:
    return common_x64_r(static_cast<X64Reg>(value));
  case RCKind::Imm:
    return common_x64_imm32(static_cast<u32>(value));
  default:
    ASSERT(false);
    return {};
  }
}

void RCOpArg::Unlock()
{
  switch (kind)
  {
  case RCKind::PReg:
    ASSERT(rc);
    rc->Unlock(value);
    break;
  case RCKind::XReg:
    // If rc, we got this from an RCX64Reg.
    // If !rc, we got this from RCOpArg::R.
    if (rc)
      rc->UnlockX(static_cast<X64Reg>(value));
    break;
  default:
    ASSERT(!rc);
    break;
  }

  rc = nullptr;
  kind = RCKind::None;
}

RCX64Reg::RCX64Reg() = default;

RCX64Reg::RCX64Reg(RegCache* rc_, preg_t preg) : rc(rc_), kind(RCKind::PReg), value(preg)
{
  rc->Lock(preg);
}

RCX64Reg::RCX64Reg(RegCache* rc_, X64Reg xr) : rc(rc_), kind(RCKind::XReg), value(xr)
{
  rc->LockX(xr);
}

RCX64Reg::~RCX64Reg()
{
  Unlock();
}

RCX64Reg::RCX64Reg(RCX64Reg&& other) noexcept : rc(other.rc), kind(other.kind), value(other.value)
{
  other.rc = nullptr;
  other.kind = RCKind::None;
}

RCX64Reg& RCX64Reg::operator=(RCX64Reg&& other) noexcept
{
  Unlock();
  rc = other.rc;
  kind = other.kind;
  value = other.value;
  other.rc = nullptr;
  other.kind = RCKind::None;
  return *this;
}

void RCX64Reg::Realize()
{
  if (kind == RCKind::PReg)
    rc->Realize(value);
}

RCX64Reg::operator X64Reg() const&
{
  switch (kind)
  {
  case RCKind::PReg:
    ASSERT(rc->IsRealized(value));
    return rc->RX(value);
  case RCKind::XReg:
    return static_cast<X64Reg>(value);
  default:
    ASSERT(false);
    return {};
  }
}

RCX64Reg::operator x64_oparg_t() const&
{
  return common_x64_r(RCX64Reg::operator X64Reg());
}

void RCX64Reg::Unlock()
{
  switch (kind)
  {
  case RCKind::PReg:
    ASSERT(rc);
    rc->Unlock(value);
    break;
  case RCKind::XReg:
    ASSERT(rc);
    rc->UnlockX(static_cast<X64Reg>(value));
    break;
  default:
    ASSERT(!rc);
    break;
  }

  rc = nullptr;
  kind = RCKind::None;
}

static_assert(std::is_trivially_copyable_v<PPCCachedReg> &&
              std::is_trivially_copyable_v<X64CachedReg>);

RCForkGuard::RCForkGuard(RegCache& rc_) : rc(&rc_)
{
  memcpy(m_regs, rc_.m_regs, sizeof(m_regs));
  memcpy(m_xregs, rc_.m_xregs, sizeof(m_xregs));
  DEBUG_ASSERT(!rc->IsAnyConstraintActive());
}

RCForkGuard::RCForkGuard(RCForkGuard&& other) noexcept : rc(other.rc)
{
  memcpy(m_regs, other.m_regs, sizeof(m_regs));
  memcpy(m_xregs, other.m_xregs, sizeof(m_xregs));
  other.rc = nullptr;
}

void RCForkGuard::EndFork()
{
  if (!rc)
    return;

  DEBUG_ASSERT(!rc->IsAnyConstraintActive());
  memcpy(rc->m_regs, m_regs, sizeof(m_regs));
  memcpy(rc->m_xregs, m_xregs, sizeof(m_xregs));
  rc = nullptr;
}

RegCache::RegCache(Jit64& jit, bool is_fpu)
    : m_jit{jit}, m_is_fpu{is_fpu} {}

// what the GPR or the FPU register cache does
#define RC_CALL(call)                                                                              \
  (m_is_fpu ? static_cast<FPURegCache*>(this)->call : static_cast<GPRRegCache*>(this)->call)
#define RC_CALL_CONST(call)                                                                        \
  (m_is_fpu ? static_cast<const FPURegCache*>(this)->call :                                        \
              static_cast<const GPRRegCache*>(this)->call)

      bool RegCache::IsImm(preg_t preg) const
{
  return RC_CALL_CONST(IsImm(preg));
}

u32 RegCache::Imm32(preg_t preg) const
{
  return RC_CALL_CONST(Imm32(preg));
}

s32 RegCache::SImm32(preg_t preg) const
{
  return RC_CALL_CONST(SImm32(preg));
}

x64_oparg_t RegCache::R(preg_t preg) const
{
  return RC_CALL_CONST(R(preg));
}

x64_oparg_t RegCache::GetDefaultLocation(preg_t preg) const
{
  return RC_CALL_CONST(GetDefaultLocation(preg));
}

void RegCache::StoreRegister(preg_t preg, const x64_oparg_t& new_loc,
                             IgnoreDiscardedRegisters ignore_discarded_registers)
{
  RC_CALL(StoreRegister(preg, new_loc, ignore_discarded_registers));
}

void RegCache::LoadRegister(preg_t preg, X64Reg new_loc)
{
  RC_CALL(LoadRegister(preg, new_loc));
}

void RegCache::DiscardImm(preg_t preg)
{
  RC_CALL(DiscardImm(preg));
}

const X64Reg* RegCache::GetAllocationOrder(size_t* count) const
{
  return RC_CALL_CONST(GetAllocationOrder(count));
}

u32 RegCache::GetRegUtilization() const
{
  return RC_CALL_CONST(GetRegUtilization());
}

u32 RegCache::CountRegsIn(preg_t preg, u32 lookahead) const
{
  return RC_CALL_CONST(CountRegsIn(preg, lookahead));
}

void RegCache::Start()
{
  for (size_t i = 0; i < NUM_XREGS; i++)
    m_xregs[i] = X64CachedReg{};
  for (size_t i = 0; i < 32; i++)
  {
    m_regs[i] = PPCCachedReg{GetDefaultLocation(i)};
  }
}

void RegCache::SetEmitter(x64_emitter_t* emitter)
{
  m_emitter = emitter;
}

bool RegCache::SanityCheck() const
{
  for (size_t i = 0; i < 32; i++)
  {
    if (m_regs[i].IsInHostRegister())
    {
      if (m_regs[i].IsLocked() || m_regs[i].IsRevertable())
        return false;

      X64Reg xr = m_regs[i].GetHostRegister();
      if (m_xregs[xr].IsLocked())
        return false;
      if (m_xregs[xr].Contents() != i)
        return false;
    }
  }
  return true;
}

RCOpArg RegCache::Use(preg_t preg, RCMode mode)
{
  m_constraints[preg].AddUse(mode);
  return RCOpArg{this, preg};
}

RCOpArg RegCache::UseNoImm(preg_t preg, RCMode mode)
{
  m_constraints[preg].AddUseNoImm(mode);
  return RCOpArg{this, preg};
}

RCOpArg RegCache::BindOrImm(preg_t preg, RCMode mode)
{
  m_constraints[preg].AddBindOrImm(mode);
  return RCOpArg{this, preg};
}

RCX64Reg RegCache::Bind(preg_t preg, RCMode mode)
{
  m_constraints[preg].AddBind(mode);
  return RCX64Reg{this, preg};
}

RCX64Reg RegCache::RevertableBind(preg_t preg, RCMode mode)
{
  m_constraints[preg].AddRevertableBind(mode);
  return RCX64Reg{this, preg};
}

RCX64Reg RegCache::Scratch()
{
  return Scratch(GetFreeXReg());
}

RCX64Reg RegCache::Scratch(X64Reg xr)
{
  FlushX(xr);
  return RCX64Reg{this, xr};
}

RCForkGuard RegCache::Fork()
{
  return RCForkGuard{*this};
}

void RegCache::Discard(u32 pregs)
{
  DEBUG_ASSERT_MSG(DYNA_REC, !IsAnyXRegLocked(), "Someone forgot to unlock a X64 reg");

  for (u32 left = pregs; left != 0; left &= left - 1)
  {
    const preg_t i = compat_ctz(left);
    ASSERT_MSG(DYNA_REC, !m_regs[i].IsLocked(),
               "Someone forgot to unlock PPC reg %" PRIu64 " (X64 reg %u).", (u64)i,
               std::to_underlying(RX(i)));
    ASSERT_MSG(DYNA_REC, !m_regs[i].IsRevertable(),
               "Register transaction is in progress for %" PRIu64 "!", (u64)i);

    DiscardRegister(i);
  }
}

void RegCache::Flush(u32 pregs, FlushMode mode, IgnoreDiscardedRegisters ignore_discarded_registers)
{
  DEBUG_ASSERT_MSG(DYNA_REC, !IsAnyXRegLocked(), "Someone forgot to unlock a X64 reg");

  for (u32 left = pregs; left != 0; left &= left - 1)
  {
    const preg_t i = compat_ctz(left);
    ASSERT_MSG(DYNA_REC, mode != FlushMode::Full || !m_regs[i].IsLocked(),
               "Someone forgot to unlock PPC reg %" PRIu64 " (X64 reg %u).", (u64)i,
               std::to_underlying(RX(i)));
    ASSERT_MSG(DYNA_REC, !m_regs[i].IsRevertable(),
               "Register transaction is in progress for %" PRIu64 "!", (u64)i);

    StoreFromRegister(i, mode, ignore_discarded_registers);
  }
}

void RegCache::Reset(u32 pregs)
{
  for (u32 left = pregs; left != 0; left &= left - 1)
  {
    const preg_t i = compat_ctz(left);
    ASSERT_MSG(DYNA_REC, !m_regs[i].IsInHostRegister(),
               "Attempted to reset a loaded register (did you mean to flush it?)");
    m_regs[i].SetFlushed(false);
  }
}

void RegCache::Revert()
{
  DEBUG_ASSERT(IsAllUnlocked());
  for (auto& reg : m_regs)
  {
    if (reg.IsRevertable())
      reg.SetRevert();
  }
}

void RegCache::Commit()
{
  DEBUG_ASSERT(IsAllUnlocked());
  for (auto& reg : m_regs)
  {
    if (reg.IsRevertable())
      reg.SetCommit();
  }
}

bool RegCache::IsAllUnlocked() const
{
  for (const PPCCachedReg& reg : m_regs)
  {
    if (reg.IsLocked())
      return false;
  }
  return !IsAnyXRegLocked() && !IsAnyConstraintActive();
}

void RegCache::PreloadRegisters(u32 to_preload)
{
  for (u32 left = to_preload; left != 0; left &= left - 1)
  {
    const preg_t preg = compat_ctz(left);
    if (NumFreeRegisters() < 2)
      return;
    if (!IsImm(preg))
      BindToRegister(preg, true, false);
  }
}

u32 RegCache::RegistersInUse() const
{
  u32 result = 0;
  for (size_t i = 0; i < NUM_XREGS; i++)
  {
    if (!m_xregs[i].IsFree())
      result |= COMMON_BIT(i);
  }
  return result;
}

void RegCache::FlushX(X64Reg reg)
{
  ASSERT_MSG(DYNA_REC, reg < NUM_XREGS, "Flushing non-existent reg %u", std::to_underlying(reg));
  ASSERT(!m_xregs[reg].IsLocked());
  if (!m_xregs[reg].IsFree())
  {
    StoreFromRegister(m_xregs[reg].Contents());
  }
}

void RegCache::DiscardRegister(preg_t preg)
{
  if (m_regs[preg].IsInHostRegister())
  {
    X64Reg xr = m_regs[preg].GetHostRegister();
    m_xregs[xr].Unbind();
  }

  m_regs[preg].SetDiscarded();
}

void RegCache::BindToRegister(preg_t i, bool doLoad, bool makeDirty)
{
  if (!m_regs[i].IsInHostRegister())
  {
    X64Reg xr = GetFreeXReg();

    ASSERT_MSG(DYNA_REC, !m_xregs[xr].IsLocked(), "GetFreeXReg returned locked register");
    ASSERT_MSG(DYNA_REC, !m_regs[i].IsRevertable(), "Invalid transaction state");

    m_xregs[xr].SetBoundTo(i);

    if (doLoad)
      LoadRegister(i, xr);

    for (const PPCCachedReg& r : m_regs)
    {
      ASSERT_MSG(DYNA_REC, !(r.IsInHostRegister() && r.GetHostRegister() == xr),
                 "Xreg %u already bound", std::to_underlying(xr));
    }

    m_regs[i].SetInHostRegister(xr, makeDirty);
  }
  else
  {
    // reg location must be simplereg; memory locations
    // and immediates are taken care of above.
    if (makeDirty)
      m_regs[i].SetDirty();
  }

  if (makeDirty)
    DiscardImm(i);

  ASSERT_MSG(DYNA_REC, !m_xregs[RX(i)].IsLocked(),
             "WTF, this reg (%" PRIu64 " -> %u) should have been flushed", (u64)i,
             std::to_underlying(RX(i)));
}

void RegCache::StoreFromRegister(preg_t i, FlushMode mode,
                                 IgnoreDiscardedRegisters ignore_discarded_registers)
{
  // When a transaction is in progress, allowing the store would overwrite the old value.
  ASSERT_MSG(DYNA_REC, !m_regs[i].IsRevertable(),
             "Register transaction on %" PRIu64 " is in progress!", (u64)i);

  if (!m_regs[i].IsInDefaultLocation())
    StoreRegister(i, GetDefaultLocation(i), ignore_discarded_registers);

  if (mode == FlushMode::Full && m_regs[i].IsInHostRegister())
    m_xregs[m_regs[i].GetHostRegister()].Unbind();

  m_regs[i].SetFlushed(mode != FlushMode::Full);
}

X64Reg RegCache::GetFreeXReg()
{
  size_t count;
  const X64Reg* const order = GetAllocationOrder(&count);
  for (size_t i = 0; i < count; i++)
  {
    if (m_xregs[order[i]].IsFree())
      return order[i];
  }

  // Okay, not found; run the register allocator heuristic and
  // figure out which register we should clobber.
  float min_score = std::numeric_limits<float>::max();
  X64Reg best_xreg = INVALID_REG;
  size_t best_preg = 0;
  for (size_t i = 0; i < count; i++)
  {
    const X64Reg xreg = order[i];
    const preg_t preg = m_xregs[xreg].Contents();
    if (m_xregs[xreg].IsLocked() || m_regs[preg].IsLocked())
      continue;

    const float score = ScoreRegister(xreg);
    if (score < min_score)
    {
      min_score = score;
      best_xreg = xreg;
      best_preg = preg;
    }
  }

  if (best_xreg != INVALID_REG)
  {
    StoreFromRegister(best_preg);
    return best_xreg;
  }

  // Still no dice? Die!
  ASSERT_MSG(DYNA_REC, false, "Regcache ran out of regs");
  return INVALID_REG;
}

int RegCache::NumFreeRegisters() const
{
  size_t order_count;
  const X64Reg* const order = GetAllocationOrder(&order_count);
  int count = 0;
  for (size_t i = 0; i < order_count; i++)
  {
    if (m_xregs[order[i]].IsFree())
      count++;
  }
  return count;
}

// Estimate roughly how bad it would be to de-allocate this register. Higher score
// means more bad.
float RegCache::ScoreRegister(X64Reg xreg) const
{
  preg_t preg = m_xregs[xreg].Contents();
  float score = 0;

  // If it's not dirty, we don't need a store to write it back to the register file, so
  // bias a bit against dirty registers. Testing shows that a bias of 2 seems roughly
  // right: 3 causes too many extra clobbers, while 1 saves very few clobbers relative
  // to the number of extra stores it causes.
  if (!m_regs[preg].IsInDefaultLocation())
    score += 2;

  // If the register isn't actually needed in a physical register for a later instruction,
  // writing it back to the register file isn't quite as bad.
  if (GetRegUtilization() & COMMON_BIT(preg))
  {
    // Don't look too far ahead; we don't want to have quadratic compilation times for
    // enormous block sizes!
    // This actually improves register allocation a tiny bit; I'm not sure why.
    u32 lookahead = std::min(m_jit.js.instructionsLeft, 64);
    // Count how many other registers are going to be used before we need this one again.
    u32 regs_in_count = common_popcount32(CountRegsIn(preg, lookahead));
    // Totally ad-hoc heuristic to bias based on how many other registers we'll need
    // before this one gets used again.
    score += 1 + 2 * (5 - log2f(1 + (float)regs_in_count));
  }

  return score;
}

X64Reg RegCache::RX(preg_t preg) const
{
  ASSERT_MSG(DYNA_REC, m_regs[preg].IsInHostRegister(), "Not in host register - %" PRIu64,
             (u64)preg);
  return m_regs[preg].GetHostRegister();
}

void RegCache::Lock(preg_t preg)
{
  m_regs[preg].Lock();
}

void RegCache::Unlock(preg_t preg)
{
  m_regs[preg].Unlock();
  if (!m_regs[preg].IsLocked())
  {
    // Fully unlocked, reset realization state.
    m_constraints[preg] = {};
  }
}

void RegCache::LockX(X64Reg xr)
{
  m_xregs[xr].Lock();
}

void RegCache::UnlockX(X64Reg xr)
{
  m_xregs[xr].Unlock();
}

bool RegCache::IsRealized(preg_t preg) const
{
  return m_constraints[preg].IsRealized();
}

void RegCache::Realize(preg_t preg)
{
  if (m_constraints[preg].IsRealized())
    return;

  const bool load = m_constraints[preg].ShouldLoad();
  const bool dirty = m_constraints[preg].ShouldDirty();
  const bool kill_imm = m_constraints[preg].ShouldKillImmediate();
  const bool kill_mem = m_constraints[preg].ShouldKillMemory();

  const auto do_bind = [&] {
    BindToRegister(preg, load, dirty);
    m_constraints[preg].Realized(RCConstraint::RealizedLoc::Bound);
  };

  if (m_constraints[preg].ShouldBeRevertable())
  {
    StoreFromRegister(preg, FlushMode::Undirty);
    do_bind();
    m_regs[preg].SetRevertable();
    return;
  }

  if (IsImm(preg))
  {
    if (dirty || kill_imm)
      do_bind();
    else
      m_constraints[preg].Realized(RCConstraint::RealizedLoc::Imm);
  }
  else if (!m_regs[preg].IsInHostRegister())
  {
    if (kill_mem)
      do_bind();
    else
      m_constraints[preg].Realized(RCConstraint::RealizedLoc::Mem);
  }
  else
  {
    do_bind();
  }
}

bool RegCache::IsAnyConstraintActive() const
{
  for (const RCConstraint& constraint : m_constraints)
  {
    if (constraint.IsActive())
      return true;
  }
  return false;
}

bool RegCache::IsAnyXRegLocked() const
{
  for (const X64CachedReg& xreg : m_xregs)
  {
    if (xreg.IsLocked())
      return true;
  }
  return false;
}
