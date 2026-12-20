// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>
#include <iosfwd>
#include <map>
#include <string_view>
#include <utility>
#include <vector>

#include "Common/AddressSet.h"
#include "Common/BitSet.h"
#include "Common/CommonTypes.h"
#include "Common/Config/ConfigInfo.h"
#if defined(_M_X86_64)
#include "Common/x64Emitter.h"
#endif
#include "Core/CPUThreadConfigCallback.h"
#include "Core/ConfigManager.h"
#include "Core/MachineContext.h"
#include "Core/PowerPC/CPUCoreBase.h"
#include "Core/PowerPC/JitCommon/JitAsmCommon.h"
#include "Core/PowerPC/JitCommon/JitCache.h"
#include "Core/PowerPC/PPCAnalyst.h"
#include "Core/PowerPC/PowerPC.h"

namespace Core
{
class System;
}  // namespace Core
typedef struct mmu mmu_t;
namespace PowerPC
{
struct PowerPCState;
}  // namespace PowerPC
typedef struct symbol_db symbol_db_t;

// Use these to control the instruction selection
// #define INSTRUCTION_START FallBackToInterpreter(inst); return;
#define INSTRUCTION_START

#define FALLBACK_IF(cond)                                                                          \
  do                                                                                               \
  {                                                                                                \
    if (cond)                                                                                      \
    {                                                                                              \
      FallBackToInterpreter(inst);                                                                 \
      return;                                                                                      \
    }                                                                                              \
  } while (0)

#define JITDISABLE(setting) FALLBACK_IF(bJITOff || setting)

class JitBase : public cpu_core_t
{
protected:
  enum class CarryFlag
  {
    InPPCState,
    InHostCarry,
#ifdef _M_X86_64
    InHostCarryInverted,
#endif
#ifdef _M_ARM_64
    ConstantTrue,
    ConstantFalse,
#endif
  };

  static constexpr size_t SAFE_STACK_SIZE = 256 * 1024;
  static constexpr size_t MIN_UNSAFE_STACK_SIZE = 192 * 1024;
  static constexpr size_t MIN_STACK_SIZE = SAFE_STACK_SIZE + MIN_UNSAFE_STACK_SIZE;
  static constexpr size_t GUARD_SIZE = 64 * 1024;
  static constexpr size_t GUARD_OFFSET = SAFE_STACK_SIZE - GUARD_SIZE;

  struct JitOptions
  {
    bool enableBlocklink;
    bool optimizeGatherPipe;
    bool accurateSinglePrecision;
    bool fastmem;
    bool fastmem_arena;
    bool memcheck;
    bool fp_exceptions;
    bool div_by_zero_exceptions;
  };
  struct JitState
  {
    u32 compilerPC;
    u32 blockStart;
    int instructionsLeft;
    u32 downcountAmount;
    u32 numLoadStoreInst;
    u32 numFloatingPointInst;
    // If this is set, we need to generate an exception handler for the fastmem load.
    u8* fastmemLoadStore;
    // If this is set, a load or store already prepared a jump to the exception handler for us,
    // so just fixup that branch instead of testing for a DSI again.
    bool fixupExceptionHandler;
#if defined(_M_X86_64)
    x64_fixup_branch_t exceptionHandler;
#endif

    bool assumeNoPairedQuantize;
    BitSet8 constantGqrValid;
    u32 constantGqr[8];
    bool firstFPInstructionFound;
    bool isLastInstruction;
    int skipInstructions;
    CarryFlag carryFlag;

    bool generatingTrampoline = false;
    u8* trampolineExceptionHandler;

    bool mustCheckFifo;
    u32 fifoBytesSinceCheck;

    PPCAnalyst::BlockStats st;
    PPCAnalyst::BlockRegStats gpa;
    PPCAnalyst::BlockRegStats fpa;
    PPCAnalyst::CodeOp* op;
    BitSet32 fpr_is_store_safe;

    JitBlock* curBlock;

