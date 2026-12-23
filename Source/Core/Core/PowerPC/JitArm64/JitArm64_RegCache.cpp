// Copyright 2014 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/JitArm64/JitArm64_RegCache.h"

#include <algorithm>
#include <cstddef>
#include <vector>

#include "Common/Assert.h"
#include "Common/BitUtils.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Core/PowerPC/JitArm64/Jit.h"


void Arm64RegCache::Init(JitArm64* jit)
{
  m_jit = jit;
  m_emit = &jit->m_code.emit;
  GetAllocationOrder();
}

void Arm64RegCache::DiscardRegisters(u32 regs)
{
  for (u32 left = regs; left != 0; left &= left - 1)
  {
    const int i = compat_ctz(left);
    DiscardRegister(i);
  }
}

void Arm64RegCache::ResetRegisters(u32 regs)
{
  for (u32 left = regs; left != 0; left &= left - 1)
  {
    const int i = compat_ctz(left);
    OpArg& reg = m_guest_registers[i];
    ARM64Reg host_reg = reg.GetReg();

    ASSERT_MSG(DYNA_REC, host_reg == ARM64_REG_INVALID_REG,
               "Attempted to reset a loaded register (did you mean to flush it?)");
    reg.Flush();
  }
}

ARM64Reg Arm64RegCache::GetReg()
{
  // If we have no registers left, dump the most stale register first
  if (GetUnlockedRegisterCount() == 0)
    FlushMostStaleRegister();

  for (u32 host_index = 0; host_index < m_num_host_registers; host_index++)
  {
    HostReg& it = m_host_registers[host_index];
    if (!it.IsLocked())
    {
      it.Lock();
      return it.GetReg();
    }
  }
  // Holy cow, how did you run out of registers?
  // We can't return anything reasonable in this case. Return INVALID_REG and watch the failure
  // happen
  ASSERT_MSG(DYNA_REC, 0, "All available registers are locked!");
  return ARM64_REG_INVALID_REG;
}

void Arm64RegCache::UpdateLastUsed(u32 regs_used)
{
  for (size_t i = 0; i < m_num_guest_registers; ++i)
  {
    OpArg& reg = m_guest_registers[i];
    if (i < 32 && (regs_used & COMMON_BIT(i)))
      reg.ResetLastUsed();
    else
      reg.IncrementLastUsed();
  }
}

u32 Arm64RegCache::GetUnlockedRegisterCount() const
{
  u32 unlocked_registers = 0;
  for (u32 host_index = 0; host_index < m_num_host_registers; host_index++)
  {
    const HostReg& it = m_host_registers[host_index];
    if (!it.IsLocked())
      ++unlocked_registers;
  }
  return unlocked_registers;
}

HostReg* Arm64RegCache::FindHostReg(ARM64Reg host_reg)
{
  for (u32 i = 0; i < m_num_host_registers; i++)
  {
    if (m_host_registers[i].GetReg() == host_reg)
      return &m_host_registers[i];
  }
  return nullptr;
}

void Arm64RegCache::LockRegister(ARM64Reg host_reg)
{
  HostReg* const reg = FindHostReg(host_reg);
  ASSERT_MSG(DYNA_REC, reg, "Don't try locking a register that isn't in the cache. Reg %d",
             static_cast<int>(host_reg));
  reg->Lock();
}

void Arm64RegCache::UnlockRegister(ARM64Reg host_reg)
{
  HostReg* const reg = FindHostReg(host_reg);
  ASSERT_MSG(DYNA_REC, reg, "Don't try unlocking a register that isn't in the cache. Reg %d",
             static_cast<int>(host_reg));
  reg->Unlock();
}

void Arm64RegCache::FlushMostStaleRegister()
{
  size_t most_stale_preg = 0;
  u32 most_stale_amount = 0;

  for (size_t i = 0; i < m_num_guest_registers; ++i)
  {
    const auto& reg = m_guest_registers[i];
    const u32 last_used = reg.GetLastUsed();

    if (last_used > most_stale_amount && reg.IsInHostRegister())
    {
      most_stale_preg = i;
      most_stale_amount = last_used;
    }
  }

  FlushRegister(most_stale_preg, FlushMode::Full, ARM64_REG_INVALID_REG);
}

void Arm64RegCache::DiscardRegister(size_t preg)
{
  OpArg& reg = m_guest_registers[preg];
  ARM64Reg host_reg = reg.GetReg();
  if (!common_arm64_is_vector(host_reg))
    host_reg = common_arm64_encode_reg_to_32(host_reg);

  reg.Discard();
  if (host_reg != ARM64_REG_INVALID_REG)
    UnlockRegister(host_reg);
}

// what the GPR or the FPR cache does
#define ARM64_RC_CALL(call)                                                                        \
  (m_is_fpr ? static_cast<Arm64FPRCache*>(this)->call : static_cast<Arm64GPRCache*>(this)->call)

