// Copyright 2015 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/JitArm64/Jit_Util.h"

#include "Common/Arm64Emitter.h"
#include "Common/Assert.h"
#include "Common/Common.h"
#include "Common/Logging/Log.h"

#include "Core/HW/MMIO.h"
#include "Core/PowerPC/JitArm64/Jit.h"
#include "Core/System.h"

// The store of src_reg to a MMIO register: nothing, a store to the register's backing memory,
// or a call to its write function. W1 and W30 are the caller's to give.
template <typename T, typename M>
static void MMIOWrite(Core::System* system, arm64_emitter_t* emit, BitSet32 gprs_in_use,
                      BitSet32 fprs_in_use, ARM64Reg src_reg, u32 address, const M& m)
{
  const int sbits = 8 * sizeof(T);

  switch (m.kind)
  {
  case MMIO_HANDLER_NOP:
    return;
  case MMIO_HANDLER_DIRECT:
  {
    const s32 offset = common_arm64_movpage2r(emit, ARM64_REG_X30, m.ptr);
    const u32 all_ones = (1ULL << sbits) - 1;
    ARM64Reg reg = src_reg;

    if ((all_ones & m.mask) != all_ones)
    {
      common_arm64_andi2r(emit, ARM64_REG_W1, src_reg, m.mask, ARM64_REG_W1);
      reg = ARM64_REG_W1;
    }
    switch (sbits)
    {
    case 8:
      common_arm64_strb(emit, ARM64_INDEX_UNSIGNED, reg, ARM64_REG_X30, offset);
      break;
    case 16:
      common_arm64_strh(emit, ARM64_INDEX_UNSIGNED, reg, ARM64_REG_X30, offset);
      break;
    default:
      common_arm64_str(emit, ARM64_INDEX_UNSIGNED, reg, ARM64_REG_X30, offset);
      break;
    }
    return;
  }
  default:
  {
    common_arm64_abi_push_registers(emit, gprs_in_use.m_val);
    common_arm64_fp_abi_push_registers(emit, fprs_in_use.m_val, ARM64_REG_X30);

    common_arm64_abi_call_function4(emit, (const void*)m.fn, common_arm64_arg_ptr(system),
                                    common_arm64_arg_imm64(m.ctx), common_arm64_arg_imm32(address),
                                    common_arm64_arg_reg(src_reg));

    common_arm64_fp_abi_pop_registers(emit, fprs_in_use.m_val, ARM64_REG_X30);
    common_arm64_abi_pop_registers(emit, gprs_in_use.m_val, 0);
    return;
  }
  }
}

