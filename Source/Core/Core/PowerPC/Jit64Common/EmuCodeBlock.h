/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_JIT64COMMON_EMU_CODE_BLOCK_H
#define CORE_POWERPC_JIT64COMMON_EMU_CODE_BLOCK_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CodePtrMap.h"
#include "Common/CommonTypes.h"
#include "Common/x64Emitter.h"
#include "Core/PowerPC/Jit64Common/ConstantPool.h"
#include "Core/PowerPC/Jit64Common/TrampolineInfo.h"
#include "Core/PowerPC/JitCommon/JitBase.h"

RETRO_BEGIN_DECLS

CODE_PTR_MAP_DEFINE(back_patch_infos, trampoline_info_t);
CODE_PTR_MAP_DEFINE(exception_handlers, u8 *);

/* a bit of a hack; the MMU results in a vast amount more code ending up in the far cache,
 * mostly exception handling, so give it a whole bunch more space if the MMU is on. */
#define FARCODE_SIZE (1024 * 1024 * 64)
#define FARCODE_SIZE_MMU (1024 * 1024 * 128)

/* We need at least this many bytes for backpatching. */
#define BACKPATCH_SIZE 5

/* The flags of the safe loads and stores */
enum
{
   SAFE_LOADSTORE_NO_SWAP = 1,
   SAFE_LOADSTORE_NO_PROLOG = 2,
   /* This indicates that the write being generated cannot be patched (and thus can't use
    * fastmem) */
   SAFE_LOADSTORE_NO_FASTMEM = 4,
   SAFE_LOADSTORE_CLOBBER_RSCRATCH_INSTEAD_OF_ADDR = 8,
   /* Always call the MMU's functions (used when generating fallbacks in trampolines) */
   SAFE_LOADSTORE_FORCE_SLOW_ACCESS = 16,
   SAFE_LOADSTORE_DR_ON = 32,
   /* Generated from a context that doesn't have the PC of the instruction that caused it */
   SAFE_LOADSTORE_NO_UPDATE_PC = 64
};

/* Code being generated for a JIT, with what accesses to the guest's memory need: the blocks, the
 * trampolines and the common routines are one each. */
typedef struct emu_code_block
{
   /* the code it generates, and where the next instruction goes */
   x64_code_block_t m_code;
   jit_base_t *jit;

   constant_pool_t m_const_pool;

   /* A place to throw blocks of code we don't want polluting the cache, e.g. rarely taken
    * exception branches. */
   x64_code_block_t m_far_code;
   bool m_far_code_enabled;

   /* Backed up when we switch to far code. */
   u8 *m_near_code;
   u8 *m_near_code_end;
   bool m_near_code_write_failed;

   /* the trampoline to patch in at each fastmem access, by its address */
   back_patch_infos_t m_back_patch_info;
   /* with memchecks, where each access's exception handler is (NULL for none) */
   exception_handlers_t m_exception_handler_at_loc;
} emu_code_block_t;

/* The caller zeroed e. fastmem: accesses that fault are patched, which takes room to note them;
 * without, every load and store has to be made with SAFE_LOADSTORE_NO_FASTMEM or
 * SAFE_LOADSTORE_FORCE_SLOW_ACCESS. */
void jit64_block_init(emu_code_block_t *e, jit_base_t *jit, bool fastmem);
/* The code goes with the block it is a child of, if it is one */
void jit64_block_free(emu_code_block_t *e);
/* Forgets the accesses: their code is gone */
void jit64_block_clear(emu_code_block_t *e);

void jit64_memory_exception_check(emu_code_block_t *e);

/* Simple functions to switch between near and far code emitting */
void jit64_switch_to_far_code(emu_code_block_t *e);
void jit64_switch_to_near_code(emu_code_block_t *e);

/* An array or variable that never changes, copied to where the code reaches it: its copy, and as
 * an operand itself or the element at index */
