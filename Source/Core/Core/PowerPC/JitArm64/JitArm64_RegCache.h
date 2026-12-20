// Copyright 2014 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>
#include <memory>
#include <type_traits>
#include <vector>

#include "Common/Arm64Emitter.h"
#include "Common/CommonTypes.h"
#include "Core/PowerPC/Gekko.h"
#include "Core/PowerPC/PPCAnalyst.h"
#include "Core/PowerPC/PowerPC.h"

class JitArm64;

// Dedicated host registers

// memory base register
constexpr ARM64Reg MEM_REG = ARM64_REG_X28;
// ppcState pointer
constexpr ARM64Reg PPC_REG = ARM64_REG_X29;
// PC register when calling the dispatcher
constexpr ARM64Reg DISPATCHER_PC = ARM64_REG_W26;

#ifdef __GNUC__
#define PPCSTATE_OFF(elem)                                                                         \
  ([]() consteval {                                                                                \
    _Pragma("GCC diagnostic push")                                                                 \
        _Pragma("GCC diagnostic ignored \"-Winvalid-offsetof\"") return offsetof(                  \
            PowerPC::PowerPCState, elem);                                                          \
    _Pragma("GCC diagnostic pop")                                                                  \
  }())
#else
#define PPCSTATE_OFF(elem) (offsetof(PowerPC::PowerPCState, elem))
#endif

#define PPCSTATE_OFF_ARRAY(elem, i)                                                                \
  (PPCSTATE_OFF(elem[0]) + sizeof(PowerPC::PowerPCState::elem[0]) * (i))

#define PPCSTATE_OFF_GPR(i) PPCSTATE_OFF_ARRAY(gpr, i)
#define PPCSTATE_OFF_CR(i) PPCSTATE_OFF_ARRAY(cr.fields, i)
#define PPCSTATE_OFF_SR(i) PPCSTATE_OFF_ARRAY(sr, i)
#define PPCSTATE_OFF_SPR(i) PPCSTATE_OFF_ARRAY(spr, i)

static_assert(std::is_same_v<decltype(PowerPC::PowerPCState::ps[0]), PowerPC::PairedSingle&>);
#define PPCSTATE_OFF_PS0(i) (PPCSTATE_OFF_ARRAY(ps, i) + offsetof(PowerPC::PairedSingle, ps0))
#define PPCSTATE_OFF_PS1(i) (PPCSTATE_OFF_ARRAY(ps, i) + offsetof(PowerPC::PairedSingle, ps1))

// Some asserts to make sure we will be able to load everything
static_assert(PPCSTATE_OFF_SPR(1023) <= 16380, "LDR(32bit) can't reach the last SPR");
static_assert((PPCSTATE_OFF_PS0(0) % 8) == 0, "LDR(64bit VFP) requires FPRs to be 8 byte aligned");
static_assert(PPCSTATE_OFF(xer_ca) < 4096, "STRB can't store xer_ca!");
static_assert(PPCSTATE_OFF(xer_so_ov) < 4096, "STRB can't store xer_so_ov!");

enum class RegType
{
  Register,          // PS0 and PS1, each 64-bit
  LowerPair,         // PS0 only, 64-bit
  Duplicated,        // PS0 and PS1 are identical, host register only stores one lane (64-bit)
  Single,            // PS0 and PS1, each 32-bit
  LowerPairSingle,   // PS0 only, 32-bit
  DuplicatedSingle,  // PS0 and PS1 are identical, host register only stores one lane (32-bit)
};

enum class FlushMode
{
  // All dirty registers get written back, and all registers get removed from the cache.
  Full,
  // All dirty registers get written back, but the state of the cache is untouched.
  // The host registers may get clobbered. This is intended for use when doing a block exit
  // after a conditional branch.
  MaintainState,
  // Most dirty registers get written back and get set as no longer dirty.
  // No registers are removed from the cache.
  Undirty,
};

