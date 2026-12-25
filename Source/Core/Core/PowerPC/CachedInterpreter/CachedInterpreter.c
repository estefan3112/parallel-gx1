/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>

#include "Common/CommonTypes.h"
#include "Common/FreeRangeSet.h"
#include "Common/Logging/LogC.h"
#include "Core/ConfigManager.h"
#include "Core/CoreTiming.h"
#include "Core/HLE/HLE.h"
#include "Core/HW/CPU.h"
#include "Core/PowerPC/CachedInterpreter/CachedInterpreterEmitter.h"
#include "Core/PowerPC/Gekko.h"
#include "Core/PowerPC/Interpreter/Interpreter.h"
#include "Core/PowerPC/JitCommon/JitBase.h"
#include "Core/PowerPC/PPCAnalyst.h"
#include "Core/PowerPC/PPCTables.h"
#include "Core/PowerPC/PowerPC.h"

#define CODE_SIZE (128 * 1024 * 1024)

typedef struct cached_interp
{
   jit_base_t jit; /* first: the JIT it is */
   cached_code_block_t code;
   free_range_set_t free_ranges;
} cached_interp_t;

/* ---- The callbacks and their operands, which lie in the code after them: whole multiples of a
 * pointer. Each returns the distance to the next callback, or 0 to leave the block. */

typedef struct end_block_operands
{
   u32 downcount;
   u32 num_load_stores;
   u32 num_fp_inst;
   u32 pad;
} end_block_operands_t;

typedef struct interpret_operands
{
   interpreter_t *interpreter;
   interp_instruction_t func;
   u32 current_pc;
   UGeckoInstruction inst;
} interpret_operands_t;

typedef struct interpret_check_operands
{
   interpret_operands_t interpret;
   power_pc_t *power_pc;
   u32 downcount;
   u32 pad;
} interpret_check_operands_t;

typedef struct hle_function_operands
{
   u32 current_pc;
   u32 hook_index;
} hle_function_operands_t;

typedef struct write_npc_operands
{
   u32 npc;
   u32 pad;
} write_npc_operands_t;

typedef struct check_fpu_operands
{
   power_pc_t *power_pc;
   u32 current_pc;
   u32 downcount;
} check_fpu_operands_t;

typedef struct check_idle_operands
{
   core_timing_t *core_timing;
   u32 idle_pc;
   u32 pad;
} check_idle_operands_t;

#define NEXT_CALLBACK(operands) ((s32)(sizeof(cached_callback_t) + sizeof(*(operands))))

static s32 end_block(void *user, const void *data)
{
   ppc_state_t *state                   = (ppc_state_t*)user;
   const end_block_operands_t *operands = (const end_block_operands_t*)data;
   state->pc         = state->npc;
   state->downcount -= operands->downcount;
   ppc_update_performance_monitor(operands->downcount, operands->num_load_stores,
         operands->num_fp_inst, state);
   return 0;
}

static s32 interpret(void *user, const void *data)
{
   const interpret_operands_t *operands = (const interpret_operands_t*)data;
   (void)user;
   operands->func(operands->interpreter, operands->inst);
   return NEXT_CALLBACK(operands);
}

static s32 interpret_write_pc(void *user, const void *data)
{
   ppc_state_t *state                   = (ppc_state_t*)user;
   const interpret_operands_t *operands = (const interpret_operands_t*)data;
   state->pc  = operands->current_pc;
   state->npc = operands->current_pc + 4;
   operands->func(operands->interpreter, operands->inst);
   return NEXT_CALLBACK(operands);
}

static s32 interpret_check(void *user, const void *data)
{
   ppc_state_t *state                         = (ppc_state_t*)user;
   const interpret_check_operands_t *operands = (const interpret_check_operands_t*)data;
   operands->interpret.func(operands->interpret.interpreter, operands->interpret.inst);

   if (state->Exceptions & (EXCEPTION_DSI | EXCEPTION_PROGRAM))
   {
      state->pc         = operands->interpret.current_pc;
      state->downcount -= operands->downcount;
      ppc_check_exceptions(operands->power_pc);
      return 0;
   }
   return NEXT_CALLBACK(operands);
}

static s32 interpret_check_write_pc(void *user, const void *data)
{
   ppc_state_t *state                         = (ppc_state_t*)user;
   const interpret_check_operands_t *operands = (const interpret_check_operands_t*)data;
   state->pc  = operands->interpret.current_pc;
   state->npc = operands->interpret.current_pc + 4;
   return interpret_check(user, data);
}

static s32 hle_function(void *user, const void *data)
{
   const hle_function_operands_t *operands = (const hle_function_operands_t*)data;
   ((ppc_state_t*)user)->pc = operands->current_pc;
   hle_execute(operands->hook_index);
   return NEXT_CALLBACK(operands);
}

