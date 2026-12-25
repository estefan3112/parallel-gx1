/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/Jit64/JitAsm.h"

#include <limits.h>
#include <stddef.h>

#include "Common/JitRegister.h"
#include "Common/MemoryUtil.h"
#include "Common/x64Emitter.h"
#include "Core/CoreTiming.h"
#include "Core/HW/CPU.h"
#include "Core/PowerPC/Jit64Common/Jit64AsmCommon.h"
#include "Core/PowerPC/Jit64Common/Jit64PowerPCState.h"
#include "Core/PowerPC/JitCommon/JitBase.h"
#include "Core/PowerPC/JitCommon/JitCache.h"
#include "Core/SystemC.h"

/* Bytes at the end of the code for the constants it reads */
#define ASM_CONST_POOL_SIZE 4096

/* The dispatcher compares both fields of a block at once */
typedef char block_key_is_one_u64[offsetof(jit_block_t, feature_flags) + 4
                                              == offsetof(jit_block_t, effective_address)
                                        ? 1
                                        : -1];

void jit64_reset_stack(x64_emitter_t *emit)
{
   common_x64_mov(emit, 64, common_x64_r(RSP), PPCSTATE(stored_stack_pointer));
}

/* A call of one of the JIT's functions, with the PC as its second parameter if it takes one */
static void call_jit(x64_emitter_t *emit, const jit_base_t *jit, const void *function, bool pass_pc)
{
   common_x64_abi_push_registers_and_adjust_stack(emit, 0, 0, 0);
   common_x64_mov(emit, 64, common_x64_r(ABI_PARAM1), common_x64_imm64((u64)(uintptr_t)jit));
   if (pass_pc)
      common_x64_mov(emit, 32, common_x64_r(ABI_PARAM2), PPCSTATE(pc));
   common_x64_abi_call_function(emit, function);
   common_x64_abi_pop_registers_and_adjust_stack(emit, 0, 0, 0);
}

/* Jumps to the block at the PC, by the map of entry points. Falls through where there is none. */
static void gen_dispatch_by_entry_points(x64_emitter_t *emit, const jit_base_t *jit)
{
   const u64 icache = (u64)(uintptr_t)jit->blocks.entry_points;
   x64_fixup_branch_t not_found;

   common_x64_mov(emit, 32, common_x64_r(RSCRATCH2), PPCSTATE(feature_flags));
   common_x64_shl(emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(32));

   common_x64_mov(emit, 32, common_x64_r(RSCRATCH_EXTRA), PPCSTATE(pc));
   common_x64_or(emit, 64, common_x64_r(RSCRATCH_EXTRA), common_x64_r(RSCRATCH2));

   common_x64_mov(emit, 64, common_x64_r(RSCRATCH2), common_x64_imm64(icache));
   /* The entry points map is indexed by ((feature_flags << 30) | (pc >> 2)).
    * The map contains 8-byte pointers and that means we need to shift feature_flags
    * left by 33 bits and pc left by 1 bit to get the correct offset in the map. */
   common_x64_mov(emit, 64, common_x64_r(RSCRATCH),
         common_x64_mcomplex(RSCRATCH2, RSCRATCH_EXTRA, SCALE_2, 0));

   /* Check if we found a block. */
   common_x64_test(emit, 64, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH));
   not_found = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);

   /* Success; branch to the block we found. */
   common_x64_jmpptr(emit, common_x64_r(RSCRATCH));

   common_x64_set_jump_target(emit, not_found);
}

/* The same without that map: jit_blocks_dispatch's quick lookup in assembly, then its C, which
 * finds the ones the lookup lost to another block. */
