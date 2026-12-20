/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/x64ABI.h"

#include "Common/x64Emitter.h"

/* The ends of what a 32-bit displacement reaches */
#define X64_S32_MIN (-(int64_t)0x7FFFFFFF - 1)
#define X64_S32_END ((int64_t)0x7FFFFFFF + 1)

static int abi_count_bits(uint32_t mask)
{
   int count = 0;
   for (; mask; mask &= mask - 1)
      count++;
   return count;
}

/* Shared code between Win64 and Unix64 */
static void abi_calculate_frame_size(uint32_t mask, size_t rsp_alignment, size_t needed_frame_size,
                                     size_t *shadowp, size_t *subtractionp, size_t *xmm_offsetp)
{
   size_t shadow = 0;
   size_t subtraction = 0;
   size_t xmm_base_subtraction;
   int count = abi_count_bits(mask & ABI_ALL_GPRS);
   int fpr_count = abi_count_bits(mask & ABI_ALL_FPRS);

#if defined(_WIN32)
   shadow = 0x20;
#endif

   rsp_alignment -= count * 8;
   if (fpr_count)
   {
      /* If we have any XMMs to save, we must align the stack here. */
      subtraction = rsp_alignment & 0xf;
   }
   subtraction += 16 * fpr_count;
   xmm_base_subtraction = subtraction;
   subtraction += needed_frame_size;
   subtraction += shadow;
   /* Final alignment. */
   rsp_alignment -= subtraction;
   subtraction += rsp_alignment & 0xf;

   *shadowp = shadow;
   *subtractionp = subtraction;
   *xmm_offsetp = subtraction - xmm_base_subtraction;
}

size_t common_x64_abi_push_registers_and_adjust_stack(x64_emitter_t *e, uint32_t mask,
                                                      size_t rsp_alignment,
                                                      size_t needed_frame_size)
{
   size_t shadow, subtraction, xmm_offset;
   int r;

   mask &= ~ABI_REG_BIT(RSP); /* Stack pointer is never pushed */
   abi_calculate_frame_size(mask, rsp_alignment, needed_frame_size, &shadow, &subtraction,
                            &xmm_offset);

   if (mask & ABI_REG_BIT(RBP))
   {
      /* Make a nice stack frame for any debuggers or profilers that might be looking at this */
      common_x64_push_r(e, RBP);
      common_x64_mov(e, 64, common_x64_r(RBP), common_x64_r(RSP));
   }
   for (r = 0; r < 16; r++)
   {
      if (r != RBP && (mask & ABI_REG_BIT(r)))
         common_x64_push_r(e, (X64Reg)r);
   }

   if (subtraction)
   {
      if (subtraction >= 0x80)
         common_x64_sub(e, 64, common_x64_r(RSP), common_x64_imm32((uint32_t)subtraction));
      else
         common_x64_sub(e, 64, common_x64_r(RSP), common_x64_imm8((uint8_t)subtraction));
   }

   for (r = 16; r < 32; r++)
   {
      if (mask & ABI_REG_BIT(r))
      {
         common_x64_movapd_mr(e, common_x64_mdisp(RSP, (int)xmm_offset), (X64Reg)(r - 16));
         xmm_offset += 16;
      }
   }

   return shadow;
}

void common_x64_abi_pop_registers_and_adjust_stack(x64_emitter_t *e, uint32_t mask,
                                                   size_t rsp_alignment, size_t needed_frame_size)
{
   size_t shadow, subtraction, xmm_offset;
   int r;

   mask &= ~ABI_REG_BIT(RSP); /* Stack pointer is never pushed */
   abi_calculate_frame_size(mask, rsp_alignment, needed_frame_size, &shadow, &subtraction,
                            &xmm_offset);

   for (r = 16; r < 32; r++)
   {
      if (mask & ABI_REG_BIT(r))
      {
         common_x64_movapd_rm(e, (X64Reg)(r - 16), common_x64_mdisp(RSP, (int)xmm_offset));
         xmm_offset += 16;
      }
   }

   if (subtraction)
   {
      if (subtraction >= 0x80)
         common_x64_add(e, 64, common_x64_r(RSP), common_x64_imm32((uint32_t)subtraction));
      else
         common_x64_add(e, 64, common_x64_r(RSP), common_x64_imm8((uint8_t)subtraction));
   }

   for (r = 15; r >= 0; r--)
   {
      if (r != RBP && (mask & ABI_REG_BIT(r)))
         common_x64_pop_r(e, (X64Reg)r);
   }
   /* RSP is pushed first and popped last to make debuggers/profilers happy */
   if (mask & ABI_REG_BIT(RBP))
      common_x64_pop_r(e, RBP);
}

