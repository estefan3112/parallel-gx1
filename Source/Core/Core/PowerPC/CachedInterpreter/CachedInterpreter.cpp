// Copyright 2014 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/CachedInterpreter/CachedInterpreter.h"

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/HLE/HLE.h"
#include "Core/HW/CPU.h"
#include "Core/Host.h"
#include "Core/PowerPC/Gekko.h"
#include "Core/PowerPC/Interpreter/Interpreter.h"
#include "Core/PowerPC/Jit64Common/Jit64Constants.h"
#include "Core/PowerPC/PPCAnalyst.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"

// The callbacks and their operands, which lie in the code after them: whole multiples of a pointer.
// Each returns the distance to the next callback, or 0 to leave the block.
namespace
{
struct EndBlockOperands
{
  u32 downcount;
  u32 num_load_stores;
  u32 num_fp_inst;
  u32 pad;
};

struct InterpretOperands
{
  interpreter_t* interpreter;
  interp_instruction_t func;
  u32 current_pc;
  UGeckoInstruction inst;
};

struct InterpretAndCheckExceptionsOperands
{
  InterpretOperands interpret;
  power_pc_t* power_pc;
  u32 downcount;
  u32 pad;
};

struct HLEFunctionOperands
{
  u32 current_pc;
  u32 hook_index;
};

struct WriteBrokenBlockNPCOperands
{
  u32 current_pc;
  u32 pad;
};

struct CheckFPUOperands
{
  power_pc_t* power_pc;
  u32 current_pc;
  u32 downcount;
};

struct CheckIdleOperands
{
  core_timing_t* core_timing;
  u32 idle_pc;
  u32 pad;
};
}  // namespace

#define NEXT_CALLBACK(operands) static_cast<s32>(sizeof(cached_callback_t) + sizeof(*(operands)))

static s32 EndBlock(void* state, const void* data)
{
  auto* const ppc_state = static_cast<PowerPC::PowerPCState*>(state);
  const auto* const operands = static_cast<const EndBlockOperands*>(data);
  ppc_state->pc = ppc_state->npc;
  ppc_state->downcount -= operands->downcount;
  PowerPC::UpdatePerformanceMonitor(operands->downcount, operands->num_load_stores,
                                    operands->num_fp_inst, *ppc_state);
  return 0;
}

static s32 Interpret(void*, const void* data)
{
  const auto* const operands = static_cast<const InterpretOperands*>(data);
  operands->func(operands->interpreter, operands->inst);
  return NEXT_CALLBACK(operands);
}

static s32 InterpretWritePC(void* state, const void* data)
{
  auto* const ppc_state = static_cast<PowerPC::PowerPCState*>(state);
  const auto* const operands = static_cast<const InterpretOperands*>(data);
  ppc_state->pc = operands->current_pc;
  ppc_state->npc = operands->current_pc + 4;
  operands->func(operands->interpreter, operands->inst);
  return NEXT_CALLBACK(operands);
}

static s32 InterpretAndCheckExceptions(void* state, const void* data)
{
  auto* const ppc_state = static_cast<PowerPC::PowerPCState*>(state);
  const auto* const operands = static_cast<const InterpretAndCheckExceptionsOperands*>(data);
  operands->interpret.func(operands->interpret.interpreter, operands->interpret.inst);

  if ((ppc_state->Exceptions & (EXCEPTION_DSI | EXCEPTION_PROGRAM)) != 0)
  {
    ppc_state->pc = operands->interpret.current_pc;
    ppc_state->downcount -= operands->downcount;
    ppc_check_exceptions(operands->power_pc);
    return 0;
  }
  return NEXT_CALLBACK(operands);
}

static s32 InterpretAndCheckExceptionsWritePC(void* state, const void* data)
{
  auto* const ppc_state = static_cast<PowerPC::PowerPCState*>(state);
  const auto* const operands = static_cast<const InterpretAndCheckExceptionsOperands*>(data);
  ppc_state->pc = operands->interpret.current_pc;
  ppc_state->npc = operands->interpret.current_pc + 4;
  return InterpretAndCheckExceptions(state, data);
}

