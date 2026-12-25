/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/DSP/Jit/x64/DSPEmitter.h"

#include <stdlib.h>

#include "Common/Logging/LogC.h"
#include "Common/PointerWrap.h"

#include "Core/DSP/DSPHost.h"
#include "Core/DSP/DSPTables.h"

#define COMPILED_CODE_SIZE 2097152
/* More than the code of the longest block; with less room left, all of it is made anew */
#define BLOCK_CODE_SIZE 0x40000
#define MAX_BLOCK_SIZE 250

#define NO_JUMP 0xffffffffu

/* The jumps to blocks that are not compiled yet */

static bool dspjit_has_unresolved_jumps(const dsp_emitter_t *jit, u16 block)
{
   return jit->unresolved_jumps[block] != NO_JUMP;
}

static void dspjit_reset_unresolved_jumps(dsp_emitter_t *jit)
{
   u32 i;
   for (i = 0; i < DSPJIT_MAX_UNRESOLVED_JUMPS; i++)
      jit->jump_pool[i].next = i + 1 < DSPJIT_MAX_UNRESOLVED_JUMPS ? i + 1 : NO_JUMP;
   jit->free_jump     = 0;
   jit->waiting_jumps = 0;
   for (i = 0; i < DSPJIT_MAX_BLOCKS; i++)
      jit->unresolved_jumps[i] = NO_JUMP;
}

static void dspjit_clear_unresolved_jumps(dsp_emitter_t *jit, u16 block)
{
   u32 node = jit->unresolved_jumps[block];
   while (node != NO_JUMP)
   {
      const u32 next            = jit->jump_pool[node].next;
      jit->jump_pool[node].next = jit->free_jump;
      jit->free_jump            = node;
      jit->waiting_jumps--;
      node = next;
   }
   jit->unresolved_jumps[block] = NO_JUMP;
}

void dspjit_add_unresolved_jump(dsp_emitter_t *jit, u16 block, u16 dest)
{
   u32 *link      = &jit->unresolved_jumps[block];
   const u32 node = jit->free_jump;

   /* A full pool only costs block linking: the jump keeps going through the dispatcher. */
   if (node == NO_JUMP)
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_DSPLLE, __FILE__, __LINE__,
            "Too many unresolved DSP JIT jumps, not linking %#06x", (unsigned)dest);
      return;
   }

   jit->free_jump = jit->jump_pool[node].next;
   jit->waiting_jumps++;
   jit->jump_pool[node].dest = dest;
   jit->jump_pool[node].next = NO_JUMP;
   while (*link != NO_JUMP)
      link = &jit->jump_pool[*link].next;
   *link = node;
}

/* Whether there were any to dest */
static bool dspjit_remove_unresolved_jumps(dsp_emitter_t *jit, u16 block, u16 dest)
{
   u32 *link    = &jit->unresolved_jumps[block];
   bool removed = false;

   while (*link != NO_JUMP)
   {
      const u32 node = *link;
      if (jit->jump_pool[node].dest == dest)
      {
         *link                     = jit->jump_pool[node].next;
         jit->jump_pool[node].next = jit->free_jump;
         jit->free_jump            = node;
         jit->waiting_jumps--;
         removed = true;
      }
      else
         link = &jit->jump_pool[node].next;
   }
   return removed;
}

bool dspjit_flags_needed(const dsp_emitter_t *jit)
{
   const dsp_analyzer_t *analyzer = &jit->dsp->analyzer;

   return !dsp_analyzer_is_start_of_instruction(analyzer, jit->compile_pc) ||
         dsp_analyzer_is_update_sr(analyzer, jit->compile_pc);
}

void dspjit_emit_exit(dsp_emitter_t *jit, u16 cycles)
{
   x64_emitter_t *emit  = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   dsp_reg_cache_t c;

   c = *gpr;
   dsprc_save(gpr);
   common_x64_mov(emit, 16, common_x64_r(EAX), common_x64_imm16(cycles));
   common_x64_jmp(emit, jit->return_dispatcher, false);
   dsprc_load(gpr, false);
   dsprc_merge(gpr, &c, false);
}

/* Whether the last instruction may have raised an exception, or unmasked one: also when the
 * analysis took what was there for something else, as with a jump into the middle of what it
 * thought an instruction. */
static bool dspjit_may_have_exception(const dsp_emitter_t *jit)
{
   return dsp_analyzer_is_check_exceptions(&jit->dsp->analyzer, jit->compile_pc) ||
         !dsp_analyzer_is_start_of_instruction(&jit->dsp->analyzer, jit->last_pc);
}

