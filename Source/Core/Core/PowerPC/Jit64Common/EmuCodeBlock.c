/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/Jit64Common/EmuCodeBlock.h"

#include <string.h>

#include "Common/CPUDetect.h"
#include "Common/FloatUtils.h"
#include "Common/MathUtil.h"
#include "Common/MsgHandler.h"
#include "Common/Swap.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/Memmap.h"
#include "Core/PowerPC/Gekko.h"
#include "Core/PowerPC/Jit64Common/Jit64Constants.h"
#include "Core/PowerPC/Jit64Common/Jit64PowerPCState.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/SystemC.h"

/* A game's code cache holds up to some hundred thousand fastmem accesses, and as many handlers
 * where it checks for memory exceptions: room for them from the start, as growing moves every
 * entry in one frame; kept across clears */
#define ACCESSES_EXPECTED 131072

void jit64_block_init(emu_code_block_t *e, jit_base_t *jit, bool fastmem)
{
   e->jit = jit;
   if (!fastmem)
      return;
   back_patch_infos_init(&e->m_back_patch_info, ACCESSES_EXPECTED);
   exception_handlers_init(&e->m_exception_handler_at_loc, ACCESSES_EXPECTED);
}

void jit64_block_free(emu_code_block_t *e)
{
   exception_handlers_free(&e->m_exception_handler_at_loc);
   back_patch_infos_free(&e->m_back_patch_info);
   constant_pool_free(&e->m_const_pool);
}

void jit64_block_clear(emu_code_block_t *e)
{
   back_patch_infos_clear(&e->m_back_patch_info);
   exception_handlers_clear(&e->m_exception_handler_at_loc);
}

static x64_oparg_t swap_immediate(int access_size, x64_oparg_t value)
{
   if (access_size == 32)
      return common_x64_imm32(common_swap32(common_x64_oparg_imm32(value)));
   if (access_size == 16)
      return common_x64_imm16(common_swap16(common_x64_oparg_imm16(value)));
   return common_x64_imm8(common_x64_oparg_imm8(value));
}

static x64_oparg_t fix_immediate(int access_size, x64_oparg_t arg)
{
   if (!common_x64_oparg_is_imm(arg))
      return arg;
   if (access_size == 8)
      return common_x64_oparg_as_imm8(arg);
   if (access_size == 16)
      return common_x64_oparg_as_imm16(arg);
   return common_x64_oparg_as_imm32(arg);
}

void jit64_memory_exception_check(emu_code_block_t *e)
{
   /* TODO: We really should untangle the trampolines, exception handlers and
    * memory checks. */
   x64_emitter_t *emit = &e->m_code.emit;
   jit_state_t *js     = &e->jit->js;

   /* If we are currently generating a trampoline for a failed fastmem
    * load/store, the trampoline generator will have stashed the exception
    * handler (that we previously generated after the fastmem instruction) in
    * trampolineExceptionHandler. */
   if (js->generatingTrampoline)
   {
      if (js->trampolineExceptionHandler)
      {
         common_x64_test(emit, 32, PPCSTATE(Exceptions), common_x64_imm32(EXCEPTION_DSI));
         common_x64_j_cc_to(emit, CC_NZ, js->trampolineExceptionHandler);
      }
      return;
   }

   /* If memcheck (ie: MMU) mode is enabled and we haven't generated an
    * exception handler for this instruction yet, we will generate an
    * exception check. */
   if (e->jit->jo.memcheck && !js->fastmemLoadStore && !js->fixupExceptionHandler)
   {
      common_x64_test(emit, 32, PPCSTATE(Exceptions), common_x64_imm32(EXCEPTION_DSI));
      js->exceptionHandler      = common_x64_j_cc(emit, CC_NZ, X64_JUMP_NEAR);
      js->fixupExceptionHandler = true;
   }
}

void jit64_switch_to_far_code(emu_code_block_t *e)
{
   const x64_emitter_t *far_emit = &e->m_far_code.emit;
   e->m_near_code                = e->m_code.emit.code;
   e->m_near_code_end            = e->m_code.emit.code_end;
   e->m_near_code_write_failed   = e->m_code.emit.write_failed;
   common_x64_block_set_code_ptr(&e->m_code, far_emit->code, far_emit->code_end,
         far_emit->write_failed);
}

void jit64_switch_to_near_code(emu_code_block_t *e)
{
   const x64_emitter_t *emit = &e->m_code.emit;
   common_x64_block_set_code_ptr(&e->m_far_code, emit->code, emit->code_end, emit->write_failed);
   common_x64_block_set_code_ptr(&e->m_code, e->m_near_code, e->m_near_code_end,
         e->m_near_code_write_failed);
}

void jit64_flush_pc(emu_code_block_t *e)
{
   /* PC is used by memory watchpoints (if enabled), profiling where to insert gather pipe
    * interrupt checks, and printing accurate PC locations in debug logs. */
   common_x64_mov(&e->m_code.emit, 32, PPCSTATE(pc), common_x64_imm32(e->jit->js.compilerPC));
}

/* The jump to code that a block puts in its far code, or a routine after its own */
static x64_fixup_branch_t jump_to_far(emu_code_block_t *e, CCFlags condition)
{
   return common_x64_j_cc(&e->m_code.emit, condition,
         e->m_far_code_enabled ? X64_JUMP_NEAR : X64_JUMP_SHORT);
}

x64_fixup_branch_t jit64_bat_address_lookup(emu_code_block_t *e, X64Reg addr, X64Reg tmp,
      const void *bat_table)
{
   x64_emitter_t *emit = &e->m_code.emit;

   common_x64_mov(emit, 64, common_x64_r(tmp), common_x64_imm_ptr(bat_table));
   common_x64_shr(emit, 32, common_x64_r(addr), common_x64_imm8(PPC_BAT_INDEX_SHIFT));
   common_x64_mov(emit, 32, common_x64_r(addr), common_x64_mcomplex(tmp, addr, SCALE_4, 0));
   common_x64_bt(emit, 32, common_x64_r(addr),
         common_x64_imm8(common_int_log2(PPC_BAT_MAPPED_BIT)));

   return jump_to_far(e, CC_NC);
}