void common_x64_movtwo(x64_emitter_t *e, int bits, X64Reg dst1, X64Reg src1, int32_t offset1,
                       X64Reg dst2, X64Reg src2)
{
   if (dst1 == src2 && dst2 == src1)
   {
      common_x64_xchg(e, bits, common_x64_r(src1), common_x64_r(src2));
      if (offset1)
         common_x64_add(e, bits, common_x64_r(dst1), common_x64_imm32(offset1));
   }
   else if (src2 != dst1)
   {
      if (dst1 != src1 && offset1)
         common_x64_lea(e, bits, dst1, common_x64_mdisp(src1, offset1));
      else if (dst1 != src1)
         common_x64_mov(e, bits, common_x64_r(dst1), common_x64_r(src1));
      else if (offset1)
         common_x64_add(e, bits, common_x64_r(dst1), common_x64_imm32(offset1));
      if (dst2 != src2)
         common_x64_mov(e, bits, common_x64_r(dst2), common_x64_r(src2));
   }
   else
   {
      if (dst2 != src2)
         common_x64_mov(e, bits, common_x64_r(dst2), common_x64_r(src2));
      if (dst1 != src1 && offset1)
         common_x64_lea(e, bits, dst1, common_x64_mdisp(src1, offset1));
      else if (dst1 != src1)
         common_x64_mov(e, bits, common_x64_r(dst1), common_x64_r(src1));
      else if (offset1)
         common_x64_add(e, bits, common_x64_r(dst1), common_x64_imm32(offset1));
   }
}

void common_x64_abi_call_function(x64_emitter_t *e, const void *func)
{
   const uint64_t address = (uint64_t)func;
   const uint64_t distance = address - ((uint64_t)e->code + 5);

   if (distance >= (uint64_t)X64_S32_END && distance < (uint64_t)X64_S32_MIN)
   {
      /* Far call */
      common_x64_mov(e, 64, common_x64_r(RAX), common_x64_imm64(address));
      common_x64_callptr(e, common_x64_r(RAX));
   }
   else
      common_x64_call(e, func);
}

#define ABI_MOV_C(reg, value) common_x64_mov(e, 32, common_x64_r(reg), common_x64_imm32(value))
#define ABI_MOV_P(reg, value) \
   common_x64_mov(e, 64, common_x64_r(reg), common_x64_imm64((uint64_t)(value)))

void common_x64_abi_call_function_c16(x64_emitter_t *e, const void *func, uint16_t param1)
{
   ABI_MOV_C(ABI_PARAM1, param1);
   common_x64_abi_call_function(e, func);
}

void common_x64_abi_call_function_cc16(x64_emitter_t *e, const void *func, uint32_t param1,
                                       uint16_t param2)
{
   ABI_MOV_C(ABI_PARAM1, param1);
   ABI_MOV_C(ABI_PARAM2, param2);
   common_x64_abi_call_function(e, func);
}

void common_x64_abi_call_function_c(x64_emitter_t *e, const void *func, uint32_t param1)
{
   ABI_MOV_C(ABI_PARAM1, param1);
   common_x64_abi_call_function(e, func);
}

void common_x64_abi_call_function_cc(x64_emitter_t *e, const void *func, uint32_t param1,
                                     uint32_t param2)
{
   ABI_MOV_C(ABI_PARAM1, param1);
   ABI_MOV_C(ABI_PARAM2, param2);
   common_x64_abi_call_function(e, func);
}

void common_x64_abi_call_function_cp(x64_emitter_t *e, const void *func, uint32_t param1,
                                     const void *param2)
{
   ABI_MOV_C(ABI_PARAM1, param1);
   ABI_MOV_P(ABI_PARAM2, param2);
   common_x64_abi_call_function(e, func);
}

void common_x64_abi_call_function_ccc(x64_emitter_t *e, const void *func, uint32_t param1,
                                      uint32_t param2, uint32_t param3)
{
   ABI_MOV_C(ABI_PARAM1, param1);
   ABI_MOV_C(ABI_PARAM2, param2);
   ABI_MOV_C(ABI_PARAM3, param3);
   common_x64_abi_call_function(e, func);
}

void common_x64_abi_call_function_ccp(x64_emitter_t *e, const void *func, uint32_t param1,
                                      uint32_t param2, const void *param3)
{
   ABI_MOV_C(ABI_PARAM1, param1);
   ABI_MOV_C(ABI_PARAM2, param2);
   ABI_MOV_P(ABI_PARAM3, param3);
   common_x64_abi_call_function(e, func);
}