static void gen_dispatch_by_lookup(x64_emitter_t *emit, const jit_base_t *jit)
{
   const u64 icache = (u64)(uintptr_t)jit->blocks.fallback;
   x64_fixup_branch_t not_found, state_mismatch, no_block_available;

   /* Fast block number lookup.
    * ((PC >> 2) & mask) * sizeof(jit_block_t*) = (PC & (mask << 2)) * 2 */
   common_x64_mov(emit, 32, common_x64_r(RSCRATCH), PPCSTATE(pc));
   /* Keep a copy for later. */
   common_x64_mov(emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_r(RSCRATCH));
   common_x64_and(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(JIT_FALLBACK_MASK << 2));
   if (icache <= INT_MAX)
   {
      common_x64_mov(
            emit, 64, common_x64_r(RSCRATCH), common_x64_mscaled(RSCRATCH, SCALE_2, (s32)icache));
   }
   else
   {
      common_x64_mov(emit, 64, common_x64_r(RSCRATCH2), common_x64_imm64(icache));
      common_x64_mov(
            emit, 64, common_x64_r(RSCRATCH), common_x64_mcomplex(RSCRATCH2, RSCRATCH, SCALE_2, 0));
   }

   /* Check if we found a block. */
   common_x64_test(emit, 64, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH));
   not_found = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);

   /* Check block.feature_flags. */
   common_x64_mov(emit, 32, common_x64_r(RSCRATCH2), PPCSTATE(feature_flags));
   /* Also check the block.effective_address. RSCRATCH_EXTRA still has the PC. */
   common_x64_shl(emit, 64, common_x64_r(RSCRATCH_EXTRA), common_x64_imm8(32));
   common_x64_or(emit, 64, common_x64_r(RSCRATCH2), common_x64_r(RSCRATCH_EXTRA));
   common_x64_cmp(emit, 64, common_x64_r(RSCRATCH2),
         common_x64_mdisp(RSCRATCH, (s32)offsetof(jit_block_t, feature_flags)));
   state_mismatch = common_x64_j_cc(emit, CC_NE, X64_JUMP_SHORT);

   /* Success; branch to the block we found. */
   common_x64_jmpptr(emit, common_x64_mdisp(RSCRATCH, (s32)offsetof(jit_block_t, normal_entry)));

   common_x64_set_jump_target(emit, not_found);
   common_x64_set_jump_target(emit, state_mismatch);

   /* Ok, no block, let's call the slow dispatcher */
   call_jit(emit, jit, (const void *)jit_base_dispatch, false);

   common_x64_test(emit, 64, common_x64_r(ABI_RETURN), common_x64_r(ABI_RETURN));
   no_block_available = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);

   /* Jump to the block */
   common_x64_jmpptr(emit, common_x64_r(ABI_RETURN));

   common_x64_set_jump_target(emit, no_block_available);
}