static x64_fixup_branch_t check_if_safe_address(emu_code_block_t *e, x64_oparg_t reg_value,
      X64Reg reg_addr, u32 registers_in_use)
{
   x64_emitter_t *emit = &e->m_code.emit;

   registers_in_use |= COMMON_BIT(reg_addr);
   if (common_x64_oparg_is_simple_reg(reg_value))
      registers_in_use |= COMMON_BIT(common_x64_oparg_get_simple_reg(reg_value));

   /* Get ourselves two free registers */
   if (registers_in_use & COMMON_BIT(RSCRATCH))
      common_x64_push_r(emit, RSCRATCH);
   if (registers_in_use & COMMON_BIT(RSCRATCH_EXTRA))
      common_x64_push_r(emit, RSCRATCH_EXTRA);

   if (reg_addr != RSCRATCH_EXTRA)
      common_x64_mov(emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_r(reg_addr));

   /* Perform lookup to see if we can use fast path. */
   common_x64_mov(emit, 64, common_x64_r(RSCRATCH), common_x64_imm_ptr(e->jit->m_mmu->dbat_table));
   common_x64_shr(emit, 32, common_x64_r(RSCRATCH_EXTRA), common_x64_imm8(PPC_BAT_INDEX_SHIFT));
   common_x64_test(emit, 32, common_x64_mcomplex(RSCRATCH, RSCRATCH_EXTRA, SCALE_4, 0),
         common_x64_imm32(PPC_BAT_PHYSICAL_BIT));

   if (registers_in_use & COMMON_BIT(RSCRATCH_EXTRA))
      common_x64_pop_r(emit, RSCRATCH_EXTRA);
   if (registers_in_use & COMMON_BIT(RSCRATCH))
      common_x64_pop_r(emit, RSCRATCH);

   return jump_to_far(e, CC_Z);
}

/* info, unless it is NULL, gets the address of the MOV, for backpatching */
static void unsafe_write_reg_to_reg(emu_code_block_t *e, x64_oparg_t reg_value, X64Reg reg_addr,
      int access_size, s32 offset, bool swap, x64_mov_info_t *info)
{
   x64_emitter_t *emit    = &e->m_code.emit;
   const x64_oparg_t dest = common_x64_mcomplex(RMEM, reg_addr, SCALE_1, offset);

   if (info)
   {
      info->address               = emit->code;
      info->non_atomic_swap_store = false;
   }

   if (!swap)
      common_x64_mov(emit, access_size, dest, reg_value);
   else if (common_x64_oparg_is_imm(reg_value))
      common_x64_mov(emit, access_size, dest, swap_immediate(access_size, reg_value));
   else
      common_x64_swap_and_store(emit, access_size, dest,
            common_x64_oparg_get_simple_reg(reg_value), info);
}

/* The same. True if the offset was added to the address in its own register, the one loaded. */
static bool unsafe_load_to_reg(emu_code_block_t *e, X64Reg reg_value, x64_oparg_t op_address,
      int access_size, s32 offset, bool sign_extend, x64_mov_info_t *info)
{
   x64_emitter_t *emit          = &e->m_code.emit;
   bool offset_added_to_address = false;
   x64_oparg_t mem_operand;

   if (common_x64_oparg_is_simple_reg(op_address))
   {
      X64Reg reg_addr = common_x64_oparg_get_simple_reg(op_address);
      /* Deal with potential wraparound.  (This is just a heuristic, and it would
       * be more correct to actually mirror the first page at the end, but the
       * only case where it probably actually matters is JitIL turning adds into
       * offsets with the wrong sign, so whatever.  Since the original code
       * *could* try to wrap an address around, however, this is the correct
       * place to address the issue.) */
      if ((u32)offset >= 0x1000)
      {
         /* This method can potentially clobber the address if it shares a register
          * with the load target. In this case we can just subtract offset from the
          * register (see Jit64 for this implementation). */
         offset_added_to_address = reg_value == reg_addr;

         common_x64_lea(emit, 32, reg_value, common_x64_mdisp(reg_addr, offset));
         reg_addr = reg_value;
         offset   = 0;
      }
      mem_operand = common_x64_mcomplex(RMEM, reg_addr, SCALE_1, offset);
   }
   else if (common_x64_oparg_is_imm(op_address))
   {
      common_x64_mov(emit, 32, common_x64_r(reg_value),
            common_x64_imm32(common_x64_oparg_imm32(op_address) + (u32)offset));
      mem_operand = common_x64_mreg_sum(RMEM, reg_value);
   }
   else
   {
      common_x64_mov(emit, 32, common_x64_r(reg_value), op_address);
      mem_operand = common_x64_mcomplex(RMEM, reg_value, SCALE_1, offset);
   }

   common_x64_load_and_swap(emit, access_size, reg_value, mem_operand, sign_extend, info);
   return offset_added_to_address;
}

/* What of a MMIO register's read handler, of any width, the load below takes */
typedef struct mmio_load
{
   const void *fn;
   const void *ctx;
   const void *ptr;
   u32 mask;
   u32 value;
   int kind;
} mmio_load_t;

#define GET_MMIO_LOAD(load, method) \
   do \
   { \
      (load)->fn    = (const void *)(method)->fn; \
      (load)->ctx   = (const void *)(method)->ctx; \
      (load)->ptr   = (method)->ptr; \
      (load)->mask  = (method)->mask; \
      (load)->value = (method)->value; \
      (load)->kind  = (method)->kind; \
   } while (0)

/* The load from a MMIO register, whose address is known, extended to 32 bits: a constant, a load
 * from the register's backing memory, or a call to its read function. */