static s32 HLEFunction(void* state, const void* data)
{
  auto* const ppc_state = static_cast<PowerPC::PowerPCState*>(state);
  const auto* const operands = static_cast<const HLEFunctionOperands*>(data);
  ppc_state->pc = operands->current_pc;
  hle_execute(operands->hook_index);
  return NEXT_CALLBACK(operands);
}

static s32 WriteBrokenBlockNPC(void* state, const void* data)
{
  auto* const ppc_state = static_cast<PowerPC::PowerPCState*>(state);
  const auto* const operands = static_cast<const WriteBrokenBlockNPCOperands*>(data);
  ppc_state->npc = operands->current_pc;
  return NEXT_CALLBACK(operands);
}

static s32 CheckFPU(void* state, const void* data)
{
  auto* const ppc_state = static_cast<PowerPC::PowerPCState*>(state);
  const auto* const operands = static_cast<const CheckFPUOperands*>(data);
  if (!ppc_state->msr.FP)
  {
    ppc_state->pc = operands->current_pc;
    ppc_state->downcount -= operands->downcount;
    ppc_state->Exceptions |= EXCEPTION_FPU_UNAVAILABLE;
    ppc_check_exceptions(operands->power_pc);
    return 0;
  }
  return NEXT_CALLBACK(operands);
}

static s32 CheckIdle(void* state, const void* data)
{
  const auto* const ppc_state = static_cast<const PowerPC::PowerPCState*>(state);
  const auto* const operands = static_cast<const CheckIdleOperands*>(data);
  if (ppc_state->npc == operands->idle_pc)
    ct_idle(operands->core_timing);
  return NEXT_CALLBACK(operands);
}

CachedInterpreter::CachedInterpreter(Core::System& system)
    : JitBase(system, CPU_CORE_CACHED_INTERPRETER), m_block_cache(*this)
{
}

CachedInterpreter::~CachedInterpreter()
{
  cached_block_free(&m_code);
  free_range_set_free(&m_free_ranges);
}

void CachedInterpreter::Init()
{
  RefreshConfig();

  cached_block_alloc(&m_code, CODE_SIZE);
  ResetFreeMemoryRanges();

  jo.enableBlocklink = false;

  m_block_cache.Init();

  code_block.m_stats = &js.st;
  code_block.m_gpa = &js.gpa;
  code_block.m_fpa = &js.fpa;
}

void CachedInterpreter::Shutdown()
{
  m_block_cache.Shutdown();
}

void CachedInterpreter::ExecuteOneBlock()
{
  const u8* normal_entry = m_block_cache.Dispatch();
  if (!normal_entry)
  {
    Jit(m_ppc_state.pc);
    return;
  }

  PowerPC::PowerPCState* const ppc_state = &m_ppc_state;
  while (true)
  {
    const cached_callback_t callback = *reinterpret_cast<const cached_callback_t*>(normal_entry);
    const u8* payload = normal_entry + sizeof(callback);
    // Direct dispatch to the most commonly used callbacks for better performance
    if (callback == Interpret) [[likely]]
    {
      Interpret(ppc_state, payload);
      normal_entry = payload + sizeof(InterpretOperands);
    }
    else if (callback == InterpretWritePC)
    {
      InterpretWritePC(ppc_state, payload);
      normal_entry = payload + sizeof(InterpretOperands);
    }
    else if (callback == EndBlock)
    {
      EndBlock(ppc_state, payload);
      break;
    }
    else
    {
      const s32 distance = callback(ppc_state, payload);
      if (!distance)
        break;
      normal_entry += distance;
    }
  }
}

void CachedInterpreter::Run()
{
  auto& core_timing = m_system.GetCoreTiming();

  const cpu_state_t* state_ptr = cpu_state_ptr(&m_system.GetCPU());
  while (*state_ptr == CPU_STATE_RUNNING)
  {
    // Start new timing slice
    // NOTE: Exceptions may change PC
    ct_advance(&core_timing);

    do
    {
      ExecuteOneBlock();
    } while (m_ppc_state.downcount > 0 && *state_ptr == CPU_STATE_RUNNING);
  }
}

