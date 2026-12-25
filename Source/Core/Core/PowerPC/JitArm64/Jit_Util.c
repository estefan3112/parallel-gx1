/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/JitArm64/Jit_Util.h"

#include "Core/HW/MMIO.h"
#include "Core/PowerPC/JitArm64/Jit.h"
#include "Core/PowerPC/JitArmCommon/BackPatch.h"

/* A MMIO register's handler, of whichever size */
typedef struct mmio_handler
{
   const void *fn;
   const void *ptr;
   uintptr_t ctx;
   u32 mask;
   u32 value;
   u32 kind;
   u32 bits;
} mmio_handler_t;

#define GET_HANDLER(handler, method, size) \
   do \
   { \
      (handler).fn = (const void *)(method)->fn; \
      (handler).ptr = (method)->ptr; \
      (handler).ctx = (method)->ctx; \
      (handler).mask = (method)->mask; \
      (handler).kind = (method)->kind; \
      (handler).bits = (size); \
   } while (0)

static mmio_handler_t get_read_handler(mmio_mapping_t *mmio, u32 address, u32 flags)
{
   mmio_handler_t handler;
   if (flags & BACKPATCH_FLAG_SIZE_8)
   {
      const mmio_read8_t *method = mmio_read8_method(mmio, address);
      GET_HANDLER(handler, method, 8);
      handler.value = method->value;
   }
   else if (flags & BACKPATCH_FLAG_SIZE_16)
   {
      const mmio_read16_t *method = mmio_read16_method(mmio, address);
      GET_HANDLER(handler, method, 16);
      handler.value = method->value;
   }
   else
   {
      const mmio_read32_t *method = mmio_read32_method(mmio, address);
      GET_HANDLER(handler, method, 32);
      handler.value = method->value;
   }
   return handler;
}

static mmio_handler_t get_write_handler(mmio_mapping_t *mmio, u32 address, u32 flags)
{
   mmio_handler_t handler;
   if (flags & BACKPATCH_FLAG_SIZE_8)
   {
      const mmio_write8_t *method = mmio_write8_method(mmio, address);
      GET_HANDLER(handler, method, 8);
   }
   else if (flags & BACKPATCH_FLAG_SIZE_16)
   {
      const mmio_write16_t *method = mmio_write16_method(mmio, address);
      GET_HANDLER(handler, method, 16);
   }
   else
   {
      const mmio_write32_t *method = mmio_write32_method(mmio, address);
      GET_HANDLER(handler, method, 32);
   }
   handler.value = 0;
   return handler;
}

/* Whether the handler's mask leaves out bits of the register */
static bool is_masked(const mmio_handler_t *handler)
{
   const u32 all_ones = 0xffffffffu >> (32 - handler->bits);
   return (all_ones & handler->mask) != all_ones;
}

/* A store to the register's backing memory */
static void write_direct(arm64_emitter_t *emit, const mmio_handler_t *handler, ARM64Reg src_reg)
{
   const s32 offset = common_arm64_movpage2r(emit, ARM64_REG_X30, handler->ptr);
   ARM64Reg reg = src_reg;

   if (is_masked(handler))
   {
      common_arm64_andi2r(emit, ARM64_REG_W1, src_reg, handler->mask, ARM64_REG_W1);
      reg = ARM64_REG_W1;
   }
   if (handler->bits == 8)
      common_arm64_strb(emit, ARM64_INDEX_UNSIGNED, reg, ARM64_REG_X30, offset);
   else if (handler->bits == 16)
      common_arm64_strh(emit, ARM64_INDEX_UNSIGNED, reg, ARM64_REG_X30, offset);
   else
      common_arm64_str(emit, ARM64_INDEX_UNSIGNED, reg, ARM64_REG_X30, offset);
}