    // made with the JIT, so adding an address while running allocates nothing
    address_set_t fifoWriteAddresses;
    address_set_t pairedQuantizeAddresses;
    address_set_t noSpeculativeConstantsAddresses;
  };

  PPCAnalyst::CodeBlock code_block;
  PPCAnalyst::CodeOp* m_code_buffer;  // code_buffer_size entries, owned
  PPCAnalyst::PPCAnalyzer analyzer;

  CPUThreadConfigCallback::ConfigChangedCallbackID m_registered_config_callback_id;
  bool bJITOff = false;
  bool bJITLoadStoreOff = false;
  bool bJITLoadStorelXzOff = false;
  bool bJITLoadStorelwzOff = false;
  bool bJITLoadStorelbzxOff = false;
  bool bJITLoadStoreFloatingOff = false;
  bool bJITLoadStorePairedOff = false;
  bool bJITFloatingPointOff = false;
  bool bJITIntegerOff = false;
  bool bJITPairedOff = false;
  bool bJITSystemRegistersOff = false;
  bool bJITBranchOff = false;
  bool bJITRegisterCacheOff = false;
  bool m_enable_branch_following = false;
  bool m_enable_float_exceptions = false;
  bool m_enable_div_by_zero_exceptions = false;
  bool m_low_dcbz_hack = false;
  bool m_fprf = false;
  bool m_accurate_nans = false;
  bool m_accurate_fmadds = false;
  bool m_fastmem_enabled = false;
  bool m_page_table_fastmem_enabled = false;
  bool m_accurate_cpu_cache_enabled = false;

  bool m_enable_blr_optimization = false;
  bool m_cleanup_after_stackfault = false;
  u8* m_stack_guard = nullptr;
  // where the guard goes on the stack starting at m_stack_guard_base, once worked out
  uintptr_t m_stack_guard_base = 0;
  uintptr_t m_stack_guard_at = 0;

  // A JIT option and the config setting it is read from
  struct JitSetting
  {
    bool JitBase::*member;
    const Config::Info<bool>* info;
  };
  static const JitSetting JIT_SETTINGS[23];

  bool DoesConfigNeedRefresh() const;
  void RefreshConfig();

  void InitFastmemArena();

  void InitBLROptimization();
  void ProtectStack();
  void UnprotectStack();
  void CleanUpAfterStackFault();

  bool CanMergeNextInstructions(int count) const;
  bool HasConstantCarry() const
  {
#ifdef _M_ARM_64
    return js.carryFlag == CarryFlag::ConstantTrue || js.carryFlag == CarryFlag::ConstantFalse;
#else
    return false;
#endif
  }

  bool ShouldHandleFPExceptionForInstruction(const PPCAnalyst::CodeOp* op) const;

public:
  JitBase(Core::System& system, enum cpu_core_kind core_kind);
  JitBase(const JitBase&) = delete;
  JitBase(JitBase&&) = delete;
  JitBase& operator=(const JitBase&) = delete;
  JitBase& operator=(JitBase&&) = delete;
  ~JitBase();

  static const u8* Dispatch(JitBase& jit);
  // These branch to the JIT this is
  JitBaseBlockCache* GetBlockCache();
  void Jit(u32 em_address);
  const CommonAsmRoutinesBase* GetAsmRoutines();
  bool HandleFault(uintptr_t access_address, SContext* ctx);
  // The game changed its page table (Jit64::RestoreFastmemAccesses)
  void RestoreFastmemAccesses();

  bool WantsPageTableMappings() const;
  bool HandleStackFault();

  static constexpr std::size_t code_buffer_size = 32000;

  // This should probably be removed from public:
  JitOptions jo{};
  JitState js{};

  Core::System& m_system;
  PowerPC::PowerPCState& m_ppc_state;
  mmu_t& m_mmu;
  symbol_db_t& m_ppc_symbol_db;
};

void JitTrampoline(JitBase& jit, u32 em_address);
