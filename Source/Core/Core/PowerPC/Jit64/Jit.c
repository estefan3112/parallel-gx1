/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* the names of the registers in ucontext.h, for Core/MachineContext.h */
#endif

#include "Core/PowerPC/Jit64/Jit.h"

#include <stdlib.h>
#include <string.h>

#include "Common/CommonFuncs.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/Swap.h"
#include "Core/ConfigManager.h"
#include "Core/CoreTiming.h"
#include "Core/HLE/HLE.h"
#include "Core/HW/CPU.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/MachineContext.h"
#include "Core/PowerPC/Interpreter/Interpreter.h"
#include "Core/PowerPC/Jit64/JitAsm.h"
#include "Core/PowerPC/Jit64Common/TrampolineCache.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/MMU.h"

static void reset_free_memory_ranges(jit64_t *jit);
static x64_fixup_branch_t check_blr_stack(jit64_t *jit);
static void emit_update_membase(jit64_t *jit);
static void just_write_exit(jit64_t *jit, u32 destination, bool bl, u32 after);
static void try_jit(jit64_t *jit, u32 em_address, bool clear_cache_and_retry_on_failure);
static bool set_emitter_state_to_free_code_region(jit64_t *jit);
static bool compile_code(jit64_t *jit, u32 em_address, jit_block_t *b, u32 nextPC);
static u8 compute_static_gqrs(const jit64_t *jit);
static void enable_block_link(jit64_t *jit);
static void enable_optimization(jit64_t *jit);
static void initialize_speculative_constants(jit64_t *jit);
static bool handle_function_hooking(jit64_t *jit, u32 address);

/* Dolphin's PowerPC->x86_64 JIT dynamic recompiler
 * Written mostly by ector (hrydgard)
 *
 * An instruction it has no code for, or a form of one, becomes a call of the interpreter's
 * function.
 *
 * Blocks are linked: the exits of every block have room for a full 5-byte jmp, and are marked so
 * that they can be patched at any time. Blocks jmp to each other, and to the dispatcher when
 * necessary; only a guest call and its return are a host call and ret, where the BLR optimization
 * is on.
 *
 * Ideas:
 * - Accurate exception handling: compute the register state at a certain instruction by running the
 *   JIT in "dry mode", and stopping at the right place. Not likely to be done :P
 * - Assume SP is in main RAM (in Wii mode too?) - partly done
 * - AMD only - use movaps instead of movapd when loading ps from memory?
 * - ABI optimizations - drop F0-F13 on blr, for example. Watch out for context switching.
 *   CR2-CR4 are non-volatile, rest of CR is volatile -> dropped on blr.
 *   R5-R12 are volatile -> dropped on blr.
 * - classic inlining across calls.
 * - Track which registers a block clobbers without using, then take advantage of this knowledge
 *   when compiling a block that links to that block.
 * - Track more dependencies between instructions, e.g. avoiding PPC_FP code, single/double
 *   conversion, movddup on non-paired singles, etc where possible.
 * - Support loads/stores directly from xmm registers in the memory accesses and the backpatcher;
 *   this might help AMD a lot since gpr/xmm transfers are slower there.
 * - Smarter register allocation in general; maybe learn to drop values once we know they won't be
 *   used again before being overwritten?
 * - More flexible reordering; there's limits to how far we can go because of exception handling
 * and such, but it's currently limited to integer ops only. This can definitely be made better. */

void jit64_report(const char *what, u32 value, const char *file, int line)
{
   if (!common_msg_alert(true, COMMON_MSG_WARNING, COMMON_LOG_DYNA_REC, file, line,
             "Jit64: %s (%08x)\n\nIgnore and continue?", what, (unsigned)value))
      Crash();
}

jit_base_t *jit64_create(core_system_t *system)
{
   jit64_t *jit = (jit64_t *)calloc(1, sizeof(*jit));
   if (!jit)
      return NULL;
   jit_base_construct(&jit->base, system, CPU_CORE_JIT64);
   jit->base.routines = &jit->routines;
   jit64_block_init(&jit->block, &jit->base, true);
   jit64_block_init(&jit->trampolines, &jit->base, false);
   jit64_block_init(&jit->asm_block, &jit->base, false);
   rc_init(&jit->gpr, &jit->base, &jit->constants, &jit->block.m_code.emit);
   rc_init(&jit->fpr, &jit->base, NULL, &jit->block.m_code.emit);
   jit64_tables_init();
   return &jit->base;
}

void jit64_destroy(jit_base_t *base)
{
   jit64_t *jit = (jit64_t *)base;
   free_range_set_free(&jit->free_ranges_near);
   free_range_set_free(&jit->free_ranges_far);
   jit64_block_free(&jit->asm_block);
   jit64_block_free(&jit->trampolines);
   jit64_block_free(&jit->block);
   if (jit->block.m_code.region)
      common_x64_block_free_code_space(&jit->block.m_code);
   jit_base_destroy(base);
   free(jit);
}

/* The access that faulted goes to its trampoline, now and whenever the code runs again.
 * restorable: jit64_restore_fastmem_accesses may put the access back. */
static bool back_patch(jit64_t *jit, SContext *ctx, bool restorable)
{
   jit_state_t *js = &jit->base.js;
   u8 *code_ptr = (u8 *)ctx->CTX_PC;
   trampoline_info_t *info;
   x64_emitter_t emit;
   const u8 *end;

   if (!common_x64_block_is_in_space(&jit->block.m_code, code_ptr))
      return false; /* this will become a regular crash real soon after this */

   info = back_patch_infos_find(&jit->block.m_back_patch_info, code_ptr);
   if (!info)
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
            "BackPatch: no register use entry for address %p", (const void *)code_ptr);
      return false;
   }

   /* In the trampoline code, we jump back into the block at the beginning
    * of the next instruction. The next instruction comes immediately
    * after the backpatched operation, or BACKPATCH_SIZE bytes after the start
    * of the backpatched operation, whichever comes last. (The JIT inserts NOPs
    * into the original code if necessary to ensure there is enough space
    * to insert the backpatch jump.) */
   if (!info->trampoline)
   {
      u8 *const *handler = NULL;
      if (jit->base.jo.memcheck)
         handler = exception_handlers_find(&jit->block.m_exception_handler_at_loc, code_ptr);

      js->generatingTrampoline = true;
      js->trampolineExceptionHandler = handler ? *handler : NULL;
      js->compilerPC = info->pc;
      info->trampoline = jit64_generate_trampoline(&jit->trampolines, info);
      js->generatingTrampoline = false;
      js->trampolineExceptionHandler = NULL;
   }

   if (restorable && info->len <= sizeof(jit->fastmem_sites[0].code)
         && jit->num_fastmem_sites < JIT64_MAX_FASTMEM_SITES)
   {
      jit64_fastmem_site_t *site = &jit->fastmem_sites[jit->num_fastmem_sites++];
      site->start = info->start;
      site->len = (u8)info->len;
      memcpy(site->code, info->start, info->len);
   }

   /* Patch the original memory operation. */
   end = info->start + info->len;
   memset(&emit, 0, sizeof(emit));
   emit.code = info->start;
   emit.code_end = info->start + info->len;
   common_x64_jmp(&emit, info->trampoline, false);
   /* NOPs become dead code */
   while (common_x64_get_code_ptr(&emit) < end)
      common_x64_int3(&emit);

   /* Rewind time to just before the start of the write block. If we swapped memory
    * before faulting (eg: the store+swap was not an atomic op like MOVBE), let's
    * swap it back so that the swap can happen again (this double swap isn't ideal but
    * only happens the first time we fault). */
   if (info->nonAtomicSwapStoreSrc != INVALID_REG)
   {
      u64 *ptr = ContextRN(ctx, info->nonAtomicSwapStoreSrc);
      if (info->accessSize == 2)
         *ptr = common_swap16((u16)*ptr);
      else if (info->accessSize == 4)
         *ptr = common_swap32((u32)*ptr);
      else if (info->accessSize == 8)
         *ptr = common_swap64(*ptr);
   }

   /* This is special code to undo the LEA of a load if it clobbered the address
    * register in the case where the value's register was the address's too. */
   if (info->offsetAddedToAddress)
   {
      u64 *ptr = ContextRN(ctx, common_x64_oparg_get_simple_reg(info->op_arg));
      *ptr = (u32)(*ptr - (u32)info->offset);
   }

   ctx->CTX_PC = (uintptr_t)info->trampoline;

   return true;
}

