// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once


#include "Common/BitSet.h"
#include "Common/CodePtrMap.h"
#include "Common/CommonTypes.h"
#include "Common/x64Emitter.h"

#include "Core/PowerPC/Jit64Common/ConstantPool.h"
#include "Core/PowerPC/Jit64Common/FarCodeCache.h"
#include "Core/PowerPC/Jit64Common/TrampolineInfo.h"

typedef struct mmio_mapping mmio_mapping_t;

class Jit64;

// Like XCodeBlock but has some utilities for memory access.
CODE_PTR_MAP_DEFINE(back_patch_infos, TrampolineInfo);
CODE_PTR_MAP_DEFINE(exception_handlers, u8*);

class EmuCodeBlock
{
public:
  // the code it generates, and where the next instruction goes
  x64_code_block_t m_code{};

  explicit EmuCodeBlock(Jit64& jit) : m_jit{jit}
  {
    /* a game's code cache holds up to some hundred thousand fastmem accesses, and as many
     * handlers where it checks for memory exceptions: room for them from the start, as growing
     * moves every entry in one frame; kept across clears */
    back_patch_infos_init(&m_back_patch_info, 131072);
    exception_handlers_init(&m_exception_handler_at_loc, 131072);
  }
  ~EmuCodeBlock()
  {
    exception_handlers_free(&m_exception_handler_at_loc);
    back_patch_infos_free(&m_back_patch_info);
    if (m_code.region)
      common_x64_block_free_code_space(&m_code);
  }
  EmuCodeBlock(const EmuCodeBlock&) = delete;
  EmuCodeBlock& operator=(const EmuCodeBlock&) = delete;
  void MemoryExceptionCheck();

  // Simple functions to switch between near and far code emitting
  void SwitchToFarCode();
  void SwitchToNearCode();

  template <typename T>
  const void* GetConstantFromPool(const T& value)
  {
    return m_const_pool.GetConstant(&value, sizeof(T), 1, 0);
  }

  template <typename T> x64_oparg_t MConst(const T& value)
  {
    return common_x64_m(GetConstantFromPool(value));
  }

  template <typename T, size_t N> x64_oparg_t MConst(const T (&value)[N], size_t index = 0)
  {
    return common_x64_m(m_const_pool.GetConstant(&value, sizeof(T), N, index));
  }

  void FlushPCBeforeSlowAccess();

  // Writes upper 15 bits of physical address to addr and clobbers the lower 17 bits of addr.
  // Jumps to the returned x64_fixup_branch_t if lookup fails.
  x64_fixup_branch_t BATAddressLookup(X64Reg addr, X64Reg tmp, const void* bat_table);

  x64_fixup_branch_t CheckIfSafeAddress(const x64_oparg_t& reg_value, X64Reg reg_addr,
                                        BitSet32 registers_in_use);
  // these return the address of the MOV, for backpatching
  void UnsafeWriteRegToReg(x64_oparg_t reg_value, X64Reg reg_addr, int accessSize, s32 offset = 0,
                           bool swap = true, x64_mov_info_t* info = nullptr);
  void UnsafeWriteRegToReg(X64Reg reg_value, X64Reg reg_addr, int accessSize, s32 offset = 0,
                           bool swap = true, x64_mov_info_t* info = nullptr);

  bool UnsafeLoadToReg(X64Reg reg_value, x64_oparg_t opAddress, int accessSize, s32 offset,
                       bool signExtend, x64_mov_info_t* info = nullptr);

  // Generate a load/write from the MMIO handler for a given address. Only
  // call for known addresses in MMIO range (mmio_is_address).
  void MMIOLoadToReg(mmio_mapping_t* mmio, X64Reg reg_value, BitSet32 registers_in_use, u32 address,
                     int access_size, bool sign_extend);