/* The NPC after a block that is cut off */
static s32 write_npc(void *user, const void *data)
{
   const write_npc_operands_t *operands = (const write_npc_operands_t*)data;
   ((ppc_state_t*)user)->npc = operands->npc;
   return NEXT_CALLBACK(operands);
}

static s32 check_fpu(void *user, const void *data)
{
   ppc_state_t *state                   = (ppc_state_t*)user;
   const check_fpu_operands_t *operands = (const check_fpu_operands_t*)data;
   if (!state->msr.FP)
   {
      state->pc          = operands->current_pc;
      state->downcount  -= operands->downcount;
      state->Exceptions |= EXCEPTION_FPU_UNAVAILABLE;
      ppc_check_exceptions(operands->power_pc);
      return 0;
   }
   return NEXT_CALLBACK(operands);
}

static s32 check_idle(void *user, const void *data)
{
   const check_idle_operands_t *operands = (const check_idle_operands_t*)data;
   if (((const ppc_state_t*)user)->npc == operands->idle_pc)
      ct_idle(operands->core_timing);
   return NEXT_CALLBACK(operands);
}

/* ---- The code space */

static void reset_free_ranges(cached_interp_t *ci)
{
   free_range_set_clear(&ci->free_ranges);
   free_range_set_insert(&ci->free_ranges, ci->code.region,
         ci->code.region + ci->code.region_size);
}

/* What destroyed blocks took can be written over */
static void free_ranges(cached_interp_t *ci)
{
   const jit_code_ranges_t *ranges = &ci->jit.blocks.free_near;
   size_t i;
   for (i = 0; i < ranges->count; i++)
      free_range_set_insert(&ci->free_ranges, ranges->data[i].from, ranges->data[i].to);
   jit_blocks_clear_ranges_to_free(&ci->jit.blocks);
}

jit_base_t *cached_interp_create(core_system_t *system)
{
   cached_interp_t *ci = (cached_interp_t*)calloc(1, sizeof(*ci));
   if (!ci)
      abort();
   jit_base_construct(&ci->jit, system, CPU_CORE_CACHED_INTERPRETER);
   return &ci->jit;
}

void cached_interp_destroy(jit_base_t *jit)
{
   cached_interp_t *ci = (cached_interp_t*)jit;
   cached_block_free(&ci->code);
   free_range_set_free(&ci->free_ranges);
   jit_base_destroy(jit);
   free(ci);
}

void cached_interp_init(jit_base_t *jit)
{
   cached_interp_t *ci = (cached_interp_t*)jit;
   jit_base_refresh_config(jit);

   cached_block_alloc(&ci->code, CODE_SIZE);
   reset_free_ranges(ci);

   jit->jo.enableBlocklink = false;

   jit_blocks_init(&jit->blocks);
}

void cached_interp_shutdown(jit_base_t *jit)
{
   jit_blocks_shutdown(&jit->blocks);
}

void cached_interp_clear_cache(jit_base_t *jit)
{
   cached_interp_t *ci = (cached_interp_t*)jit;
   jit_blocks_clear(&jit->blocks);
   jit_blocks_clear_ranges_to_free(&jit->blocks);
   cached_block_clear(&ci->code);
   reset_free_ranges(ci);
   jit_base_refresh_config(jit);
}

void cached_interp_write_destroyed(const jit_block_t *block)
{
   cached_emitter_t emit;
   cached_emitter_set_code_ptr(&emit, block->normal_entry, block->near_end);
   cached_emitter_write(&emit, cached_poison_callback, 0);
}

/* ---- Runs */

static void execute_one_block(jit_base_t *jit)
{
   ppc_state_t *state = jit->m_ppc_state;
   const u8 *code     = jit_blocks_dispatch(&jit->blocks);
   if (!code)
   {
      cached_interp_compile(jit, state->pc);
      return;
   }

   for (;;)
   {
      const cached_callback_t callback = *(const cached_callback_t*)code;
      const u8 *operands               = code + sizeof(callback);
      /* Direct dispatch to the most commonly used callbacks for better performance */
      if (callback == interpret)
      {
         interpret(state, operands);
         code = operands + sizeof(interpret_operands_t);
      }
      else if (callback == interpret_write_pc)
      {
         interpret_write_pc(state, operands);
         code = operands + sizeof(interpret_operands_t);
      }
      else if (callback == end_block)
      {
         end_block(state, operands);
         break;
      }
      else
      {
         const s32 distance = callback(state, operands);
         if (!distance)
            break;
         code += distance;
      }
   }
}

