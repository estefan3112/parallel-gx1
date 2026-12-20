// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>
#include <type_traits>

#include "Common/BitSet.h"
#include "Common/x64Emitter.h"
#include "Core/PowerPC/Jit64/RegCache/CachedReg.h"

class Jit64;
enum class RCMode;

class RCOpArg;
class RCX64Reg;
class RegCache;

using preg_t = size_t;
static constexpr size_t NUM_XREGS = 16;

// What a register handle holds: nothing, a host register, an immediate or a guest register
enum class RCKind : u8
{
  None,
  XReg,
  Imm,
  PReg,
};

class RCOpArg
{
public:
  static RCOpArg Imm32(u32 imm);
  static RCOpArg R(X64Reg xr);
  RCOpArg();
  ~RCOpArg();
  RCOpArg(RCOpArg&&) noexcept;
  RCOpArg& operator=(RCOpArg&&) noexcept;

  RCOpArg(RCX64Reg&&) noexcept;
  RCOpArg& operator=(RCX64Reg&&) noexcept;

  RCOpArg(const RCOpArg&) = delete;
  RCOpArg& operator=(const RCOpArg&) = delete;

  void Realize();
  x64_oparg_t Location() const;
  operator x64_oparg_t() const& { return Location(); }
  operator x64_oparg_t() const&& = delete;
  bool IsSimpleReg() const { return common_x64_oparg_is_simple_reg(Location()); }
  bool IsSimpleReg(X64Reg reg) const { return common_x64_oparg_is_simple_reg_eq(Location(), reg); }
  X64Reg GetSimpleReg() const { return common_x64_oparg_get_simple_reg(Location()); }

  void Unlock();

  bool IsImm() const { return common_x64_oparg_is_imm(Location()); }
  s32 SImm32() const { return common_x64_oparg_simm32(Location()); }
  u32 Imm32() const { return common_x64_oparg_imm32(Location()); }
  bool IsZero() const { return IsImm() && Imm32() == 0; }

private:
  friend class RegCache;

  explicit RCOpArg(u32 imm);
  explicit RCOpArg(X64Reg xr);
  RCOpArg(RegCache* rc_, preg_t preg);

  RegCache* rc = nullptr;
  RCKind kind = RCKind::None;
  // the X64Reg, the immediate or the preg, as kind says; a preg_t, so the preg calls on rc
  // take it as one
  preg_t value = 0;
};

class RCX64Reg
{
public:
  RCX64Reg();
  ~RCX64Reg();
  RCX64Reg(RCX64Reg&&) noexcept;
  RCX64Reg& operator=(RCX64Reg&&) noexcept;

  RCX64Reg(const RCX64Reg&) = delete;
  RCX64Reg& operator=(const RCX64Reg&) = delete;

  void Realize();
  operator x64_oparg_t() const&;
  operator X64Reg() const&;
  operator x64_oparg_t() const&& = delete;
  operator X64Reg() const&& = delete;

  void Unlock();

private:
  friend class RegCache;
  friend class RCOpArg;

  RCX64Reg(RegCache* rc_, preg_t preg);
  RCX64Reg(RegCache* rc_, X64Reg xr);

  RegCache* rc = nullptr;
  RCKind kind = RCKind::None;  // never Imm
  preg_t value = 0;
};

class RCForkGuard
{
public:
  ~RCForkGuard() { EndFork(); }
  RCForkGuard(RCForkGuard&&) noexcept;

  RCForkGuard(const RCForkGuard&) = delete;
  RCForkGuard& operator=(const RCForkGuard&) = delete;
  RCForkGuard& operator=(RCForkGuard&&) = delete;

  void EndFork();

private:
  friend class RegCache;

  explicit RCForkGuard(RegCache& rc_);

  RegCache* rc;
  PPCCachedReg m_regs[32];
  X64CachedReg m_xregs[NUM_XREGS];
};

// The register cache of the general purpose registers (GPRRegCache) or of the floating point ones
// (FPURegCache), the two classes derived from this. Which one is noted when it is made, and the
// functions each defines for itself are reached from here through a branch on that, not a table
// of virtual functions; through one of the two, they are called directly.
class RegCache
{
public:
  enum class FlushMode
  {
    // All dirty registers get written back, and all registers get removed from the cache.
    Full,
    // All dirty registers get written back and get set as no longer dirty.
    // No registers are removed from the cache.
    Undirty,
  };