// The load from a MMIO register into dst_reg, extended to 32 bits: a constant, a load from the
// register's backing memory, or a call to its read function. W30 is the caller's to give.
template <typename T, typename M>
static void MMIORead(Core::System* system, arm64_emitter_t* emit, BitSet32 gprs_in_use,
                     BitSet32 fprs_in_use, ARM64Reg dst_reg, u32 address, bool sign_extend,
                     const M& m)
{
  const int sbits = 8 * sizeof(T);

  switch (m.kind)
  {
  case MMIO_HANDLER_CONSTANT:
    common_arm64_movi2r(emit, dst_reg, m.value);
    if (sign_extend)
      common_arm64_sbfm(emit, dst_reg, dst_reg, 0, sbits - 1);
    return;
  case MMIO_HANDLER_DIRECT:
  {
    const s32 offset = common_arm64_movpage2r(emit, ARM64_REG_X30, m.ptr);
    // If we do not need to mask, we can do the sign extend while loading from memory. If masking
    // is required, we have to first zero extend, then mask, then sign extend if needed (1 instr
    // vs. ~4).
    const u32 all_ones = (1ULL << sbits) - 1;
    const bool masked = (all_ones & m.mask) != all_ones;
    const bool extend_in_load = sign_extend && !masked;

    switch (sbits)
    {
    case 8:
      if (extend_in_load)
        common_arm64_ldrsb(emit, ARM64_INDEX_UNSIGNED, dst_reg, ARM64_REG_X30, offset);
      else
        common_arm64_ldrb(emit, ARM64_INDEX_UNSIGNED, dst_reg, ARM64_REG_X30, offset);
      break;
    case 16:
      if (extend_in_load)
        common_arm64_ldrsh(emit, ARM64_INDEX_UNSIGNED, dst_reg, ARM64_REG_X30, offset);
      else
        common_arm64_ldrh(emit, ARM64_INDEX_UNSIGNED, dst_reg, ARM64_REG_X30, offset);
      break;
    default:
      common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, dst_reg, ARM64_REG_X30, offset);
      break;
    }
    if (masked)
    {
      common_arm64_andi2r(emit, dst_reg, dst_reg, m.mask, ARM64_REG_W30);
      if (sign_extend)
        common_arm64_sbfm(emit, dst_reg, dst_reg, 0, sbits - 1);
    }
    return;
  }
  default:
  {
    common_arm64_abi_push_registers(emit, gprs_in_use.m_val);
    common_arm64_fp_abi_push_registers(emit, fprs_in_use.m_val, ARM64_REG_X30);

    common_arm64_abi_call_function3(emit, (const void*)m.fn, common_arm64_arg_ptr(system),
                                    common_arm64_arg_imm64(m.ctx), common_arm64_arg_imm32(address));

    if (sign_extend)
      common_arm64_sbfm(emit, dst_reg, ARM64_REG_W0, 0, sbits - 1);
    else
      common_arm64_ubfm(emit, dst_reg, ARM64_REG_W0, 0, sbits - 1);

    common_arm64_fp_abi_pop_registers(emit, fprs_in_use.m_val, ARM64_REG_X30);
    common_arm64_abi_pop_registers(emit, gprs_in_use.m_val, 0);
    return;
  }
  }
}

void SwapPairs(arm64_emitter_t* emit, ARM64Reg dst_reg, ARM64Reg src_reg, u32 flags)
{
  if (flags & BackPatchInfo::FLAG_SIZE_32)
    common_arm64_ror(emit, dst_reg, src_reg, 32);
  else if (flags & BackPatchInfo::FLAG_SIZE_16)
    common_arm64_ror(emit, dst_reg, src_reg, 16);
  else
    common_arm64_rev16(emit, dst_reg, src_reg);
}

void ByteswapAfterLoad(arm64_emitter_t* emit, ARM64Reg dst_reg, ARM64Reg src_reg, u32 flags,
                       bool is_reversed, bool is_extended)
{
  if (is_reversed == !(flags & BackPatchInfo::FLAG_REVERSE))
  {
    if (flags & BackPatchInfo::FLAG_SIZE_64)
    {
      if (flags & BackPatchInfo::FLAG_FLOAT)
        common_arm64_fp_rev64(emit, 8, dst_reg, src_reg);
      else
        common_arm64_rev64(emit, dst_reg, src_reg);

      src_reg = dst_reg;
    }
    else if (flags & BackPatchInfo::FLAG_SIZE_32)
    {
      if (flags & BackPatchInfo::FLAG_FLOAT)
        common_arm64_fp_rev32(emit, 8, dst_reg, src_reg);
      else
        common_arm64_rev32(emit, dst_reg, src_reg);

      src_reg = dst_reg;
    }
    else if (flags & BackPatchInfo::FLAG_SIZE_16)
    {
      if (flags & BackPatchInfo::FLAG_FLOAT)
        common_arm64_fp_rev16(emit, 8, dst_reg, src_reg);
      else
        common_arm64_rev16(emit, dst_reg, src_reg);

      src_reg = dst_reg;
    }
  }

  if (!is_extended && (flags & BackPatchInfo::FLAG_EXTEND))
  {
    common_arm64_sxth(emit, dst_reg, src_reg);
    src_reg = dst_reg;
  }

  if (dst_reg != src_reg)
  {
    if (flags & BackPatchInfo::FLAG_FLOAT)
      common_arm64_fp_orr(emit, dst_reg, src_reg, src_reg);
    else
      common_arm64_mov(emit, dst_reg, src_reg);
  }
}