enum class IgnoreDiscardedRegisters
{
  No,
  Yes,
};

class OpArg
{
public:
  OpArg() = default;

  RegType GetFPRType() const { return m_fpr_type; }
  ARM64Reg GetReg() const { return m_reg; }
  void Load(ARM64Reg reg, RegType format = RegType::Register)
  {
    m_reg = reg;
    m_fpr_type = format;
    m_in_host_register = true;
  }
  void Discard()
  {
    // Invalidate any previous information
    m_reg = ARM64_REG_INVALID_REG;
    m_fpr_type = RegType::Register;
    m_in_ppc_state = false;
    m_in_host_register = false;

    // Arbitrarily large value that won't roll over on a lot of increments
    m_last_used = 0xFFFF;
  }
  void Flush()
  {
    // Invalidate any previous information
    m_reg = ARM64_REG_INVALID_REG;
    m_fpr_type = RegType::Register;
    m_in_ppc_state = true;
    m_in_host_register = false;

    // Arbitrarily large value that won't roll over on a lot of increments
    m_last_used = 0xFFFF;
  }

  u32 GetLastUsed() const { return m_last_used; }
  void ResetLastUsed() { m_last_used = 0; }
  void IncrementLastUsed() { ++m_last_used; }
  void SetDirty(bool dirty) { m_in_ppc_state = !dirty; }
  bool IsInPPCState() const { return m_in_ppc_state; }
  bool IsInHostRegister() const { return m_in_host_register; }

private:
  ARM64Reg m_reg = ARM64_REG_INVALID_REG;                      // host register we are in
  RegType m_fpr_type = RegType::Register;                      // for FPRs only

  u32 m_last_used = 0;

  bool m_in_ppc_state = true;
  bool m_in_host_register = false;
};

class HostReg
{
public:
  HostReg() = default;
  HostReg(ARM64Reg reg) : m_reg(reg) {}

  bool IsLocked() const { return m_locked; }
  void Lock() { m_locked = true; }
  void Unlock() { m_locked = false; }
  ARM64Reg GetReg() const { return m_reg; }

private:
  ARM64Reg m_reg = ARM64_REG_INVALID_REG;
  bool m_locked = false;
};

// The register cache of the general purpose registers (Arm64GPRCache) or of the floating point
// ones (Arm64FPRCache), the two classes derived from this. Which one is noted when it is made,
// and what each does for itself is reached from here through a branch on that.
class Arm64RegCache
{
public:
  Arm64RegCache(size_t guest_reg_count, bool is_fpr)
      : m_is_fpr(is_fpr), m_num_guest_registers(static_cast<u32>(guest_reg_count))
  {
  }
  Arm64RegCache(const Arm64RegCache&) = delete;
  Arm64RegCache& operator=(const Arm64RegCache&) = delete;

  void Init(JitArm64* jit);

  // the GPR cache's; the FPR cache has nothing to do
  void Start(PPCAnalyst::BlockRegStats& stats);
  void DiscardRegisters(BitSet32 regs);
  void ResetRegisters(BitSet32 regs);
  // Flushes the register cache in different ways depending on the mode.
  // A temporary register must be supplied when flushing GPRs with FlushMode::MaintainState,
  // but in other cases it can be set to ARM64_REG_INVALID_REG when convenient for the caller.
  void Flush(FlushMode mode, ARM64Reg tmp_reg, IgnoreDiscardedRegisters ignore_discarded_registers);

  BitSet32 GetCallerSavedUsed() const;

  // Returns a temporary register for use
  // Requires unlocking after done
  ARM64Reg GetReg();

  class ScopedARM64Reg
  {
  public:
    inline ScopedARM64Reg() = default;
    ScopedARM64Reg(const ScopedARM64Reg&) = delete;
    explicit inline ScopedARM64Reg(Arm64RegCache& cache) : m_reg(cache.GetReg()), m_gpr(&cache) {}
    inline ScopedARM64Reg(ARM64Reg reg) : m_reg(reg) {}
    inline ScopedARM64Reg(ScopedARM64Reg&& scoped_reg) { *this = std::move(scoped_reg); }
    inline ~ScopedARM64Reg() { Unlock(); }