void Arm64RegCache::Start(PPCAnalyst::BlockRegStats& stats)
{
  if (!m_is_fpr)
    static_cast<Arm64GPRCache*>(this)->Start(stats);
}

void Arm64RegCache::Flush(FlushMode mode, ARM64Reg tmp_reg,
                          IgnoreDiscardedRegisters ignore_discarded_registers)
{
  ARM64_RC_CALL(Flush(mode, tmp_reg, ignore_discarded_registers));
}

u32 Arm64RegCache::GetCallerSavedUsed() const
{
  return m_is_fpr ? static_cast<const Arm64FPRCache*>(this)->GetCallerSavedUsed() :
                    static_cast<const Arm64GPRCache*>(this)->GetCallerSavedUsed();
}

void Arm64RegCache::GetAllocationOrder()
{
  ARM64_RC_CALL(GetAllocationOrder());
}

void Arm64RegCache::FlushByHost(ARM64Reg host_reg, ARM64Reg tmp_reg)
{
  ARM64_RC_CALL(FlushByHost(host_reg, tmp_reg));
}

void Arm64RegCache::FlushRegister(size_t preg, FlushMode mode, ARM64Reg tmp_reg)
{
  ARM64_RC_CALL(FlushRegister(preg, mode, tmp_reg));
}

Arm64GPRCache::Arm64GPRCache() : Arm64RegCache(GUEST_GPR_COUNT + GUEST_CR_COUNT, false)
{
}

void Arm64GPRCache::Start(PPCAnalyst::BlockRegStats& stats)
{
}

// Returns if a register is set as an immediate. Only valid for guest GPRs.
bool Arm64GPRCache::IsImm(size_t preg) const
{
  return m_jit->GetConstantPropagation().HasGPR(preg);
}

// Gets the immediate that a register is set to. Only valid for guest GPRs.
u32 Arm64GPRCache::GetImm(size_t preg) const
{
  ASSERT(m_jit->GetConstantPropagation().HasGPR(preg));
  return m_jit->GetConstantPropagation().GetGPR(preg);
}

bool Arm64GPRCache::IsCallerSaved(ARM64Reg reg) const
{
  return ((ARM64_CALLER_SAVED_GPRS >> common_arm64_decode_reg(reg)) & 1) != 0;
}

const OpArg& Arm64GPRCache::GetGuestGPROpArg(size_t preg) const
{
  ASSERT(preg < GUEST_GPR_COUNT);
  return m_guest_registers[preg];
}

Arm64GPRCache::GuestRegInfo Arm64GPRCache::GetGuestGPR(size_t preg)
{
  ASSERT(preg < GUEST_GPR_COUNT);
  return {32, PPCSTATE_OFF_GPR(preg), m_guest_registers[GUEST_GPR_OFFSET + preg]};
}

Arm64GPRCache::GuestRegInfo Arm64GPRCache::GetGuestCR(size_t preg)
{
  ASSERT(preg < GUEST_CR_COUNT);
  return {64, PPCSTATE_OFF_CR(preg), m_guest_registers[GUEST_CR_OFFSET + preg]};
}

Arm64GPRCache::GuestRegInfo Arm64GPRCache::GetGuestByIndex(size_t index)
{
  if (IsIndexGPR(index))
    return GetGuestGPR(index - GUEST_GPR_OFFSET);
  if (IsIndexCR(index))
    return GetGuestCR(index - GUEST_CR_OFFSET);
  ASSERT_MSG(DYNA_REC, false, "Invalid index for guest register");
  return GetGuestGPR(0);
}

void Arm64GPRCache::FlushRegister(size_t index, FlushMode mode, ARM64Reg tmp_reg)
{
  GuestRegInfo guest_reg = GetGuestByIndex(index);
  OpArg& reg = guest_reg.reg;
  size_t bitsize = guest_reg.bitsize;
  const bool is_gpr = IsIndexGPR(index);

  if (reg.IsInHostRegister())
  {
    ARM64Reg host_reg = reg.GetReg();
    if (!reg.IsInPPCState())
      common_arm64_str(m_emit, ARM64_INDEX_UNSIGNED, host_reg, PPC_REG, u32(guest_reg.ppc_offset));

    if (mode == FlushMode::Full)
    {
      UnlockRegister(common_arm64_encode_reg_to_32(host_reg));
      reg.Flush();
    }
    else if (mode == FlushMode::Undirty)
    {
      reg.SetDirty(false);
    }
  }
  else if (is_gpr && IsImm(index - GUEST_GPR_OFFSET))
  {
    if (!reg.IsInPPCState())
    {
      const u32 imm = GetImm(index - GUEST_GPR_OFFSET);
      if (imm == 0)
      {
        common_arm64_str(m_emit, ARM64_INDEX_UNSIGNED, bitsize == 64 ? ARM64_REG_ZR : ARM64_REG_WZR,
                         PPC_REG, u32(guest_reg.ppc_offset));
      }
      else
      {
        bool allocated_tmp_reg = false;
        if (tmp_reg != ARM64_REG_INVALID_REG)
        {
          ASSERT(common_arm64_is_gpr(tmp_reg));
        }
        else
        {
          ASSERT_MSG(DYNA_REC, mode != FlushMode::MaintainState,
                     "Flushing immediate while maintaining state requires temporary register");
          tmp_reg = GetReg();
          allocated_tmp_reg = true;
        }

        const ARM64Reg encoded_tmp_reg =
            bitsize != 64 ? tmp_reg : common_arm64_encode_reg_to_64(tmp_reg);

        common_arm64_movi2r(m_emit, encoded_tmp_reg, imm);
        common_arm64_str(m_emit, ARM64_INDEX_UNSIGNED, encoded_tmp_reg, PPC_REG,
                         u32(guest_reg.ppc_offset));

        if (allocated_tmp_reg)
          UnlockRegister(tmp_reg);
      }
    }

    if (mode == FlushMode::Full)
      reg.Flush();
    else if (mode == FlushMode::Undirty)
      reg.SetDirty(false);
  }
}