void common_x64_abi_call_function_cccp(x64_emitter_t *e, const void *func, uint32_t param1,
                                       uint32_t param2, uint32_t param3, const void *param4)
{
   ABI_MOV_C(ABI_PARAM1, param1);
   ABI_MOV_C(ABI_PARAM2, param2);
   ABI_MOV_C(ABI_PARAM3, param3);
   ABI_MOV_P(ABI_PARAM4, param4);
   common_x64_abi_call_function(e, func);
}

void common_x64_abi_call_function_p(x64_emitter_t *e, const void *func, const void *param1)
{
   ABI_MOV_P(ABI_PARAM1, param1);
   common_x64_abi_call_function(e, func);
}

void common_x64_abi_call_function_pp(x64_emitter_t *e, const void *func, const void *param1,
                                     const void *param2)
{
   ABI_MOV_P(ABI_PARAM1, param1);
   ABI_MOV_P(ABI_PARAM2, param2);
   common_x64_abi_call_function(e, func);
}

void common_x64_abi_call_function_pc(x64_emitter_t *e, const void *func, const void *param1,
                                     uint32_t param2)
{
   ABI_MOV_P(ABI_PARAM1, param1);
   ABI_MOV_C(ABI_PARAM2, param2);
   common_x64_abi_call_function(e, func);
}

void common_x64_abi_call_function_ppc(x64_emitter_t *e, const void *func, const void *param1,
                                      const void *param2, uint32_t param3)
{
   ABI_MOV_P(ABI_PARAM1, param1);
   ABI_MOV_P(ABI_PARAM2, param2);
   ABI_MOV_C(ABI_PARAM3, param3);
   common_x64_abi_call_function(e, func);
}

void common_x64_abi_call_function_r(x64_emitter_t *e, const void *func, X64Reg reg1)
{
   if (reg1 != ABI_PARAM1)
      common_x64_mov(e, 32, common_x64_r(ABI_PARAM1), common_x64_r(reg1));
   common_x64_abi_call_function(e, func);
}

void common_x64_abi_call_function_pr(x64_emitter_t *e, const void *func, const void *ptr,
                                     X64Reg reg1)
{
   if (reg1 != ABI_PARAM2)
      common_x64_mov(e, 64, common_x64_r(ABI_PARAM2), common_x64_r(reg1));
   ABI_MOV_P(ABI_PARAM1, ptr);
   common_x64_abi_call_function(e, func);
}

void common_x64_abi_call_function_rr(x64_emitter_t *e, const void *func, X64Reg reg1, X64Reg reg2)
{
   common_x64_movtwo(e, 64, ABI_PARAM1, reg1, 0, ABI_PARAM2, reg2);
   common_x64_abi_call_function(e, func);
}

void common_x64_abi_call_function_prr(x64_emitter_t *e, const void *func, const void *ptr,
                                      X64Reg reg1, X64Reg reg2)
{
   common_x64_movtwo(e, 64, ABI_PARAM2, reg1, 0, ABI_PARAM3, reg2);
   ABI_MOV_P(ABI_PARAM1, ptr);
   common_x64_abi_call_function(e, func);
}

void common_x64_abi_call_function_ac(x64_emitter_t *e, int bits, const void *func, x64_oparg_t arg1,
                                     uint32_t param2)
{
   if (!common_x64_oparg_is_simple_reg_eq(arg1, ABI_PARAM1))
      common_x64_mov(e, bits, common_x64_r(ABI_PARAM1), arg1);
   ABI_MOV_C(ABI_PARAM2, param2);
   common_x64_abi_call_function(e, func);
}

void common_x64_abi_call_function_pac(x64_emitter_t *e, int bits, const void *func,
                                      const void *ptr1, x64_oparg_t arg2, uint32_t param3)
{
   if (!common_x64_oparg_is_simple_reg_eq(arg2, ABI_PARAM2))
      common_x64_mov(e, bits, common_x64_r(ABI_PARAM2), arg2);
   ABI_MOV_C(ABI_PARAM3, param3);
   ABI_MOV_P(ABI_PARAM1, ptr1);
   common_x64_abi_call_function(e, func);
}

void common_x64_abi_call_function_a(x64_emitter_t *e, int bits, const void *func, x64_oparg_t arg1)
{
   if (!common_x64_oparg_is_simple_reg_eq(arg1, ABI_PARAM1))
      common_x64_mov(e, bits, common_x64_r(ABI_PARAM1), arg1);
   common_x64_abi_call_function(e, func);
}