    inline ScopedARM64Reg& operator=(const ScopedARM64Reg&) = delete;
    inline ScopedARM64Reg& operator=(ARM64Reg reg)
    {
      Unlock();
      m_reg = reg;
      return *this;
    }
    inline ScopedARM64Reg& operator=(ScopedARM64Reg&& scoped_reg)
    {
      // Taking ownership of an existing scoped register, no need to release.
      m_reg = scoped_reg.m_reg;
      m_gpr = scoped_reg.m_gpr;
      scoped_reg.Invalidate();
      return *this;
    }

    inline ARM64Reg GetReg() const { return m_reg; }
    inline operator ARM64Reg() const { return GetReg(); }
    inline void Unlock()
    {
      // Only unlock the register if GPR is set.
      if (m_gpr != nullptr)
      {
        m_gpr->Unlock(m_reg);
      }
      Invalidate();
    }

  private:
    inline void Invalidate()
    {
      m_reg = ARM64_REG_INVALID_REG;
      m_gpr = nullptr;
    }

    ARM64Reg m_reg = ARM64_REG_INVALID_REG;
    Arm64RegCache* m_gpr = nullptr;
  };

  // Returns a temporary register
  // Unlocking is implicitly handled through RAII
  inline ScopedARM64Reg GetScopedReg() { return ScopedARM64Reg(*this); }

  void UpdateLastUsed(BitSet32 regs_used);

  // Get available host registers
  u32 GetUnlockedRegisterCount() const;

  // Locks a register so a cache cannot use it
  // Useful for function calls
  template <typename T = ARM64Reg, typename... Args> void Lock(Args... args)
  {
    for (T reg : {args...})
    {
      FlushByHost(reg);
      LockRegister(reg);
    }
  }

  // Unlocks a locked register
  // Unlocks registers locked with both GetReg and LockRegister
  template <typename T = ARM64Reg, typename... Args> void Unlock(Args... args)
  {
    for (T reg : {args...})
    {
      FlushByHost(reg);
      UnlockRegister(reg);
    }
  }

protected:

  // Get the order of the host registers
  void GetAllocationOrder();

  // Flushes the most stale register
  void FlushMostStaleRegister();

  // Lock a register
  // The entry of host_reg, null when the cache does not hand it out
  HostReg* FindHostReg(ARM64Reg host_reg);
  void LockRegister(ARM64Reg host_reg);

  // Unlock a register
  void UnlockRegister(ARM64Reg host_reg);

  // Flushes a guest register by host provided
  void FlushByHost(ARM64Reg host_reg, ARM64Reg tmp_reg = ARM64_REG_INVALID_REG);

  void DiscardRegister(size_t preg);
  void FlushRegister(size_t preg, FlushMode mode, ARM64Reg tmp_reg);

  void IncrementAllUsed()
  {
    for (u32 i = 0; i < m_num_guest_registers; i++)
      m_guest_registers[i].IncrementLastUsed();
  }

  JitArm64* m_jit = nullptr;

  // whether this is the FPR cache, else the GPR one
  const bool m_is_fpr;

  // Code emitter
  arm64_emitter_t* m_emit = nullptr;

  // Float emitter
  // made by Init, deleted with the cache

  // Host side registers that hold the host registers in order of use, the first
  // m_num_host_registers of them
  HostReg m_host_registers[32];
  u32 m_num_host_registers = 0;

  // Our guest GPRs, the first m_num_guest_registers of them
  // PowerPC has 32 GPRs and 8 CRs
  // PowerPC also has 32 paired FPRs
  OpArg m_guest_registers[40];
  const u32 m_num_guest_registers;

