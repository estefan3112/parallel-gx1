// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/Interpreter/Interpreter.h"

#include <cinttypes>
#include <string>

#include <cstdio>

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Core/Config/MainSettings.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/Debugger/Debugger_SymbolMap.h"
#include "Core/HLE/HLE.h"
#include "Core/HW/CPU.h"
#include "Core/PowerPC/Interpreter/ExceptionUtils.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PPCTables.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"
#include "Core/SystemC.h"

namespace
{
// Determines whether or not the given instruction is one where its execution
// validity is determined by whether or not HID2's LSQE bit is set.
// In other words, if the instruction is psq_l, psq_lu, psq_st, or psq_stu
bool IsPairedSingleQuantizedNonIndexedInstruction(UGeckoInstruction inst)
{
  const u32 opcode = inst.OPCD;
  return opcode == 0x38 || opcode == 0x39 || opcode == 0x3C || opcode == 0x3D;
}

bool IsPairedSingleInstruction(UGeckoInstruction inst)
{
  return inst.OPCD == 4 || IsPairedSingleQuantizedNonIndexedInstruction(inst);
}
}  // namespace

// Checks if a given instruction would be illegal to execute if it's a paired single instruction.
//
// Paired single instructions are illegal to execute if HID2.PSE is not set.
// It's also illegal to execute psq_l, psq_lu, psq_st, and psq_stu if HID2.PSE is enabled,
// but HID2.LSQE is not set.
static bool IsInvalidPairedSingleExecution(const PowerPC::PowerPCState& ppc_state,
                                           UGeckoInstruction inst)
{
  if (!HID2(ppc_state).PSE && IsPairedSingleInstruction(inst))
    return true;

  return HID2(ppc_state).PSE && !HID2(ppc_state).LSQE &&
         IsPairedSingleQuantizedNonIndexedInstruction(inst);
}

static void interp_update_pc(interpreter_t* interpreter)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  interpreter->last_pc = ppc_state.pc;
  ppc_state.pc = ppc_state.npc;
}

void interp_construct(interpreter_t* interpreter, Core::System* system,
                      PowerPC::PowerPCState* ppc_state, mmu_t* mmu, symbol_db_t* ppc_symbol_db)
{
  interpreter->base.kind = CPU_CORE_INTERPRETER;
  interpreter->system = system;
  interpreter->ppc_state = ppc_state;
  interpreter->mmu = mmu;
  interpreter->ppc_symbol_db = ppc_symbol_db;
  interpreter->prev_inst.hex = 0;
  interpreter->last_pc = 0;
  interpreter->end_block = false;
}

void interp_init(interpreter_t* interpreter)
{
  interpreter->end_block = false;
}

void interp_shutdown(interpreter_t* interpreter)
{
}

static bool interp_handle_function_hooking(interpreter_t* interpreter, u32 address)
{
  u32 hook_index;
  const enum hle_hook_type type = hle_try_replace_function(
      interpreter->ppc_symbol_db, address, PPC_CORE_MODE_INTERPRETER, &hook_index);
  if (type == HLE_HOOK_NONE)
    return false;

  interp_hle_function(interpreter, hook_index);

  return type != HLE_HOOK_START;
}

int interp_single_step_inner(interpreter_t* interpreter)
{
  if (interp_handle_function_hooking(interpreter, interpreter->ppc_state->pc))
  {
    interp_update_pc(interpreter);
    // TODO: Does it make sense to use prev_inst here?
    // It seems like we should use the num_cycles for the instruction at PC instead
    // (prev_inst has not yet been updated)
    return PPCTables::GetOpInfo(interpreter->prev_inst, interpreter->ppc_state->pc)->num_cycles;
  }

  interpreter->ppc_state->npc = interpreter->ppc_state->pc + sizeof(UGeckoInstruction);
  interpreter->prev_inst.hex = mmu_read_opcode(interpreter->mmu, interpreter->ppc_state->pc);

  const GekkoOPInfo* opinfo =
      PPCTables::GetOpInfo(interpreter->prev_inst, interpreter->ppc_state->pc);

  if (interpreter->prev_inst.hex != 0)
  {
    if (IsInvalidPairedSingleExecution(*interpreter->ppc_state, interpreter->prev_inst))
    {
      GenerateProgramException(*interpreter->ppc_state, ProgramExceptionCause::IllegalInstruction);
      interp_check_exceptions(interpreter);
    }
    else if (interpreter->ppc_state->msr.FP)
    {
      interp_run_op(interpreter, interpreter->prev_inst);
      if ((interpreter->ppc_state->Exceptions & EXCEPTION_DSI) != 0)
      {
        interp_check_exceptions(interpreter);
      }
    }
    else
    {
      // check if we have to generate a FPU unavailable exception or a program exception.
      if ((opinfo->flags & FL_USE_FPU) != 0)
      {
        interpreter->ppc_state->Exceptions |= EXCEPTION_FPU_UNAVAILABLE;
        interp_check_exceptions(interpreter);
      }
      else
      {
        interp_run_op(interpreter, interpreter->prev_inst);
        if ((interpreter->ppc_state->Exceptions & EXCEPTION_DSI) != 0)
        {
          interp_check_exceptions(interpreter);
        }
      }
    }
  }
  else
  {
    // Memory exception on instruction fetch
    interp_check_exceptions(interpreter);
  }

  interp_update_pc(interpreter);

  PowerPC::UpdatePerformanceMonitor(opinfo->num_cycles, (opinfo->flags & FL_LOADSTORE) != 0,
                                    (opinfo->flags & FL_USE_FPU) != 0, *interpreter->ppc_state);
  return opinfo->num_cycles;
}