#define JIT64_CONSTANT(e, value) constant_pool_get(&(e)->m_const_pool, &(value), sizeof(value))
#define JIT64_MCONST(e, value) common_x64_m(JIT64_CONSTANT(e, value))
#define JIT64_MCONST_AT(e, array, index) \
   common_x64_m(JIT64_CONSTANT(e, array) + sizeof((array)[0]) * (index))

void jit64_flush_pc(emu_code_block_t *e);

/* Writes upper 15 bits of physical address to addr and clobbers the lower 17 bits of addr.
 * Jumps to the returned x64_fixup_branch_t if lookup fails. */
x64_fixup_branch_t jit64_bat_address_lookup(emu_code_block_t *e, X64Reg addr, X64Reg tmp,
      const void *bat_table);

void jit64_safe_load_to_reg(emu_code_block_t *e, X64Reg reg_value, x64_oparg_t op_address,
      int access_size, s32 offset, u32 registers_in_use, bool sign_extend, int flags);

/* Clobbers RSCRATCH or reg_addr depending on the relevant flag.  Preserves
 * reg_value if the load fails and js.memcheck is enabled.
 * Works with immediate inputs and simple registers only. */
void jit64_safe_write_reg_to_reg(emu_code_block_t *e, x64_oparg_t reg_value, X64Reg reg_addr,
      int access_size, s32 offset, u32 registers_in_use, int flags);

/* Whether a store leaves the register it stores swapped */
bool jit64_write_clobbers_reg_value(int access_size, bool swap);

/* returns true if an exception could have been caused
 * update: the instruction binds a register after the store, which a fault handled in a
 * trampoline would jump over, so its store is no fastmem one */
bool jit64_write_to_const_address(emu_code_block_t *e, int access_size, x64_oparg_t arg,
      u32 address, u32 registers_in_use, bool update);

void jit64_get_and_clear_ca_ov(emu_code_block_t *e, bool oe);
void jit64_set_ca(emu_code_block_t *e);
void jit64_set_ca_if(emu_code_block_t *e, CCFlags condition);
void jit64_clear_ca(emu_code_block_t *e);

typedef void (*jit64_avx_imm_fn_t)(x64_emitter_t *e, X64Reg reg1, X64Reg reg2, x64_oparg_t arg,
      u8 imm);
typedef void (*jit64_sse_imm_fn_t)(x64_emitter_t *e, X64Reg reg, x64_oparg_t arg, u8 imm);
typedef void (*jit64_avx_shift_fn_t)(x64_emitter_t *e, X64Reg reg1, X64Reg reg2, u8 shift);
typedef void (*jit64_sse_shift_fn_t)(x64_emitter_t *e, X64Reg reg, u8 shift);

/* Abstract between AVX and SSE: an operation and its three-operand form share a prefix and
 * an opcode. The scratch register, XMM0 where the caller has no other, is written when dest is
 * arg2 alone and the operation is not reversible. */
void jit64_avx_op(emu_code_block_t *e, u8 op_prefix, u16 op, X64Reg dest, x64_oparg_t arg1,
      x64_oparg_t arg2, bool packed, bool reversible, X64Reg scratch);
/* The same for the operations with an immediate */
void jit64_avx_op_imm(emu_code_block_t *e, jit64_avx_imm_fn_t avx_op, jit64_sse_imm_fn_t sse_op,
      X64Reg dest, x64_oparg_t arg1, x64_oparg_t arg2, u8 imm, X64Reg scratch);
/* The same for the shifts by an immediate */
void jit64_avx_shift(emu_code_block_t *e, jit64_avx_shift_fn_t avx_op,
      jit64_sse_shift_fn_t sse_op, X64Reg dest, X64Reg src, u8 shift);

void jit64_force_25_bit_precision(emu_code_block_t *e, X64Reg output, x64_oparg_t input,
      X64Reg tmp);

/* RSCRATCH might get trashed */
void jit64_convert_single_to_double(emu_code_block_t *e, X64Reg dst, X64Reg src, bool src_is_gpr);
void jit64_set_fprf(emu_code_block_t *e, X64Reg xmm, bool single);

RETRO_END_DECLS

#endif
