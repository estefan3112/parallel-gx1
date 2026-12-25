/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/Interpreter/Interpreter.h"

#include "Common/CommonFuncs.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Core/CoreTiming.h"
#include "Core/Debugger/Debugger_SymbolMap.h"
#include "Core/HLE/HLE.h"
#include "Core/HW/CPU.h"
#include "Core/PowerPC/Interpreter/ExceptionUtils.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PPCTables.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/SystemC.h"

/* Paired single instructions are illegal to execute if HID2.PSE is not set.
 * It's also illegal to execute psq_l, psq_lu, psq_st, and psq_stu if HID2.PSE is enabled,
 * but HID2.LSQE is not set. */
static INLINE bool is_invalid_paired(const ppc_state_t *state, UGeckoInstruction inst)
{
   const u32 opcode = inst.OPCD;
   if (opcode == 0x38 || opcode == 0x39 || opcode == 0x3C || opcode == 0x3D)
      return !HID2(*state).PSE || !HID2(*state).LSQE;
   return opcode == 4 && !HID2(*state).PSE;
}

static INLINE void update_pc(interpreter_t *interpreter)
{
   ppc_state_t *state   = interpreter->ppc_state;
   interpreter->last_pc = state->pc;
   state->pc            = state->npc;
}

void interp_construct(interpreter_t *interpreter, core_system_t *system, ppc_state_t *ppc_state,
      mmu_t *mmu, symbol_db_t *ppc_symbol_db)
{
   interpreter->base.kind     = CPU_CORE_INTERPRETER;
   interpreter->system        = system;
   interpreter->ppc_state     = ppc_state;
   interpreter->mmu           = mmu;
   interpreter->ppc_symbol_db = ppc_symbol_db;
   interpreter->prev_inst.hex = 0;
   interpreter->last_pc       = 0;
   interpreter->end_block     = false;
}

void interp_init(interpreter_t *interpreter)
{
   interpreter->end_block = false;
}

void interp_shutdown(interpreter_t *interpreter)
{
   (void)interpreter;
}

/* Whether a hook ran in the place of what is at address */
static bool handle_function_hooking(interpreter_t *interpreter, u32 address)
{
   UGeckoInstruction inst;
   u32 hook_index;
   const enum hle_hook_type type = hle_try_replace_function(interpreter->ppc_symbol_db, address,
         PPC_CORE_MODE_INTERPRETER, &hook_index);
   if (type == HLE_HOOK_NONE)
      return false;

   inst.hex = hook_index;
   interp_hle_function(interpreter, inst);
   return type != HLE_HOOK_START;
}

int interp_single_step_inner(interpreter_t *interpreter)
{
   ppc_state_t *state = interpreter->ppc_state;
   const ppc_op_info_t *opinfo;
   UGeckoInstruction inst;

   if (handle_function_hooking(interpreter, state->pc))
   {
      update_pc(interpreter);
      /* TODO: Does it make sense to use prev_inst here?
       * It seems like we should use the num_cycles for the instruction at PC instead
       * (prev_inst has not yet been updated) */
      return (int)ppc_get_op_info(interpreter->prev_inst)->num_cycles;
   }

   state->npc             = state->pc + 4;
   inst.hex               = mmu_read_opcode(interpreter->mmu, state->pc);
   interpreter->prev_inst = inst;
   opinfo                 = ppc_get_op_info(inst);

   if (inst.hex == 0) /* Memory exception on instruction fetch */
      interp_check_exceptions(interpreter);
   else if (is_invalid_paired(state, inst))
   {
      raise_program(state, PROGRAM_EXCEPTION_ILLEGAL);
      interp_check_exceptions(interpreter);
   }
   else if (!state->msr.FP && (opinfo->flags & FL_USE_FPU))
   {
      state->Exceptions |= EXCEPTION_FPU_UNAVAILABLE;
      interp_check_exceptions(interpreter);
   }
   else
   {
      opinfo->interpret(interpreter, inst);
      if (state->Exceptions & EXCEPTION_DSI)
         interp_check_exceptions(interpreter);
   }

   update_pc(interpreter);

   ppc_update_performance_monitor(opinfo->num_cycles, (opinfo->flags & FL_LOADSTORE) != 0,
         (opinfo->flags & FL_USE_FPU) != 0, state);
   return (int)opinfo->num_cycles;
}