static void mmio_load_to_reg(emu_code_block_t *e, X64Reg dst, u32 registers_in_use, u32 address,
      int bits, bool sign_extend)
{
   x64_emitter_t *emit      = &e->m_code.emit;
   struct mmio_mapping *map = core_system_memory(e->jit->m_system)->mmio_mapping;
   const u32 all_ones       = 0xFFFFFFFF >> (32 - bits);
   mmio_load_t load;

   if (bits == 8)
      GET_MMIO_LOAD(&load, mmio_read8_method(map, address));
   else if (bits == 16)
      GET_MMIO_LOAD(&load, mmio_read16_method(map, address));
   else
      GET_MMIO_LOAD(&load, mmio_read32_method(map, address));

   switch (load.kind)
   {
      case MMIO_HANDLER_CONSTANT:
         /* In practice it would be better to avoid using a register for this, but it would require
          * refactoring a lot of JIT code. */
         if (sign_extend && (load.value & (1u << (bits - 1))))
            load.value |= ~all_ones;
         common_x64_mov(emit, 32, common_x64_r(dst), common_x64_imm32(load.value));
         return;
      case MMIO_HANDLER_DIRECT:
         common_x64_mov(emit, 64, common_x64_r(RSCRATCH), common_x64_imm_ptr(load.ptr));
         /* If we do not need to mask, we can do the sign extend while loading from memory. If
          * masking is required, we have to first zero extend, then mask, then sign extend if
          * needed (1 instr vs. 2/3). */
         if ((all_ones & load.mask) == all_ones)
         {
            if (sign_extend)
               common_x64_movsx(emit, 32, bits, dst, common_x64_mat_r(RSCRATCH));
            else
               common_x64_movzx(emit, 32, bits, dst, common_x64_mat_r(RSCRATCH));
         }
         else
         {
            common_x64_movzx(emit, 32, bits, dst, common_x64_mat_r(RSCRATCH));
            common_x64_and(emit, 32, common_x64_r(dst), common_x64_imm32(load.mask));
            if (sign_extend)
               common_x64_movsx(emit, 32, bits, dst, common_x64_r(dst));
         }
         return;
      default:
         common_x64_abi_push_registers_and_adjust_stack(emit, registers_in_use, 0, 0);
         common_x64_abi_call_function_ppc(emit, load.fn, e->jit->m_system, load.ctx, address);
         common_x64_abi_pop_registers_and_adjust_stack(emit, registers_in_use, 0, 0);
         if (sign_extend)
            common_x64_movsx(emit, 32, bits, dst, common_x64_r(ABI_RETURN));
         else
            common_x64_movzx(emit, 32, bits, dst, common_x64_r(ABI_RETURN));
         return;
   }
}

/* The MMU's function for a load */
static const void *read_function(int access_size)
{
   switch (access_size)
   {
      case 64:
         return (const void *)mmu_read_u64;
      case 32:
         return (const void *)mmu_read_u32;
      case 16:
         return (const void *)mmu_read_u16;
      default:
         return (const void *)mmu_read_u8;
   }
}

/* The MMU's function for a store of a value in the host's order, or with swap false in the
 * guest's */
static const void *write_function(int access_size, bool swap)
{
   switch (access_size)
   {
      case 64:
         return swap ? (const void *)mmu_write_u64 : (const void *)mmu_write_u64_swap;
      case 32:
         return swap ? (const void *)mmu_write_u32 : (const void *)mmu_write_u32_swap;
      case 16:
         return swap ? (const void *)mmu_write_u16 : (const void *)mmu_write_u16_swap;
      default:
         return (const void *)mmu_write_u8;
   }
}

/* After a call to a read function: its exception, and its result in reg_value */
static void finish_slow_load(emu_code_block_t *e, X64Reg reg_value, int access_size,
      bool sign_extend)
{
   x64_emitter_t *emit = &e->m_code.emit;

   jit64_memory_exception_check(e);
   if (sign_extend && access_size < 32)
   {
      /* Need to sign extend values coming from the MMU's functions. */
      common_x64_movsx(emit, 32, access_size, reg_value, common_x64_r(ABI_RETURN));
   }
   else if (reg_value != ABI_RETURN)
      common_x64_movzx(emit, 64, access_size, reg_value, common_x64_r(ABI_RETURN));
}

/* A load or store whose access was written at mov, between start and here: noted for the fault
 * handler, which patches a jump over all of it, and padded to make room for one. The caller fills
 * in the rest of what it returns. */
static trampoline_info_t *note_fastmem_access(emu_code_block_t *e, u8 *start,
      const x64_mov_info_t *mov, s32 offset, int access_size, u32 registers_in_use, int flags)
{
   x64_emitter_t *emit     = &e->m_code.emit;
   trampoline_info_t *info = back_patch_infos_get(&e->m_back_patch_info, mov->address);
   const ptrdiff_t padding = BACKPATCH_SIZE - (common_x64_get_code_ptr(emit) - start);

   if (padding > 0)
      common_x64_nop(emit, (size_t)padding);

   info->pc                    = e->jit->js.compilerPC;
   info->nonAtomicSwapStoreSrc =
         mov->non_atomic_swap_store ? mov->non_atomic_swap_store_src : INVALID_REG;
   info->start                 = start;
   info->len                   = (u16)(common_x64_get_code_ptr(emit) - start);
   info->trampoline            = NULL;
   info->accessSize            = (u8)(access_size >> 3);
   info->offset                = offset;
   info->registersInUse        = registers_in_use;
   info->flags                 = (u8)flags;
   e->jit->js.fastmemLoadStore = mov->address;
   return info;
}

/* Whether an access made with these flags is written as a fastmem one, for the fault handler */
static bool uses_fastmem(const emu_code_block_t *e, int flags)
{
   return e->jit->jo.fastmem
         && !(flags & (SAFE_LOADSTORE_NO_FASTMEM | SAFE_LOADSTORE_NO_UPDATE_PC
               | SAFE_LOADSTORE_FORCE_SLOW_ACCESS));
}

/* Whether one that is not looks its address up in the BATs, and skips the MMU for plain memory */
static bool uses_fast_check(const emu_code_block_t *e, int flags)
{
   return !(flags & SAFE_LOADSTORE_FORCE_SLOW_ACCESS)
         && ((flags & SAFE_LOADSTORE_DR_ON)
               || (e->jit->m_ppc_state->feature_flags & FEATURE_FLAG_MSR_DR))
         && e->jit->jo.fastmem_arena && !e->jit->m_ppc_state->m_enable_dcache;
}

/* Between the access of an address that passed the lookup and the call for one that did not: the
 * call goes to the far code where there is any, and is jumped over (exit) where there is none */