bool jit64_handle_fault(jit_base_t *base, uintptr_t access_address, void *context)
{
   /* This generates some fairly heavy trampolines, but it doesn't really hurt.
    * Only instructions that access I/O will get these, and there won't be that
    * many of them in a typical program/game. */
   jit64_t *jit = (jit64_t *)base;
   SContext *ctx = (SContext *)context;
   const memory_manager_t *memory = core_system_memory(base->m_system);
   const ppc_state_t *ppc_state = base->m_ppc_state;
   uintptr_t memory_base;
   bool missing = false;

   if (!mem_is_address_in_fastmem_area(memory, (u8 *)access_address))
      return false;

   memory_base = (uintptr_t)(ppc_state->msr.DR ? memory->logical_base : memory->physical_base);

   if (access_address < memory_base || access_address - memory_base >= UINT64_C(0x100000000))
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
            "Jit64 address calculation overflowed! Please report if this happens a lot. "
            "PC %p, access address %p, memory base %p, MSR.DR %u",
            (const void *)ctx->CTX_PC, (const void *)access_address, (const void *)memory_base,
            (unsigned)ppc_state->msr.DR);
   }
   /* a page the game's page table maps, not mapped on the host yet: mapped now, the access runs
    * again and stays fast */
   else if (ppc_state->msr.DR && common_x64_block_is_in_space(&jit->block.m_code, (u8 *)ctx->CTX_PC)
            && mmu_map_page_for_fastmem_fault(
                  base->m_mmu, (u32)(access_address - memory_base), &missing))
      return true;

   return back_patch(jit, ctx, missing);
}

void jit64_init(jit_base_t *base)
{
   jit64_t *jit = (jit64_t *)base;
   emu_code_block_t *e = &jit->block;
   jit_state_t *js = &jit->base.js;
   size_t routines_size, trampolines_size, farcode_size, constpool_size;

   jit_base_init_fastmem_arena(&jit->base);

   /* blocks destroyed and compiled again leave the free code in pieces: room for them from the
    * start, not found by growing in play */
   free_range_set_reserve(&jit->free_ranges_near, JIT64_FREE_RANGES_RESERVED);
   free_range_set_reserve(&jit->free_ranges_far, JIT64_FREE_RANGES_RESERVED);

   jit_base_refresh_config(&jit->base);

   enable_block_link(jit);

   jit->base.jo.optimizeGatherPipe = true;
   jit->base.jo.accurateSinglePrecision = true;
   js->fastmemLoadStore = NULL;
   js->compilerPC = 0;

   routines_size = JIT64_ASM_CODE_SIZE;
   trampolines_size = jit->base.jo.memcheck ? TRAMPOLINE_CODE_SIZE_MMU : TRAMPOLINE_CODE_SIZE;
   farcode_size = jit->base.jo.memcheck ? FARCODE_SIZE_MMU : FARCODE_SIZE;
   constpool_size = CONST_POOL_SIZE;
   common_x64_block_alloc_code_space(&jit->block.m_code,
         JIT64_CODE_SIZE + routines_size + trampolines_size + farcode_size + constpool_size);
   common_x64_block_add_child_code_space(&jit->block.m_code, &jit->asm_block.m_code, routines_size);
   common_x64_block_add_child_code_space(
         &jit->block.m_code, &jit->trampolines.m_code, trampolines_size);
   common_x64_block_add_child_code_space(&jit->block.m_code, &jit->block.m_far_code, farcode_size);
   constant_pool_init(&jit->block.m_const_pool,
         common_x64_block_alloc_child_code_space(&jit->block.m_code, constpool_size),
         constpool_size);
   common_x64_block_reset_code_ptr(&jit->block.m_code);

   jit_base_init_blr_optimization(&jit->base);

   jit_blocks_init(&jit->base.blocks);
   jit64_asm_init(&jit->asm_block, &jit->routines);

   /* important: do this *after* generating the global asm routines, because we can't use farcode in
    * them. it'll crash because the farcode functions get cleared on JIT clears. */
   jit->block.m_far_code_enabled = true;
   jit64_block_clear(e);

   enable_optimization(jit);

   reset_free_memory_ranges(jit);
}

void jit64_clear_cache(jit_base_t *base)
{
   jit64_t *jit = (jit64_t *)base;
   emu_code_block_t *e = &jit->block;
   jit->num_fastmem_sites = 0;
   jit_blocks_clear(&jit->base.blocks);
   jit_blocks_clear_ranges_to_free(&jit->base.blocks);
   common_x64_block_clear_code_space(&jit->trampolines.m_code);
   common_x64_block_clear_code_space(&jit->block.m_far_code);
   constant_pool_clear(&jit->block.m_const_pool);
   common_x64_block_clear_code_space(&jit->block.m_code);
   jit64_block_clear(e);
   jit_base_refresh_config(&jit->base);
   jit64_asm_regenerate(&jit->asm_block, &jit->routines);
   reset_free_memory_ranges(jit);
}

void jit64_restore_fastmem_accesses(jit_base_t *base)
{
   jit64_t *jit = (jit64_t *)base;
   u32 i;

   for (i = 0; i < jit->num_fastmem_sites; i++)
      memcpy(jit->fastmem_sites[i].start, jit->fastmem_sites[i].code, jit->fastmem_sites[i].len);
   jit->num_fastmem_sites = 0;
}

/* What is kept by the address of a load or store in code that is free to be written over goes: the
 * maps would otherwise keep an entry for every address code was ever at, and grow to that. By
 * address where little was freed, by a pass over a map where much was. */
#define FORGET_FREED_CODE(name, map) \
   do \
   { \
      if (!(map).count) \
         break; \
      if (freed * 2 <= (map).mask + 1) \
      { \
         size_t near_range; \
         for (near_range = 0; near_range < jit->base.blocks.free_near.count; near_range++) \
         { \
            const u8 *at = jit->base.blocks.free_near.data[near_range].from; \
            for (; at < jit->base.blocks.free_near.data[near_range].to; at++) \
               name##_erase(&(map), at); \
         } \
      } \
      else \
      { \
         size_t slot = 0; \
         while (slot <= (map).mask) \
         { \
            uintptr_t key; \
            /* an entry erased leaves another, or none, in its slot */ \
            if (name##_slot_key(&(map), slot, &key) \
                  && free_range_set_contains(&jit->free_ranges_near, (u8 *)key)) \
               name##_erase(&(map), (const void *)key); \
            else \
               slot++; \
         } \
      } \
   } while (0)