/* A load from it */
static void read_direct(
      arm64_emitter_t *emit, const mmio_handler_t *handler, ARM64Reg dst_reg, bool sign_extend)
{
   /* If we do not need to mask, we can do the sign extend while loading from memory. If masking
    * is required, we have to first zero extend, then mask, then sign extend if needed (1 instr
    * vs. ~4). */
   const s32 offset = common_arm64_movpage2r(emit, ARM64_REG_X30, handler->ptr);
   const bool masked = is_masked(handler);
   const bool extend_in_load = sign_extend && !masked;

   if (handler->bits == 8)
   {
      if (extend_in_load)
         common_arm64_ldrsb(emit, ARM64_INDEX_UNSIGNED, dst_reg, ARM64_REG_X30, offset);
      else
         common_arm64_ldrb(emit, ARM64_INDEX_UNSIGNED, dst_reg, ARM64_REG_X30, offset);
   }
   else if (handler->bits == 16)
   {
      if (extend_in_load)
         common_arm64_ldrsh(emit, ARM64_INDEX_UNSIGNED, dst_reg, ARM64_REG_X30, offset);
      else
         common_arm64_ldrh(emit, ARM64_INDEX_UNSIGNED, dst_reg, ARM64_REG_X30, offset);
   }
   else
      common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, dst_reg, ARM64_REG_X30, offset);

   if (masked)
   {
      common_arm64_andi2r(emit, dst_reg, dst_reg, handler->mask, ARM64_REG_W30);
      if (sign_extend)
         common_arm64_sbfm(emit, dst_reg, dst_reg, 0, handler->bits - 1);
   }
}

void jit_arm64_mmio_load_to_reg(core_system_t *system, mmio_mapping_t *mmio, arm64_emitter_t *emit,
      u32 gprs_in_use, u32 fprs_in_use, ARM64Reg dst_reg, u32 address, u32 flags)
{
   const bool sign_extend = (flags & BACKPATCH_FLAG_EXTEND) != 0;
   const mmio_handler_t handler = get_read_handler(mmio, address, flags);

   JIT_ARM64_ASSERT(!(flags & BACKPATCH_FLAG_FLOAT));

   switch (handler.kind)
   {
      case MMIO_HANDLER_CONSTANT:
         common_arm64_movi2r(emit, dst_reg, handler.value);
         if (sign_extend)
            common_arm64_sbfm(emit, dst_reg, dst_reg, 0, handler.bits - 1);
         break;
      case MMIO_HANDLER_DIRECT:
         read_direct(emit, &handler, dst_reg, sign_extend);
         break;
      default:
         common_arm64_abi_push_registers(emit, gprs_in_use);
         common_arm64_fp_abi_push_registers(emit, fprs_in_use, ARM64_REG_X30);
         common_arm64_abi_call_function3(emit, handler.fn, common_arm64_arg_ptr(system),
               common_arm64_arg_imm64(handler.ctx), common_arm64_arg_imm32(address));
         if (sign_extend)
            common_arm64_sbfm(emit, dst_reg, ARM64_REG_W0, 0, handler.bits - 1);
         else
            common_arm64_ubfm(emit, dst_reg, ARM64_REG_W0, 0, handler.bits - 1);
         common_arm64_fp_abi_pop_registers(emit, fprs_in_use, ARM64_REG_X30);
         common_arm64_abi_pop_registers(emit, gprs_in_use, 0);
         break;
   }

   jit_arm64_byteswap_after_load(emit, dst_reg, dst_reg, flags, false, true);
}