/* The cycles the block has run at its end: all there are, for an idle loop */
static u16 dspjit_block_cycles(const dsp_emitter_t *jit)
{
   if (!dsp_host_on_thread() &&
         dsp_analyzer_is_idle_skip(&jit->dsp->analyzer, jit->start_address))
      return DSPJIT_IDLE_SKIP_CYCLES;
   return jit->block_size[jit->start_address];
}

/* What the code calls: a bool takes a part of a register */
static u32 dspjit_check_exceptions(sdsp_t *dsp)
{
   return sdsp_check_exceptions(dsp) ? 1u : 0u;
}

/* Must go out of block if exception is detected */
static void dspjit_emit_check_exceptions(dsp_emitter_t *jit)
{
   x64_emitter_t *emit  = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   dsp_reg_cache_t c;
   x64_fixup_branch_t skip_check, skip_return;

   /* Check for interrupts and exceptions */
   common_x64_test(emit, 8, M_DSP_EXCEPTIONS, common_x64_imm8(0xff));
   skip_check = common_x64_j_cc(emit, CC_Z, X64_JUMP_NEAR);

   common_x64_mov(emit, 16, M_DSP_PC, common_x64_imm16(jit->compile_pc));

   c = *gpr;
   dsprc_save(gpr);
   common_x64_abi_call_function_p(emit, (const void*)dspjit_check_exceptions, jit->dsp);
   common_x64_test(emit, 32, common_x64_r(ABI_RETURN), common_x64_r(ABI_RETURN));
   skip_return = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);
   common_x64_mov(
         emit, 32, common_x64_r(EAX), common_x64_imm32((u32)jit->block_size[jit->start_address]));
   common_x64_jmp(emit, jit->return_dispatcher, false);
   common_x64_set_jump_target(emit, skip_return);
   /* none was taken: the call has changed the registers */
   dsprc_load(gpr, true);
   dsprc_merge(gpr, &c, false);

   common_x64_set_jump_target(emit, skip_check);
}

static void dspjit_call_interpreter(dsp_emitter_t *jit, dspint_fn_t function, u16 inst)
{
   dsprc_push(&jit->gpr);
   common_x64_abi_call_function_pc(
         &jit->code.emit, (const void*)function, jit->interpreter, inst);
   dsprc_pop(&jit->gpr);
}

static void dspjit_emit_instruction(dsp_emitter_t *jit, u16 inst, const dsp_opcode_t *opcode)
{
   const bool extended = (opcode->flags & DSP_OP_EXTENDED) != 0;
   bool ext_is_jit     = false;
   dspjit_fn_t function;

   /* Call extended */
   if (extended)
   {
      function = dspjit_get_ext_op(inst);
      if (function)
      {
         function(jit, inst);
         ext_is_jit = true;
      }
      else
         dspjit_call_interpreter(jit, dspint_get_ext_op(inst), inst);
   }

   /* Main instruction */
   function = dspjit_get_op(inst);
   if (function)
      function(jit, inst);
   else
   {
      /* Increment PC - we shouldn't need to do this for every instruction. only for branches and
       * end of block.
       * Fallbacks to interpreter need this for fetching immediate values */
      if (opcode->flags & DSP_OP_READS_PC)
         common_x64_mov(
               &jit->code.emit, 16, M_DSP_PC, common_x64_imm16((u16)(jit->compile_pc + 1)));
      dspjit_call_interpreter(jit, dspint_get_op(inst), inst);
   }

   /* Backlog */
   if (ext_is_jit)
      dspjit_pop_ext_value(jit);
   else if (extended)
   {
      /* need to call the online cleanup function because
       * the backlog gets populated at runtime */
      dsprc_push(&jit->gpr);
      common_x64_abi_call_function_p(
            &jit->code.emit, (const void*)dspint_apply_write_back_log, jit->interpreter);
      dsprc_pop(&jit->gpr);
   }
}