static void free_ranges(jit64_t *jit)
{
   size_t freed = 0;
   size_t range;

   /* Check if any code blocks have been freed in the block cache and transfer this information to
    * the local rangesets to allow overwriting them with new code. */
   for (range = 0; range < jit->base.blocks.free_near.count; range++)
   {
      u8 *const from = jit->base.blocks.free_near.data[range].from;
      u8 *const to = jit->base.blocks.free_near.data[range].to;
      u32 i = 0;

      freed += to - from;
      /* code to be written over is not put back */
      while (i < jit->num_fastmem_sites)
      {
         if (jit->fastmem_sites[i].start >= from && jit->fastmem_sites[i].start < to)
            jit->fastmem_sites[i] = jit->fastmem_sites[--jit->num_fastmem_sites];
         else
            i++;
      }
      free_range_set_insert(&jit->free_ranges_near, from, to);
   }
   FORGET_FREED_CODE(back_patch_infos, jit->block.m_back_patch_info);
   FORGET_FREED_CODE(exception_handlers, jit->block.m_exception_handler_at_loc);
   for (range = 0; range < jit->base.blocks.free_far.count; range++)
      free_range_set_insert(&jit->free_ranges_far, jit->base.blocks.free_far.data[range].from,
            jit->base.blocks.free_far.data[range].to);
   jit_blocks_clear_ranges_to_free(&jit->base.blocks);
}

static void reset_free_memory_ranges(jit64_t *jit)
{
   /* Set the entire near and far code regions as unused. */
   free_range_set_clear(&jit->free_ranges_near);
   free_range_set_insert(&jit->free_ranges_near, jit->block.m_code.region,
         jit->block.m_code.region + jit->block.m_code.region_size);
   free_range_set_clear(&jit->free_ranges_far);
   free_range_set_insert(&jit->free_ranges_far, jit->block.m_far_code.emit.code,
         jit->block.m_far_code.emit.code_end);
}

void jit64_shutdown(jit_base_t *base)
{
   jit64_t *jit = (jit64_t *)base;
   common_x64_block_free_code_space(&jit->block.m_code);

   mem_shutdown_fastmem_arena(core_system_memory(jit->base.m_system));

   jit_blocks_shutdown(&jit->base.blocks);
   jit->block.m_far_code_enabled = false;
   constant_pool_free(&jit->block.m_const_pool);
}

void jit64_fallback_to_interpreter(jit64_t *jit, UGeckoInstruction inst)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   reg_cache_t *gpr = &jit->gpr;
   reg_cache_t *fpr = &jit->fpr;
   interp_instruction_t instr;

   jit64_flush_carry(jit);
   rc_flush_ignore_discarded(gpr, RC_ALL_PREGS);
   rc_flush_ignore_discarded(fpr, RC_ALL_PREGS);

   if (js->op->canEndBlock)
   {
      common_x64_mov(emit, 32, PPCSTATE(pc), common_x64_imm32(js->compilerPC));
      common_x64_mov(emit, 32, PPCSTATE(npc), common_x64_imm32(js->compilerPC + 4));
   }

   instr = ppc_get_op_info(inst)->interpret;
   common_x64_abi_push_registers_and_adjust_stack(emit, 0, 0, 0);
   common_x64_abi_call_function_pc(
         emit, (const void *)instr, core_system_interpreter(jit->base.m_system), inst.hex);
   common_x64_abi_pop_registers_and_adjust_stack(emit, 0, 0, 0);

   /* If the instruction wrote to any registers which were marked as discarded,
    * we must mark them as no longer discarded */
   rc_reset(gpr, js->op->regsOut);
   rc_reset(fpr, ppc_code_op_fregs_out(js->op));

   /* We must also update constant propagation */
   const_prop_forget(&jit->constants, js->op->regsOut);

   if (js->op->opinfo->flags & FL_SET_MSR)
      emit_update_membase(jit);

   if (js->op->canEndBlock)
   {
      if (js->isLastInstruction)
      {
         common_x64_mov(emit, 32, common_x64_r(RSCRATCH), PPCSTATE(npc));
         common_x64_mov(emit, 32, PPCSTATE(pc), common_x64_r(RSCRATCH));
         jit64_write_exception_exit(jit);
      }
      else
      {
         x64_fixup_branch_t c;

         common_x64_mov(emit, 32, common_x64_r(RSCRATCH), PPCSTATE(npc));
         common_x64_cmp(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(js->compilerPC + 4));
         c = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);
         common_x64_mov(emit, 32, PPCSTATE(pc), common_x64_r(RSCRATCH));
         jit64_write_exception_exit(jit);
         common_x64_set_jump_target(emit, c);
      }
   }
   else if (jit_base_should_handle_fp_exception(&jit->base, js->op))
   {
      x64_fixup_branch_t exception;
      rc_fork_t gpr_guard, fpr_guard;

      common_x64_test(emit, 32, PPCSTATE(Exceptions), common_x64_imm32(EXCEPTION_PROGRAM));
      exception = common_x64_j_cc(emit, CC_NZ, X64_JUMP_NEAR);

      jit64_switch_to_far_code(e);
      common_x64_set_jump_target(emit, exception);

      rc_fork(gpr, &gpr_guard);
      rc_fork(fpr, &fpr_guard);

      rc_flush(gpr, RC_ALL_PREGS, RC_FLUSH_FULL);
      rc_flush(fpr, RC_ALL_PREGS, RC_FLUSH_FULL);

      common_x64_mov(emit, 32, PPCSTATE(pc), common_x64_imm32(js->op->address));
      jit64_write_exception_exit(jit);
      jit64_switch_to_near_code(e);
      rc_end_fork(&fpr_guard);
      rc_end_fork(&gpr_guard);
   }
}

static void hle_function(jit64_t *jit, u32 hook_index)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   reg_cache_t *fpr = &jit->fpr;
   rc_flush(gpr, RC_ALL_PREGS, RC_FLUSH_FULL);
   rc_flush(fpr, RC_ALL_PREGS, RC_FLUSH_FULL);
   common_x64_abi_push_registers_and_adjust_stack(emit, 0, 0, 0);
   common_x64_abi_call_function_c(emit, (const void *)(hle_execute), hook_index);
   common_x64_abi_pop_registers_and_adjust_stack(emit, 0, 0, 0);
}

void jit64_do_nothing(jit64_t *jit, UGeckoInstruction inst)
{
   /* Yup, just don't do anything. */
   (void)jit;
   (void)inst;
}

static bool cleanup(jit64_t *jit)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   bool did_something = false;

   if (jit->base.jo.optimizeGatherPipe && js->fifoBytesSinceCheck > 0)
   {
      x64_fixup_branch_t exit;

      common_x64_mov(emit, 64, common_x64_r(RSCRATCH), PPCSTATE(gather_pipe_ptr));
      common_x64_sub(emit, 64, common_x64_r(RSCRATCH), PPCSTATE(gather_pipe_base_ptr));
      common_x64_cmp(emit, 64, common_x64_r(RSCRATCH), common_x64_imm32(GATHER_PIPE_SIZE));
      exit = common_x64_j_cc(emit, CC_L, X64_JUMP_SHORT);
      common_x64_abi_push_registers_and_adjust_stack(emit, 0, 0, 0);
      common_x64_abi_call_function_p(emit, (const void *)gp_fifo_update_gather_pipe,
            core_system_gp_fifo(jit->base.m_system));
      common_x64_abi_pop_registers_and_adjust_stack(emit, 0, 0, 0);
      common_x64_set_jump_target(emit, exit);
      did_something = true;
   }

   if (jit->base.m_ppc_state->feature_flags & FEATURE_FLAG_PERFMON)
   {
      common_x64_abi_push_registers_and_adjust_stack(emit, 0, 0, 0);
      common_x64_abi_call_function_cccp(emit, (const void *)(ppc_update_performance_monitor),
            js->downcountAmount, js->numLoadStoreInst, js->numFloatingPointInst,
            jit->base.m_ppc_state);
      common_x64_abi_pop_registers_and_adjust_stack(emit, 0, 0, 0);
      did_something = true;
   }

   return did_something;
}