  // Register stats for the current block
  PPCAnalyst::BlockRegStats* m_reg_stats = nullptr;
};

class Arm64GPRCache final : public Arm64RegCache
{
public:
  Arm64GPRCache();

  void Start(PPCAnalyst::BlockRegStats& stats);

  // Flushes the register cache in different ways depending on the mode.
  // A temporary register must be supplied when flushing GPRs with FlushMode::MaintainState,
  // but in other cases it can be set to ARM64_REG_INVALID_REG when convenient for the caller.
  void Flush(FlushMode mode, ARM64Reg tmp_reg,
             IgnoreDiscardedRegisters ignore_discarded_registers = IgnoreDiscardedRegisters::No);

  // Returns a guest GPR inside of a host register.
  // Will dump an immediate to the host register as well.
  ARM64Reg R(size_t preg) { return BindForRead(GUEST_GPR_OFFSET + preg); }

  // Returns a guest CR inside of a host register.
  ARM64Reg CR(size_t preg) { return BindForRead(GUEST_CR_OFFSET + preg); }

  // Set a register to an immediate. Only valid for guest GPRs.
  void SetImmediate(size_t preg, u32 imm, bool dirty = true)
  {
    SetImmediateInternal(GUEST_GPR_OFFSET + preg, imm, dirty);
  }

  // Returns whether a register is set as an immediate. Only valid for guest GPRs.
  bool IsImm(size_t preg) const;

  // Gets the immediate that a register is set to. Only valid for guest GPRs.
  u32 GetImm(size_t preg) const;

  bool IsImm(size_t preg, u32 imm) const { return IsImm(preg) && GetImm(preg) == imm; }

  // Binds a guest GPR to a host register, optionally loading its value.
  //
  // preg: The guest register index.
  // will_read: Whether the caller intends to read from the register.
  // will_write: Whether the caller intends to write to the register.
  //
  // Normally, you should call this function if you intend to write to a register, and shouldn't
  // call this function if you don't intend to write to a register. There is however one situation
  // where calling this function with will_write = false is a useful trick: When emulating a memory
  // load that might have to be rolled back.
  //
  // By calling this function with will_write = false before performing the load, this function
  // guarantees that the guest register will be marked as dirty (needing to be written back to
  // ppcState) only if the guest register previously contained a value that needs to be written back
  // to ppcState. This trick prevents the following problem that otherwise would happen:
  //
  // 1. The caller calls this function with will_read = false and will_write = true.
  // 2. The guest register didn't have a host register allocated, so this function allocates one.
  // 3. This function does *not* write anything to the host register, since will_read was false.
  // 4. The caller emits code for the load.
  // 5. The caller calls Flush (to emit code for jumping to an exception handler).
  // 6. Flush writes the value in the host register to ppcState, even though it was a stale value.
  //
  // By calling this function with will_write = false before the Flush call, no stale values will be
  // flushed. Just remember to call this function again with will_write = true after the Flush call.
  void BindToRegister(size_t preg, bool will_read, bool will_write = true)
  {
    BindForWrite(GUEST_GPR_OFFSET + preg, will_read, will_write);
  }

  // Binds a guest CR to a host register, optionally loading its value.
  // The description of BindToRegister above applies to this function as well.
  void BindCRToRegister(size_t preg, bool will_read, bool will_write = true)
  {
    BindForWrite(GUEST_CR_OFFSET + preg, will_read, will_write);
  }

  BitSet32 GetCallerSavedUsed() const;

  BitSet32 GetDirtyGPRs() const;

  void FlushRegisters(
      BitSet32 regs, FlushMode flush_mode = FlushMode::Full,
      ARM64Reg tmp_reg = ARM64_REG_INVALID_REG,
      IgnoreDiscardedRegisters ignore_discarded_registers = IgnoreDiscardedRegisters::No);