void interp_single_step(interpreter_t* interpreter)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  auto& core_timing = interpreter->system->GetCoreTiming();
  auto& core_timing_globals = core_timing.globals;

  // Declare start of new slice
  ct_advance(&core_timing);

  interp_single_step_inner(interpreter);

  // The interpreter ignores instruction timing information outside the 'fast runloop'.
  core_timing_globals.slice_length = 1;
  ppc_state.downcount = 0;

  if (ppc_state.Exceptions != 0)
  {
    ppc_check_exceptions(interpreter->system->GetPowerPC());
    ppc_state.pc = ppc_state.npc;
  }
}

int interp_run_block(interpreter_t* interpreter)
{
  int cycles = 0;
  interpreter->end_block = false;
  while (!interpreter->end_block)
    cycles += interp_single_step_inner(interpreter);
  return cycles;
}

// FastRun - inspired by GCemu (to imitate the JIT so that they can be compared).
void interp_run(interpreter_t* interpreter)
{
  PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  auto& core_timing = interpreter->system->GetCoreTiming();
  cpu_manager_t* const cpu = &interpreter->system->GetCPU();
  while (cpu_state(cpu) == CPU_STATE_RUNNING)
  {
    // CoreTiming Advance() ends the previous slice and declares the start of the next
    // one so it must always be called at the start. At boot, we are in slice -1 and must
    // advance into slice 0 to get a correct slice length before executing any cycles.
    ct_advance(&core_timing);

    while (ppc_state.downcount > 0)
      ppc_state.downcount -= interp_run_block(interpreter);
  }
}

void interp_unknown_instruction(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ASSERT(core_is_cpu_thread());
  auto& system = (*interpreter->system);

  const u32 last_pc = interpreter->last_pc;
  const u32 opcode = mmu_host_read_u32(last_pc);
  NOTICE_LOG(POWERPC, "Last PC = %08x : %08x", last_pc, opcode);
  Dolphin_Debugger::PrintCallstack(COMMON_LOG_POWERPC, COMMON_LOG_LNOTICE);

  const PowerPC::PowerPCState& ppc_state = *interpreter->ppc_state;
  NOTICE_LOG(POWERPC,
             "\nIntCPU: Unknown instruction %08x at PC = %08x  last_PC = %08x  LR = %08x\n",
             inst.hex, ppc_state.pc, last_pc, LR(ppc_state));
  for (int i = 0; i < 32; i += 4)
  {
    NOTICE_LOG(POWERPC, "r%d: %#010x r%d: %#010x r%d: %#010x r%d: %#010x", i, ppc_state.gpr[i],
               i + 1, ppc_state.gpr[i + 1], i + 2, ppc_state.gpr[i + 2], i + 3,
               ppc_state.gpr[i + 3]);
  }
  ASSERT_MSG(POWERPC, 0,
             "\nIntCPU: Unknown instruction %08x at PC = %08x  last_PC = %08x  LR = %08x\n",
             inst.hex, ppc_state.pc, last_pc, LR(ppc_state));
  if (system.IsPauseOnPanicMode())
    cpu_break(&system.GetCPU());
}

void interp_clear_cache(interpreter_t* interpreter)
{
  // Do nothing.
}

void interp_check_exceptions(interpreter_t* interpreter)
{
  ppc_check_exceptions(interpreter->system->GetPowerPC());
  interpreter->end_block = true;
}

const char* interp_name(const interpreter_t* interpreter)
{
#ifdef _ARCH_64
  return "Interpreter64";
#else
  return "Interpreter32";
#endif
}