static void begin_slow_access(emu_code_block_t *e, const x64_fixup_branch_t *slow,
      x64_fixup_branch_t *exit)
{
   if (e->m_far_code_enabled)
      jit64_switch_to_far_code(e);
   else
      *exit = common_x64_j(&e->m_code.emit, X64_JUMP_NEAR);
   common_x64_set_jump_target(&e->m_code.emit, *slow);
}

static void end_slow_access(emu_code_block_t *e, x64_fixup_branch_t *exit)
{
   if (e->m_far_code_enabled)
   {
      *exit = common_x64_j(&e->m_code.emit, X64_JUMP_NEAR);
      jit64_switch_to_near_code(e);
   }
   common_x64_set_jump_target(&e->m_code.emit, *exit);
}

static void safe_load_to_reg_immediate(emu_code_block_t *e, X64Reg reg_value, u32 address,
      int access_size, u32 registers_in_use, bool sign_extend)
{
   x64_emitter_t *emit = &e->m_code.emit;
   mmu_t *mmu          = e->jit->m_mmu;
   u32 mmio_address;

   /* If the address is known to be RAM, just load it directly. */
   if (e->jit->jo.fastmem_arena && mmu_is_optimizable_ram_address(mmu, address, access_size))
   {
      unsafe_load_to_reg(e, reg_value, common_x64_imm32(address), access_size, 0, sign_extend,
            NULL);
      return;
   }

   /* If the address maps to an MMIO register, inline MMIO read code. */
   mmio_address = mmu_is_optimizable_mmio_access(mmu, address, access_size);
   if (access_size != 64 && mmio_address)
   {
      mmio_load_to_reg(e, reg_value, registers_in_use, mmio_address, access_size, sign_extend);
      return;
   }

   jit64_flush_pc(e);

   /* Fall back to general-case code. */
   common_x64_abi_push_registers_and_adjust_stack(emit, registers_in_use, 0, 0);
   common_x64_abi_call_function_pc(emit, read_function(access_size), mmu, address);
   common_x64_abi_pop_registers_and_adjust_stack(emit, registers_in_use, 0, 0);

   finish_slow_load(e, reg_value, access_size, sign_extend);
}

void jit64_safe_load_to_reg(emu_code_block_t *e, X64Reg reg_value, x64_oparg_t op_address,
      int access_size, s32 offset, u32 registers_in_use, bool sign_extend, int flags)
{
   x64_emitter_t *emit        = &e->m_code.emit;
   const size_t rsp_alignment = (flags & SAFE_LOADSTORE_NO_PROLOG) ? 8 : 0;
   const bool fast_check      = uses_fast_check(e, flags);
   x64_fixup_branch_t slow, exit;
   X64Reg reg_addr;

   registers_in_use &= ~COMMON_BIT(reg_value);

   if (uses_fastmem(e, flags))
   {
      u8 *start = emit->code;
      x64_mov_info_t mov;
      const bool offset_added = unsafe_load_to_reg(e, reg_value, op_address, access_size, offset,
            sign_extend, &mov);
      trampoline_info_t *info =
            note_fastmem_access(e, start, &mov, offset, access_size, registers_in_use, flags);
      info->read                 = 1;
      info->op_reg               = reg_value;
      info->op_arg               = op_address;
      info->offsetAddedToAddress = offset_added;
      info->signExtend           = sign_extend;
      return;
   }

   if (common_x64_oparg_is_imm(op_address))
   {
      safe_load_to_reg_immediate(e, reg_value, common_x64_oparg_imm32(op_address) + (u32)offset,
            access_size, registers_in_use, sign_extend);
      return;
   }

   if (!common_x64_oparg_is_simple_reg(op_address))
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
            "A load's address is neither in a register nor an immediate");
   reg_addr = common_x64_oparg_get_simple_reg(op_address);
   if (offset)
   {
      common_x64_lea(emit, 32, RSCRATCH, common_x64_mdisp(reg_addr, offset));
      reg_addr = RSCRATCH;
   }

   if (fast_check)
   {
      slow = check_if_safe_address(e, common_x64_r(reg_value), reg_addr, registers_in_use);
      unsafe_load_to_reg(e, reg_value, common_x64_r(reg_addr), access_size, 0, sign_extend, NULL);
      begin_slow_access(e, &slow, &exit);
   }

   /* In the case of the common routines, the state we want to store here isn't known
    * when compiling the routine, so the caller has to store it themselves. */
   if (!(flags & SAFE_LOADSTORE_NO_UPDATE_PC))
      jit64_flush_pc(e);

   common_x64_abi_push_registers_and_adjust_stack(emit, registers_in_use, rsp_alignment, 0);
   common_x64_abi_call_function_pr(emit, read_function(access_size), e->jit->m_mmu, reg_addr);
   common_x64_abi_pop_registers_and_adjust_stack(emit, registers_in_use, rsp_alignment, 0);

   finish_slow_load(e, reg_value, access_size, sign_extend);

   if (fast_check)
      end_slow_access(e, &exit);
}