  enum class IgnoreDiscardedRegisters
  {
    No,
    Yes,
  };

  RegCache(Jit64& jit, bool is_fpu);
  RegCache(const RegCache&) = delete;
  RegCache& operator=(const RegCache&) = delete;

  void Start();
  void SetEmitter(x64_emitter_t* emitter);
  bool SanityCheck() const;

  template <typename... Ts>
  static void Realize(Ts&... rc)
  {
    static_assert(((std::is_same<Ts, RCOpArg>() || std::is_same<Ts, RCX64Reg>()) && ...));
    (rc.Realize(), ...);
  }

  template <typename... Ts>
  static void Unlock(Ts&... rc)
  {
    static_assert(((std::is_same<Ts, RCOpArg>() || std::is_same<Ts, RCX64Reg>()) && ...));
    (rc.Unlock(), ...);
  }

  template <typename... Args>
  bool IsImm(Args... pregs) const
  {
    static_assert(sizeof...(pregs) > 0);
    return (IsImm(preg_t(pregs)) && ...);
  }

  bool IsImm(preg_t preg) const;
  u32 Imm32(preg_t preg) const;
  s32 SImm32(preg_t preg) const;

  bool IsBound(preg_t preg) const { return m_regs[preg].IsInHostRegister(); }

  RCOpArg Use(preg_t preg, RCMode mode);
  RCOpArg UseNoImm(preg_t preg, RCMode mode);
  RCOpArg BindOrImm(preg_t preg, RCMode mode);
  RCX64Reg Bind(preg_t preg, RCMode mode);
  RCX64Reg RevertableBind(preg_t preg, RCMode mode);
  RCX64Reg Scratch();
  RCX64Reg Scratch(X64Reg xr);

  RCForkGuard Fork();
  void Discard(BitSet32 pregs);
  void Flush(BitSet32 pregs = BitSet32::AllTrue(32), FlushMode mode = FlushMode::Full,
             IgnoreDiscardedRegisters ignore_discarded_registers = IgnoreDiscardedRegisters::No);
  void Reset(BitSet32 pregs);
  void Revert();
  void Commit();

  bool IsAllUnlocked() const;

  void PreloadRegisters(BitSet32 pregs);
  BitSet32 RegistersInUse() const;

protected:
  friend class RCOpArg;
  friend class RCX64Reg;
  friend class RCForkGuard;

  ~RegCache() = default;

  x64_oparg_t GetDefaultLocation(preg_t preg) const;
  void StoreRegister(preg_t preg, const x64_oparg_t& new_loc,
                     IgnoreDiscardedRegisters ignore_discarded_registers);
  void LoadRegister(preg_t preg, X64Reg new_loc);
  void DiscardImm(preg_t preg);

  // the registers in the order they are handed out, *count of them
  const X64Reg* GetAllocationOrder(size_t* count) const;

  BitSet32 GetRegUtilization() const;
  BitSet32 CountRegsIn(preg_t preg, u32 lookahead) const;

  void FlushX(X64Reg reg);
  void DiscardRegister(preg_t preg);
  void BindToRegister(preg_t preg, bool doLoad = true, bool makeDirty = true);
  void StoreFromRegister(
      preg_t preg, FlushMode mode = FlushMode::Full,
      IgnoreDiscardedRegisters ignore_discarded_registers = IgnoreDiscardedRegisters::No);

  X64Reg GetFreeXReg();

  int NumFreeRegisters() const;
  float ScoreRegister(X64Reg xreg) const;

  x64_oparg_t R(preg_t preg) const;
  X64Reg RX(preg_t preg) const;

  void Lock(preg_t preg);
  void Unlock(preg_t preg);
  void LockX(X64Reg xr);
  void UnlockX(X64Reg xr);
  bool IsRealized(preg_t preg) const;
  void Realize(preg_t preg);

  bool IsAnyConstraintActive() const;
  bool IsAnyXRegLocked() const;

  Jit64& m_jit;
  const bool m_is_fpu;
  PPCCachedReg m_regs[32];
  X64CachedReg m_xregs[NUM_XREGS];
  RCConstraint m_constraints[32];
  x64_emitter_t* m_emitter = nullptr;
};