void CachedInterpreter::SingleStep()
{
  // Enter new timing slice
  ct_advance(&m_system.GetCoreTiming());
  ExecuteOneBlock();
}

bool CachedInterpreter::HandleFunctionHooking(u32 address)
{
  // CachedInterpreter inherits from JitBase and is considered a JIT by relevant code.
  // (see JitInterface and how m_mode is set within PowerPC.cpp)
  u32 hook_index;
  const enum hle_hook_type type =
      hle_try_replace_function(&m_ppc_symbol_db, address, PPC_CORE_MODE_JIT, &hook_index);
  if (type == HLE_HOOK_NONE)
    return false;

  if (auto* const operands = static_cast<HLEFunctionOperands*>(
          cached_emitter_write(&m_code.emit, HLEFunction, sizeof(HLEFunctionOperands))))
    *operands = {address, hook_index};

  if (type != HLE_HOOK_REPLACE)
    return false;

  js.downcountAmount += js.st.numCycles;
  WriteEndBlock();
  return true;
}

void CachedInterpreter::WriteEndBlock()
{
  if (auto* const operands = static_cast<EndBlockOperands*>(
          cached_emitter_write(&m_code.emit, EndBlock, sizeof(EndBlockOperands))))
    *operands = {js.downcountAmount, js.numLoadStoreInst, js.numFloatingPointInst, 0};
}

bool CachedInterpreter::SetEmitterStateToFreeCodeRegion()
{
  const free_range_t free = free_range_set_largest(&m_free_ranges);
  if (!free.from)
  {
    WARN_LOG(DYNA_REC, "Failed to find free memory region in code region.");
    return false;
  }
  cached_block_set_code_ptr(&m_code, free.from, free.to);
  return true;
}

void CachedInterpreter::FreeRanges()
{
  for (const auto& [from, to] : m_block_cache.GetRangesToFree())
    free_range_set_insert(&m_free_ranges, from, to);
  m_block_cache.ClearRangesToFree();
}

void CachedInterpreter::ResetFreeMemoryRanges()
{
  free_range_set_clear(&m_free_ranges);
  free_range_set_insert(&m_free_ranges, m_code.region, m_code.region + m_code.region_size);
}

void CachedInterpreter::Jit(u32 em_address)
{
  if (em_address == m_no_space_address)
    InterpretBlock(em_address);
  else
    Jit(em_address, true);
}

void CachedInterpreter::Jit(u32 em_address, bool clear_cache_and_retry_on_failure)
{
  if (cached_block_is_almost_full(&m_code) || g_core_config.jit_no_block_cache)
  {
    ClearCache();
  }
  FreeRanges();

  const u32 nextPC = analyzer.Analyze(em_address, &code_block, m_code_buffer, code_buffer_size);
  if (code_block.m_memory_exception)
  {
    // Address of instruction could not be translated
    m_ppc_state.npc = nextPC;
    m_ppc_state.Exceptions |= EXCEPTION_ISI;
    ppc_check_exceptions(m_system.GetPowerPC());
    WARN_LOG(POWERPC, "ISI exception at %#010x", nextPC);
    return;
  }

  if (SetEmitterStateToFreeCodeRegion())
  {
    JitBlock* b = m_block_cache.AllocateBlock(em_address);
    b->normalEntry = b->near_begin = m_code.emit.code;

    if (DoJit(em_address, b, nextPC))
    {
      // Record what memory region was used so we know what to free if this block gets invalidated.
      b->near_end = m_code.emit.code;
      b->far_begin = b->far_end = nullptr;

      // Mark the memory region that this code block uses in the free ranges.
      if (b->near_begin != b->near_end)
        free_range_set_erase(&m_free_ranges, b->near_begin, b->near_end);

      m_block_cache.FinalizeBlock(*b, jo.enableBlocklink, code_block, m_code_buffer);
      return;
    }
  }

  if (clear_cache_and_retry_on_failure)
  {
    WARN_LOG(DYNA_REC, "flushing code caches, please report if this happens a lot");
    ClearCache();
    Jit(em_address, false);
    return;
  }

  // With the whole cache free this block does not fit: it runs without being compiled
  InterpretBlock(em_address);
}