void Arm64GPRCache::FlushRegisters(u32 regs, FlushMode mode, ARM64Reg tmp_reg,
                                   IgnoreDiscardedRegisters ignore_discarded_registers)
{
  for (u32 left = regs; left != 0; left &= left - 1)
  {
    const int i = compat_ctz(left);
    OpArg& reg = m_guest_registers[GUEST_GPR_OFFSET + i];
    ASSERT_MSG(DYNA_REC,
               ignore_discarded_registers != IgnoreDiscardedRegisters::No || reg.IsInPPCState() ||
                   reg.IsInHostRegister() || IsImm(i),
               "Attempted to flush discarded register");

    if (i + 1 < int(GUEST_GPR_COUNT) && (regs & COMMON_BIT(i + 1)))
    {
      // We've got two guest registers in a row to store
      OpArg& reg1 = m_guest_registers[GUEST_GPR_OFFSET + i];
      OpArg& reg2 = m_guest_registers[GUEST_GPR_OFFSET + i + 1];
      const bool reg1_imm = IsImm(i);
      const bool reg2_imm = IsImm(i + 1);
      const bool reg1_zero = reg1_imm && GetImm(i) == 0;
      const bool reg2_zero = reg2_imm && GetImm(i + 1) == 0;
      const bool can_allocate_reg = mode != FlushMode::MaintainState;
      if (!reg1.IsInPPCState() && !reg2.IsInPPCState() &&
          (reg1.IsInHostRegister() || (reg1_imm && (reg1_zero || can_allocate_reg))) &&
          (reg2.IsInHostRegister() || (reg2_imm && (reg2_zero || can_allocate_reg))))
      {
        const size_t ppc_offset = GetGuestByIndex(i).ppc_offset;
        if (ppc_offset <= 252)
        {
          ARM64Reg RX1 = reg1_zero ? ARM64_REG_WZR : BindForRead(i);
          ARM64Reg RX2 = reg2_zero ? ARM64_REG_WZR : BindForRead(i + 1);
          common_arm64_stp(m_emit, ARM64_INDEX_SIGNED, RX1, RX2, PPC_REG, u32(ppc_offset));
          if (mode == FlushMode::Full)
          {
            if (reg1.IsInHostRegister())
              UnlockRegister(reg1.GetReg());
            if (reg2.IsInHostRegister())
              UnlockRegister(reg2.GetReg());
            reg1.Flush();
            reg2.Flush();
          }
          else if (mode == FlushMode::Undirty)
          {
            reg1.SetDirty(false);
            reg2.SetDirty(false);
          }
          left &= ~COMMON_BIT(i + 1);
          continue;
        }
      }
    }

    FlushRegister(GUEST_GPR_OFFSET + i, mode, tmp_reg);
  }
}

void Arm64GPRCache::FlushCRRegisters(u8 regs, FlushMode mode, ARM64Reg tmp_reg,
                                     IgnoreDiscardedRegisters ignore_discarded_registers)
{
  for (u32 left = regs; left != 0; left &= left - 1)
  {
    const int i = compat_ctz(left);
    OpArg& reg = m_guest_registers[GUEST_CR_OFFSET + i];
    ASSERT_MSG(DYNA_REC,
               ignore_discarded_registers != IgnoreDiscardedRegisters::No || reg.IsInPPCState() ||
                   reg.IsInHostRegister(),
               "Attempted to flush discarded register");

    FlushRegister(GUEST_CR_OFFSET + i, mode, tmp_reg);
  }
}

void Arm64GPRCache::DiscardCRRegisters(u8 regs)
{
  for (u32 left = regs; left != 0; left &= left - 1)
  {
    const int i = compat_ctz(left);
    DiscardRegister(GUEST_CR_OFFSET + i);
  }
}