void jit64_safe_write_reg_to_reg(emu_code_block_t *e, x64_oparg_t reg_value, X64Reg reg_addr,
      int access_size, s32 offset, u32 registers_in_use, int flags)
{
   x64_emitter_t *emit        = &e->m_code.emit;
   const size_t rsp_alignment = (flags & SAFE_LOADSTORE_NO_PROLOG) ? 8 : 0;
   const bool swap            = !(flags & SAFE_LOADSTORE_NO_SWAP);
   const bool fast_check      = uses_fast_check(e, flags);
   x64_fixup_branch_t slow, exit;
   X64Reg reg;

   /* set the correct immediate format */
   reg_value = fix_immediate(access_size, reg_value);

   if (uses_fastmem(e, flags))
   {
      u8 *start = emit->code;
      trampoline_info_t *info;
      x64_mov_info_t mov;
      unsafe_write_reg_to_reg(e, reg_value, reg_addr, access_size, offset, swap, &mov);
      info = note_fastmem_access(e, start, &mov, offset, access_size, registers_in_use, flags);
      info->read                 = 0;
      info->op_arg               = reg_value;
      info->op_reg               = reg_addr;
      info->offsetAddedToAddress = 0;
      return;
   }

   if (offset)
   {
      if (flags & SAFE_LOADSTORE_CLOBBER_RSCRATCH_INSTEAD_OF_ADDR)
      {
         common_x64_lea(emit, 32, RSCRATCH, common_x64_mdisp(reg_addr, offset));
         reg_addr = RSCRATCH;
      }
      else
         common_x64_add(emit, 32, common_x64_r(reg_addr), common_x64_imm32((u32)offset));
   }

   if (fast_check)
   {
      slow = check_if_safe_address(e, reg_value, reg_addr, registers_in_use);
      unsafe_write_reg_to_reg(e, reg_value, reg_addr, access_size, 0, swap, NULL);
      begin_slow_access(e, &slow, &exit);
   }

   /* In the case of the common routines, the state we want to store here isn't known
    * when compiling the routine, so the caller has to store it themselves. */
   if (!(flags & SAFE_LOADSTORE_NO_UPDATE_PC))
      jit64_flush_pc(e);

   common_x64_abi_push_registers_and_adjust_stack(emit, registers_in_use, rsp_alignment, 0);

   /* If the input is an immediate, we need to put it in a register. */
   if (common_x64_oparg_is_imm(reg_value))
   {
      reg = reg_addr == ABI_PARAM1 ? RSCRATCH : ABI_PARAM1;
      common_x64_mov(emit, access_size, common_x64_r(reg), reg_value);
   }
   else
      reg = common_x64_oparg_get_simple_reg(reg_value);

   common_x64_abi_call_function_prr(emit, write_function(access_size, swap), e->jit->m_mmu, reg,
         reg_addr);
   common_x64_abi_pop_registers_and_adjust_stack(emit, registers_in_use, rsp_alignment, 0);

   jit64_memory_exception_check(e);

   if (fast_check)
      end_slow_access(e, &exit);
}

bool jit64_write_clobbers_reg_value(int access_size, bool swap)
{
   return swap && !cpu_info.bMOVBE && access_size > 8;
}

static void write_to_const_ram_address(emu_code_block_t *e, int access_size, x64_oparg_t arg,
      u32 address)
{
   x64_emitter_t *emit = &e->m_code.emit;
   X64Reg reg          = RSCRATCH;

   if (common_x64_oparg_is_imm(arg))
   {
      arg = swap_immediate(access_size, arg);
      common_x64_mov(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(address));
      common_x64_mov(emit, access_size, common_x64_mreg_sum(RMEM, RSCRATCH), arg);
      return;
   }

   if (common_x64_oparg_is_simple_reg(arg)
         && (cpu_info.bMOVBE || common_x64_oparg_get_simple_reg(arg) == RSCRATCH))
      reg = common_x64_oparg_get_simple_reg(arg);
   else
      common_x64_mov(emit, access_size, common_x64_r(RSCRATCH), arg);

   common_x64_mov(emit, 32, common_x64_r(RSCRATCH2), common_x64_imm32(address));
   common_x64_swap_and_store(emit, access_size, common_x64_mreg_sum(RMEM, RSCRATCH2), reg, NULL);
}

bool jit64_write_to_const_address(emu_code_block_t *e, int access_size, x64_oparg_t arg,
      u32 address, u32 registers_in_use, bool update)
{
   x64_emitter_t *emit = &e->m_code.emit;
   jit_base_t *jit     = e->jit;
   mmu_t *mmu          = jit->m_mmu;

   arg = fix_immediate(access_size, arg);

   /* If we already know the address through constant folding, we can do some
    * fun tricks... */
   if (jit->jo.optimizeGatherPipe && mmu_is_optimizable_gather_pipe_write(mmu, address))
   {
      X64Reg arg_reg = RSCRATCH;

      /* With movbe, we can store inplace without temporary register */
      if (common_x64_oparg_is_simple_reg(arg) && cpu_info.bMOVBE)
         arg_reg = common_x64_oparg_get_simple_reg(arg);

      if (!common_x64_oparg_is_simple_reg_eq(arg, arg_reg))
         common_x64_mov(emit, access_size, common_x64_r(arg_reg), arg);

      /* And store it in the gather pipe */
      common_x64_mov(emit, 64, common_x64_r(RSCRATCH2), PPCSTATE(gather_pipe_ptr));
      common_x64_swap_and_store(emit, access_size, common_x64_mat_r(RSCRATCH2), arg_reg, NULL);
      common_x64_add(emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(access_size >> 3));
      common_x64_mov(emit, 64, PPCSTATE(gather_pipe_ptr), common_x64_r(RSCRATCH2));

      jit->js.fifoBytesSinceCheck += access_size >> 3;
      return false;
   }

   if (jit->jo.fastmem_arena && mmu_is_optimizable_ram_address(mmu, address, access_size))
   {
      write_to_const_ram_address(e, access_size, arg, address);
      return false;
   }

   if (!update && jit->jo.fastmem && (jit->m_ppc_state->feature_flags & FEATURE_FLAG_MSR_DR)
         && !(mmu->dbat_table[address >> PPC_BAT_INDEX_SHIFT] & PPC_BAT_MAPPED_BIT))
   {
      /* An address the page table translates: fastmem, as for one in a register, the fault
       * handler mapping its page or sending the access to its slow path. */
      if (!common_x64_oparg_is_imm(arg)
            && (!common_x64_oparg_is_simple_reg(arg)
                  || (jit64_write_clobbers_reg_value(access_size, true)
                        && !common_x64_oparg_is_simple_reg_eq(arg, RSCRATCH))))
      {
         common_x64_mov(emit, access_size, common_x64_r(RSCRATCH), arg);
         arg = common_x64_r(RSCRATCH);
      }
      common_x64_mov(emit, 32, common_x64_r(RSCRATCH2), common_x64_imm32(address));
      jit64_safe_write_reg_to_reg(e, arg, RSCRATCH2, access_size, 0, registers_in_use, 0);
      return true;
   }

   jit64_flush_pc(e);
   common_x64_abi_push_registers_and_adjust_stack(emit, registers_in_use, 0, 0);
   common_x64_abi_call_function_pac(emit, access_size, write_function(access_size, true), mmu, arg,
         address);
   common_x64_abi_pop_registers_and_adjust_stack(emit, registers_in_use, 0, 0);
   return true;
}

