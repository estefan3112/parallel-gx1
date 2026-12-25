/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What JitArm64 changes in the blocks it wrote */

#include "Common/Arm64Emitter.h"
#include "Common/CommonFuncs.h"
#include "Common/Logging/LogC.h"
#include "Common/MemoryUtil.h"
#include "Common/MsgHandler.h"
#include "Core/PowerPC/JitCommon/JitBase.h"

/* DISPATCHER_PC, in JitArm64_RegCache.h */
#define PC_REG ARM64_REG_W26

void jit_arm64_emit_link(const jit_base_t *jit, arm64_emitter_t *emit, const jit_exit_t *exit,
      const jit_block_t *dest)
{
   const u8 *start = common_arm64_get_code_ptr(emit);
   const u8 *end   = start + JIT_ARM64_LINK_SIZE;

   if (!dest)
   {
      common_arm64_movi2r(emit, PC_REG, exit->address);
      if (exit->call)
      {
         if (common_arm64_get_code_ptr(emit) == start + JIT_ARM64_LINK_BL_OFFSET - sizeof(u32))
            common_arm64_nop(emit);
         common_arm64_bl_to(emit, jit->routines->dispatcher);
      }
      else
         common_arm64_b_to(emit, jit->routines->dispatcher);
   }
   else if (exit->call)
   {
      /* The "fast" BL should be the last instruction, so that the return address matches the
       * address that was pushed onto the stack by the function that called this */
      const arm64_fixup_branch_t fast = common_arm64_b_cc(emit, CC_GT);
      common_arm64_b_to(emit, exit->far_code);
      common_arm64_set_jump_target(emit, fast);
      common_arm64_bl_to(emit, dest->normal_entry);
   }
   else
   {
      /* Are we able to jump directly to the block? */
      const s64 distance =
         ((s64)(uintptr_t)dest->normal_entry - (s64)(uintptr_t)common_arm64_get_code_ptr(emit))
         >> 2;
      if (distance >= -0x40000 && distance <= 0x3FFFF)
      {
         common_arm64_b_cc_to(emit, CC_GT, dest->normal_entry);
         common_arm64_b_to(emit, exit->far_code);
      }
      else
      {
         const arm64_fixup_branch_t slow = common_arm64_b_cc(emit, CC_LE);
         common_arm64_b_to(emit, dest->normal_entry);
         common_arm64_set_jump_target(emit, slow);
         common_arm64_b_to(emit, exit->far_code);
      }
   }

   /* Use a fixed number of instructions so we have enough room for any patching needed later. */
   while (common_arm64_get_code_ptr(emit) < end)
   {
      common_arm64_brk(emit, 101);
      if (emit->write_failed)
         return;
   }
   if (common_arm64_get_code_ptr(emit) != end && !common_msg_alert(true, COMMON_MSG_WARNING,
         COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
         "An exit is longer than the room for it\n\nIgnore and continue?"))
      Crash();
}

static arm64_emitter_t get_emitter(const jit_base_t *jit, u8 *code, size_t size)
{
   arm64_emitter_t emit      = common_arm64_emitter(code, code + size);
   emit.writable_region_diff = jit->code_emitter->writable_region_diff;
   return emit;
}

void jit_arm64_write_link(const jit_base_t *jit, const jit_exit_t *exit, const jit_block_t *dest)
{
   arm64_emitter_t emit = get_emitter(jit, exit->code, JIT_ARM64_LINK_SIZE);
   common_jit_page_write_enable_execute_disable(exit->code);
   jit_arm64_emit_link(jit, &emit, exit, dest);
   common_arm64_flush_icache(&emit);
   common_jit_page_write_disable_execute_enable(exit->code);
}

void jit_arm64_write_destroyed(const jit_base_t *jit, const jit_block_t *block)
{
   /* Only clear the entry point as we might still be within this block. */
   arm64_emitter_t emit = get_emitter(jit, block->normal_entry, sizeof(u32));
   common_jit_page_write_enable_execute_disable(block->normal_entry);
   common_arm64_brk(&emit, 0x123);
   common_arm64_flush_icache(&emit);
   common_jit_page_write_disable_execute_enable(block->normal_entry);
}