void Arm64GPRCache::ResetCRRegisters(u8 regs)
{
  for (u32 left = regs; left != 0; left &= left - 1)
  {
    const int i = compat_ctz(left);
    OpArg& reg = m_guest_registers[GUEST_CR_OFFSET + i];
    ARM64Reg host_reg = reg.GetReg();

    ASSERT_MSG(DYNA_REC, host_reg == ARM64_REG_INVALID_REG,
               "Attempted to reset a loaded register (did you mean to flush it?)");
    reg.Flush();
  }
}

void Arm64GPRCache::Flush(FlushMode mode, ARM64Reg tmp_reg,
                          IgnoreDiscardedRegisters ignore_discarded_registers)
{
  FlushRegisters(0xFFFFFFFF, mode, tmp_reg, ignore_discarded_registers);
  FlushCRRegisters(0xFF, mode, tmp_reg, ignore_discarded_registers);
}

ARM64Reg Arm64GPRCache::BindForRead(size_t index)
{
  GuestRegInfo guest_reg = GetGuestByIndex(index);
  OpArg& reg = guest_reg.reg;
  size_t bitsize = guest_reg.bitsize;
  const bool is_gpr = IsIndexGPR(index);

  IncrementAllUsed();
  reg.ResetLastUsed();

  if (reg.IsInHostRegister())
  {
    return reg.GetReg();
  }
  else if (is_gpr && IsImm(index - GUEST_GPR_OFFSET))
  {
    ARM64Reg host_reg = bitsize != 64 ? GetReg() : common_arm64_encode_reg_to_64(GetReg());
    common_arm64_movi2r(m_emit, host_reg, GetImm(index - GUEST_GPR_OFFSET));
    reg.Load(host_reg);
    return host_reg;
  }
  else  // Register isn't loaded at /all/
  {
    ASSERT_MSG(DYNA_REC, reg.IsInPPCState(), "Attempted to read discarded register");
    ARM64Reg host_reg = bitsize != 64 ? GetReg() : common_arm64_encode_reg_to_64(GetReg());
    reg.Load(host_reg);
    reg.SetDirty(false);
    common_arm64_ldr(m_emit, ARM64_INDEX_UNSIGNED, host_reg, PPC_REG, u32(guest_reg.ppc_offset));
    return host_reg;
  }
}

void Arm64GPRCache::SetImmediateInternal(size_t index, u32 imm, bool dirty)
{
  GuestRegInfo guest_reg = GetGuestByIndex(index);
  OpArg& reg = guest_reg.reg;
  if (reg.IsInHostRegister())
    UnlockRegister(common_arm64_encode_reg_to_32(reg.GetReg()));
  reg.Discard();
  reg.SetDirty(dirty);
  m_jit->GetConstantPropagation().SetGPR(index - GUEST_GPR_OFFSET, imm);
}

void Arm64GPRCache::BindForWrite(size_t index, bool will_read, bool will_write)
{
  GuestRegInfo guest_reg = GetGuestByIndex(index);
  OpArg& reg = guest_reg.reg;
  const size_t bitsize = guest_reg.bitsize;
  const bool is_gpr = IsIndexGPR(index);

  reg.ResetLastUsed();

  if (!reg.IsInHostRegister())
  {
    if (is_gpr && IsImm(index - GUEST_GPR_OFFSET))
    {
      const ARM64Reg host_reg = bitsize != 64 ? GetReg() : common_arm64_encode_reg_to_64(GetReg());
      if (will_read || !will_write)
      {
        // TODO: Emitting this instruction when (!will_read && !will_write) would be unnecessary if
        // we had some way to indicate to Flush that the immediate value should be written to
        // ppcState even though there is a host register allocated
        common_arm64_movi2r(m_emit, host_reg, GetImm(index - GUEST_GPR_OFFSET));
      }
      reg.Load(host_reg);
    }
    else
    {
      ASSERT_MSG(DYNA_REC, !will_read || reg.IsInPPCState(), "Attempted to load a discarded value");
      const ARM64Reg host_reg = bitsize != 64 ? GetReg() : common_arm64_encode_reg_to_64(GetReg());
      reg.Load(host_reg);
      reg.SetDirty(will_write);
      if (will_read)
        common_arm64_ldr(m_emit, ARM64_INDEX_UNSIGNED, host_reg, PPC_REG,
                         u32(guest_reg.ppc_offset));
      return;
    }
  }

  if (will_write)
  {
    reg.SetDirty(true);
    if (is_gpr)
      m_jit->GetConstantPropagation().ClearGPR(index - GUEST_GPR_OFFSET);
  }
}