  enum SafeLoadStoreFlags
  {
    SAFE_LOADSTORE_NO_SWAP = 1,
    SAFE_LOADSTORE_NO_PROLOG = 2,
    // This indicates that the write being generated cannot be patched (and thus can't use fastmem)
    SAFE_LOADSTORE_NO_FASTMEM = 4,
    SAFE_LOADSTORE_CLOBBER_RSCRATCH_INSTEAD_OF_ADDR = 8,
    // Always call into C++ (used when generating fallbacks in trampolines)
    SAFE_LOADSTORE_FORCE_SLOW_ACCESS = 16,
    SAFE_LOADSTORE_DR_ON = 32,
    // Generated from a context that doesn't have the PC of the instruction that caused it
    SAFE_LOADSTORE_NO_UPDATE_PC = 64,
  };

  void SafeLoadToReg(X64Reg reg_value, const x64_oparg_t& opAddress, int accessSize, s32 offset,
                     BitSet32 registersInUse, bool signExtend, int flags = 0);
  void SafeLoadToRegImmediate(X64Reg reg_value, u32 address, int accessSize,
                              BitSet32 registersInUse, bool signExtend);

  // Clobbers RSCRATCH or reg_addr depending on the relevant flag.  Preserves
  // reg_value if the load fails and js.memcheck is enabled.
  // Works with immediate inputs and simple registers only.
  void SafeWriteRegToReg(x64_oparg_t reg_value, X64Reg reg_addr, int accessSize, s32 offset,
                         BitSet32 registersInUse, int flags = 0);
  void SafeWriteRegToReg(X64Reg reg_value, X64Reg reg_addr, int accessSize, s32 offset,
                         BitSet32 registersInUse, int flags = 0);

  // applies to safe and unsafe WriteRegToReg
  bool WriteClobbersRegValue(int accessSize, bool swap);

  // returns true if an exception could have been caused
  // update: the instruction binds a register after the store, which a fault handled in a
  // trampoline would jump over, so its store is no fastmem one
  bool WriteToConstAddress(int accessSize, x64_oparg_t arg, u32 address, BitSet32 registersInUse,
                           bool update);
  void WriteToConstRamAddress(int accessSize, x64_oparg_t arg, u32 address, bool swap = true);

  void JitGetAndClearCAOV(bool oe);
  void JitSetCA();
  void JitSetCAIf(CCFlags conditionCode);
  void JitClearCA();

  // Abstract between AVX and SSE: an operation and its three-operand form share a prefix and
  // an opcode
  void avx_op(u8 op_prefix, u16 op, X64Reg regOp, const x64_oparg_t& arg1, const x64_oparg_t& arg2,
              bool packed = true, bool reversible = false, X64Reg scratch = XMM0);
  void avx_op(void (*avxOp)(x64_emitter_t*, X64Reg, X64Reg, x64_oparg_t, u8),
              void (*sseOp)(x64_emitter_t*, X64Reg, x64_oparg_t, u8), X64Reg regOp,
              const x64_oparg_t& arg1, const x64_oparg_t& arg2, u8 imm, X64Reg scratch = XMM0);
  void avx_op(void (*avxOp)(x64_emitter_t*, X64Reg, X64Reg, u8),
              void (*sseOp)(x64_emitter_t*, X64Reg, u8), X64Reg regOp1, X64Reg regOp2, u8 imm);

  void Force25BitPrecision(X64Reg output, const x64_oparg_t& input, X64Reg tmp);

  // RSCRATCH might get trashed
  void ConvertSingleToDouble(X64Reg dst, X64Reg src, bool src_is_gpr = false);
  void ConvertDoubleToSingle(X64Reg dst, X64Reg src);
  void SetFPRF(X64Reg xmm, bool single);
  void Clear();

protected:
  Jit64& m_jit;
  ConstantPool m_const_pool;
  FarCodeCache m_far_code;

  // Backed up when we switch to far code.
  u8* m_near_code = nullptr;
  u8* m_near_code_end = nullptr;
  bool m_near_code_write_failed = false;

  // the trampoline to patch in at each fastmem access, by its address
  back_patch_infos_t m_back_patch_info;
  // with memchecks, where each access's exception handler is (null for none)
  exception_handlers_t m_exception_handler_at_loc;
};