void cached_interp_run(jit_base_t *jit)
{
   const ppc_state_t *state   = jit->m_ppc_state;
   core_timing_t *timing      = core_system_timing(jit->m_system);
   const cpu_state_t *running = cpu_state_ptr(core_system_cpu(jit->m_system));

   while (*running == CPU_STATE_RUNNING)
   {
      /* Start new timing slice
       * NOTE: Exceptions may change PC */
      ct_advance(timing);

      do
      {
         execute_one_block(jit);
      } while (state->downcount > 0 && *running == CPU_STATE_RUNNING);
   }
}

void cached_interp_single_step(jit_base_t *jit)
{
   /* Enter new timing slice */
   ct_advance(core_system_timing(jit->m_system));
   execute_one_block(jit);
}

/* ---- Compiles. What is written is filled in where it goes; where there is no room for it,
 * nothing is, and write_failed is looked at in the end. */

static void write_end_block(cached_interp_t *ci)
{
   end_block_operands_t *operands = (end_block_operands_t*)cached_emitter_write(
         &ci->code.emit, end_block, sizeof(*operands));
   if (operands)
   {
      operands->downcount       = ci->jit.js.downcountAmount;
      operands->num_load_stores = ci->jit.js.numLoadStoreInst;
      operands->num_fp_inst     = ci->jit.js.numFloatingPointInst;
      operands->pad             = 0;
   }
}

static void fill_interpret(cached_interp_t *ci, interpret_operands_t *operands,
      const ppc_code_op_t *op)
{
   operands->interpreter = core_system_interpreter(ci->jit.m_system);
   operands->func        = op->opinfo->interpret;
   operands->current_pc  = op->address;
   operands->inst        = op->inst;
}

/* Whether a hook takes the place of the block's code from address on */
static bool handle_function_hooking(cached_interp_t *ci, u32 address)
{
   hle_function_operands_t *operands;
   u32 hook_index;
   /* The cached interpreter is considered a JIT by relevant code.
    * (see ppc_mode and how it is set within PowerPC.c) */
   const enum hle_hook_type type = hle_try_replace_function(ci->jit.m_ppc_symbol_db, address,
         PPC_CORE_MODE_JIT, &hook_index);
   if (type == HLE_HOOK_NONE)
      return false;

   operands = (hle_function_operands_t*)cached_emitter_write(&ci->code.emit, hle_function,
         sizeof(*operands));
   if (operands)
   {
      operands->current_pc = address;
      operands->hook_index = hook_index;
   }

   if (type != HLE_HOOK_REPLACE)
      return false;

   ci->jit.js.downcountAmount += ci->jit.code_block.num_cycles;
   write_end_block(ci);
   return true;
}

static void write_check_fpu(cached_interp_t *ci, const ppc_code_op_t *op)
{
   check_fpu_operands_t *operands = (check_fpu_operands_t*)cached_emitter_write(
         &ci->code.emit, check_fpu, sizeof(*operands));
   if (operands)
   {
      operands->power_pc   = core_system_ppc(ci->jit.m_system);
      operands->current_pc = op->address;
      operands->downcount  = ci->jit.js.downcountAmount;
   }
}

static void write_check_idle(cached_interp_t *ci)
{
   check_idle_operands_t *operands = (check_idle_operands_t*)cached_emitter_write(
         &ci->code.emit, check_idle, sizeof(*operands));
   if (operands)
   {
      operands->core_timing = core_system_timing(ci->jit.m_system);
      operands->idle_pc     = ci->jit.js.blockStart;
      operands->pad         = 0;
   }
}

static void write_instruction(cached_interp_t *ci, const ppc_code_op_t *op)
{
   /* Instruction may cause a DSI Exception or Program Exception. */
   if (     (ci->jit.jo.memcheck && (op->opinfo->flags & FL_LOADSTORE))
         || (!op->canEndBlock && jit_base_should_handle_fp_exception(&ci->jit, op)))
   {
      interpret_check_operands_t *operands = (interpret_check_operands_t*)cached_emitter_write(
            &ci->code.emit, op->canEndBlock ? interpret_check_write_pc : interpret_check,
            sizeof(*operands));
      if (operands)
      {
         fill_interpret(ci, &operands->interpret, op);
         operands->power_pc  = core_system_ppc(ci->jit.m_system);
         operands->downcount = ci->jit.js.downcountAmount;
         operands->pad       = 0;
      }
   }
   else
   {
      interpret_operands_t *operands = (interpret_operands_t*)cached_emitter_write(
            &ci->code.emit, op->canEndBlock ? interpret_write_pc : interpret, sizeof(*operands));
      if (operands)
         fill_interpret(ci, operands, op);
   }
}