void Arm64GPRCache::GetAllocationOrder()
{
  // Callee saved registers first in hopes that we will keep everything stored there first
  static constexpr ARM64Reg allocation_order[] = {
      // Callee saved
      ARM64_REG_W27,
      ARM64_REG_W26,
      ARM64_REG_W25,
      ARM64_REG_W24,
      ARM64_REG_W23,
      ARM64_REG_W22,
      ARM64_REG_W21,
      ARM64_REG_W20,
      ARM64_REG_W19,

      // Caller saved
      ARM64_REG_W17,
      ARM64_REG_W16,
      ARM64_REG_W15,
      ARM64_REG_W14,
      ARM64_REG_W13,
      ARM64_REG_W12,
      ARM64_REG_W11,
      ARM64_REG_W10,
      ARM64_REG_W9,
      ARM64_REG_W8,
      ARM64_REG_W7,
      ARM64_REG_W6,
      ARM64_REG_W5,
      ARM64_REG_W4,
      ARM64_REG_W3,
      ARM64_REG_W2,
      ARM64_REG_W1,
      ARM64_REG_W0,
      ARM64_REG_W30,
  };

  static_assert(sizeof(allocation_order) / sizeof(allocation_order[0]) <=
                sizeof(m_host_registers) / sizeof(m_host_registers[0]));
  m_num_host_registers = 0;
  for (ARM64Reg reg : allocation_order)
    m_host_registers[m_num_host_registers++] = HostReg(reg);
}

u32 Arm64GPRCache::GetCallerSavedUsed() const
{
  u32 registers = 0;
  for (u32 host_index = 0; host_index < m_num_host_registers; host_index++)
  {
    const HostReg& it = m_host_registers[host_index];
    if (it.IsLocked() && IsCallerSaved(it.GetReg()))
      registers |= COMMON_BIT(common_arm64_decode_reg(it.GetReg()));
  }
  return registers;
}

u32 Arm64GPRCache::GetDirtyGPRs() const
{
  u32 registers = 0;
  for (size_t i = 0; i < GUEST_GPR_COUNT; ++i)
  {
    const OpArg& arg = m_guest_registers[GUEST_GPR_OFFSET + i];
    registers = common_with_bit(registers, i, !arg.IsInPPCState());
  }
  return registers;
}

void Arm64GPRCache::FlushByHost(ARM64Reg host_reg, ARM64Reg tmp_reg)
{
  for (size_t i = 0; i < m_num_guest_registers; ++i)
  {
    const OpArg& reg = m_guest_registers[i];
    if (reg.IsInHostRegister() &&
        common_arm64_decode_reg(reg.GetReg()) == common_arm64_decode_reg(host_reg))
    {
      FlushRegister(i, FlushMode::Full, tmp_reg);
      return;
    }
  }
}

// FPR Cache
constexpr size_t GUEST_FPR_COUNT = 32;

Arm64FPRCache::Arm64FPRCache() : Arm64RegCache(GUEST_FPR_COUNT, true)
{
}

void Arm64FPRCache::Flush(FlushMode mode, ARM64Reg tmp_reg,
                          IgnoreDiscardedRegisters ignore_discarded_registers)
{
  for (size_t i = 0; i < m_num_guest_registers; ++i)
  {
    if (m_guest_registers[i].IsInHostRegister())
    {
      FlushRegister(i, mode, tmp_reg);
    }
    else
    {
      ASSERT_MSG(DYNA_REC,
                 ignore_discarded_registers != IgnoreDiscardedRegisters::No ||
                     m_guest_registers[i].IsInPPCState(),
                 "Attempted to flush discarded register");
    }
  }
}