/* The end of a loop: goes on, or back to its start */
static void dspjit_emit_loop_end(dsp_emitter_t *jit, const dsp_opcode_t *opcode)
{
   x64_emitter_t *emit = &jit->code.emit;
   x64_fixup_branch_t loop_address_exit, loop_counter_exit;
   dsp_reg_cache_t c;

   common_x64_movzx(emit, 32, 16, EAX, M_DSP_STACK_TOP(DSP_STACK_LOOP_ADDRESS));
   common_x64_test(emit, 32, common_x64_r(EAX), common_x64_r(EAX));
   loop_address_exit = common_x64_j_cc(emit, CC_LE, X64_JUMP_NEAR);

   common_x64_movzx(emit, 32, 16, EAX, M_DSP_STACK_TOP(DSP_STACK_LOOP_COUNTER));
   common_x64_test(emit, 32, common_x64_r(EAX), common_x64_r(EAX));
   loop_counter_exit = common_x64_j_cc(emit, CC_LE, X64_JUMP_NEAR);

   /* branch insns update the pc */
   if ((opcode->flags & DSP_OP_BRANCH) == 0)
      common_x64_mov(emit, 16, M_DSP_PC, common_x64_imm16(jit->compile_pc));

   /* These functions branch and therefore only need to be called in the
    * end of each block and in this order */
   c = jit->gpr;
   dspjit_handle_loop(jit);
   dsprc_save(&jit->gpr);
   /* The check after an instruction that may raise an exception is only where the loop ends. */
   if (dspjit_may_have_exception(jit))
   {
      x64_fixup_branch_t none;
      common_x64_test(emit, 8, M_DSP_EXCEPTIONS, common_x64_imm8(0xff));
      none = common_x64_j_cc(emit, CC_Z, X64_JUMP_NEAR);
      common_x64_abi_call_function_p(emit, (const void*)sdsp_take_exception, jit->dsp);
      common_x64_set_jump_target(emit, none);
   }
   common_x64_mov(emit, 16, common_x64_r(EAX), common_x64_imm16(dspjit_block_cycles(jit)));
   common_x64_jmp(emit, jit->return_dispatcher, false);
   dsprc_load(&jit->gpr, false);
   dsprc_merge(&jit->gpr, &c, false);

   common_x64_set_jump_target(emit, loop_address_exit);
   common_x64_set_jump_target(emit, loop_counter_exit);
}

static void dspjit_compile(dsp_emitter_t *jit, u16 start_addr)
{
   x64_emitter_t *emit            = &jit->code.emit;
   const dsp_analyzer_t *analyzer = &jit->dsp->analyzer;
   const u8 *entry_point          = common_x64_align_code16(emit);
   const u8 *link_entry;
   bool fixup_pc = false;

   /* Remember the current block address for later */
   jit->start_address = start_addr;
   dspjit_clear_unresolved_jumps(jit, start_addr);

   dsprc_load(&jit->gpr, true);

   link_entry = common_x64_get_code_ptr(emit);

   jit->compile_pc             = start_addr;
   jit->last_pc                = start_addr;
   jit->block_size[start_addr] = 0;

   while (jit->compile_pc < start_addr + MAX_BLOCK_SIZE)
   {
      const u16 inst             = sdsp_read_imem(jit->dsp, jit->compile_pc);
      const dsp_opcode_t *opcode = dsp_opcode(inst);

      if (dspjit_may_have_exception(jit))
         dspjit_emit_check_exceptions(jit);

      dspjit_emit_instruction(jit, inst, opcode);

      jit->block_size[start_addr]++;
      jit->last_pc = jit->compile_pc;
      jit->compile_pc += opcode->size;

      /* If the block was trying to link into itself, remove the link */
      dspjit_remove_unresolved_jumps(jit, start_addr, jit->compile_pc);

      fixup_pc = true;

      /* Handle loop condition, only if current instruction was flagged as a loop destination
       * by the analyzer. HALT does not end one, as the PC stays at it. */
      if (inst != 0x0021 && dsp_analyzer_is_loop_end(analyzer, (u16)(jit->compile_pc - 1u)))
         dspjit_emit_loop_end(jit, opcode);

      if (opcode->flags & DSP_OP_BRANCH)
      {
         /* don't update pc -- the branch insn already did */
         fixup_pc = false;
         if (opcode->flags & DSP_OP_UNCOND_BRANCH)
            break;

         if (!dspjit_get_op(inst))
         {
            /* look at pc if we actually branched */
            x64_fixup_branch_t no_branch;
            common_x64_mov(emit, 16, common_x64_r(AX), M_DSP_PC);
            common_x64_cmp(emit, 16, common_x64_r(AX), common_x64_imm16(jit->compile_pc));
            no_branch = common_x64_j_cc(emit, CC_Z, X64_JUMP_NEAR);
            dspjit_emit_exit(jit, dspjit_block_cycles(jit));
            common_x64_set_jump_target(emit, no_branch);
         }
      }

      /* End the block if we're before an idle skip address */
      if (dsp_analyzer_is_idle_skip(analyzer, jit->compile_pc))
         break;
   }

   if (fixup_pc)
      common_x64_mov(emit, 16, M_DSP_PC, common_x64_imm16(jit->compile_pc));

   jit->blocks[start_addr] = entry_point;

   /* Mark this block as a linkable destination if it does not contain
    * any unresolved CALL's */
   if (!dspjit_has_unresolved_jumps(jit, start_addr))
   {
      u32 i;
      jit->block_links[start_addr] = link_entry;

      for (i = 0; jit->waiting_jumps && i < 0x9000; i = i == 0xfff ? 0x8000 : i + 1)
      {
         /* Check if there were any blocks waiting for this block to be linkable */
         if (dspjit_remove_unresolved_jumps(jit, (u16)i, start_addr))
         {
            /* Mark the block to be recompiled again */
            jit->blocks[i]      = jit->stub_entry_point;
            jit->block_links[i] = NULL;
            jit->block_size[i]  = 0;
         }
      }
   }

   /* just a safeguard, should never happen anymore.
    * if it does we might get stuck over in dspjit_run_cycles. */
   if (jit->block_size[start_addr] == 0)
      jit->block_size[start_addr] = 1;

   dsprc_save(&jit->gpr);
   common_x64_mov(emit, 16, common_x64_r(EAX), common_x64_imm16(dspjit_block_cycles(jit)));
   common_x64_jmp(emit, jit->return_dispatcher, false);
}