void jit_arm64_mmio_write_reg(core_system_t *system, mmio_mapping_t *mmio, arm64_emitter_t *emit,
      u32 gprs_in_use, u32 fprs_in_use, ARM64Reg src_reg, u32 address, u32 flags)
{
   const mmio_handler_t handler = get_write_handler(mmio, address, flags);

   JIT_ARM64_ASSERT(!(flags & BACKPATCH_FLAG_FLOAT));

   src_reg = jit_arm64_byteswap_before_store(emit, ARM64_REG_W1, src_reg, flags, false);

   switch (handler.kind)
   {
      case MMIO_HANDLER_NOP:
         break;
      case MMIO_HANDLER_DIRECT:
         write_direct(emit, &handler, src_reg);
         break;
      default:
         common_arm64_abi_push_registers(emit, gprs_in_use);
         common_arm64_fp_abi_push_registers(emit, fprs_in_use, ARM64_REG_X30);
         common_arm64_abi_call_function4(emit, handler.fn, common_arm64_arg_ptr(system),
               common_arm64_arg_imm64(handler.ctx), common_arm64_arg_imm32(address),
               common_arm64_arg_reg(src_reg));
         common_arm64_fp_abi_pop_registers(emit, fprs_in_use, ARM64_REG_X30);
         common_arm64_abi_pop_registers(emit, gprs_in_use, 0);
         break;
   }
}

void jit_arm64_swap_pairs(arm64_emitter_t *emit, ARM64Reg dst_reg, ARM64Reg src_reg, u32 flags)
{
   if (flags & BACKPATCH_FLAG_SIZE_32)
      common_arm64_ror(emit, dst_reg, src_reg, 32);
   else if (flags & BACKPATCH_FLAG_SIZE_16)
      common_arm64_ror(emit, dst_reg, src_reg, 16);
   else
      common_arm64_rev16(emit, dst_reg, src_reg);
}

/* The value's bytes the other way around; false, and nothing done, for one of a byte */
static bool byteswap(arm64_emitter_t *emit, ARM64Reg dst_reg, ARM64Reg src_reg, u32 flags)
{
   const bool fp = (flags & BACKPATCH_FLAG_FLOAT) != 0;

   if (flags & BACKPATCH_FLAG_SIZE_64)
   {
      if (fp)
         common_arm64_fp_rev64(emit, 8, dst_reg, src_reg);
      else
         common_arm64_rev64(emit, dst_reg, src_reg);
   }
   else if (flags & BACKPATCH_FLAG_SIZE_32)
   {
      if (fp)
         common_arm64_fp_rev32(emit, 8, dst_reg, src_reg);
      else
         common_arm64_rev32(emit, dst_reg, src_reg);
   }
   else if (flags & BACKPATCH_FLAG_SIZE_16)
   {
      if (fp)
         common_arm64_fp_rev16(emit, 8, dst_reg, src_reg);
      else
         common_arm64_rev16(emit, dst_reg, src_reg);
   }
   else
      return false;
   return true;
}

void jit_arm64_byteswap_after_load(arm64_emitter_t *emit, ARM64Reg dst_reg, ARM64Reg src_reg,
      u32 flags, bool is_reversed, bool is_extended)
{
   if (is_reversed == !(flags & BACKPATCH_FLAG_REVERSE) && byteswap(emit, dst_reg, src_reg, flags))
      src_reg = dst_reg;

   if (!is_extended && (flags & BACKPATCH_FLAG_EXTEND))
   {
      common_arm64_sxth(emit, dst_reg, src_reg);
      src_reg = dst_reg;
   }

   if (dst_reg != src_reg)
   {
      if (flags & BACKPATCH_FLAG_FLOAT)
         common_arm64_fp_orr(emit, dst_reg, src_reg, src_reg);
      else
         common_arm64_mov(emit, dst_reg, src_reg);
   }
}

ARM64Reg jit_arm64_byteswap_before_store(
      arm64_emitter_t *emit, ARM64Reg tmp_reg, ARM64Reg src_reg, u32 flags, bool want_reversed)
{
   /* Byteswapping zero is still zero.
    * We'd typically expect a writable register to be passed in, but recognize
    * WZR for optimization purposes. */
   if ((flags & BACKPATCH_FLAG_FLOAT) == 0 && src_reg == ARM64_REG_WZR)
      return ARM64_REG_WZR;

   if (want_reversed == !(flags & BACKPATCH_FLAG_REVERSE)
         && byteswap(emit, tmp_reg, src_reg, flags))
      return tmp_reg;
   return src_reg;
}