void jit64_fake_bl_call(jit64_t *jit, u32 after)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   /* Past the budget no frame is made: the return goes through the dispatcher. */
   x64_fixup_branch_t too_deep, skip_exit;

   if (!jit->base.m_enable_blr_optimization)
      return;

   if (jit->base.m_check_blr_stack)
      too_deep = check_blr_stack(jit);

   /* We may need to fake the BLR stack on inlined CALL instructions.
    * Else we can't return to this location any more. */
   common_x64_mov(emit, 64, common_x64_r(RSCRATCH2),
         common_x64_imm64((u64)(jit->base.m_ppc_state->feature_flags) << 32 | after));
   common_x64_push_r(emit, RSCRATCH2);
   skip_exit = common_x64_call_forward(emit);
   common_x64_pop_r(emit, RSCRATCH2);
   just_write_exit(jit, after, false, 0);
   common_x64_set_jump_target(emit, skip_exit);
   if (jit->base.m_check_blr_stack)
      common_x64_set_jump_target(emit, too_deep);
}

/* Branches when the guest's unreturned calls are past the budget */
static x64_fixup_branch_t check_blr_stack(jit64_t *jit)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   common_x64_cmp(emit, 64, common_x64_r(RSP), PPCSTATE(blr_stack_limit));
   return common_x64_j_cc(emit, CC_B, X64_JUMP_NEAR);
}

/* Past the budget, drops the frames and goes to the destination (pc already, when nullptr)
 * through the dispatcher */
static void write_deep_call_exit(jit64_t *jit, const u32 *destination)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   x64_fixup_branch_t too_deep = check_blr_stack(jit);

   jit64_switch_to_far_code(e);
   common_x64_set_jump_target(emit, too_deep);
   jit64_reset_stack(emit);
   if (destination)
      common_x64_mov(emit, 32, PPCSTATE(pc), common_x64_imm32(*destination));
   common_x64_sub(emit, 32, PPCSTATE(downcount), common_x64_imm32(js->downcountAmount));
   common_x64_jmp(emit, jit->base.routines->dispatcher, false);
   jit64_switch_to_near_code(e);
}

static void emit_update_membase(jit64_t *jit)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   common_x64_mov(emit, 64, common_x64_r(RMEM), PPCSTATE(mem_ptr));
}

void jit64_msr_updated(jit64_t *jit, x64_oparg_t msr, X64Reg scratch_reg)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   reg_cache_t *fpr = &jit->fpr;
   u32 dr_bit, other_feature_flags;

   JIT64_ASSERT(!common_x64_oparg_is_simple_reg_eq(msr, scratch_reg));

   dr_bit = 1 << MSR_DR_SHIFT;

   /* Update mem_ptr */
   if (common_x64_oparg_is_imm(msr))
   {
      common_x64_mov(emit, 64, common_x64_r(RMEM),
            common_x64_imm_ptr((common_x64_oparg_imm32(msr) >> MSR_DR_SHIFT & 1)
                                     ? core_system_memory(jit->base.m_system)->logical_base
                                     : core_system_memory(jit->base.m_system)->physical_base));
   }
   else
   {
      common_x64_mov(emit, 64, common_x64_r(RMEM),
            common_x64_imm_ptr(core_system_memory(jit->base.m_system)->logical_base));
      common_x64_mov(emit, 64, common_x64_r(scratch_reg),
            common_x64_imm_ptr(core_system_memory(jit->base.m_system)->physical_base));
      common_x64_test(emit, 32, msr, common_x64_imm32(dr_bit));
      common_x64_cmovcc(emit, 64, RMEM, common_x64_r(scratch_reg), CC_Z);
   }
   common_x64_mov(emit, 64, PPCSTATE(mem_ptr), common_x64_r(RMEM));

   /* Update feature_flags */
   other_feature_flags = jit->base.m_ppc_state->feature_flags & ~0x3;
   if (common_x64_oparg_is_imm(msr))
   {
      common_x64_mov(emit, 32, PPCSTATE(feature_flags),
            common_x64_imm32(other_feature_flags | ((common_x64_oparg_imm32(msr) >> 4) & 0x3)));
   }
   else
   {
      common_x64_mov(emit, 32, common_x64_r(scratch_reg), msr);
      common_x64_shr(emit, 32, common_x64_r(scratch_reg), common_x64_imm8(4));
      common_x64_and(emit, 32, common_x64_r(scratch_reg), common_x64_imm32(0x3));
      if (other_feature_flags != 0)
         common_x64_or(emit, 32, common_x64_r(scratch_reg), common_x64_imm32(other_feature_flags));
      common_x64_mov(emit, 32, PPCSTATE(feature_flags), common_x64_r(scratch_reg));
   }

   /* Call PageTableUpdatedFromJit if needed */
   if (!common_x64_oparg_is_imm(msr) || (common_x64_oparg_imm32(msr) >> MSR_DR_SHIFT & 1))
   {
      x64_fixup_branch_t dr_unset, update_not_pending;

      rc_flush(gpr, RC_ALL_PREGS, RC_FLUSH_FULL);
      rc_flush(fpr, RC_ALL_PREGS, RC_FLUSH_FULL);
      if (!common_x64_oparg_is_imm(msr))
      {
         common_x64_test(emit, 32, msr, common_x64_imm32(dr_bit));
         dr_unset = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);
      }
      common_x64_cmp(emit, 8, PPCSTATE(pagetable_update_pending), common_x64_imm8(0));
      update_not_pending = common_x64_j_cc(emit, CC_E, X64_JUMP_SHORT);
      common_x64_abi_call_function_p(
            emit, (const void *)&mmu_page_table_updated, core_system_mmu(jit->base.m_system));
      common_x64_set_jump_target(emit, update_not_pending);
      if (!common_x64_oparg_is_imm(msr))
         common_x64_set_jump_target(emit, dr_unset);
   }
}

void jit64_write_exit(jit64_t *jit, u32 destination, bool bl, u32 after)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   if (!jit->base.m_enable_blr_optimization)
      bl = false;

   cleanup(jit);

   if (bl)
   {
      if (jit->base.m_check_blr_stack)
         write_deep_call_exit(jit, &destination);
      common_x64_mov(emit, 64, common_x64_r(RSCRATCH2),
            common_x64_imm64((u64)(jit->base.m_ppc_state->feature_flags) << 32 | after));
      common_x64_push_r(emit, RSCRATCH2);
   }

   common_x64_sub(emit, 32, PPCSTATE(downcount), common_x64_imm32(js->downcountAmount));

   just_write_exit(jit, destination, bl, after);
}

static void just_write_exit(jit64_t *jit, u32 destination, bool bl, u32 after)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   /* If nobody has taken care of this yet (this can be removed when all branches are done) */
   jit_block_t *b = js->curBlock;
   jit_exit_t exit;

   memset(&exit, 0, sizeof(exit));
   exit.address = destination;
   exit.linked = false;
   exit.call = bl;

   common_x64_mov(emit, 32, PPCSTATE(pc), common_x64_imm32(destination));

   /* Perform downcount flag check, followed by the requested exit */
   if (bl)
   {
      x64_fixup_branch_t do_timing = common_x64_j_cc(emit, CC_LE, X64_JUMP_NEAR);
      x64_fixup_branch_t after_fixup;

      jit64_switch_to_far_code(e);
      common_x64_set_jump_target(emit, do_timing);
      common_x64_call(emit, jit->base.routines->do_timing);
      after_fixup = common_x64_j(emit, X64_JUMP_NEAR);
      jit64_switch_to_near_code(e);

      exit.code = emit->code;
      common_x64_call(emit, jit->base.routines->dispatcher_no_timing_check);

      common_x64_set_jump_target(emit, after_fixup);
      common_x64_pop_r(emit, RSCRATCH);
      just_write_exit(jit, after, false, 0);
   }
   else
   {
      common_x64_j_cc_to(emit, CC_LE, jit->base.routines->do_timing);

      exit.code = emit->code;
      /* Padding required for correctness, as the JMP length might differ between dispatcher and
       * linked block: if this wrote a Short JMP but then jit64_write_link wrote a Near
       * JMP, the latter would overwrite other instructions. */
      common_x64_jmp(emit, jit->base.routines->dispatcher_no_timing_check, true);
   }

   jit_blocks_add_exit(&jit->base.blocks, b, &exit);
}