void interp_single_step(interpreter_t *interpreter)
{
   ppc_state_t *state    = interpreter->ppc_state;
   core_timing_t *timing = core_system_timing(interpreter->system);

   /* Declare start of new slice */
   ct_advance(timing);

   interp_single_step_inner(interpreter);

   /* The interpreter ignores instruction timing information outside the 'fast runloop'. */
   timing->globals.slice_length = 1;
   state->downcount             = 0;

   if (state->Exceptions != 0)
   {
      ppc_check_exceptions(core_system_ppc(interpreter->system));
      state->pc = state->npc;
   }
}

int interp_run_block(interpreter_t *interpreter)
{
   int cycles             = 0;
   interpreter->end_block = false;
   while (!interpreter->end_block)
      cycles += interp_single_step_inner(interpreter);
   return cycles;
}

/* FastRun - inspired by GCemu (to imitate the JIT so that they can be compared). */
void interp_run(interpreter_t *interpreter)
{
   ppc_state_t *state       = interpreter->ppc_state;
   core_timing_t *timing    = core_system_timing(interpreter->system);
   const cpu_manager_t *cpu = core_system_cpu(interpreter->system);

   while (cpu_state(cpu) == CPU_STATE_RUNNING)
   {
      /* ct_advance ends the previous slice and declares the start of the next one so it must
       * always be called at the start. At boot, we are in slice -1 and must advance into slice 0
       * to get a correct slice length before executing any cycles. */
      ct_advance(timing);

      while (state->downcount > 0)
      {
         /* First, as what it runs may change the downcount */
         const int cycles  = interp_run_block(interpreter);
         state->downcount -= cycles;
      }
   }
}

void interp_unknown_instruction(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const ppc_state_t *state = interpreter->ppc_state;
   const u32 last_pc        = interpreter->last_pc;
   int i;

   common_log(COMMON_LOG_LNOTICE, COMMON_LOG_POWERPC, __FILE__, __LINE__, "Last PC = %08x : %08x",
         last_pc, mmu_host_read_u32(last_pc));
   debugger_print_callstack(interpreter->system, COMMON_LOG_POWERPC, COMMON_LOG_LNOTICE);
   for (i = 0; i < 32; i += 4)
      common_log(COMMON_LOG_LNOTICE, COMMON_LOG_POWERPC, __FILE__, __LINE__,
            "r%d: %#010x r%d: %#010x r%d: %#010x r%d: %#010x", i, state->gpr[i],
            i + 1, state->gpr[i + 1], i + 2, state->gpr[i + 2], i + 3, state->gpr[i + 3]);

   if (!common_msg_alert(true, COMMON_MSG_WARNING, COMMON_LOG_POWERPC, __FILE__, __LINE__,
         "IntCPU: Unknown instruction %08x at PC = %08x  last_PC = %08x  LR = %08x\n\n"
         "Ignore and continue?", inst.hex, state->pc, last_pc, LR(*state)))
      Crash();
   if (core_system_is_pause_on_panic(interpreter->system))
      cpu_break(core_system_cpu(interpreter->system));
}

void interp_clear_cache(interpreter_t *interpreter)
{
   /* There is none */
   (void)interpreter;
}

void interp_check_exceptions(interpreter_t *interpreter)
{
   ppc_check_exceptions(core_system_ppc(interpreter->system));
   interpreter->end_block = true;
}

const char *interp_name(const interpreter_t *interpreter)
{
   (void)interpreter;
#ifdef _ARCH_64
   return "Interpreter64";
#else
   return "Interpreter32";
#endif
}