static void gen_dispatcher(emu_code_block_t *e, CommonAsmRoutinesBase *routines)
{
   x64_emitter_t *emit = &e->m_code.emit;
   const jit_base_t *jit = e->jit;
   x64_fixup_branch_t in_budget, skip_to_real_dispatch, bail;
   const u8 *outer_loop;

   routines->enter_code = common_x64_align_code16(emit);
   /* We need to own the beginning of RSP, so we do an extra stack adjustment
    * for the shadow region before calls in this function.  This call will
    * waste a bit of space for a second shadow, but whatever. */
   common_x64_abi_push_registers_and_adjust_stack(emit, ABI_ALL_CALLEE_SAVED, 8,
         /*frame*/ 16);

   /* One of the two statically allocated registers; RMEM is set below */
   common_x64_mov(emit, 64, common_x64_r(RPPCSTATE),
         common_x64_imm64((u64)(uintptr_t)jit->m_ppc_state + 0x80));

   common_x64_mov(emit, 64, PPCSTATE(stored_stack_pointer), common_x64_r(RSP));
   common_x64_lea(emit, 64, RSCRATCH, common_x64_mdisp(RSP, -(int)(JIT_BLR_STACK_BUDGET)));
   common_x64_mov(emit, 64, PPCSTATE(blr_stack_limit), common_x64_r(RSCRATCH));

   /* something that can't pass the BLR test */
   common_x64_mov(emit, 64, common_x64_mdisp(RSP, 8), common_x64_imm32((u32)-1));

   /* A slice ends here: drop the BLR optimization's frames where the guest left too many */
   outer_loop = common_x64_get_code_ptr(emit);
   common_x64_cmp(emit, 64, common_x64_r(RSP), PPCSTATE(blr_stack_limit));
   in_budget = common_x64_j_cc(emit, CC_AE, X64_JUMP_SHORT);
   jit64_reset_stack(emit);
   common_x64_set_jump_target(emit, in_budget);
   common_x64_abi_push_registers_and_adjust_stack(emit, 0, 0, 0);
   common_x64_abi_call_function(emit, (const void *)ct_global_advance);
   common_x64_abi_pop_registers_and_adjust_stack(emit, 0, 0, 0);

   /* When we've just entered the jit we need to update the membase
    * GlobalAdvance also checks exceptions after which we need to
    * update the membase so it makes sense to do this here. */
   common_x64_mov(emit, 64, common_x64_r(RMEM), PPCSTATE(mem_ptr));

   /* skip the sync and compare first time */
   skip_to_real_dispatch = common_x64_j(emit, X64_JUMP_SHORT);

   routines->dispatcher_mispredicted_blr = common_x64_get_code_ptr(emit);
   common_x64_and(emit, 32, PPCSTATE(pc), common_x64_imm32(0xFFFFFFFC));

   jit64_reset_stack(emit);

   common_x64_sub(emit, 32, PPCSTATE(downcount), common_x64_r(RSCRATCH2));

   routines->dispatcher = common_x64_get_code_ptr(emit);

   /* Expected result of SUB(32, PPCSTATE(downcount), Imm32(block_cycles)) is in RFLAGS.
    * Branch if downcount is <= 0 (signed). */
   bail = common_x64_j_cc(emit, CC_LE, X64_JUMP_NEAR);

   routines->dispatcher_no_timing_check = common_x64_get_code_ptr(emit);

   common_x64_set_jump_target(emit, skip_to_real_dispatch);

   routines->dispatcher_no_check = common_x64_get_code_ptr(emit);

   /* There is no point in calling the slow dispatcher in the fast lookup table case, since the
    * assembly would already have found a block. */
   if (jit->blocks.entry_points)
      gen_dispatch_by_entry_points(emit, jit);
   else
      gen_dispatch_by_lookup(emit, jit);

   /* We reset the stack because Jit might clear the code cache. */
   jit64_reset_stack(emit);

   call_jit(emit, jit, (const void *)jit_base_compile, true);

   /* If jitting triggered an ISI exception, MSR.DR may have changed */
   common_x64_mov(emit, 64, common_x64_r(RMEM), PPCSTATE(mem_ptr));

   /* A block that was interpreted instead took its time from the downcount */
   common_x64_cmp(emit, 32, PPCSTATE(downcount), common_x64_imm32(0));
   common_x64_jmp(emit, routines->dispatcher, false);

   common_x64_set_jump_target(emit, bail);
   routines->do_timing = common_x64_get_code_ptr(emit);

   /* make sure npc contains the next pc (needed for exception checking in ct_advance) */
   common_x64_mov(emit, 32, common_x64_r(RSCRATCH), PPCSTATE(pc));
   common_x64_mov(emit, 32, PPCSTATE(npc), common_x64_r(RSCRATCH));

   /* Check the state pointer to see if we are exiting
    * Gets checked on at the end of every slice */
   common_x64_mov(emit, 64, common_x64_r(RSCRATCH),
         common_x64_imm_ptr(cpu_state_ptr(core_system_cpu(jit->m_system))));
   common_x64_cmp(emit, 32, common_x64_mat_r(RSCRATCH), common_x64_imm32(CPU_STATE_RUNNING));
   common_x64_j_cc_to(emit, CC_E, outer_loop);

   /* Landing pad for drec space */
   routines->dispatcher_exit = common_x64_get_code_ptr(emit);
   /* Reset the stack pointer, since the BLR optimization may have pushed things onto the stack
    * without popping them. */
   jit64_reset_stack(emit);

   common_x64_abi_pop_registers_and_adjust_stack(emit, ABI_ALL_CALLEE_SAVED, 8, 16);
   common_x64_ret(emit);

   common_jit_register(routines->enter_code, common_x64_get_code_ptr(emit), "JIT_Loop");
}

void jit64_asm_init(emu_code_block_t *e, CommonAsmRoutinesBase *routines)
{
   constant_pool_init(&e->m_const_pool,
         common_x64_block_alloc_child_code_space(&e->m_code, ASM_CONST_POOL_SIZE),
         ASM_CONST_POOL_SIZE);
   gen_dispatcher(e, routines);
   jit64_gen_common_routines(e, routines);
   common_x64_block_write_protect(&e->m_code, true);
}

void jit64_asm_regenerate(emu_code_block_t *e, CommonAsmRoutinesBase *routines)
{
   common_x64_block_un_write_protect(&e->m_code, false);
   common_x64_block_reset_code_ptr(&e->m_code);
   gen_dispatcher(e, routines);
   jit64_gen_common_routines(e, routines);
   common_x64_block_write_protect(&e->m_code, true);
}