ARM64Reg Arm64FPRCache::R(size_t preg, RegType type)
{
  OpArg& reg = m_guest_registers[preg];
  IncrementAllUsed();
  reg.ResetLastUsed();

  if (!reg.IsInHostRegister())
  {
    ASSERT_MSG(DYNA_REC, reg.IsInPPCState(), "Attempted to read discarded register");

    ARM64Reg host_reg = GetReg();
    u32 load_size;
    if (type == RegType::Register)
    {
      load_size = 128;
      reg.Load(host_reg, RegType::Register);
    }
    else
    {
      load_size = 64;
      reg.Load(host_reg, RegType::LowerPair);
    }
    reg.SetDirty(false);
    common_arm64_fp_ldr(m_emit, load_size, ARM64_INDEX_UNSIGNED, host_reg, PPC_REG,
                        static_cast<s32>(PPCSTATE_OFF_PS0(preg)));
    return host_reg;
  }

  ARM64Reg host_reg = reg.GetReg();

  switch (reg.GetFPRType())
  {
  case RegType::Single:
  {
    // We're asked for singles, so just return the register.
    if (type == RegType::Single || type == RegType::LowerPairSingle)
      return host_reg;

    // Else convert this register back to doubles.
    const ARM64Reg tmp_reg = GetReg();
    m_jit->ConvertSingleToDoublePair(preg, host_reg, host_reg, tmp_reg);
    UnlockRegister(tmp_reg);

    reg.Load(host_reg, RegType::Register);
    [[fallthrough]];
  }
  case RegType::Register:  // already in a reg
  {
    return host_reg;
  }
  case RegType::LowerPairSingle:
  {
    // We're asked for the lower single, so just return the register.
    if (type == RegType::LowerPairSingle)
      return host_reg;

    // Else convert this register back to a double.
    const ARM64Reg tmp_reg = GetReg();
    m_jit->ConvertSingleToDoubleLower(preg, host_reg, host_reg, tmp_reg);
    UnlockRegister(tmp_reg);

    reg.Load(host_reg, RegType::LowerPair);
    [[fallthrough]];
  }
  case RegType::LowerPair:
  {
    if (type == RegType::Register)
    {
      // Load the high 64bits from the file and insert them in to the high 64bits of the host
      // register
      const ARM64Reg tmp_reg = GetReg();
      common_arm64_fp_ldr(m_emit, 64, ARM64_INDEX_UNSIGNED, tmp_reg, PPC_REG,
                          static_cast<s32>(PPCSTATE_OFF_PS1(preg)));
      common_arm64_fp_ins_elem(m_emit, 64, host_reg, 1, tmp_reg, 0);
      UnlockRegister(tmp_reg);

      // Change it over to a full 128bit register
      reg.Load(host_reg, RegType::Register);
    }
    return host_reg;
  }
  case RegType::DuplicatedSingle:
  {
    if (type == RegType::LowerPairSingle)
      return host_reg;

    if (type == RegType::Single)
    {
      // Duplicate to the top and change over
      common_arm64_fp_ins_elem(m_emit, 32, host_reg, 1, host_reg, 0);
      reg.Load(host_reg, RegType::Single);
      return host_reg;
    }

    const ARM64Reg tmp_reg = GetReg();
    m_jit->ConvertSingleToDoubleLower(preg, host_reg, host_reg, tmp_reg);
    UnlockRegister(tmp_reg);

    reg.Load(host_reg, RegType::Duplicated);
    [[fallthrough]];
  }
  case RegType::Duplicated:
  {
    if (type == RegType::Register)
    {
      // We are requesting a full 128bit register
      // but we are only available in the lower 64bits
      // Duplicate to the top and change over
      common_arm64_fp_ins_elem(m_emit, 64, host_reg, 1, host_reg, 0);
      reg.Load(host_reg, RegType::Register);
    }
    return host_reg;
  }
  default:
    DEBUG_ASSERT_MSG(DYNA_REC, false, "Invalid OpArg Type!");
    break;
  }
  // We've got an issue if we end up here
  return ARM64_REG_INVALID_REG;
}

ARM64Reg Arm64FPRCache::RW(size_t preg, RegType type, bool set_dirty)
{
  OpArg& reg = m_guest_registers[preg];

  IncrementAllUsed();
  reg.ResetLastUsed();

  // If PS1 is dirty, but the caller wants a RegType with only PS0, we must write PS1 to m_ppc_state
  // now so the contents of PS1 aren't lost.
  if (!reg.IsInPPCState() && (type == RegType::LowerPair || type == RegType::LowerPairSingle))
  {
    // We must *not* modify host_reg, as the current guest instruction might want to read its old
    // value before overwriting it. So it's fine to store this register, but it's *not* fine to
    // convert it to double in place. For double conversion, a temporary register needs to be used.
    ARM64Reg host_reg = reg.GetReg();
    ARM64Reg flush_reg = host_reg;

    switch (reg.GetFPRType())
    {
    case RegType::Single:
      // For a store-safe register, conversion is just one instruction regardless of whether
      // we're whether we're converting a pair, so ConvertSingleToDoublePair followed by a
      // 128-bit store is faster than INS followed by ConvertSingleToDoubleLower and a
      // 64-bit store. But for registers which are not store-safe, the latter is better.
      flush_reg = GetReg();
      if (!m_jit->IsFPRStoreSafe(preg))
      {
        ARM64Reg scratch_reg = GetReg();
        common_arm64_fp_ins_elem(m_emit, 32, flush_reg, 0, host_reg, 1);
        m_jit->ConvertSingleToDoubleLower(preg, flush_reg, flush_reg, scratch_reg);
        common_arm64_fp_str(m_emit, 64, ARM64_INDEX_UNSIGNED, flush_reg, PPC_REG,
                            u32(PPCSTATE_OFF_PS1(preg)));
        Unlock(scratch_reg);
        reg.Load(host_reg, RegType::LowerPairSingle);
        break;
      }
      else
      {
        m_jit->ConvertSingleToDoublePair(preg, flush_reg, host_reg, flush_reg);
        common_arm64_fp_str(m_emit, 128, ARM64_INDEX_UNSIGNED, flush_reg, PPC_REG,
                            u32(PPCSTATE_OFF_PS0(preg)));
        reg.SetDirty(false);
      }
      break;
    case RegType::Register:
      // We are doing a full 128bit store because it takes 2 cycles on a Cortex-A57 to do a 128bit
      // store.
      // It would take longer to do an insert to a temporary and a 64bit store than to just do this.
      common_arm64_fp_str(m_emit, 128, ARM64_INDEX_UNSIGNED, flush_reg, PPC_REG,
                          static_cast<s32>(PPCSTATE_OFF_PS0(preg)));
      reg.SetDirty(false);
      break;
    case RegType::DuplicatedSingle:
      flush_reg = GetReg();
      m_jit->ConvertSingleToDoubleLower(preg, flush_reg, host_reg, flush_reg);
      [[fallthrough]];
    case RegType::Duplicated:
      // Store PSR1 (which is equal to PSR0) in memory.
      common_arm64_fp_str(m_emit, 64, ARM64_INDEX_UNSIGNED, flush_reg, PPC_REG,
                          static_cast<s32>(PPCSTATE_OFF_PS1(preg)));
      reg.Load(host_reg, reg.GetFPRType() == RegType::DuplicatedSingle ? RegType::LowerPairSingle :
                                                                         RegType::LowerPair);
      break;
    default:
      // All other types doesn't store anything in PSR1.
      break;
    }

    if (host_reg != flush_reg)
      Unlock(flush_reg);
  }

  if (!reg.IsInHostRegister())
  {
    // If not loaded at all, just alloc a new one.
    reg.Load(GetReg(), type);
    reg.SetDirty(set_dirty);
  }
  else if (set_dirty)
  {
    reg.Load(reg.GetReg(), type);
    reg.SetDirty(true);
  }

  return reg.GetReg();
}