  void FlushCRRegisters(
      BitSet8 regs, FlushMode flush_mode = FlushMode::Full,
      ARM64Reg tmp_reg = ARM64_REG_INVALID_REG,
      IgnoreDiscardedRegisters ignore_discarded_registers = IgnoreDiscardedRegisters::No);

  void DiscardCRRegisters(BitSet8 regs);
  void ResetCRRegisters(BitSet8 regs);

protected:
  // Arm64RegCache calls these as the GPR or FPR cache it is
  friend class Arm64RegCache;

  // Get the order of the host registers
  void GetAllocationOrder();

  // Flushes a guest register by host provided
  void FlushByHost(ARM64Reg host_reg, ARM64Reg tmp_reg = ARM64_REG_INVALID_REG);

  void FlushRegister(size_t index, FlushMode mode, ARM64Reg tmp_reg);

private:
  bool IsCallerSaved(ARM64Reg reg) const;

  struct GuestRegInfo
  {
    size_t bitsize;
    size_t ppc_offset;
    OpArg& reg;
  };

  const OpArg& GetGuestGPROpArg(size_t preg) const;
  GuestRegInfo GetGuestGPR(size_t preg);
  GuestRegInfo GetGuestCR(size_t preg);
  GuestRegInfo GetGuestByIndex(size_t index);

  constexpr bool IsIndexGPR(size_t index)
  {
    // We do not need to test for `index >= GUEST_GPR_OFFSET` because
    // GUEST_GPR_OFFSET is always 0. This otherwise raises a warning.
    static_assert(GUEST_GPR_OFFSET == 0);
    return index < GUEST_GPR_OFFSET + GUEST_GPR_COUNT;
  }

  constexpr bool IsIndexCR(size_t index)
  {
    return index >= GUEST_CR_OFFSET && index < GUEST_CR_OFFSET + GUEST_CR_COUNT;
  }

  ARM64Reg BindForRead(size_t index);
  void SetImmediateInternal(size_t index, u32 imm, bool dirty);
  void BindForWrite(size_t index, bool will_read, bool will_write = true);

  static constexpr size_t GUEST_GPR_COUNT = 32;
  static constexpr size_t GUEST_CR_COUNT = 8;
  static constexpr size_t GUEST_GPR_OFFSET = 0;
  static constexpr size_t GUEST_CR_OFFSET = GUEST_GPR_COUNT;
};

class Arm64FPRCache final : public Arm64RegCache
{
public:
  Arm64FPRCache();

  // Flushes the register cache in different ways depending on the mode.
  // The temporary register can be set to ARM64_REG_INVALID_REG when convenient for the caller.
  void Flush(FlushMode mode, ARM64Reg tmp_reg,
             IgnoreDiscardedRegisters ignore_discarded_registers = IgnoreDiscardedRegisters::No);

  // Returns a guest register inside of a host register
  // Will dump an immediate to the host register as well
  ARM64Reg R(size_t preg, RegType format);

  ARM64Reg RW(size_t preg, RegType format, bool set_dirty = true);

  BitSet32 GetCallerSavedUsed() const;

  bool IsSingle(size_t preg, bool lower_only = false) const;

  void FixSinglePrecision(size_t preg);

  void FlushRegisters(BitSet32 regs, FlushMode flush_mode = FlushMode::Full,
                      ARM64Reg tmp_reg = ARM64_REG_INVALID_REG);

protected:
  // Arm64RegCache calls these as the GPR or FPR cache it is
  friend class Arm64RegCache;

  // Get the order of the host registers
  void GetAllocationOrder();

  // Flushes a guest register by host provided
  void FlushByHost(ARM64Reg host_reg, ARM64Reg tmp_reg = ARM64_REG_INVALID_REG);

  void FlushRegister(size_t preg, FlushMode mode, ARM64Reg tmp_reg);

private:
  bool IsCallerSaved(ARM64Reg reg) const;
  bool IsTopHalfUsed(ARM64Reg reg) const;
};