ARM64Reg ByteswapBeforeStore(arm64_emitter_t* emit, ARM64Reg tmp_reg, ARM64Reg src_reg, u32 flags,
                             bool want_reversed)
{
  // Byteswapping zero is still zero.
  // We'd typically expect a writable register to be passed in, but recognize
  // WZR for optimization purposes.
  if ((flags & BackPatchInfo::FLAG_FLOAT) == 0 && src_reg == ARM64_REG_WZR)
    return ARM64_REG_WZR;

  ARM64Reg dst_reg = src_reg;

  if (want_reversed == !(flags & BackPatchInfo::FLAG_REVERSE))
  {
    if (flags & BackPatchInfo::FLAG_SIZE_64)
    {
      dst_reg = tmp_reg;

      if (flags & BackPatchInfo::FLAG_FLOAT)
        common_arm64_fp_rev64(emit, 8, dst_reg, src_reg);
      else
        common_arm64_rev64(emit, dst_reg, src_reg);
    }
    else if (flags & BackPatchInfo::FLAG_SIZE_32)
    {
      dst_reg = tmp_reg;

      if (flags & BackPatchInfo::FLAG_FLOAT)
        common_arm64_fp_rev32(emit, 8, dst_reg, src_reg);
      else
        common_arm64_rev32(emit, dst_reg, src_reg);
    }
    else if (flags & BackPatchInfo::FLAG_SIZE_16)
    {
      dst_reg = tmp_reg;

      if (flags & BackPatchInfo::FLAG_FLOAT)
        common_arm64_fp_rev16(emit, 8, dst_reg, src_reg);
      else
        common_arm64_rev16(emit, dst_reg, src_reg);
    }
  }

  return dst_reg;
}

void MMIOLoadToReg(Core::System& system, mmio_mapping_t* mmio, arm64_emitter_t* emit,
                   BitSet32 gprs_in_use, BitSet32 fprs_in_use, ARM64Reg dst_reg, u32 address,
                   u32 flags)
{
  ASSERT(!(flags & BackPatchInfo::FLAG_FLOAT));

  const bool sign_extend = (flags & BackPatchInfo::FLAG_EXTEND) != 0;
  if (flags & BackPatchInfo::FLAG_SIZE_8)
    MMIORead<u8>(&system, emit, gprs_in_use, fprs_in_use, dst_reg, address, sign_extend,
                 *mmio_read8_method(mmio, address));
  else if (flags & BackPatchInfo::FLAG_SIZE_16)
    MMIORead<u16>(&system, emit, gprs_in_use, fprs_in_use, dst_reg, address, sign_extend,
                  *mmio_read16_method(mmio, address));
  else if (flags & BackPatchInfo::FLAG_SIZE_32)
    MMIORead<u32>(&system, emit, gprs_in_use, fprs_in_use, dst_reg, address, sign_extend,
                  *mmio_read32_method(mmio, address));

  ByteswapAfterLoad(emit, dst_reg, dst_reg, flags, false, true);
}

void MMIOWriteRegToAddr(Core::System& system, mmio_mapping_t* mmio, arm64_emitter_t* emit,
                        BitSet32 gprs_in_use, BitSet32 fprs_in_use, ARM64Reg src_reg, u32 address,
                        u32 flags)
{
  ASSERT(!(flags & BackPatchInfo::FLAG_FLOAT));

  src_reg = ByteswapBeforeStore(emit, ARM64_REG_W1, src_reg, flags, false);

  if (flags & BackPatchInfo::FLAG_SIZE_8)
    MMIOWrite<u8>(&system, emit, gprs_in_use, fprs_in_use, src_reg, address,
                  *mmio_write8_method(mmio, address));
  else if (flags & BackPatchInfo::FLAG_SIZE_16)
    MMIOWrite<u16>(&system, emit, gprs_in_use, fprs_in_use, src_reg, address,
                   *mmio_write16_method(mmio, address));
  else if (flags & BackPatchInfo::FLAG_SIZE_32)
    MMIOWrite<u32>(&system, emit, gprs_in_use, fprs_in_use, src_reg, address,
                   *mmio_write32_method(mmio, address));
}