void Arm64FPRCache::GetAllocationOrder()
{
  static constexpr ARM64Reg allocation_order[] = {
      // Callee saved
      ARM64_REG_Q8,
      ARM64_REG_Q9,
      ARM64_REG_Q10,
      ARM64_REG_Q11,
      ARM64_REG_Q12,
      ARM64_REG_Q13,
      ARM64_REG_Q14,
      ARM64_REG_Q15,

      // Caller saved
      ARM64_REG_Q16,
      ARM64_REG_Q17,
      ARM64_REG_Q18,
      ARM64_REG_Q19,
      ARM64_REG_Q20,
      ARM64_REG_Q21,
      ARM64_REG_Q22,
      ARM64_REG_Q23,
      ARM64_REG_Q24,
      ARM64_REG_Q25,
      ARM64_REG_Q26,
      ARM64_REG_Q27,
      ARM64_REG_Q28,
      ARM64_REG_Q29,
      ARM64_REG_Q30,
      ARM64_REG_Q31,
      ARM64_REG_Q7,
      ARM64_REG_Q6,
      ARM64_REG_Q5,
      ARM64_REG_Q4,
      ARM64_REG_Q3,
      ARM64_REG_Q2,
      ARM64_REG_Q1,
      ARM64_REG_Q0,
  };

  static_assert(sizeof(allocation_order) / sizeof(allocation_order[0]) <=
                sizeof(m_host_registers) / sizeof(m_host_registers[0]));
  m_num_host_registers = 0;
  for (ARM64Reg reg : allocation_order)
    m_host_registers[m_num_host_registers++] = HostReg(reg);
}

void Arm64FPRCache::FlushByHost(ARM64Reg host_reg, ARM64Reg tmp_reg)
{
  for (size_t i = 0; i < m_num_guest_registers; ++i)
  {
    const OpArg& reg = m_guest_registers[i];

    if (reg.IsInHostRegister() && reg.GetReg() == host_reg)
    {
      FlushRegister(i, FlushMode::Full, tmp_reg);
      return;
    }
  }
}

bool Arm64FPRCache::IsCallerSaved(ARM64Reg reg) const
{
  return ((ARM64_CALLER_SAVED_FPRS >> common_arm64_decode_reg(reg)) & 1) != 0;
}

bool Arm64FPRCache::IsTopHalfUsed(ARM64Reg reg) const
{
  for (u32 i = 0; i < m_num_guest_registers; i++)
  {
    const OpArg& r = m_guest_registers[i];
    if (r.IsInHostRegister() && common_arm64_decode_reg(r.GetReg()) == common_arm64_decode_reg(reg))
      return r.GetFPRType() == RegType::Register;
  }

  return false;
}