void jit64_get_and_clear_ca_ov(emu_code_block_t *e, bool oe)
{
   if (oe) /* XER.OV = 0 */
      common_x64_and(&e->m_code.emit, 8, PPCSTATE(xer_so_ov), common_x64_imm8(~XER_OV_MASK));
   /* carry = XER.CA, XER.CA = 0 */
   common_x64_shr(&e->m_code.emit, 8, PPCSTATE(xer_ca), common_x64_imm8(1));
}

void jit64_set_ca(emu_code_block_t *e)
{
   common_x64_mov(&e->m_code.emit, 8, PPCSTATE(xer_ca), common_x64_imm8(1));
}

/* Some testing shows CA is set roughly ~1/3 of the time (relative to clears), so
 * branchless calculation of CA is probably faster in general. */
void jit64_set_ca_if(emu_code_block_t *e, CCFlags condition)
{
   common_x64_setcc(&e->m_code.emit, condition, PPCSTATE(xer_ca));
}

void jit64_clear_ca(emu_code_block_t *e)
{
   common_x64_mov(&e->m_code.emit, 8, PPCSTATE(xer_ca), common_x64_imm8(0));
}

void jit64_avx_op(emu_code_block_t *e, u8 op_prefix, u16 op, X64Reg dest, x64_oparg_t arg1,
      x64_oparg_t arg2, bool packed, bool reversible, X64Reg scratch)
{
   x64_emitter_t *emit = &e->m_code.emit;
   if (common_x64_oparg_is_simple_reg_eq(arg1, dest))
   {
      common_x64_write_sse_op(emit, op_prefix, op, dest, arg2, 0);
   }
   else if (reversible && common_x64_oparg_is_simple_reg_eq(arg2, dest))
   {
      common_x64_write_sse_op(emit, op_prefix, op, dest, arg1, 0);
   }
   else if (cpu_info.bAVX && common_x64_oparg_is_simple_reg(arg1))
   {
      common_x64_write_avx_op(
            emit, op_prefix, op, dest, common_x64_oparg_get_simple_reg(arg1), arg2, 0, 0);
   }
   else if (cpu_info.bAVX && reversible && common_x64_oparg_is_simple_reg(arg2))
   {
      common_x64_write_avx_op(
            emit, op_prefix, op, dest, common_x64_oparg_get_simple_reg(arg2), arg1, 0, 0);
   }
   else if (!common_x64_oparg_is_simple_reg_eq(arg2, dest))
   {
      if (packed)
         common_x64_movapd_rm(emit, dest, arg1);
      else
         common_x64_movsd_rm(emit, dest, arg1);
      common_x64_write_sse_op(emit, op_prefix, op, dest,
            common_x64_oparg_equals(arg1, arg2) ? common_x64_r(dest) : arg2, 0);
   }
   else if (reversible && !common_x64_oparg_is_simple_reg_eq(arg1, dest))
   {
      if (packed)
         common_x64_movapd_rm(emit, dest, arg2);
      else
         common_x64_movsd_rm(emit, dest, arg2);
      common_x64_write_sse_op(emit, op_prefix, op, dest,
            common_x64_oparg_equals(arg1, arg2) ? common_x64_r(dest) : arg1, 0);
   }
   else
   {
      /* The ugly case: Not reversible, and we have dest == arg2 without AVX or with arg1 ==
       * memory */
      if (!common_x64_oparg_is_simple_reg_eq(arg1, scratch))
         common_x64_movapd_rm(emit, scratch, arg1);
      if (cpu_info.bAVX)
      {
         common_x64_write_avx_op(emit, op_prefix, op, dest, scratch, arg2, 0, 0);
      }
      else
      {
         common_x64_write_sse_op(emit, op_prefix, op, scratch, arg2, 0);
         if (packed)
            common_x64_movapd_rm(emit, dest, common_x64_r(scratch));
         else
            common_x64_movsd_rm(emit, dest, common_x64_r(scratch));
      }
   }
}

void jit64_avx_op_imm(emu_code_block_t *e, jit64_avx_imm_fn_t avx_op, jit64_sse_imm_fn_t sse_op,
      X64Reg dest, x64_oparg_t arg1, x64_oparg_t arg2, u8 imm, X64Reg scratch)
{
   x64_emitter_t *emit = &e->m_code.emit;
   if (common_x64_oparg_is_simple_reg_eq(arg1, dest))
   {
      sse_op(emit, dest, arg2, imm);
   }
   else if (cpu_info.bAVX && common_x64_oparg_is_simple_reg(arg1))
   {
      avx_op(emit, dest, common_x64_oparg_get_simple_reg(arg1), arg2, imm);
   }
   else if (!common_x64_oparg_is_simple_reg_eq(arg2, dest))
   {
      common_x64_movapd_rm(emit, dest, arg1);
      sse_op(emit, dest, common_x64_oparg_equals(arg1, arg2) ? common_x64_r(dest) : arg2, imm);
   }
   else
   {
      /* The ugly case: dest == arg2 without AVX, or with arg1 == memory */
      if (!common_x64_oparg_is_simple_reg_eq(arg1, scratch))
         common_x64_movapd_rm(emit, scratch, arg1);
      if (cpu_info.bAVX)
      {
         avx_op(emit, dest, scratch, arg2, imm);
      }
      else
      {
         sse_op(emit, scratch, arg2, imm);
         if (dest != scratch)
            common_x64_movapd_rm(emit, dest, common_x64_r(scratch));
      }
   }
}

void jit64_avx_shift(emu_code_block_t *e, jit64_avx_shift_fn_t avx_op, jit64_sse_shift_fn_t sse_op,
      X64Reg dest, X64Reg src, u8 imm)
{
   x64_emitter_t *emit = &e->m_code.emit;
   if (dest == src)
   {
      sse_op(emit, dest, imm);
   }
   else if (cpu_info.bAVX)
   {
      avx_op(emit, dest, src, imm);
   }
   else
   {
      common_x64_movapd_rm(emit, dest, common_x64_r(src));
      sse_op(emit, dest, imm);
   }
}

static const PPC_ALIGNED(16) u64 psMantissaTruncate[2] = {
      UINT64_C(0xFFFFFFFFF8000000), UINT64_C(0xFFFFFFFFF8000000)};