/* Has the running code leave as soon as it can, for all of it to be made anew before the cycles
 * left are run. A block that finds no cycles left jumps to no other. */
static void dspjit_request_reset(dsp_emitter_t *jit)
{
   if (jit->running && !jit->dsp->reset_dspjit_codespace)
   {
      jit->cycles_owed = jit->cycles_left;
      jit->cycles_left = 0;
   }
   jit->dsp->reset_dspjit_codespace = true;
}

static bool dspjit_has_room(const dsp_emitter_t *jit)
{
   return common_x64_block_get_space_left(&jit->code) >= BLOCK_CODE_SIZE;
}

/* The stub calls this: compiles the block at the PC, then those that blocks jump to, until none
 * waits for another. */
static void dspjit_compile_current(dsp_emitter_t *jit)
{
   bool retry = true;

   if (!dspjit_has_room(jit))
   {
      dspjit_request_reset(jit);
      return;
   }
   dspjit_compile(jit, jit->dsp->pc);

   while (retry && dspjit_has_room(jit))
   {
      u32 i;
      retry = false;
      for (i = 0; jit->waiting_jumps && i < 0x9000 && dspjit_has_room(jit);
            i = i == 0xfff ? 0x8000 : i + 1)
      {
         if (dspjit_has_unresolved_jumps(jit, (u16)i))
         {
            dspjit_compile(jit, jit->jump_pool[jit->unresolved_jumps[i]].dest);
            if (dspjit_has_unresolved_jumps(jit, (u16)i))
               retry = true;
         }
      }
   }
}

static void dspjit_compile_stub(dsp_emitter_t *jit)
{
   x64_emitter_t *emit   = &jit->code.emit;
   jit->stub_entry_point = common_x64_align_code16(emit);
   common_x64_mov(emit, 64, common_x64_r(ABI_PARAM1), common_x64_imm_ptr(jit));
   common_x64_abi_call_function(emit, (const void*)dspjit_compile_current);
   /* Return 0 cycles executed */
   common_x64_xor(emit, 32, common_x64_r(EAX), common_x64_r(EAX));
   common_x64_jmp(emit, jit->return_dispatcher, false);
}