bool CachedInterpreter::DoJit(u32 em_address, JitBlock* b, u32 nextPC)
{
  js.blockStart = em_address;
  js.firstFPInstructionFound = false;
  js.fifoBytesSinceCheck = 0;
  js.downcountAmount = 0;
  js.numLoadStoreInst = 0;
  js.numFloatingPointInst = 0;
  js.curBlock = b;

  interpreter_t* const interpreter = m_system.GetInterpreter();
  power_pc_t* const power_pc = m_system.GetPowerPC();

  for (u32 i = 0; i < code_block.m_num_instructions; i++)
  {
    PPCAnalyst::CodeOp& op = m_code_buffer[i];
    js.op = &op;

    js.compilerPC = op.address;
    js.instructionsLeft = (code_block.m_num_instructions - 1) - i;
    js.downcountAmount += op.opinfo->num_cycles;
    if (op.opinfo->flags & FL_LOADSTORE)
      ++js.numLoadStoreInst;
    if (op.opinfo->flags & FL_USE_FPU)
      ++js.numFloatingPointInst;

    if (HandleFunctionHooking(js.compilerPC))
      break;

    if (!op.skip)
    {
      if (!js.firstFPInstructionFound && (op.opinfo->flags & FL_USE_FPU) != 0)
      {
        if (auto* const operands = static_cast<CheckFPUOperands*>(
                cached_emitter_write(&m_code.emit, CheckFPU, sizeof(CheckFPUOperands))))
          *operands = {power_pc, js.compilerPC, js.downcountAmount};
        js.firstFPInstructionFound = true;
      }

      // Instruction may cause a DSI Exception or Program Exception.
      if ((jo.memcheck && (op.opinfo->flags & FL_LOADSTORE) != 0) ||
          (!op.canEndBlock && ShouldHandleFPExceptionForInstruction(&op)))
      {
        const cached_callback_t callback =
            op.canEndBlock ? InterpretAndCheckExceptionsWritePC : InterpretAndCheckExceptions;
        if (auto* const operands =
                static_cast<InterpretAndCheckExceptionsOperands*>(cached_emitter_write(
                    &m_code.emit, callback, sizeof(InterpretAndCheckExceptionsOperands))))
        {
          operands->interpret = {interpreter, interp_get_op(op.inst), js.compilerPC, op.inst};
          operands->power_pc = power_pc;
          operands->downcount = js.downcountAmount;
          operands->pad = 0;
        }
      }
      else
      {
        const cached_callback_t callback = op.canEndBlock ? InterpretWritePC : Interpret;
        if (auto* const operands = static_cast<InterpretOperands*>(
                cached_emitter_write(&m_code.emit, callback, sizeof(InterpretOperands))))
          *operands = {interpreter, interp_get_op(op.inst), js.compilerPC, op.inst};
      }

      if (op.branchIsIdleLoop)
      {
        if (auto* const operands = static_cast<CheckIdleOperands*>(
                cached_emitter_write(&m_code.emit, CheckIdle, sizeof(CheckIdleOperands))))
          *operands = {&m_system.GetCoreTiming(), js.blockStart, 0};
      }
      if (op.canEndBlock)
        WriteEndBlock();
    }
  }
  if (code_block.m_broken)
  {
    if (auto* const operands = static_cast<WriteBrokenBlockNPCOperands*>(cached_emitter_write(
            &m_code.emit, WriteBrokenBlockNPC, sizeof(WriteBrokenBlockNPCOperands))))
      *operands = {nextPC, 0};
    WriteEndBlock();
  }

  if (m_code.emit.write_failed)
  {
    WARN_LOG(DYNA_REC, "JIT ran out of space in code region during code generation.");
    return false;
  }
  return true;
}

void CachedInterpreter::ClearCache()
{
  m_block_cache.Clear();
  m_block_cache.ClearRangesToFree();
  cached_block_clear(&m_code);
  ResetFreeMemoryRanges();
  RefreshConfig();
}

