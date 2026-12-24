// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/JitCommon/JitBase.h"

#include "Core/PowerPC/CachedInterpreter/CachedInterpreter.h"
#ifdef _M_X86_64
#include "Core/PowerPC/Jit64/Jit.h"
#endif
#ifdef _M_ARM_64
#include "Core/PowerPC/JitArm64/Jit.h"
#endif

#include <algorithm>
#include <cinttypes>
#include <utility>

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/MemoryUtil.h"

#include "Core/CPUThreadConfigCallback.h"
#include "Core/Config/MainSettings.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/HW/CPU.h"
#include "Core/MemTools.h"
#include "Core/PowerPC/Interpreter/Interpreter.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PPCAnalyst.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"

// The BLR optimization runs the guest's calls and returns as the host's own, so guest code that
// calls without returning leaves its frames on the host's stack. What bounds them:
// - The end of every timing slice, which every exit checks for, drops the frames when more than
//   BLR_STACK_BUDGET of them are left. A frame is 16 bytes and its call costs a cycle at least, so
//   a slice of 20000 cycles leaves 320 KiB at most, times the overclock: 2.5 MiB at the 8x that
//   the clock option and a patch's field rate can reach. The CPU thread's own stack
//   (Core::CPU_THREAD_STACK_SIZE) holds that, and its calls check nothing.
// - On the frontend's thread (single core), whose stack is not the core's to size, each call checks
//   the budget first, and past it drops the frames and goes through the dispatcher.
// A return whose frame was dropped finds no match, and goes through the dispatcher too.

const JitBase::JitSetting JitBase::JIT_SETTINGS[23] = {
    {&JitBase::bJITOff, &MAIN_DEBUG_JIT_OFF},
    {&JitBase::bJITLoadStoreOff, &MAIN_DEBUG_JIT_LOAD_STORE_OFF},
    {&JitBase::bJITLoadStorelXzOff, &MAIN_DEBUG_JIT_LOAD_STORE_LXZ_OFF},
    {&JitBase::bJITLoadStorelwzOff, &MAIN_DEBUG_JIT_LOAD_STORE_LWZ_OFF},
    {&JitBase::bJITLoadStorelbzxOff, &MAIN_DEBUG_JIT_LOAD_STORE_LBZX_OFF},
    {&JitBase::bJITLoadStoreFloatingOff, &MAIN_DEBUG_JIT_LOAD_STORE_FLOATING_OFF},
    {&JitBase::bJITLoadStorePairedOff, &MAIN_DEBUG_JIT_LOAD_STORE_PAIRED_OFF},
    {&JitBase::bJITFloatingPointOff, &MAIN_DEBUG_JIT_FLOATING_POINT_OFF},
    {&JitBase::bJITIntegerOff, &MAIN_DEBUG_JIT_INTEGER_OFF},
    {&JitBase::bJITPairedOff, &MAIN_DEBUG_JIT_PAIRED_OFF},
    {&JitBase::bJITSystemRegistersOff, &MAIN_DEBUG_JIT_SYSTEM_REGISTERS_OFF},
    {&JitBase::bJITBranchOff, &MAIN_DEBUG_JIT_BRANCH_OFF},
    {&JitBase::bJITRegisterCacheOff, &MAIN_DEBUG_JIT_REGISTER_CACHE_OFF},
    {&JitBase::m_enable_branch_following, &MAIN_JIT_FOLLOW_BRANCH},
    {&JitBase::m_enable_float_exceptions, &MAIN_FLOAT_EXCEPTIONS},
    {&JitBase::m_enable_div_by_zero_exceptions, &MAIN_DIVIDE_BY_ZERO_EXCEPTIONS},
    {&JitBase::m_low_dcbz_hack, &MAIN_LOW_DCBZ_HACK},
    {&JitBase::m_fprf, &MAIN_FPRF},
    {&JitBase::m_accurate_nans, &MAIN_ACCURATE_NANS},
    {&JitBase::m_accurate_fmadds, &MAIN_ACCURATE_FMADDS},
    {&JitBase::m_fastmem_enabled, &MAIN_FASTMEM},
    {&JitBase::m_page_table_fastmem_enabled, &MAIN_PAGE_TABLE_FASTMEM},
    {&JitBase::m_accurate_cpu_cache_enabled, &MAIN_ACCURATE_CPU_CACHE},
};

const u8* JitBase::Dispatch(JitBase& jit)
{
  return jit.GetBlockCache()->Dispatch();
}

void JitTrampoline(JitBase& jit, u32 em_address)
{
  jit.Jit(em_address);
}

JitBase::JitBase(Core::System& system, enum cpu_core_kind core_kind)
    : cpu_core_t{u8(core_kind)}, m_code_buffer(new PPCAnalyst::CodeOp[code_buffer_size]()),
      m_system(system), m_ppc_state(system.GetPPCState()), m_mmu(system.GetMMU()),
      m_ppc_symbol_db(system.GetPPCSymbolDB())
{
  address_set_init(&js.fifoWriteAddresses, 1024);
  address_set_init(&js.pairedQuantizeAddresses, 1024);
  address_set_init(&js.noSpeculativeConstantsAddresses, 1024);
  m_registered_config_callback_id = cpu_config_add_callback(
      [](void* user) {
        JitBase* const jit = static_cast<JitBase*>(user);
        if (jit->DoesConfigNeedRefresh())
          cpu_core_clear_cache(jit);
      },
      this);
  // The JIT is responsible for calling RefreshConfig on Init and ClearCache
}

