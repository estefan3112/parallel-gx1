/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What Jit64 changes in the blocks it wrote */

#include <string.h>

#include "Common/x64Emitter.h"
#include "Core/PowerPC/JitCommon/JitBase.h"

static x64_emitter_t get_emitter(u8 *code, size_t size)
{
   x64_emitter_t emit;
   memset(&emit, 0, sizeof(emit));
   emit.code     = code;
   emit.code_end = code + size;
   return emit;
}

void jit64_write_link(const jit_base_t *jit, const jit_exit_t *exit, const jit_block_t *dest)
{
   u8 *location      = exit->code;
   const u8 *address = dest ? dest->normal_entry : jit->routines->dispatcher_no_timing_check;
   x64_emitter_t emit;
   if (exit->call)
   {
      emit = get_emitter(location, 5);
      common_x64_call(&emit, address);
   }
   else
   {
      /* If we're going to link with the next block, there is no need
       * to emit JMP. So just NOP out the gap to the next block.
       * Support up to 3 additional bytes because of alignment. */
      const ptrdiff_t offset = address - location;
      if (offset > 0 && offset <= X64_NEAR_JMP_LEN + 3)
      {
         emit = get_emitter(location, (size_t)offset);
         common_x64_nop(&emit, (size_t)offset);
      }
      else
      {
         /* Length forced to Near because JMP length might differ between dispatcher and linked
          * block. Technically this isn't necessary, as this is executed after Jit64::JustWriteExit
          * (which also pads), and a Short JMP written on top of a Near JMP isn't incorrect since
          * the garbage bytes are skipped. But they confuse the disassembler, and probably the CPU
          * speculation too. */
         emit = get_emitter(location, X64_NEAR_JMP_LEN);
         common_x64_jmp(&emit, address, true);
      }
   }
}

void jit64_write_destroyed(const jit_block_t *block)
{
   /* Only clear the entry point as we might still be within this block. */
   x64_emitter_t emit = get_emitter(block->normal_entry, 1);
   common_x64_int3(&emit);
}

/* A block's code is longer than a near JMP, and nothing jumps into the first instruction it
 * emits: at least as long as a CALL, or padded for fastmem to as long as the JMP of a backpatch.
 * Its exits set the PC before they jump, so whatever comes in goes to the dispatcher closed. */
void jit64_write_close_entry(const jit_base_t *jit, jit_block_t *block)
{
   x64_emitter_t emit = get_emitter(block->normal_entry, X64_NEAR_JMP_LEN);
   memcpy(block->entry_code, block->normal_entry, X64_NEAR_JMP_LEN);
   common_x64_jmp(&emit, jit->routines->dispatcher_no_timing_check, true);
}

void jit64_write_open_entry(const jit_block_t *block)
{
   memcpy(block->normal_entry, block->entry_code, X64_NEAR_JMP_LEN);
}