static const PPC_ALIGNED(16) u64 psRoundBit[2] = {0x8000000, 0x8000000};

/* Emulate the odd truncation/rounding that the PowerPC does on the RHS operand before
 * a single precision multiply. To be precise, it drops the low 28 bits of the mantissa,
 * rounding to nearest as it does.
 * It needs a temp, so let the caller pass that in. */
void jit64_force_25_bit_precision(emu_code_block_t *e, X64Reg output, x64_oparg_t input, X64Reg tmp)
{
   x64_emitter_t *emit = &e->m_code.emit;
   if (e->jit->jo.accurateSinglePrecision)
   {
      /* mantissa = (mantissa & ~0xFFFFFFF) + ((mantissa & (1ULL << 27)) << 1); */
      if (common_x64_oparg_is_simple_reg(input) && !common_x64_oparg_is_simple_reg_eq(input, tmp)
            && cpu_info.bAVX)
      {
         common_x64_vpand(
               emit, tmp, common_x64_oparg_get_simple_reg(input), JIT64_MCONST(e, psRoundBit));
         common_x64_vpand(emit, output, common_x64_oparg_get_simple_reg(input),
               JIT64_MCONST(e, psMantissaTruncate));
         common_x64_paddq(emit, output, common_x64_r(tmp));
      }
      else
      {
         if (!common_x64_oparg_is_simple_reg_eq(input, output))
            common_x64_movapd_rm(emit, output, input);
         jit64_avx_op(e, 0x66, 0xDB /* PAND */, tmp, common_x64_r(output),
               JIT64_MCONST(e, psRoundBit), true, true, XMM0);
         common_x64_pand(emit, output, JIT64_MCONST(e, psMantissaTruncate));
         common_x64_paddq(emit, output, common_x64_r(tmp));
      }
   }
   else if (!common_x64_oparg_is_simple_reg_eq(input, output))
   {
      common_x64_movapd_rm(emit, output, input);
   }
}

static const PPC_ALIGNED(16) u64 double_qnan_bit[2] = {
      UINT64_C(0xfff7ffffffffffff), UINT64_C(0xffffffffffffffff)};

/* Converting single->double is a bit easier because all single denormals are double normals. */
void jit64_convert_single_to_double(emu_code_block_t *e, X64Reg dst, X64Reg src, bool src_is_gpr)
{
   x64_emitter_t *emit = &e->m_code.emit;
   x64_fixup_branch_t nan_conversion, continue1, continue2;
   X64Reg gprsrc = src_is_gpr ? src : RSCRATCH;
   if (src_is_gpr)
   {
      common_x64_movd_xmm_rm(emit, dst, common_x64_r(src));
   }
   else
   {
      if (dst != src)
         common_x64_movaps_rm(emit, dst, common_x64_r(src));
      common_x64_movd_xmm_mr(emit, common_x64_r(RSCRATCH), src);
   }

   common_x64_ucomiss(emit, dst, common_x64_r(dst));
   common_x64_cvtss2sd(emit, dst, common_x64_r(dst));
   nan_conversion = common_x64_j_cc(emit, CC_P, X64_JUMP_NEAR);

   jit64_switch_to_far_code(e);
   common_x64_set_jump_target(emit, nan_conversion);
   common_x64_test(emit, 32, common_x64_r(gprsrc), common_x64_imm32(0x00400000));
   continue1 = common_x64_j_cc(emit, CC_NZ, X64_JUMP_NEAR);
   common_x64_andpd(emit, dst, JIT64_MCONST(e, double_qnan_bit));
   continue2 = common_x64_j(emit, X64_JUMP_NEAR);
   jit64_switch_to_near_code(e);

   common_x64_set_jump_target(emit, continue1);
   common_x64_set_jump_target(emit, continue2);
   common_x64_movddup(emit, dst, common_x64_r(dst));
}

static const PPC_ALIGNED(16) u64 psDoubleExp[2] = {COMMON_DOUBLE_EXP, 0};
static const PPC_ALIGNED(16) u64 psDoubleFrac[2] = {COMMON_DOUBLE_FRAC, 0};
static const PPC_ALIGNED(16) u64 psDoubleNoSign[2] = {~COMMON_DOUBLE_SIGN, 0};

static const PPC_ALIGNED(16) u32 psFloatExp[4] = {COMMON_FLOAT_EXP, 0, 0, 0};
static const PPC_ALIGNED(16) u32 psFloatFrac[4] = {COMMON_FLOAT_FRAC, 0, 0, 0};
static const PPC_ALIGNED(16) u32 psFloatNoSign[4] = {~COMMON_FLOAT_SIGN, 0, 0, 0};

/* TODO: it might be faster to handle FPRF in the same way as CR is currently handled for integer,
 * storing the result of each floating point op and calculating it when needed. This is trickier
 * than for integers though, because there's 32 possible FPRF bit combinations but only 9 categories
 * of floating point values. Fortunately, PPCAnalyzer can optimize out a large portion of FPRF
 * calculations, so maybe this isn't quite that necessary. */