void jit64_write_exit_dest_in_rscratch(jit64_t *jit, bool bl, u32 after)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   if (!jit->base.m_enable_blr_optimization)
      bl = false;
   common_x64_mov(emit, 32, PPCSTATE(pc), common_x64_r(RSCRATCH));
   cleanup(jit);

   if (bl)
   {
      if (jit->base.m_check_blr_stack)
         write_deep_call_exit(jit, NULL);
      common_x64_mov(emit, 64, common_x64_r(RSCRATCH2),
            common_x64_imm64((u64)(jit->base.m_ppc_state->feature_flags) << 32 | after));
      common_x64_push_r(emit, RSCRATCH2);
   }

   common_x64_sub(emit, 32, PPCSTATE(downcount), common_x64_imm32(js->downcountAmount));
   if (bl)
   {
      common_x64_call(emit, jit->base.routines->dispatcher);
      common_x64_pop_r(emit, RSCRATCH);
      just_write_exit(jit, after, false, 0);
   }
   else
   {
      common_x64_jmp(emit, jit->base.routines->dispatcher, false);
   }
}

void jit64_write_blr_exit(jit64_t *jit)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   bool disturbed;

   if (!jit->base.m_enable_blr_optimization)
   {
      jit64_write_exit_dest_in_rscratch(jit, false, 0);
      return;
   }
   common_x64_mov(emit, 32, PPCSTATE(pc), common_x64_r(RSCRATCH));
   disturbed = cleanup(jit);
   if (disturbed)
      common_x64_mov(emit, 32, common_x64_r(RSCRATCH), PPCSTATE(pc));
   if (jit->base.m_ppc_state->feature_flags != 0)
   {
      common_x64_mov(emit, 32, common_x64_r(RSCRATCH2),
            common_x64_imm32(jit->base.m_ppc_state->feature_flags));
      common_x64_shl(emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(32));
      common_x64_or(emit, 64, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH2));
   }
   common_x64_mov(emit, 32, common_x64_r(RSCRATCH2), common_x64_imm32(js->downcountAmount));
   common_x64_cmp(emit, 64, common_x64_r(RSCRATCH), common_x64_mdisp(RSP, 8));
   common_x64_j_cc_to(emit, CC_NE, jit->base.routines->dispatcher_mispredicted_blr);
   common_x64_sub(emit, 32, PPCSTATE(downcount), common_x64_r(RSCRATCH2));
   common_x64_ret(emit);
}

void jit64_write_rfi_exit_dest_in_rscratch(jit64_t *jit)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   common_x64_mov(emit, 32, PPCSTATE(pc), common_x64_r(RSCRATCH));
   common_x64_mov(emit, 32, PPCSTATE(npc), common_x64_r(RSCRATCH));
   cleanup(jit);
   common_x64_abi_push_registers_and_adjust_stack(emit, 0, 0, 0);
   common_x64_abi_call_function_p(
         emit, (const void *)ppc_check_exceptions, core_system_ppc(jit->base.m_system));
   common_x64_abi_pop_registers_and_adjust_stack(emit, 0, 0, 0);
   emit_update_membase(jit);
   common_x64_sub(emit, 32, PPCSTATE(downcount), common_x64_imm32(js->downcountAmount));
   common_x64_jmp(emit, jit->base.routines->dispatcher, false);
}

void jit64_write_idle_exit(jit64_t *jit, u32 destination)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   common_x64_abi_push_registers_and_adjust_stack(emit, 0, 0, 0);
   common_x64_abi_call_function(emit, (const void *)ct_global_idle);
   common_x64_abi_pop_registers_and_adjust_stack(emit, 0, 0, 0);
   common_x64_mov(emit, 32, PPCSTATE(pc), common_x64_imm32(destination));
   jit64_write_exception_exit(jit);
}

void jit64_write_exception_exit(jit64_t *jit)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   cleanup(jit);
   common_x64_mov(emit, 32, common_x64_r(RSCRATCH), PPCSTATE(pc));
   common_x64_mov(emit, 32, PPCSTATE(npc), common_x64_r(RSCRATCH));
   common_x64_abi_push_registers_and_adjust_stack(emit, 0, 0, 0);
   common_x64_abi_call_function_p(
         emit, (const void *)ppc_check_exceptions, core_system_ppc(jit->base.m_system));
   common_x64_abi_pop_registers_and_adjust_stack(emit, 0, 0, 0);
   emit_update_membase(jit);
   common_x64_sub(emit, 32, PPCSTATE(downcount), common_x64_imm32(js->downcountAmount));
   common_x64_jmp(emit, jit->base.routines->dispatcher, false);
}

void jit64_write_external_exception_exit(jit64_t *jit)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   cleanup(jit);
   common_x64_mov(emit, 32, common_x64_r(RSCRATCH), PPCSTATE(pc));
   common_x64_mov(emit, 32, PPCSTATE(npc), common_x64_r(RSCRATCH));
   common_x64_abi_push_registers_and_adjust_stack(emit, 0, 0, 0);
   common_x64_abi_call_function_p(
         emit, (const void *)ppc_check_external_exceptions, core_system_ppc(jit->base.m_system));
   common_x64_abi_pop_registers_and_adjust_stack(emit, 0, 0, 0);
   emit_update_membase(jit);
   common_x64_sub(emit, 32, PPCSTATE(downcount), common_x64_imm32(js->downcountAmount));
   common_x64_jmp(emit, jit->base.routines->dispatcher, false);
}

void jit64_run(jit_base_t *base)
{
   jit64_t *jit = (jit64_t *)base;
   CompiledCode pExecAddr;

   jiti_update_membase(core_system_jit_interface(jit->base.m_system));

   pExecAddr = (CompiledCode)jit->base.routines->enter_code;
   pExecAddr();
}

void jit64_single_step(jit_base_t *base)
{
   jit64_t *jit = (jit64_t *)base;
   CompiledCode pExecAddr;

   jiti_update_membase(core_system_jit_interface(jit->base.m_system));

   pExecAddr = (CompiledCode)jit->base.routines->enter_code;
   pExecAddr();
}

void jit64_compile(jit_base_t *base, u32 em_address)
{
   jit64_t *jit = (jit64_t *)base;
   if (em_address == jit->base.m_no_space_address)
      jit_base_interpret_block(&jit->base, em_address);
   else
      try_jit(jit, em_address, true);
}