JitBase::~JitBase()
{
  delete[] m_code_buffer;
  cpu_config_remove_callback(m_registered_config_callback_id);
  address_set_free(&js.fifoWriteAddresses);
  address_set_free(&js.pairedQuantizeAddresses);
  address_set_free(&js.noSpeculativeConstantsAddresses);
}

bool JitBase::DoesConfigNeedRefresh() const
{
  for (const JitSetting& setting : JIT_SETTINGS)
  {
    if (this->*setting.member != config_get_bool(setting.info))
      return true;
  }
  return false;
}

void JitBase::RefreshConfig()
{
  const bool wanted_page_table_mappings = WantsPageTableMappings();

  for (const JitSetting& setting : JIT_SETTINGS)
    this->*setting.member = config_get_bool(setting.info);

  if (m_accurate_cpu_cache_enabled)
  {
    m_fastmem_enabled = false;
    // This hack is unneeded if the data cache is being emulated.
    m_low_dcbz_hack = false;
  }

  analyzer.SetBranchFollowingEnabled(m_enable_branch_following);
  analyzer.SetFloatExceptionsEnabled(m_enable_float_exceptions);
  analyzer.SetDivByZeroExceptionsEnabled(m_enable_div_by_zero_exceptions);

  jo.fastmem = m_fastmem_enabled && jo.fastmem_arena && EMM::IsExceptionHandlerSupported();
  jo.memcheck = m_system.IsMMUMode() || m_system.IsPauseOnPanicMode();
  jo.fp_exceptions = m_enable_float_exceptions;
  jo.div_by_zero_exceptions = m_enable_div_by_zero_exceptions;

  if (wanted_page_table_mappings != WantsPageTableMappings())
  {
    // Mustn't call this if we're still initializing - it'll cause a crash
    if (Core::IsRunning(m_system))
      mmu_page_table_updated(&m_system.GetMMU());
  }
}

bool JitBase::WantsPageTableMappings() const
{
  return jo.fastmem && m_page_table_fastmem_enabled;
}

void JitBase::InitFastmemArena()
{
  auto& memory = m_system.GetMemory();
  jo.fastmem_arena = config_get_bool(&MAIN_FASTMEM_ARENA) && mem_init_fastmem_arena(&memory);
}

void JitBase::InitBLROptimization()
{
  m_enable_blr_optimization = jo.enableBlocklink;
  m_check_blr_stack = !m_system.IsDualCoreMode();
}

bool JitBase::CanMergeNextInstructions(int count) const
{
  if (cpu_is_stepping(&m_system.GetCPU()) || js.instructionsLeft < count)
    return false;
  return true;
}

bool JitBase::ShouldHandleFPExceptionForInstruction(const PPCAnalyst::CodeOp* op) const
{
  if (jo.fp_exceptions)
    return (op->opinfo->flags & FL_FLOAT_EXCEPTION) != 0;
  else if (jo.div_by_zero_exceptions)
    return (op->opinfo->flags & FL_FLOAT_DIV) != 0;
  else
    return false;
}

#ifdef _M_X86_64
#define JIT_JIT64(call)                                                                            \
  case CPU_CORE_JIT64:                                                                             \
    return static_cast<Jit64*>(this)->call;
#else
#define JIT_JIT64(call)
#endif
#ifdef _M_ARM_64
#define JIT_JITARM64(call)                                                                         \
  case CPU_CORE_JITARM64:                                                                          \
    return static_cast<JitArm64*>(this)->call;
#else
#define JIT_JITARM64(call)
#endif

/* The call made on the JIT this is; @none: what a kind that is no JIT gives */
#define JIT_CALL(call, none)                                                                       \
  switch (kind)                                                                                    \
  {                                                                                                \
  case CPU_CORE_CACHED_INTERPRETER:                                                                \
    return static_cast<CachedInterpreter*>(this)->call;                                            \
    JIT_JIT64(call)                                                                                \
    JIT_JITARM64(call)                                                                             \
  default:                                                                                         \
    return none;                                                                                   \
  }

JitBaseBlockCache* JitBase::GetBlockCache()
{
  JIT_CALL(GetBlockCache(), nullptr)
}

void JitBase::Jit(u32 em_address)
{
  JIT_CALL(Jit(em_address), void())
}

void JitBase::InterpretBlock(u32 em_address)
{
  if (em_address != m_no_space_address)
  {
    m_no_space_address = em_address;
    ERROR_LOG(DYNA_REC, "No code space for the block at %08x, interpreting it", em_address);
  }
  m_ppc_state.downcount -= interp_run_block(m_system.GetInterpreter());
  jiti_update_membase(m_system.GetJitInterface());
}

const CommonAsmRoutinesBase* JitBase::GetAsmRoutines()
{
  JIT_CALL(GetAsmRoutines(), nullptr)
}

bool JitBase::HandleFault(uintptr_t access_address, SContext* ctx)
{
  JIT_CALL(HandleFault(access_address, ctx), false)
}

void JitBase::RestoreFastmemAccesses()
{
#ifdef _M_X86_64
  if (kind == CPU_CORE_JIT64)
    static_cast<Jit64*>(this)->RestoreFastmemAccesses();
#endif
}