void jit64_set_fprf(emu_code_block_t *e, X64Reg xmm, bool single)
{
   x64_emitter_t *emit = &e->m_code.emit;
   x64_fixup_branch_t max_exponent, zero_exponent, not_nan, zero, nan, infinity, continue1,
         continue2, continue3, continue4;
   const int bits = single ? 32 : 64;

   common_x64_and(emit, 32, PPCSTATE(fpscr), common_x64_imm32(~FPRF_MASK));
   if (cpu_info.bSSE4_1)
   {
      common_x64_movq_xmm_mr(emit, common_x64_r(RSCRATCH), xmm);
      /* Get the sign bit; almost all the branches need it. */
      common_x64_shr(emit, bits, common_x64_r(RSCRATCH), common_x64_imm8(bits - 1));
      if (single)
         common_x64_ptest(emit, xmm, JIT64_MCONST(e, psFloatExp));
      else
         common_x64_ptest(emit, xmm, JIT64_MCONST(e, psDoubleExp));
      max_exponent = common_x64_j_cc(emit, CC_C, X64_JUMP_SHORT);
      zero_exponent = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);

      /* Nice normalized number: sign ? PPC_FPCLASS_NN : PPC_FPCLASS_PN; */
      common_x64_lea(emit, 32, RSCRATCH,
            common_x64_mscaled(RSCRATCH, PPC_FPCLASS_NN - PPC_FPCLASS_PN, PPC_FPCLASS_PN));
      continue1 = common_x64_j(emit, X64_JUMP_SHORT);

      common_x64_set_jump_target(emit, max_exponent);
      if (single)
         common_x64_ptest(emit, xmm, JIT64_MCONST(e, psFloatFrac));
      else
         common_x64_ptest(emit, xmm, JIT64_MCONST(e, psDoubleFrac));
      not_nan = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);

      /* Max exponent + mantissa: PPC_FPCLASS_QNAN */
      common_x64_mov(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(PPC_FPCLASS_QNAN));
      continue2 = common_x64_j(emit, X64_JUMP_SHORT);

      /* Max exponent + no mantissa: sign ? PPC_FPCLASS_NINF : PPC_FPCLASS_PINF; */
      common_x64_set_jump_target(emit, not_nan);
      common_x64_lea(emit, 32, RSCRATCH,
            common_x64_mscaled(RSCRATCH, PPC_FPCLASS_NINF - PPC_FPCLASS_PINF, PPC_FPCLASS_PINF));
      continue3 = common_x64_j(emit, X64_JUMP_SHORT);

      common_x64_set_jump_target(emit, zero_exponent);
      if (single)
         common_x64_ptest(emit, xmm, JIT64_MCONST(e, psFloatNoSign));
      else
         common_x64_ptest(emit, xmm, JIT64_MCONST(e, psDoubleNoSign));
      zero = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);

      /* No exponent + mantissa: sign ? PPC_FPCLASS_ND : PPC_FPCLASS_PD; */
      common_x64_lea(emit, 32, RSCRATCH,
            common_x64_mscaled(RSCRATCH, PPC_FPCLASS_ND - PPC_FPCLASS_PD, PPC_FPCLASS_PD));
      continue4 = common_x64_j(emit, X64_JUMP_SHORT);

      /* Zero: sign ? PPC_FPCLASS_NZ : PPC_FPCLASS_PZ; */
      common_x64_set_jump_target(emit, zero);
      common_x64_shl(emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(4));
      common_x64_add(emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(PPC_FPCLASS_PZ));
   }
   else
   {
      common_x64_movq_xmm_mr(emit, common_x64_r(RSCRATCH), xmm);
      if (single)
         common_x64_test(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(COMMON_FLOAT_EXP));
      else
         common_x64_test(emit, 64, common_x64_r(RSCRATCH), JIT64_MCONST(e, psDoubleExp));
      zero_exponent = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);

      if (single)
      {
         common_x64_and(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(~COMMON_FLOAT_SIGN));
         common_x64_cmp(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(COMMON_FLOAT_EXP));
      }
      else
      {
         common_x64_and(emit, 64, common_x64_r(RSCRATCH), JIT64_MCONST(e, psDoubleNoSign));
         common_x64_cmp(emit, 64, common_x64_r(RSCRATCH), JIT64_MCONST(e, psDoubleExp));
      }
      nan = common_x64_j_cc(emit, CC_G,
            X64_JUMP_SHORT); /* This works because if the sign bit is set, RSCRATCH is negative */
      infinity = common_x64_j_cc(emit, CC_E, X64_JUMP_SHORT);

      common_x64_movq_xmm_mr(emit, common_x64_r(RSCRATCH), xmm);
      common_x64_shr(emit, bits, common_x64_r(RSCRATCH), common_x64_imm8(bits - 1));
      common_x64_lea(emit, 32, RSCRATCH,
            common_x64_mscaled(RSCRATCH, PPC_FPCLASS_NN - PPC_FPCLASS_PN, PPC_FPCLASS_PN));
      continue1 = common_x64_j(emit, X64_JUMP_SHORT);

      common_x64_set_jump_target(emit, nan);
      common_x64_mov(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(PPC_FPCLASS_QNAN));
      continue2 = common_x64_j(emit, X64_JUMP_SHORT);

      common_x64_set_jump_target(emit, infinity);
      common_x64_movq_xmm_mr(emit, common_x64_r(RSCRATCH), xmm);
      common_x64_shr(emit, bits, common_x64_r(RSCRATCH), common_x64_imm8(bits - 1));
      common_x64_lea(emit, 32, RSCRATCH,
            common_x64_mscaled(RSCRATCH, PPC_FPCLASS_NINF - PPC_FPCLASS_PINF, PPC_FPCLASS_PINF));
      continue3 = common_x64_j(emit, X64_JUMP_SHORT);

      common_x64_set_jump_target(emit, zero_exponent);
      if (single)
         common_x64_test(emit, bits, common_x64_r(RSCRATCH), common_x64_imm32(~COMMON_FLOAT_SIGN));
      else
         common_x64_test(emit, bits, common_x64_r(RSCRATCH), JIT64_MCONST(e, psDoubleNoSign));
      zero = common_x64_j_cc(emit, CC_Z, X64_JUMP_SHORT);

      common_x64_shr(emit, bits, common_x64_r(RSCRATCH), common_x64_imm8(bits - 1));
      common_x64_lea(emit, 32, RSCRATCH,
            common_x64_mscaled(RSCRATCH, PPC_FPCLASS_ND - PPC_FPCLASS_PD, PPC_FPCLASS_PD));
      continue4 = common_x64_j(emit, X64_JUMP_SHORT);

      common_x64_set_jump_target(emit, zero);
      common_x64_shr(emit, bits, common_x64_r(RSCRATCH), common_x64_imm8(bits - 1));
      common_x64_shl(emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(4));
      common_x64_add(emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(PPC_FPCLASS_PZ));
   }

   common_x64_set_jump_target(emit, continue1);
   common_x64_set_jump_target(emit, continue2);
   common_x64_set_jump_target(emit, continue3);
   common_x64_set_jump_target(emit, continue4);
   common_x64_shl(emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(FPRF_SHIFT));
   common_x64_or(emit, 32, PPCSTATE(fpscr), common_x64_r(RSCRATCH));
}