static void dspjit_compile_dispatcher(dsp_emitter_t *jit)
{
   /* We don't use floating point (high 16 bits). */
   const u32 registers_used = ABI_ALL_CALLEE_SAVED & 0xffff;
   const bool on_thread     = dsp_host_on_thread();
   x64_emitter_t *emit      = &jit->code.emit;
   x64_fixup_branch_t exception_exit, halt;
   const u8 *loop;

   jit->enter_dispatcher = common_x64_align_code16(emit);
   common_x64_abi_push_registers_and_adjust_stack(emit, registers_used, 8, 0);

   common_x64_mov(emit, 64, common_x64_r(R15), common_x64_imm_ptr(jit->dsp));

   loop = common_x64_get_code_ptr(emit);

   exception_exit.ptr  = NULL;
   exception_exit.type = X64_FIXUP_8BIT;
   if (on_thread)
   {
      common_x64_cmp(emit, 32, M_DSP_EXTERNAL_INTERRUPT, common_x64_imm32(0));
      exception_exit = common_x64_j_cc(emit, CC_NE, X64_JUMP_SHORT);
   }

   /* Check for DSP halt */
   common_x64_test(emit, 8, M_DSP_CONTROL_REG, common_x64_imm8(CR_HALT));
   halt = common_x64_j_cc(emit, CC_NE, X64_JUMP_SHORT);

   /* Execute block. Cycles executed returned in EAX. */
   common_x64_movzx(emit, 64, 16, ECX, M_DSP_PC);
   common_x64_mov(emit, 64, common_x64_r(RBX), common_x64_imm_ptr(jit->blocks));
   common_x64_jmpptr(emit, common_x64_mcomplex(RBX, RCX, SCALE_8, 0));

   jit->return_dispatcher = common_x64_get_code_ptr(emit);

   /* Decrement cycles_left */
   common_x64_mov(emit, 64, common_x64_r(RCX), common_x64_imm_ptr(&jit->cycles_left));
   common_x64_sub(emit, 16, common_x64_mat_r(RCX), common_x64_r(EAX));

   common_x64_j_cc_to(emit, CC_A, loop);

   /* DSP gave up the remaining cycles. */
   common_x64_set_jump_target(emit, halt);
   if (on_thread)
      common_x64_set_jump_target(emit, exception_exit);
   common_x64_abi_pop_registers_and_adjust_stack(emit, registers_used, 8, 0);
   common_x64_ret(emit);
}

/* Makes the code space anew, empty but for the dispatcher and the stub */
static void dspjit_reset(dsp_emitter_t *jit)
{
   unsigned i;

   common_x64_block_clear_code_space(&jit->code);
   dspjit_compile_dispatcher(jit);
   dspjit_compile_stub(jit);

   for (i = 0; i < DSPJIT_MAX_BLOCKS; i++)
   {
      jit->blocks[i]      = jit->stub_entry_point;
      jit->block_links[i] = NULL;
      jit->block_size[i]  = 0;
   }
   dspjit_reset_unresolved_jumps(jit);
   jit->dsp->reset_dspjit_codespace = false;
}

dsp_emitter_t *dspjit_new(dsp_core_t *core)
{
   dsp_emitter_t *jit = (dsp_emitter_t*)calloc(1, sizeof(*jit));
   if (!jit)
      return NULL;

   jit->dsp          = &core->dsp;
   jit->interpreter  = &core->interpreter;
   jit->store_index  = -1;
   jit->store_index2 = -1;
   dsprc_init(&jit->gpr, &jit->code.emit);
   dspjit_init_instruction_tables();

   common_x64_block_alloc_code_space(&jit->code, COMPILED_CODE_SIZE);
   if (!jit->code.region)
   {
      free(jit);
      return NULL;
   }
   dspjit_reset(jit);
   return jit;
}

void dspjit_delete(dsp_emitter_t *jit)
{
   if (!jit)
      return;
   common_x64_block_free_code_space(&jit->code);
   free(jit);
}

u16 dspjit_run_cycles(dsp_emitter_t *jit, u16 cycles)
{
   sdsp_t *dsp = jit->dsp;
   bool more;

   if (retro_atomic_exchange_int(&dsp->external_interrupt_waiting, 0))
   {
      sdsp_check_external_interrupt(dsp);
      sdsp_check_exceptions(dsp);
   }

   if (dsp->reset_dspjit_codespace)
      dspjit_reset(jit);

   jit->running     = true;
   jit->cycles_left = cycles;
   for (;;)
   {
      ((void (*)(void))jit->enter_dispatcher)();
      if (!dsp->reset_dspjit_codespace)
         break;

      /* what ran since the reset was asked for is below zero */
      dspjit_reset(jit);
      more             = jit->cycles_owed > (u16)(0 - jit->cycles_left);
      jit->cycles_left = (u16)(jit->cycles_owed + jit->cycles_left);
      if (!more)
         break;
   }
   jit->running = false;

   return jit->cycles_left;
}

void dspjit_do_state(dsp_emitter_t *jit, pointer_wrap_t *p)
{
   POINTER_WRAP_DO(p, jit->cycles_left);
}

void dspjit_clear_iram(dsp_emitter_t *jit)
{
   unsigned i;
   for (i = 0; i < DSP_IRAM_SIZE; i++)
   {
      jit->blocks[i]      = jit->stub_entry_point;
      jit->block_links[i] = NULL;
      jit->block_size[i]  = 0;
      dspjit_clear_unresolved_jumps(jit, (u16)i);
   }
   dspjit_request_reset(jit);
}