static void try_jit(jit64_t *jit, u32 em_address, bool clear_cache_and_retry_on_failure)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   size_t block_size;
   u32 nextPC;

   if (common_x64_block_is_almost_full(&jit->trampolines.m_code)
         || g_core_config.jit_no_block_cache)
   {
      if (!g_core_config.jit_no_block_cache)
      {
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
               "flushing trampoline code cache, please report if this happens a lot");
      }
      jit64_clear_cache(&jit->base);
   }
   else if (jit_blocks_resume(&jit->base.blocks, em_address, jit->base.m_ppc_state->feature_flags))
   {
      return;
   }
   free_ranges(jit);

   block_size = JIT_CODE_BUFFER_SIZE;

   /* Analyze the block, collect all instructions it is made of (including inlining,
    * if that is enabled), reorder instructions for optimal performance, and join joinable
    * instructions. */
   nextPC = ppc_analyze_block(&jit->base.analyzer, em_address, &jit->base.code_block,
         jit->base.m_code_buffer, block_size);

   if (jit->base.code_block.memory_exception)
   {
      /* Address of instruction could not be translated */
      jit->base.m_ppc_state->npc = nextPC;
      jit->base.m_ppc_state->Exceptions |= EXCEPTION_ISI;
      ppc_check_exceptions(core_system_ppc(jit->base.m_system));
      jiti_update_membase(core_system_jit_interface(jit->base.m_system));
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_POWERPC, __FILE__, __LINE__,
            "ISI exception at %#010x", nextPC);
      return;
   }

   if (set_emitter_state_to_free_code_region(jit))
   {
      u8 *near_start = emit->code;
      u8 *far_start = jit->block.m_far_code.emit.code;

      jit_block_t *b = jit_blocks_allocate(&jit->base.blocks, em_address);

      if (compile_code(jit, em_address, b, nextPC))
      {
         /* Code generation succeeded. */

         /* Mark the memory regions that this code block uses as used in the local rangesets. */
         u8 *near_end = emit->code;
         u8 *far_end;

         if (near_start != near_end)
            free_range_set_erase(&jit->free_ranges_near, near_start, near_end);
         far_end = jit->block.m_far_code.emit.code;
         if (far_start != far_end)
            free_range_set_erase(&jit->free_ranges_far, far_start, far_end);

         /* Store the used memory regions in the block so we know what to mark as unused when the
          * block gets invalidated. */
         b->near_begin = near_start;
         b->near_end = near_end;
         b->far_begin = far_start;
         b->far_end = far_end;

         jit_blocks_finalize(&jit->base.blocks, b, jit->base.jo.enableBlocklink,
               &jit->base.code_block, jit->base.m_code_buffer);

         return;
      }
      jit_blocks_abandon(&jit->base.blocks, b);
   }

   if (clear_cache_and_retry_on_failure)
   {
      /* Code generation failed due to not enough free space in either the near or far code regions.
       * Clear the entire JIT cache and retry. */
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
            "flushing code caches, please report if this happens a lot");
      jit64_clear_cache(&jit->base);
      try_jit(jit, em_address, false);
      return;
   }

   /* With the whole cache free this block does not fit: it runs without being compiled */
   jit_base_interpret_block(&jit->base, em_address);
}

static bool set_emitter_state_to_free_code_region(jit64_t *jit)
{
   /* Find the largest free memory blocks and set code emitters to point at them.
    * If we can't find a free block return false instead, which will trigger a JIT cache clear. */
   const free_range_t free_near = free_range_set_largest(&jit->free_ranges_near);
   free_range_t free_far;

   if (!free_near.from)
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
            "Failed to find free memory region in near code region.");
      return false;
   }
   common_x64_block_set_code_ptr(&jit->block.m_code, free_near.from, free_near.to, false);

   free_far = free_range_set_largest(&jit->free_ranges_far);
   if (!free_far.from)
   {
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
            "Failed to find free memory region in far code region.");
      return false;
   }
   common_x64_block_set_code_ptr(&jit->block.m_far_code, free_far.from, free_far.to, false);

   return true;
}

static bool compile_code(jit64_t *jit, u32 em_address, jit_block_t *b, u32 nextPC)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   reg_cache_t *gpr = &jit->gpr;
   reg_cache_t *fpr = &jit->fpr;
   u32 i;

   js->firstFPInstructionFound = false;
   js->isLastInstruction = false;
   js->blockStart = em_address;
   js->fifoBytesSinceCheck = 0;
   js->mustCheckFifo = false;
   js->curBlock = b;
   js->numLoadStoreInst = 0;
   js->numFloatingPointInst = 0;

   /* TODO: Test if this or AlignCode16 make a difference from GetCodePtr */
   b->normal_entry = common_x64_align_code4(emit);

#if defined(_DEBUG) || defined(DEBUGFAST) || defined(NAN_CHECK)
   /* should help logged stack-traces become more accurate */
   common_x64_mov(emit, 32, PPCSTATE(pc), common_x64_imm32(js->blockStart));