static bool write_block(cached_interp_t *ci, u32 em_address, jit_block_t *block, u32 next_pc)
{
   const ppc_code_block_t *code_block = &ci->jit.code_block;
   jit_state_t *js                    = &ci->jit.js;
   u32 i;

   js->blockStart              = em_address;
   js->firstFPInstructionFound = false;
   js->fifoBytesSinceCheck     = 0;
   js->downcountAmount         = 0;
   js->numLoadStoreInst        = 0;
   js->numFloatingPointInst    = 0;
   js->curBlock                = block;

   for (i = 0; i < code_block->num_instructions; i++)
   {
      ppc_code_op_t *op = &ci->jit.m_code_buffer[i];
      const u64 flags   = op->opinfo->flags;

      js->op               = op;
      js->compilerPC       = op->address;
      js->instructionsLeft = (int)(code_block->num_instructions - 1 - i);
      js->downcountAmount += op->opinfo->num_cycles;
      if (flags & FL_LOADSTORE)
         ++js->numLoadStoreInst;
      if (flags & FL_USE_FPU)
         ++js->numFloatingPointInst;

      if (handle_function_hooking(ci, op->address))
         break;
      if (op->skip)
         continue;

      if (!js->firstFPInstructionFound && (flags & FL_USE_FPU))
      {
         write_check_fpu(ci, op);
         js->firstFPInstructionFound = true;
      }
      write_instruction(ci, op);
      if (op->branchIsIdleLoop)
         write_check_idle(ci);
      if (op->canEndBlock)
         write_end_block(ci);
   }
   if (code_block->broken)
   {
      write_npc_operands_t *operands = (write_npc_operands_t*)cached_emitter_write(
            &ci->code.emit, write_npc, sizeof(*operands));
      if (operands)
      {
         operands->npc = next_pc;
         operands->pad = 0;
      }
      write_end_block(ci);
   }

   if (ci->code.emit.write_failed)
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
            "JIT ran out of space in code region during code generation.");
      return false;
   }
   return true;
}

/* The block analyzed, written to the largest free range; false without the room */
static bool compile_block(cached_interp_t *ci, u32 em_address, u32 next_pc)
{
   jit_base_t *jit         = &ci->jit;
   const free_range_t room = free_range_set_largest(&ci->free_ranges);
   jit_block_t *block;
   if (!room.from)
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
            "Failed to find free memory region in code region.");
      return false;
   }
   cached_block_set_code_ptr(&ci->code, room.from, room.to);

   block               = jit_blocks_allocate(&jit->blocks, em_address);
   block->near_begin   = ci->code.emit.code;
   block->normal_entry = ci->code.emit.code;
   if (!write_block(ci, em_address, block, next_pc))
   {
      jit_blocks_abandon(&jit->blocks, block);
      return false;
   }

   /* The room it takes, to be freed when this block gets invalidated */
   block->near_end = ci->code.emit.code;
   if (block->near_begin != block->near_end)
      free_range_set_erase(&ci->free_ranges, block->near_begin, block->near_end);

   jit_blocks_finalize(&jit->blocks, block, jit->jo.enableBlocklink, &jit->code_block,
         jit->m_code_buffer);
   return true;
}

void cached_interp_compile(jit_base_t *jit, u32 em_address)
{
   cached_interp_t *ci = (cached_interp_t*)jit;
   bool cleared        = false;

   if (em_address == jit->m_no_space_address)
   {
      jit_base_interpret_block(jit, em_address);
      return;
   }

   if (cached_block_is_almost_full(&ci->code) || g_core_config.jit_no_block_cache)
      cached_interp_clear_cache(jit);

   for (;;)
   {
      u32 next_pc;
      free_ranges(ci);

      next_pc = ppc_analyze_block(&jit->analyzer, em_address, &jit->code_block,
            jit->m_code_buffer, JIT_CODE_BUFFER_SIZE);
      if (jit->code_block.memory_exception)
      {
         /* Address of instruction could not be translated */
         jit->m_ppc_state->npc         = next_pc;
         jit->m_ppc_state->Exceptions |= EXCEPTION_ISI;
         ppc_check_exceptions(core_system_ppc(jit->m_system));
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_POWERPC, __FILE__, __LINE__,
               "ISI exception at %#010x", (unsigned)next_pc);
         return;
      }

      if (compile_block(ci, em_address, next_pc))
         return;
      if (cleared)
         break;
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
            "flushing code caches, please report if this happens a lot");
      cached_interp_clear_cache(jit);
      cleared = true;
   }

   /* With the whole cache free this block does not fit: it runs without being compiled */
   jit_base_interpret_block(jit, em_address);
}