void Arm64FPRCache::FlushRegister(size_t preg, FlushMode mode, ARM64Reg tmp_reg)
{
  OpArg& reg = m_guest_registers[preg];
  // Nothing to write back or unlock: its value is in PPCState already, or it was discarded
  if (!reg.IsInHostRegister())
    return;

  const ARM64Reg host_reg = reg.GetReg();
  const bool dirty = !reg.IsInPPCState();
  RegType type = reg.GetFPRType();

  if (mode == FlushMode::Undirty)
  {
    switch (type)
    {
    case RegType::Single:
    case RegType::DuplicatedSingle:
    case RegType::LowerPairSingle:
      // In this situation, skip flushing. It's usually better to wait until later instead to avoid
      // extra conversions. We can revisit this decision in the future if the register cache gets
      // the ability to store both the single and double versions of a value simultaneously.
      return;
    default:
      break;
    }
  }

  bool allocated_tmp_reg = false;
  if (tmp_reg != ARM64_REG_INVALID_REG)
  {
    ASSERT(common_arm64_is_vector(tmp_reg));
  }
  else if (GetUnlockedRegisterCount() > 0)
  {
    // Calling GetReg here with 0 registers free could cause problems for two reasons:
    //
    // 1. When GetReg needs to flush, it calls this function, which can lead to infinite recursion
    // 2. When GetReg needs to flush, it does not respect mode == FlushMode::MaintainState
    //
    // So if we have 0 registers free, just don't allocate a temporary register.
    // The emitted code will still work but might be a little less efficient.

    tmp_reg = GetReg();
    allocated_tmp_reg = true;
  }

  // If we're in single mode, just convert it back to a double.
  if (type == RegType::Single)
  {
    if (dirty)
      m_jit->ConvertSingleToDoublePair(preg, host_reg, host_reg, tmp_reg);
    type = RegType::Register;
  }
  if (type == RegType::DuplicatedSingle || type == RegType::LowerPairSingle)
  {
    if (dirty)
      m_jit->ConvertSingleToDoubleLower(preg, host_reg, host_reg, tmp_reg);

    if (type == RegType::DuplicatedSingle)
      type = RegType::Duplicated;
    else
      type = RegType::LowerPair;
  }

  if (type == RegType::Register || type == RegType::LowerPair)
  {
    u32 store_size;
    if (type == RegType::Register)
      store_size = 128;
    else
      store_size = 64;

    if (dirty)
    {
      common_arm64_fp_str(m_emit, store_size, ARM64_INDEX_UNSIGNED, host_reg, PPC_REG,
                          static_cast<s32>(PPCSTATE_OFF_PS0(preg)));
    }

    if (mode == FlushMode::Full)
    {
      UnlockRegister(host_reg);
      reg.Flush();
    }
    else if (mode == FlushMode::Undirty)
    {
      reg.SetDirty(false);
    }
  }
  else if (type == RegType::Duplicated)
  {
    if (dirty)
    {
      if (PPCSTATE_OFF_PS0(preg) <= 504)
      {
        common_arm64_fp_stp(m_emit, 64, ARM64_INDEX_SIGNED, host_reg, host_reg, PPC_REG,
                            static_cast<s32>(PPCSTATE_OFF_PS0(preg)));
      }
      else
      {
        common_arm64_fp_str(m_emit, 64, ARM64_INDEX_UNSIGNED, host_reg, PPC_REG,
                            static_cast<s32>(PPCSTATE_OFF_PS0(preg)));
        common_arm64_fp_str(m_emit, 64, ARM64_INDEX_UNSIGNED, host_reg, PPC_REG,
                            static_cast<s32>(PPCSTATE_OFF_PS1(preg)));
      }
    }

    if (mode == FlushMode::Full)
    {
      UnlockRegister(host_reg);
      reg.Flush();
    }
    else if (mode == FlushMode::Undirty)
    {
      reg.SetDirty(false);
    }
  }

  if (allocated_tmp_reg)
    UnlockRegister(tmp_reg);
}

void Arm64FPRCache::FlushRegisters(u32 regs, FlushMode mode, ARM64Reg tmp_reg)
{
  for (u32 left = regs; left != 0; left &= left - 1)
  {
    const int j = compat_ctz(left);
    FlushRegister(j, mode, tmp_reg);
  }
}

u32 Arm64FPRCache::GetCallerSavedUsed() const
{
  u32 registers = 0;
  for (u32 host_index = 0; host_index < m_num_host_registers; host_index++)
  {
    const HostReg& it = m_host_registers[host_index];
    if (it.IsLocked() && (IsCallerSaved(it.GetReg()) || IsTopHalfUsed(it.GetReg())))
      registers |= COMMON_BIT(common_arm64_decode_reg(it.GetReg()));
  }
  return registers;
}

bool Arm64FPRCache::IsSingle(size_t preg, bool lower_only) const
{
  const RegType type = m_guest_registers[preg].GetFPRType();
  return type == RegType::Single || type == RegType::DuplicatedSingle ||
         (lower_only && type == RegType::LowerPairSingle);
}

void Arm64FPRCache::FixSinglePrecision(size_t preg)
{
  OpArg& reg = m_guest_registers[preg];
  if (!reg.IsInHostRegister())
    return;

  ARM64Reg host_reg = reg.GetReg();
  if (reg.GetFPRType() == RegType::Duplicated)  // only PS0 needs to be converted
  {
    common_arm64_fp_fcvt(m_emit, 32, 64, common_arm64_encode_reg_to_double(host_reg),
                         common_arm64_encode_reg_to_double(host_reg));
    reg.Load(host_reg, RegType::DuplicatedSingle);
  }
  else if (reg.GetFPRType() == RegType::Register)  // PS0 and PS1 need to be converted
  {
    common_arm64_fp_fcvtn(m_emit, 32, common_arm64_encode_reg_to_double(host_reg),
                          common_arm64_encode_reg_to_double(host_reg));
    reg.Load(host_reg, RegType::Single);
  }
}