#endif

   /* Start up the register allocators
    * They use the information in gpa/fpa to preload commonly used registers. */
   rc_start(gpr);
   rc_start(fpr);

   const_prop_forget(&jit->constants, 0xFFFFFFFF);

   js->downcountAmount = 0;
   js->skipInstructions = 0;
   js->carryFlag = JIT_CARRY_IN_PPC_STATE;
   js->constantGqrValid = 0;

   /* Assume that GQR values don't change often at runtime. Many paired-heavy games use largely
    * float
    * loads and stores, which are significantly faster when inlined (especially in MMU mode, where
    * this lets them use fastmem). */
   if (!address_set_contains(&js->pairedQuantizeAddresses, js->blockStart))
   {
      /* If there are GQRs used but not set, we'll treat those as constant and optimize them */
      u8 gqr_static = compute_static_gqrs(jit);

      if (gqr_static)
      {
         const u8 *target;
         u32 left;

         jit64_switch_to_far_code(e);
         target = common_x64_get_code_ptr(emit);
         common_x64_mov(emit, 32, PPCSTATE(pc), common_x64_imm32(js->blockStart));
         common_x64_abi_push_registers_and_adjust_stack(emit, 0, 0, 0);
         common_x64_abi_call_function_pc(emit, (const void *)jiti_compile_exception_check,
               core_system_jit_interface(jit->base.m_system),
               (u32)(JITI_EXCEPTION_PAIRED_QUANTIZE));
         common_x64_abi_pop_registers_and_adjust_stack(emit, 0, 0, 0);
         common_x64_jmp(emit, jit->base.routines->dispatcher_no_check, false);
         jit64_switch_to_near_code(e);

         /* Insert a check that the GQRs are still the value we expect at
          * the start of the block in case our guess turns out wrong. */
         for (left = gqr_static; left != 0; left &= left - 1)
         {
            const int gqr = compat_ctz(left);
            u32 value = GQR(*jit->base.m_ppc_state, gqr);

            js->constantGqr[gqr] = value;
            common_x64_cmp_or_test(emit, 32, PPCSTATE_SPR(SPR_GQR0 + gqr), common_x64_imm32(value));
            common_x64_j_cc_to(emit, CC_NZ, target);
         }
         js->constantGqrValid = gqr_static;
      }
   }

   if (!address_set_contains(&js->noSpeculativeConstantsAddresses, js->blockStart))
   {
      initialize_speculative_constants(jit);
   }

   /* Translate instructions */
   for (i = 0; i < jit->base.code_block.num_instructions; i++)
   {
      ppc_code_op_t *op = &jit->base.m_code_buffer[i];

      const ppc_op_info_t *opinfo;

      js->compilerPC = op->address;
      js->op = op;
      js->fpr_is_store_safe = op->fprIsStoreSafeBeforeInst;
      js->instructionsLeft = (jit->base.code_block.num_instructions - 1) - i;
      opinfo = op->opinfo;
      js->downcountAmount += opinfo->num_cycles;
      js->fastmemLoadStore = NULL;
      js->fixupExceptionHandler = false;

      if (i == (jit->base.code_block.num_instructions - 1))
      {
         js->isLastInstruction = true;
      }

      if (i != 0)
      {
         /* Gather pipe writes using a non-immediate address are discovered by profiling. */
         const u32 prev_address = jit->base.m_code_buffer[i - 1].address;
         bool gatherPipeIntCheck = address_set_contains(&js->fifoWriteAddresses, prev_address);

         if (gatherPipeIntCheck)
            js->curBlock->learned_fifo = true;

         /* Gather pipe writes using an immediate address are explicitly tracked. */
         if (jit->base.jo.optimizeGatherPipe
               && (js->fifoBytesSinceCheck >= GATHER_PIPE_SIZE || js->mustCheckFifo))
         {
            u32 registersInUse;

            js->fifoBytesSinceCheck = 0;
            js->mustCheckFifo = false;
            registersInUse = jit64_caller_saved_registers_in_use(jit, 0);
            common_x64_abi_push_registers_and_adjust_stack(emit, registersInUse, 0, 0);
            common_x64_abi_call_function_p(emit, (const void *)gp_fifo_fast_check_gather_pipe,
                  core_system_gp_fifo(jit->base.m_system));
            common_x64_abi_pop_registers_and_adjust_stack(emit, registersInUse, 0, 0);
            gatherPipeIntCheck = true;
         }

         /* Gather pipe writes can generate an exception; add an exception check.
          * TODO: This doesn't really match hardware; the CP interrupt is
          * asynchronous. */
         if (gatherPipeIntCheck)
         {
            x64_fixup_branch_t extException, noExtIntEnable, noCPInt;

            common_x64_test(
                  emit, 32, PPCSTATE(Exceptions), common_x64_imm32(EXCEPTION_EXTERNAL_INT));
            extException = common_x64_j_cc(emit, CC_NZ, X64_JUMP_NEAR);

            jit64_switch_to_far_code(e);
            common_x64_set_jump_target(emit, extException);
            common_x64_test(emit, 32, PPCSTATE(msr), common_x64_imm32(0x0008000));
            noExtIntEnable = common_x64_j_cc(emit, CC_Z, X64_JUMP_NEAR);
            common_x64_mov(emit, 64, common_x64_r(RSCRATCH),
                  common_x64_imm_ptr(
                        &core_system_processor_interface(jit->base.m_system)->interrupt_cause));
            common_x64_test(emit, 32, common_x64_mat_r(RSCRATCH),
                  common_x64_imm32(
                        PI_INT_CAUSE_CP | PI_INT_CAUSE_PE_TOKEN | PI_INT_CAUSE_PE_FINISH));
            noCPInt = common_x64_j_cc(emit, CC_Z, X64_JUMP_NEAR);

            {
               rc_fork_t gpr_guard, fpr_guard;

               rc_fork(gpr, &gpr_guard);
               rc_fork(fpr, &fpr_guard);

               rc_flush(gpr, RC_ALL_PREGS, RC_FLUSH_FULL);
               rc_flush(fpr, RC_ALL_PREGS, RC_FLUSH_FULL);

               common_x64_mov(emit, 32, PPCSTATE(pc), common_x64_imm32(op->address));
               jit64_write_external_exception_exit(jit);
               rc_end_fork(&fpr_guard);
               rc_end_fork(&gpr_guard);
            }
            jit64_switch_to_near_code(e);
            common_x64_set_jump_target(emit, noCPInt);
            common_x64_set_jump_target(emit, noExtIntEnable);
         }
      }

      if (handle_function_hooking(jit, op->address))
         break;

      if (!op->skip)
      {
         if ((opinfo->flags & FL_USE_FPU) && !js->firstFPInstructionFound)
         {
            x64_fixup_branch_t b1;

            /* This instruction uses FPU - needs to add FP exception bailout */
            common_x64_test(
                  emit, 32, PPCSTATE(msr), common_x64_imm32(1 << 13)); /* Test FP enabled bit */
            b1 = common_x64_j_cc(emit, CC_Z, X64_JUMP_NEAR);

            jit64_switch_to_far_code(e);
            common_x64_set_jump_target(emit, b1);
            {
               rc_fork_t gpr_guard, fpr_guard;

               rc_fork(gpr, &gpr_guard);
               rc_fork(fpr, &fpr_guard);

               rc_flush(gpr, RC_ALL_PREGS, RC_FLUSH_FULL);
               rc_flush(fpr, RC_ALL_PREGS, RC_FLUSH_FULL);

               /* If a FPU exception occurs, the exception handler will read
                * from PC.  Update PC with the latest value in case that happens. */
               common_x64_mov(emit, 32, PPCSTATE(pc), common_x64_imm32(op->address));
               common_x64_or(
                     emit, 32, PPCSTATE(Exceptions), common_x64_imm32(EXCEPTION_FPU_UNAVAILABLE));
               jit64_write_exception_exit(jit);
               rc_end_fork(&fpr_guard);
               rc_end_fork(&gpr_guard);
            }
            jit64_switch_to_near_code(e);

            js->firstFPInstructionFound = true;
         }

         if (jit->base.bJITRegisterCacheOff)
         {
            rc_flush(gpr, RC_ALL_PREGS, RC_FLUSH_FULL);
            rc_flush(fpr, RC_ALL_PREGS, RC_FLUSH_FULL);
            const_prop_forget(&jit->constants, 0xFFFFFFFF);

            jit64_compile_instruction(jit, op->inst);
         }
         else
         {
            const const_prop_result_t constant_propagation_result =
                  const_prop_evaluate(&jit->constants, op->inst, opinfo->flags);

            if (!constant_propagation_result.instruction_fully_executed)
            {
               if (!jit->base.bJITRegisterCacheOff)
               {
                  /* If we have an input register that is going to be used again, load it
                   * pre-emptively,
                   * even if the instruction doesn't strictly need it in a register, to avoid
                   * redundant
                   * loads later. Of course, don't do this if we're already out of registers.
                   * As a bit of a heuristic, make sure we have at least one register left over for
                   * the
                   * output, which needs to be bound in the actual instruction compilation.
                   * TODO: make this smarter in the case that we're actually register-starved, i.e.
                   * prioritize the more important registers. */
                  rc_preload(gpr, op->regsIn & (op->gprWillBeRead | op->gprWillBeWritten)
                                        & ~op->gprDiscardable);
                  rc_preload(fpr, op->fregsIn & op->fprInXmm & ~op->fprDiscardable);
               }

               jit64_compile_instruction(jit, op->inst);
            }

            const_prop_apply(&jit->constants, &constant_propagation_result);

            if (constant_propagation_result.gpr >= 0)
            {
               /* Mark the GPR as dirty in the register cache */
               rc_set_imm32(gpr, constant_propagation_result.gpr,
                     constant_propagation_result.gpr_value, true);
            }

            if (constant_propagation_result.instruction_fully_executed)
            {
               if (constant_propagation_result.carry != FLAG_UNWRITTEN)
                  jit64_finalize_carry(jit, constant_propagation_result.carry == FLAG_SET);

               if (constant_propagation_result.overflow != FLAG_UNWRITTEN)
                  jit64_generate_constant_overflow(
                        jit, constant_propagation_result.overflow == FLAG_SET);

               /* jit64_finalize_immediate_rc is called last, because it may trigger branch
                * merging */
               if (constant_propagation_result.compute_rc)
                  jit64_finalize_immediate_rc(jit, constant_propagation_result.gpr_value);
            }
         }

         js->fpr_is_store_safe = op->fprIsStoreSafeAfterInst;

         if (jit->base.jo.memcheck && (opinfo->flags & FL_LOADSTORE))
         {
            /* If we have a fastmem loadstore, we can omit the exception check and let fastmem
             * handle
             * it. */
            x64_fixup_branch_t memException;
            rc_fork_t gpr_guard, fpr_guard;

            JIT64_ASSERT(!(js->fastmemLoadStore && js->fixupExceptionHandler));
            if (!js->fastmemLoadStore && !js->fixupExceptionHandler)
            {
               common_x64_test(emit, 32, PPCSTATE(Exceptions), common_x64_imm32(EXCEPTION_DSI));
               memException = common_x64_j_cc(emit, CC_NZ, X64_JUMP_NEAR);
            }

            jit64_switch_to_far_code(e);
            if (!js->fastmemLoadStore)
            {
               common_x64_set_jump_target(
                     emit, js->fixupExceptionHandler ? js->exceptionHandler : memException);
            }
            else
            {
               u8 **handler = exception_handlers_get(
                     &jit->block.m_exception_handler_at_loc, js->fastmemLoadStore);
               if (handler)
                  *handler = emit->code;
            }

            rc_fork(gpr, &gpr_guard);
            rc_fork(fpr, &fpr_guard);

            rc_revert(gpr);
            rc_revert(fpr);
            rc_flush(gpr, RC_ALL_PREGS, RC_FLUSH_FULL);
            rc_flush(fpr, RC_ALL_PREGS, RC_FLUSH_FULL);

            common_x64_mov(emit, 32, PPCSTATE(pc), common_x64_imm32(op->address));
            jit64_write_exception_exit(jit);
            jit64_switch_to_near_code(e);
            rc_end_fork(&fpr_guard);
            rc_end_fork(&gpr_guard);
         }

         rc_commit(gpr);
         rc_commit(fpr);

         /* If we have a register that will never be used again, discard or flush it. */
         if (!jit->base.bJITRegisterCacheOff)
         {
            rc_discard(gpr, op->gprDiscardable);
            rc_discard(fpr, op->fprDiscardable);
         }
         rc_flush(gpr, ~(op->gprWillBeRead | op->gprWillBeWritten) & (op->regsIn | op->regsOut),
               RC_FLUSH_FULL);
         rc_flush(fpr,
               ~(op->fprWillBeRead | op->fprWillBeWritten)
                     & (op->fregsIn | ppc_code_op_fregs_out(op)),
               RC_FLUSH_FULL);
         rc_flush(gpr, ~op->gprWillBeWritten & op->regsOut, RC_FLUSH_UNDIRTY);
         rc_flush(fpr, ~op->fprWillBeWritten & ppc_code_op_fregs_out(op), RC_FLUSH_UNDIRTY);

         if (opinfo->flags & FL_LOADSTORE)
            ++js->numLoadStoreInst;

         if (opinfo->flags & FL_USE_FPU)
            ++js->numFloatingPointInst;
      }

#if defined(_DEBUG) || defined(DEBUGFAST)
      if (!rc_sanity_check(gpr) || !rc_sanity_check(fpr))
      {
         common_log(COMMON_LOG_LNOTICE, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
               "Unflushed register: %08x at %08x", op->inst.hex, em_address);
      }
#endif
      i += js->skipInstructions;
      js->skipInstructions = 0;
   }

   if (jit->base.code_block.broken)
   {
      rc_flush(gpr, RC_ALL_PREGS, RC_FLUSH_FULL);
      rc_flush(fpr, RC_ALL_PREGS, RC_FLUSH_FULL);
      jit64_write_exit(jit, nextPC, false, 0);
   }

   /* When linking to an entry point immediately following it in memory, a JIT block's furthest
    * exit can, as a micro-optimization, overwrite the JMP instruction with a multibyte NOP.
    * See: 'jit64_write_link' In order to do this in a non-sketchy way, a JIT block must own the
    * alignment padding bytes. */
   /* TODO: Test if this or AlignCode16 make a difference from GetCodePtr */
   common_x64_align_code4(emit);

   if (emit->write_failed || jit->block.m_far_code.emit.write_failed)
   {
      if (emit->write_failed)
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
               "JIT ran out of space in near code region during code generation.");
      if (jit->block.m_far_code.emit.write_failed)
         common_log(COMMON_LOG_LWARNING, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
               "JIT ran out of space in far code region during code generation.");

      return false;
   }

   return true;
}

static u8 compute_static_gqrs(const jit64_t *jit)
{
   return jit->base.code_block.gqr_used & ~jit->base.code_block.gqr_modified;
}

u32 jit64_caller_saved_registers_in_use(const jit64_t *jit, u32 additional_registers)
{
   const u32 in_use =
         rc_xregs_in_use(&jit->gpr) | (rc_xregs_in_use(&jit->fpr) << 16) | additional_registers;
   return in_use & ABI_ALL_CALLER_SAVED;
}

static void enable_block_link(jit64_t *jit)
{
   jit->base.jo.enableBlocklink = true;
   if (g_core_config.jit_no_block_linking)
      jit->base.jo.enableBlocklink = false;
}

static void enable_optimization(jit64_t *jit)
{
   jit->base.analyzer.options |= PPC_ANALYST_CONDITIONAL_CONTINUE;
   jit->base.analyzer.options |= PPC_ANALYST_BRANCH_MERGE;
   jit->base.analyzer.options |= PPC_ANALYST_CROR_MERGE;
   jit->base.analyzer.options |= PPC_ANALYST_CARRY_MERGE;
   jit->base.analyzer.options |= PPC_ANALYST_BRANCH_FOLLOW;
}

static void initialize_speculative_constants(jit64_t *jit)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   reg_cache_t *gpr = &jit->gpr;
   /* If the block depends on an input register which looks like a gather pipe or MMIO related
    * constant, guess that it is actually a constant input, and specialize the block based on this
    * assumption. This happens when there are branches in code writing to the gather pipe, but only
    * the first block loads the constant.
    * Insert a check at the start of the block to verify that the value is actually constant.
    * This can save a lot of backpatching and optimize gather pipe writes in more places. */
   const u8 *target = NULL;
   u32 left;

   for (left = jit->base.code_block.gpr_inputs; left != 0; left &= left - 1)
   {
      const u32 i = compat_ctz(left);
      u32 compileTimeValue = jit->base.m_ppc_state->gpr[i];

      if (mmu_is_optimizable_gather_pipe_write(jit->base.m_mmu, compileTimeValue)
            || mmu_is_optimizable_gather_pipe_write(jit->base.m_mmu, compileTimeValue - 0x8000)
            || compileTimeValue == 0xCC000000)
      {
         if (!target)
         {
            jit64_switch_to_far_code(e);
            target = common_x64_get_code_ptr(emit);
            common_x64_mov(emit, 32, PPCSTATE(pc), common_x64_imm32(js->blockStart));
            common_x64_abi_push_registers_and_adjust_stack(emit, 0, 0, 0);
            common_x64_abi_call_function_pc(emit, (const void *)jiti_compile_exception_check,
                  core_system_jit_interface(jit->base.m_system),
                  (u32)(JITI_EXCEPTION_SPECULATIVE_CONSTANTS));
            common_x64_abi_pop_registers_and_adjust_stack(emit, 0, 0, 0);
            common_x64_jmp(emit, jit->base.routines->dispatcher_no_check, false);
            jit64_switch_to_near_code(e);
         }
         common_x64_cmp(emit, 32, PPCSTATE_GPR(i), common_x64_imm32(compileTimeValue));
         common_x64_j_cc_to(emit, CC_NZ, target);
         rc_set_imm32(gpr, i, compileTimeValue, false);
      }
   }
}

static bool handle_function_hooking(jit64_t *jit, u32 address)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   u32 hook_index;
   const enum hle_hook_type type = hle_try_replace_function(
         jit->base.m_ppc_symbol_db, address, PPC_CORE_MODE_JIT, &hook_index);

   if (type == HLE_HOOK_NONE)
      return false;

   /* the call changes the host flags, which may hold the carry */
   jit64_flush_carry(jit);
   hle_function(jit, hook_index);

   if (type != HLE_HOOK_REPLACE)
      return false;

   common_x64_mov(emit, 32, common_x64_r(RSCRATCH), PPCSTATE(npc));
   js->downcountAmount += jit->base.code_block.num_cycles;
   jit64_write_exit_dest_in_rscratch(jit, false, 0);
   return true;
}
