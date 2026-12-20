/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/x64Emitter.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "Common/CPUDetect.h"
#include "Common/CommonFuncs.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"

/* The ends of what a 32-bit displacement reaches */
#define X64_S32_MIN (-(int64_t)0x7FFFFFFF - 1)
#define X64_S32_END ((int64_t)0x7FFFFFFF + 1)

#if defined(_MSC_VER) || defined(__GNUC__)
#define X64_FUNCTION __FUNCTION__
#else
#define X64_FUNCTION __func__
#endif

/* Asks whether to go on when cond does not hold, and stops the core when the answer is no */
#define X64_ASSERT(cond, message) \
   do \
   { \
      if (!(cond)) \
         x64_assert_failed(#cond, __LINE__, X64_FUNCTION, "%s", message); \
   } while (0)

/* The same with no message of its own */
#define X64_ASSERT_PLAIN(cond) \
   do \
   { \
      if (!(cond) && \
          !common_msg_alert(true, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__, \
                            "An error occurred.\n\n  Condition: %s\n  File: %s\n  Line: %d\n" \
                            "  Function: %s\n\nIgnore and continue?", \
                            #cond, __FILE__, __LINE__, X64_FUNCTION)) \
         Crash(); \
   } while (0)

#if defined(_DEBUG) || defined(DEBUGFAST)
#define X64_DEBUG_ASSERT(cond) \
   do \
   { \
      if (!(cond)) \
         x64_assert_failed(#cond, __LINE__, X64_FUNCTION, "%s", ""); \
   } while (0)
#else
#define X64_DEBUG_ASSERT(cond) ((void)0)
#endif

typedef struct x64_normal_op_def
{
   uint8_t toRm8, toRm32, fromRm8, fromRm32, imm8, imm32, simm8, eaximm8, eaximm32, ext;
} x64_normal_op_def_t;

/* 0xCC is code for invalid combination of immediates */
static const x64_normal_op_def_t normalops[11] = {
      {0x00, 0x01, 0x02, 0x03, 0x80, 0x81, 0x83, 0x04, 0x05, 0}, /* ADD */
      {0x10, 0x11, 0x12, 0x13, 0x80, 0x81, 0x83, 0x14, 0x15, 2}, /* ADC */
      {0x28, 0x29, 0x2A, 0x2B, 0x80, 0x81, 0x83, 0x2C, 0x2D, 5}, /* SUB */
      {0x18, 0x19, 0x1A, 0x1B, 0x80, 0x81, 0x83, 0x1C, 0x1D, 3}, /* SBB */
      {0x20, 0x21, 0x22, 0x23, 0x80, 0x81, 0x83, 0x24, 0x25, 4}, /* AND */
      {0x08, 0x09, 0x0A, 0x0B, 0x80, 0x81, 0x83, 0x0C, 0x0D, 1}, /* OR */
      {0x30, 0x31, 0x32, 0x33, 0x80, 0x81, 0x83, 0x34, 0x35, 6}, /* XOR */
      {0x88, 0x89, 0x8A, 0x8B, 0xC6, 0xC7, 0xCC, 0xCC, 0xCC, 0}, /* MOV */
      {0x84, 0x85, 0x84, 0x85, 0xF6, 0xF7, 0xCC, 0xA8, 0xA9, 0}, /* TEST (to == from) */
      {0x38, 0x39, 0x3A, 0x3B, 0x80, 0x81, 0x83, 0x3C, 0x3D, 7}, /* CMP */
      {0x86, 0x87, 0x86, 0x87, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 7}  /* XCHG */
};

static void x64_assert_failed(const char *condition, int line, const char *function,
                              const char *format, ...)
{
   char message[256];
   va_list args;

   va_start(args, format);
   vsnprintf(message, sizeof(message), format, args);
   va_end(args);
   if (!common_msg_alert(true, COMMON_MSG_WARNING, COMMON_LOG_DYNA_REC, __FILE__, line,
                         "An error occurred.\n\n%s\n\n  Condition: %s\n  File: %s\n  Line: %d\n"
                         "  Function: %s\n\nIgnore and continue?",
                         message, condition, __FILE__, line, function))
      Crash();
}

static int GetVEXmmmmm(uint16_t op)
{
   if ((op & 0xFF00) == 0x3800)
      return 2;
   if ((op & 0xFF00) == 0x3A00)
      return 3;
   return 1;
}

static int GetVEXpp(uint8_t opPrefix)
{
   if (opPrefix == 0x66)
      return 1;
   if (opPrefix == 0xF3)
      return 2;
   if (opPrefix == 0xF2)
      return 3;
   return 0;
}

static void CheckAVXSupport(void)
{
   if (!cpu_info.bAVX)
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
                       "Trying to use AVX on a system that doesn't support it. Bad programmer.");
}

uint32_t common_x64_ptr_offset(const void *ptr, const void *base)
{
   int64_t distance = (int64_t)ptr - (int64_t)base;
   if (distance >= X64_S32_END || distance < X64_S32_MIN)
   {
      X64_ASSERT(0, "pointer offset out of range");
      return 0;
   }
   return (uint32_t)distance;
}

void common_x64_set_code_ptr(x64_emitter_t *e, uint8_t *ptr, uint8_t *end, bool write_failed)
{
   e->code = ptr;
   e->code_end = end;
   e->write_failed = write_failed;
}

void common_x64_write8(x64_emitter_t *e, uint8_t value)
{
   if (e->code >= e->code_end)
   {
      e->code = e->code_end;
      e->write_failed = true;
      return;
   }

   *e->code++ = value;
}

void common_x64_write16(x64_emitter_t *e, uint16_t value)
{
   if (e->code + sizeof(uint16_t) > e->code_end)
   {
      e->code = e->code_end;
      e->write_failed = true;
      return;
   }

   memcpy(e->code, &value, sizeof(uint16_t));
   e->code += sizeof(uint16_t);
}

void common_x64_write32(x64_emitter_t *e, uint32_t value)
{
   if (e->code + sizeof(uint32_t) > e->code_end)
   {
      e->code = e->code_end;
      e->write_failed = true;
      return;
   }

   memcpy(e->code, &value, sizeof(uint32_t));
   e->code += sizeof(uint32_t);
}

void common_x64_write64(x64_emitter_t *e, uint64_t value)
{
   if (e->code + sizeof(uint64_t) > e->code_end)
   {
      e->code = e->code_end;
      e->write_failed = true;
      return;
   }

   memcpy(e->code, &value, sizeof(uint64_t));
   e->code += sizeof(uint64_t);
}

void common_x64_reserve_code_space(x64_emitter_t *e, int bytes)
{
   if (e->code + bytes > e->code_end)
   {
      e->code = e->code_end;
      e->write_failed = true;
      return;
   }

   if (bytes > 0)
   {
      memset(e->code, 0xCC, (size_t)bytes);
      e->code += bytes;
   }
}

uint8_t *common_x64_align_code_to(x64_emitter_t *e, size_t alignment)
{
   uint64_t c;
   X64_ASSERT(alignment != 0 && (alignment & (alignment - 1)) == 0,
              "Alignment must be power of two");
   c = ((uint64_t)(e->code)) & (alignment - 1);
   if (c)
      common_x64_reserve_code_space(e, ((int)(alignment - c)));
   return e->code;
}

/* This operation modifies flags; check to see the flags are locked. */
/* If the flags are locked, we should immediately and loudly fail before */
/* causing a subtle JIT bug. */
void common_x64_check_flags(x64_emitter_t *e)
{
   X64_ASSERT(!e->flags_locked, "Attempt to modify flags while flags locked!");
}

void common_x64_write_mod_rm(x64_emitter_t *e, int mod, int reg, int rm)
{
   common_x64_write8(e, (uint8_t)((mod << 6) | ((reg & 7) << 3) | (rm & 7)));
}

void common_x64_oparg_write_rex(const x64_oparg_t *arg, x64_emitter_t *emit, int opBits, int bits,
                                int customOp)
{
   uint8_t op = 0x40;
   if (customOp == -1)
      customOp = arg->operand_reg;
   /* REX.W (whether operation is a 64-bit operation) */
   if (opBits == 64)
      op |= 8;
   /* REX.R (whether ModR/M reg field refers to R8-R15. */
   if (customOp & 8)
      op |= 4;
   /* REX.X (whether ModR/M SIB index field refers to R8-R15) */
   if (arg->index_reg & 8)
      op |= 2;
   /* REX.B (whether ModR/M rm or SIB base or opcode reg field refers to R8-R15) */
   if (arg->base_reg & 8)
      op |= 1;
   /* Write REX if wr have REX bits to write, or if the operation accesses */
   /* SIL, DIL, BPL, or SPL. */
   if (op != 0x40 || (arg->scale == SCALE_NONE && bits == 8 && (arg->base_reg & 0x10c) == 4) ||
       (opBits == 8 && (customOp & 0x10c) == 4))
   {
      common_x64_write8(emit, op);
      /* Check the operation doesn't access AH, BH, CH, or DH. */
      X64_DEBUG_ASSERT((base_reg & 0x100) == 0);
      X64_DEBUG_ASSERT((customOp & 0x100) == 0);
   }
}

void common_x64_oparg_write_vex(const x64_oparg_t *arg, x64_emitter_t *emit, X64Reg regOp1,
                                X64Reg regOp2, int L, int pp, int mmmmm, int W)
{
   int R = !(regOp1 & 8);
   int X = !(arg->index_reg & 8);
   int B = !(arg->base_reg & 8);

   uint8_t vvvv = (regOp2 == INVALID_REG) ? 0xf : (regOp2 ^ 0xf);

   /* do we need any VEX fields that only appear in the three-byte form? */
   if (X == 1 && B == 1 && W == 0 && mmmmm == 1)
   {
      uint8_t RvvvvLpp = (R << 7) | (vvvv << 3) | (L << 2) | pp;
      common_x64_write8(emit, 0xC5);
      common_x64_write8(emit, RvvvvLpp);
   }
   else
   {
      uint8_t RXBmmmmm = (R << 7) | (X << 6) | (B << 5) | mmmmm;
      uint8_t WvvvvLpp = (W << 7) | (vvvv << 3) | (L << 2) | pp;
      common_x64_write8(emit, 0xC4);
      common_x64_write8(emit, RXBmmmmm);
      common_x64_write8(emit, WvvvvLpp);
   }
}

void common_x64_oparg_write_rest(const x64_oparg_t *arg, x64_emitter_t *emit, int extraBytes,
                                 X64Reg _operandReg, bool warn_64bit_offset)
{
   int mod = 0;
   int ireg = arg->index_reg;
   bool SIB = false;
   int _offsetOrBaseReg = arg->base_reg;
   int oreg;
   if (_operandReg == INVALID_REG)
      _operandReg = (X64Reg)arg->operand_reg;

   if (arg->scale == SCALE_RIP) /* Also, on 32-bit, just an immediate address */
   {
      /* Oh, RIP addressing. */
      uint64_t ripAddr;
      int64_t distance;
      _offsetOrBaseReg = 5;
      common_x64_write_mod_rm(emit, 0, _operandReg, _offsetOrBaseReg);
      /* TODO : add some checks */
      ripAddr = (uint64_t)emit->code + 4 + extraBytes;
      distance = (int64_t)arg->offset - (int64_t)ripAddr;
      if (!((distance < X64_S32_END && distance >= X64_S32_MIN) || !warn_64bit_offset))
         x64_assert_failed(
               "(distance < 0x80000000LL && distance >= -0x80000000LL) || !warn_64bit_offset",
               __LINE__, X64_FUNCTION,
               "WriteRest: op out of range (%#" PRIx64 " uses %#" PRIx64 ")", (uint64_t)ripAddr,
               (uint64_t)arg->offset);
      common_x64_write32(emit, (uint32_t)(int32_t)distance);
      return;
   }

   if (arg->scale == SCALE_NONE)
   {
      /* Oh, no memory, Just a reg. */
      mod = 3; /* 11 */
   }
   else if (arg->scale >= SCALE_NOBASE_2 && arg->scale <= SCALE_NOBASE_8)
   {
      SIB = true;
      mod = 0;
      _offsetOrBaseReg = 5;
      /* Always has 32-bit displacement */
   }
   else
   {
      int ioff;
      if (arg->scale != SCALE_ATREG)
      {
         SIB = true;
      }
      else if ((_offsetOrBaseReg & 7) == 4)
      {
         /* Special case for which SCALE_ATREG needs SIB */
         SIB = true;
         ireg = _offsetOrBaseReg;
      }

      /* Okay, we're fine. Just disp encoding. */
      /* We need displacement. Which size? */
      ioff = (int)(int64_t)arg->offset;
      if (ioff == 0 && (_offsetOrBaseReg & 7) != 5)
      {
         mod = 0; /* No displacement */
      }
      else if (ioff >= -128 && ioff <= 127)
      {
         mod = 1; /* 8-bit displacement */
      }
      else
      {
         mod = 2; /* 32-bit displacement */
      }
   }

   /* Okay. Time to do the actual writing */
   /* ModRM byte: */
   oreg = _offsetOrBaseReg;
   if (SIB)
      oreg = 4;

   common_x64_write_mod_rm(emit, mod, _operandReg, oreg);

   if (SIB)
   {
      /* SIB byte */
      int ss;
      switch (arg->scale)
      {
         case SCALE_NONE:
            _offsetOrBaseReg = 4;
            ss = 0;
            break; /* RSP */
         case SCALE_1:
            ss = 0;
            break;
         case SCALE_2:
            ss = 1;
            break;
         case SCALE_4:
            ss = 2;
            break;
         case SCALE_8:
            ss = 3;
            break;
         case SCALE_NOBASE_2:
            ss = 1;
            break;
         case SCALE_NOBASE_4:
            ss = 2;
            break;
         case SCALE_NOBASE_8:
            ss = 3;
            break;
         case SCALE_ATREG:
            ss = 0;
            break;
         default:
            X64_ASSERT(0, "Invalid scale for SIB byte");
            ss = 0;
            break;
      }
      common_x64_write8(emit, (uint8_t)((ss << 6) | ((ireg & 7) << 3) | (_offsetOrBaseReg & 7)));
   }

   if (mod == 1) /* 8-bit disp */
   {
      common_x64_write8(emit, (uint8_t)(int8_t)(int32_t)arg->offset);
   }
   else if (mod == 2 ||
            (arg->scale >= SCALE_NOBASE_2 && arg->scale <= SCALE_NOBASE_8)) /* 32-bit disp */
   {
      common_x64_write32(emit, (uint32_t)arg->offset);
   }
}

/* W = operand extended width (1 if 64-bit) */
/* R = register# upper bit */
/* X = scale amnt upper bit */
/* B = base register# upper bit */
void common_x64_rex(x64_emitter_t *e, int w, int r, int x, int b)
{
   uint8_t rx;
   w = w ? 1 : 0;
   r = r ? 1 : 0;
   x = x ? 1 : 0;
   b = b ? 1 : 0;
   rx = (uint8_t)(0x40 | (w << 3) | (r << 2) | (x << 1) | (b));
   if (rx != 0x40)
      common_x64_write8(e, rx);
}

void common_x64_jmp(x64_emitter_t *e, const uint8_t *addr, bool force_near_padding)
{
   uint64_t fn = (uint64_t)addr;
   int64_t distance = (int64_t)(fn - ((uint64_t)e->code + X64_SHORT_JMP_LEN));
   if (distance < -0x80 || distance >= 0x80)
   {
      distance = (int64_t)(fn - ((uint64_t)e->code + X64_NEAR_JMP_LEN));
      if (!(distance >= X64_S32_MIN && distance < X64_S32_END))
         x64_assert_failed("distance >= -0x80000000LL && distance < 0x80000000LL", __LINE__,
                           X64_FUNCTION,
                           "Jump target too far away (%" PRId64 "), needs indirect register",
                           (int64_t)distance);
      common_x64_write8(e, 0xE9);
      common_x64_write32(e, (uint32_t)(int32_t)distance);
   }
   else
   {
      common_x64_write8(e, 0xEB);
      common_x64_write8(e, (uint8_t)(int8_t)distance);
      if (force_near_padding)
      {
         int i;
         for (i = 0; i < X64_NEAR_JMP_LEN - X64_SHORT_JMP_LEN; i++)
         {
            /* INT3 is more efficient than NOP if never executed, as it stops CPU speculation. */
            common_x64_int3(e);
         }
      }
   }
}

void common_x64_jmpptr(x64_emitter_t *e, x64_oparg_t arg2)
{
   x64_oparg_t arg = arg2;
   if (common_x64_oparg_is_imm(arg))
      X64_ASSERT(0, "JMPptr - Imm argument");
   arg.operand_reg = 4;
   common_x64_oparg_write_rex(&arg, e, 0, 0, -1);
   common_x64_write8(e, 0xFF);
   common_x64_oparg_write_rest(&arg, e, 0, INVALID_REG, true);
}

/* Can be used to trap other processors, before overwriting their code */
/* not used in Dolphin */
void common_x64_callptr(x64_emitter_t *e, x64_oparg_t arg)
{
   if (common_x64_oparg_is_imm(arg))
      X64_ASSERT(0, "CALLptr - Imm argument");
   arg.operand_reg = 2;
   common_x64_oparg_write_rex(&arg, e, 0, 0, -1);
   common_x64_write8(e, 0xFF);
   common_x64_oparg_write_rest(&arg, e, 0, INVALID_REG, true);
}

void common_x64_call(x64_emitter_t *e, const void *fnptr)
{
   uint64_t distance = (uint64_t)(fnptr) - ((uint64_t)(e->code) + 5);
   if (!(distance < (uint64_t)X64_S32_END || distance >= (uint64_t)X64_S32_MIN))
      x64_assert_failed("distance < 0x0000000080000000ULL || distance >= 0xFFFFFFFF80000000ULL",
                        __LINE__, X64_FUNCTION, "CALL out of range (%p calls %p)",
                        ((const void *)(e->code)), ((const void *)(fnptr)));
   common_x64_write8(e, 0xE8);
   common_x64_write32(e, (uint32_t)(distance));
}

x64_fixup_branch_t common_x64_call_forward(x64_emitter_t *e)
{
   x64_fixup_branch_t branch;
   branch.type = X64_FIXUP_32BIT;
   branch.ptr = e->code + 5;
   common_x64_write8(e, 0xE8);
   common_x64_write32(e, 0);

   /* If we couldn't write the full call instruction, indicate that in the returned
    * x64_fixup_branch_t by */
   /* setting the branch's address to null. This will prevent a later SetJumpTarget() from writing
    * to */
   /* invalid memory. */
   if (e->write_failed)
      branch.ptr = NULL;

   return branch;
}

x64_fixup_branch_t common_x64_j(x64_emitter_t *e, const enum x64_jump jump)
{
   x64_fixup_branch_t branch;
   const bool is_near_jump = jump == X64_JUMP_NEAR;
   branch.type = is_near_jump ? X64_FIXUP_32BIT : X64_FIXUP_8BIT;
   branch.ptr = e->code + (is_near_jump ? 5 : 2);
   if (!is_near_jump)
   {
      /* 8 bits will do */
      common_x64_write8(e, 0xEB);
      common_x64_write8(e, 0);
   }
   else
   {
      common_x64_write8(e, 0xE9);
      common_x64_write32(e, 0);
   }

   /* If we couldn't write the full jump instruction, indicate that in the returned
    * x64_fixup_branch_t by */
   /* setting the branch's address to null. This will prevent a later SetJumpTarget() from writing
    * to */
   /* invalid memory. */
   if (e->write_failed)
      branch.ptr = NULL;

   return branch;
}

x64_fixup_branch_t common_x64_j_cc(x64_emitter_t *e, CCFlags conditionCode,
                                   const enum x64_jump jump)
{
   x64_fixup_branch_t branch;
   const bool is_near_jump = jump == X64_JUMP_NEAR;
   branch.type = is_near_jump ? X64_FIXUP_32BIT : X64_FIXUP_8BIT;
   branch.ptr = e->code + (is_near_jump ? 6 : 2);
   if (!is_near_jump)
   {
      /* 8 bits will do */
      common_x64_write8(e, 0x70 + conditionCode);
      common_x64_write8(e, 0);
   }
   else
   {
      common_x64_write8(e, 0x0F);
      common_x64_write8(e, 0x80 + conditionCode);
      common_x64_write32(e, 0);
   }

   /* If we couldn't write the full jump instruction, indicate that in the returned
    * x64_fixup_branch_t by */
   /* setting the branch's address to null. This will prevent a later SetJumpTarget() from writing
    * to */
   /* invalid memory. */
   if (e->write_failed)
      branch.ptr = NULL;

   return branch;
}

void common_x64_j_cc_to(x64_emitter_t *e, CCFlags conditionCode, const uint8_t *addr)
{
   uint64_t fn = (uint64_t)addr;
   int64_t distance = (int64_t)(fn - ((uint64_t)e->code + 2));
   if (distance < -0x80 || distance >= 0x80)
   {
      distance = (int64_t)(fn - ((uint64_t)e->code + 6));
      if (!(distance >= X64_S32_MIN && distance < X64_S32_END))
         x64_assert_failed("distance >= -0x80000000LL && distance < 0x80000000LL", __LINE__,
                           X64_FUNCTION,
                           "Jump target too far away (%" PRId64 "), needs indirect register",
                           (int64_t)distance);
      common_x64_write8(e, 0x0F);
      common_x64_write8(e, 0x80 + conditionCode);
      common_x64_write32(e, (uint32_t)(int32_t)distance);
   }
   else
   {
      common_x64_write8(e, 0x70 + conditionCode);
      common_x64_write8(e, (uint8_t)(int8_t)distance);
   }
}

void common_x64_set_jump_target(x64_emitter_t *e, x64_fixup_branch_t branch)
{
   if (!branch.ptr)
      return;

   if (branch.type == X64_FIXUP_8BIT)
   {
      int64_t distance = (int64_t)(e->code - branch.ptr);
      if (!(distance >= -0x80 && distance < 0x80))
         x64_assert_failed("distance >= -0x80 && distance < 0x80", __LINE__, X64_FUNCTION,
                           "Jump::Short target too far away (%" PRId64 "), needs Jump::Near",
                           (int64_t)distance);
      branch.ptr[-1] = (uint8_t)(int8_t)distance;
   }
   else if (branch.type == X64_FIXUP_32BIT)
   {
      int32_t valid_distance;
      int64_t distance = (int64_t)(e->code - branch.ptr);
      if (!(distance >= X64_S32_MIN && distance < X64_S32_END))
         x64_assert_failed("distance >= -0x80000000LL && distance < 0x80000000LL", __LINE__,
                           X64_FUNCTION,
                           "Jump::Near target too far away (%" PRId64 "), needs indirect register",
                           (int64_t)distance);
      valid_distance = ((int32_t)(distance));
      memcpy(&branch.ptr[-4], &valid_distance, sizeof(int32_t));
   }
}

/* Single byte opcodes */
/* There is no PUSHAD/POPAD in 64-bit mode. */
void common_x64_int3(x64_emitter_t *e)
{
   common_x64_write8(e, 0xCC);
}

void common_x64_ret(x64_emitter_t *e)
{
   common_x64_write8(e, 0xC3);
}

/* The first sign of decadence: optimized NOPs. */
void common_x64_nop(x64_emitter_t *e, size_t size)
{
   X64_DEBUG_ASSERT((int)size > 0);
   while (true)
   {
      switch (size)
      {
         case 0:
            return;
         case 1:
            common_x64_write8(e, 0x90);
            return;
         case 2:
            common_x64_write8(e, 0x66);
            common_x64_write8(e, 0x90);
            return;
         case 3:
            common_x64_write8(e, 0x0F);
            common_x64_write8(e, 0x1F);
            common_x64_write8(e, 0x00);
            return;
         case 4:
            common_x64_write8(e, 0x0F);
            common_x64_write8(e, 0x1F);
            common_x64_write8(e, 0x40);
            common_x64_write8(e, 0x00);
            return;
         case 5:
            common_x64_write8(e, 0x0F);
            common_x64_write8(e, 0x1F);
            common_x64_write8(e, 0x44);
            common_x64_write8(e, 0x00);
            common_x64_write8(e, 0x00);
            return;
         case 6:
            common_x64_write8(e, 0x66);
            common_x64_write8(e, 0x0F);
            common_x64_write8(e, 0x1F);
            common_x64_write8(e, 0x44);
            common_x64_write8(e, 0x00);
            common_x64_write8(e, 0x00);
            return;
         case 7:
            common_x64_write8(e, 0x0F);
            common_x64_write8(e, 0x1F);
            common_x64_write8(e, 0x80);
            common_x64_write8(e, 0x00);
            common_x64_write8(e, 0x00);
            common_x64_write8(e, 0x00);
            common_x64_write8(e, 0x00);
            return;
         case 8:
            common_x64_write8(e, 0x0F);
            common_x64_write8(e, 0x1F);
            common_x64_write8(e, 0x84);
            common_x64_write8(e, 0x00);
            common_x64_write8(e, 0x00);
            common_x64_write8(e, 0x00);
            common_x64_write8(e, 0x00);
            common_x64_write8(e, 0x00);
            return;
         case 9:
            common_x64_write8(e, 0x66);
            common_x64_write8(e, 0x0F);
            common_x64_write8(e, 0x1F);
            common_x64_write8(e, 0x84);
            common_x64_write8(e, 0x00);
            common_x64_write8(e, 0x00);
            common_x64_write8(e, 0x00);
            common_x64_write8(e, 0x00);
            common_x64_write8(e, 0x00);
            return;
         case 10:
            common_x64_write8(e, 0x66);
            common_x64_write8(e, 0x66);
            common_x64_write8(e, 0x0F);
            common_x64_write8(e, 0x1F);
            common_x64_write8(e, 0x84);
            common_x64_write8(e, 0x00);
            common_x64_write8(e, 0x00);
            common_x64_write8(e, 0x00);
            common_x64_write8(e, 0x00);
            common_x64_write8(e, 0x00);
            return;
         default:
            /* Even though x86 instructions are allowed to be up to 15 bytes long, */
            /* AMD advises against using NOPs longer than 11 bytes because they */
            /* carry a performance penalty on CPUs older than AMD family 16h. */
            common_x64_write8(e, 0x66);
            common_x64_write8(e, 0x66);
            common_x64_write8(e, 0x66);
            common_x64_write8(e, 0x0F);
            common_x64_write8(e, 0x1F);
            common_x64_write8(e, 0x84);
            common_x64_write8(e, 0x00);
            common_x64_write8(e, 0x00);
            common_x64_write8(e, 0x00);
            common_x64_write8(e, 0x00);
            common_x64_write8(e, 0x00);
            size -= 11;
            continue;
      }
   }
}

void common_x64_clc(x64_emitter_t *e)
{
   common_x64_check_flags(e);
   common_x64_write8(e, 0xF8);
}

void common_x64_cmc(x64_emitter_t *e)
{
   common_x64_check_flags(e);
   common_x64_write8(e, 0xF5);
}

void common_x64_stc(x64_emitter_t *e)
{
   common_x64_check_flags(e);
   common_x64_write8(e, 0xF9);
}

/* TODO: xchg ah, al ??? */
/* These two can not be executed on early Intel 64-bit CPU:s, only on AMD! */
void common_x64_write_simple1_byte(x64_emitter_t *e, int bits, uint8_t byte, X64Reg reg)
{
   if (bits == 16)
      common_x64_write8(e, 0x66);
   common_x64_rex(e, bits == 64, 0, 0, (int)reg >> 3);
   common_x64_write8(e, byte + ((int)reg & 7));
}

void common_x64_write_simple2_byte(x64_emitter_t *e, int bits, uint8_t byte1, uint8_t byte2,
                                   X64Reg reg)
{
   if (bits == 16)
      common_x64_write8(e, 0x66);
   common_x64_rex(e, bits == 64, 0, 0, (int)reg >> 3);
   common_x64_write8(e, byte1);
   common_x64_write8(e, byte2 + ((int)reg & 7));
}

void common_x64_cwd(x64_emitter_t *e, int bits)
{
   if (bits == 16)
      common_x64_write8(e, 0x66);
   common_x64_rex(e, bits == 64, 0, 0, 0);
   common_x64_write8(e, 0x99);
}

void common_x64_cbw(x64_emitter_t *e, int bits)
{
   if (bits == 8)
      common_x64_write8(e, 0x66);
   common_x64_rex(e, bits == 32, 0, 0, 0);
   common_x64_write8(e, 0x98);
}

void common_x64_push(x64_emitter_t *e, int bits, x64_oparg_t reg)
{
   if (common_x64_oparg_is_simple_reg(reg))
      common_x64_push_r(e, common_x64_oparg_get_simple_reg(reg));
   else if (common_x64_oparg_is_imm(reg))
   {
      switch (common_x64_oparg_get_imm_bits(reg))
      {
         case 8:
            common_x64_write8(e, 0x6A);
            common_x64_write8(e, (uint8_t)(int8_t)reg.offset);
            break;
         case 16:
            common_x64_write8(e, 0x66);
            common_x64_write8(e, 0x68);
            common_x64_write16(e, (uint16_t)(int16_t)(int32_t)reg.offset);
            break;
         case 32:
            common_x64_write8(e, 0x68);
            common_x64_write32(e, (uint32_t)reg.offset);
            break;
         default:
            X64_ASSERT(0, "PUSH - Bad imm bits");
            break;
      }
   }
   else
   {
      if (bits == 16)
         common_x64_write8(e, 0x66);
      common_x64_oparg_write_rex(&reg, e, bits, bits, -1);
      common_x64_write8(e, 0xFF);
      common_x64_oparg_write_rest(&reg, e, 0, (X64Reg)6, true);
   }
}

void common_x64_pop(x64_emitter_t *e, int bits, x64_oparg_t reg)
{
   (void)bits;
   if (common_x64_oparg_is_simple_reg(reg))
      common_x64_pop_r(e, common_x64_oparg_get_simple_reg(reg));
   else
      X64_ASSERT(0, "POP - Unsupported encoding");
}

void common_x64_bswap(x64_emitter_t *e, int bits, X64Reg reg)
{
   if (bits >= 32)
   {
      common_x64_write_simple2_byte(e, bits, 0x0F, 0xC8, reg);
   }
   else if (bits == 16)
   {
      common_x64_rol(e, 16, common_x64_r(reg), common_x64_imm8(8));
   }
   else if (bits == 8)
   {
      /* Do nothing - can't bswap a single byte... */
   }
   else
   {
      X64_ASSERT(0, "BSWAP - Wrong number of bits");
   }
}

/* Undefined opcode - reserved */
/* If we ever need a way to always cause a non-breakpoint hard exception... */
void common_x64_ud2(x64_emitter_t *e)
{
   common_x64_write8(e, 0x0F);
   common_x64_write8(e, 0x0B);
}

void common_x64_setcc(x64_emitter_t *e, CCFlags flag, x64_oparg_t dest)
{
   X64_ASSERT(!common_x64_oparg_is_imm(dest), "SETcc - Imm argument");
   dest.operand_reg = 0;
   common_x64_oparg_write_rex(&dest, e, 0, 8, -1);
   common_x64_write8(e, 0x0F);
   common_x64_write8(e, 0x90 + (uint8_t)flag);
   common_x64_oparg_write_rest(&dest, e, 0, INVALID_REG, true);
}

void common_x64_cmovcc(x64_emitter_t *e, int bits, X64Reg dest, x64_oparg_t src, CCFlags flag)
{
   X64_ASSERT(!common_x64_oparg_is_imm(src), "CMOVcc - Imm argument");
   X64_ASSERT(bits != 8, "CMOVcc - 8 bits unsupported");
   if (bits == 16)
      common_x64_write8(e, 0x66);
   src.operand_reg = dest;
   common_x64_oparg_write_rex(&src, e, bits, bits, -1);
   common_x64_write8(e, 0x0F);
   common_x64_write8(e, 0x40 + (uint8_t)flag);
   common_x64_oparg_write_rest(&src, e, 0, INVALID_REG, true);
}

void common_x64_write_mul_div_type(x64_emitter_t *e, int bits, x64_oparg_t src, int ext)
{
   X64_ASSERT(!common_x64_oparg_is_imm(src), "WriteMulDivType - Imm argument");
   common_x64_check_flags(e);
   src.operand_reg = ext;
   if (bits == 16)
      common_x64_write8(e, 0x66);
   common_x64_oparg_write_rex(&src, e, bits, bits, 0);
   if (bits == 8)
   {
      common_x64_write8(e, 0xF6);
   }
   else
   {
      common_x64_write8(e, 0xF7);
   }
   common_x64_oparg_write_rest(&src, e, 0, INVALID_REG, true);
}

void common_x64_write_bit_search_type(x64_emitter_t *e, int bits, X64Reg dest, x64_oparg_t src,
                                      uint8_t byte2, bool rep)
{
   X64_ASSERT(!common_x64_oparg_is_imm(src), "WriteBitSearchType - Imm argument");
   common_x64_check_flags(e);
   src.operand_reg = (uint8_t)dest;
   if (bits == 16)
      common_x64_write8(e, 0x66);
   if (rep)
      common_x64_write8(e, 0xF3);
   common_x64_oparg_write_rex(&src, e, bits, bits, -1);
   common_x64_write8(e, 0x0F);
   common_x64_write8(e, byte2);
   common_x64_oparg_write_rest(&src, e, 0, INVALID_REG, true);
}

void common_x64_lzcnt(x64_emitter_t *e, int bits, X64Reg dest, x64_oparg_t src)
{
   common_x64_check_flags(e);
   if (!cpu_info.bLZCNT)
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
                       "Trying to use LZCNT on a system that doesn't support it. Bad programmer.");
   common_x64_write_bit_search_type(e, bits, dest, src, 0xBD, true);
}

void common_x64_movsx(x64_emitter_t *e, int dbits, int sbits, X64Reg dest, x64_oparg_t src)
{
   X64_ASSERT(!common_x64_oparg_is_imm(src), "MOVSX - Imm argument");
   if (dbits == sbits)
   {
      common_x64_mov(e, dbits, common_x64_r(dest), src);
      return;
   }
   src.operand_reg = (uint8_t)dest;
   if (dbits == 16)
      common_x64_write8(e, 0x66);
   common_x64_oparg_write_rex(&src, e, dbits, sbits, -1);
   if (sbits == 8)
   {
      common_x64_write8(e, 0x0F);
      common_x64_write8(e, 0xBE);
   }
   else if (sbits == 16)
   {
      common_x64_write8(e, 0x0F);
      common_x64_write8(e, 0xBF);
   }
   else if (sbits == 32 && dbits == 64)
   {
      common_x64_write8(e, 0x63);
   }
   else
   {
      Crash();
   }
   common_x64_oparg_write_rest(&src, e, 0, INVALID_REG, true);
}

void common_x64_movzx(x64_emitter_t *e, int dbits, int sbits, X64Reg dest, x64_oparg_t src)
{
   X64_ASSERT(!common_x64_oparg_is_imm(src), "MOVZX - Imm argument");
   if (dbits == sbits)
   {
      common_x64_mov(e, dbits, common_x64_r(dest), src);
      return;
   }
   src.operand_reg = (uint8_t)dest;
   if (dbits == 16)
      common_x64_write8(e, 0x66);
   /* the 32bit result is automatically zero extended to 64bit */
   common_x64_oparg_write_rex(&src, e, dbits == 64 ? 32 : dbits, sbits, -1);
   if (sbits == 8)
   {
      common_x64_write8(e, 0x0F);
      common_x64_write8(e, 0xB6);
   }
   else if (sbits == 16)
   {
      common_x64_write8(e, 0x0F);
      common_x64_write8(e, 0xB7);
   }
   else if (sbits == 32 && dbits == 64)
   {
      common_x64_write8(e, 0x8B);
   }
   else
   {
      X64_ASSERT(0, "MOVZX - Invalid size");
   }
   common_x64_oparg_write_rest(&src, e, 0, INVALID_REG, true);
}

void common_x64_write_movbe(x64_emitter_t *e, int bits, uint8_t op, X64Reg reg, x64_oparg_t arg)
{
   X64_ASSERT(cpu_info.bMOVBE, "Generating MOVBE on a system that does not support it.");
   if (bits == 8)
   {
      common_x64_mov(e, 8, op & 1 ? arg : common_x64_r(reg), op & 1 ? common_x64_r(reg) : arg);
      return;
   }
   if (bits == 16)
      common_x64_write8(e, 0x66);
   X64_ASSERT(!common_x64_oparg_is_simple_reg(arg) && !common_x64_oparg_is_imm(arg),
              "MOVBE: need r<-m or m<-r!");
   common_x64_oparg_write_rex(&arg, e, bits, bits, reg);
   common_x64_write8(e, 0x0F);
   common_x64_write8(e, 0x38);
   common_x64_write8(e, op);
   common_x64_oparg_write_rest(&arg, e, 0, reg, true);
}

void common_x64_load_and_swap(x64_emitter_t *e, int size, X64Reg dst, x64_oparg_t src,
                              bool sign_extend, x64_mov_info_t *info)
{
   if (info)
   {
      info->address = e->code;
      info->non_atomic_swap_store = false;
   }

   switch (size)
   {
      case 8:
         if (sign_extend)
            common_x64_movsx(e, 32, 8, dst, src);
         else
            common_x64_movzx(e, 32, 8, dst, src);
         break;
      case 16:
         common_x64_movzx(e, 32, 16, dst, src);
         if (sign_extend)
         {
            common_x64_bswap(e, 32, dst);
            common_x64_sar(e, 32, common_x64_r(dst), common_x64_imm8(16));
         }
         else
         {
            common_x64_rol(e, 16, common_x64_r(dst), common_x64_imm8(8));
         }
         break;
      case 32:
      case 64:
         if (cpu_info.bMOVBE)
         {
            common_x64_movbe_rm(e, size, dst, src);
         }
         else
         {
            common_x64_mov(e, size, common_x64_r(dst), src);
            common_x64_bswap(e, size, dst);
         }
         break;
   }
}

void common_x64_swap_and_store(x64_emitter_t *e, int size, x64_oparg_t dst, X64Reg src,
                               x64_mov_info_t *info)
{
   if (cpu_info.bMOVBE)
   {
      if (info)
      {
         info->address = e->code;
         info->non_atomic_swap_store = false;
      }
      common_x64_movbe_mr(e, size, dst, src);
   }
   else
   {
      common_x64_bswap(e, size, src);
      if (info)
      {
         info->address = e->code;
         info->non_atomic_swap_store = true;
         info->non_atomic_swap_store_src = src;
      }
      common_x64_mov(e, size, dst, common_x64_r(src));
   }
}

void common_x64_lea(x64_emitter_t *e, int bits, X64Reg dest, x64_oparg_t src)
{
   X64_ASSERT(!common_x64_oparg_is_imm(src), "LEA - Imm argument");
   src.operand_reg = (uint8_t)dest;
   if (bits == 16)
      common_x64_write8(e, 0x66); /* TODO: performance warning */
   common_x64_oparg_write_rex(&src, e, bits, bits, -1);
   common_x64_write8(e, 0x8D);
   common_x64_oparg_write_rest(&src, e, 0, INVALID_REG, bits == 64);
}

/* shift can be either imm8 or cl */
void common_x64_write_shift(x64_emitter_t *e, int bits, x64_oparg_t dest, x64_oparg_t shift,
                            int ext)
{
   bool writeImm = false;
   common_x64_check_flags(e);
   if (common_x64_oparg_is_imm(dest))
   {
      X64_ASSERT(0, "WriteShift - can't shift imms");
   }
   if ((common_x64_oparg_is_simple_reg(shift) && common_x64_oparg_get_simple_reg(shift) != ECX) ||
       (common_x64_oparg_is_imm(shift) && common_x64_oparg_get_imm_bits(shift) != 8))
   {
      X64_ASSERT(0, "WriteShift - illegal argument");
   }
   dest.operand_reg = ext;
   if (bits == 16)
      common_x64_write8(e, 0x66);
   common_x64_oparg_write_rex(&dest, e, bits, bits, 0);
   if (common_x64_oparg_get_imm_bits(shift) == 8)
   {
      /* ok an imm */
      uint8_t imm = (uint8_t)shift.offset;
      if (imm == 1)
      {
         common_x64_write8(e, bits == 8 ? 0xD0 : 0xD1);
      }
      else
      {
         writeImm = true;
         common_x64_write8(e, bits == 8 ? 0xC0 : 0xC1);
      }
   }
   else
   {
      common_x64_write8(e, bits == 8 ? 0xD2 : 0xD3);
   }
   common_x64_oparg_write_rest(&dest, e, writeImm ? 1 : 0, INVALID_REG, true);
   if (writeImm)
      common_x64_write8(e, (uint8_t)shift.offset);
}

/* index can be either imm8 or register, don't use memory destination because it's slow */
void common_x64_write_bit_test(x64_emitter_t *e, int bits, x64_oparg_t dest, x64_oparg_t index,
                               int ext)
{
   common_x64_check_flags(e);
   if (common_x64_oparg_is_imm(dest))
   {
      X64_ASSERT(0, "WriteBitTest - can't test imms");
   }
   if ((common_x64_oparg_is_imm(index) && common_x64_oparg_get_imm_bits(index) != 8))
   {
      X64_ASSERT(0, "WriteBitTest - illegal argument");
   }
   if (bits == 16)
      common_x64_write8(e, 0x66);
   if (common_x64_oparg_is_imm(index))
   {
      common_x64_oparg_write_rex(&dest, e, bits, bits, -1);
      common_x64_write8(e, 0x0F);
      common_x64_write8(e, 0xBA);
      common_x64_oparg_write_rest(&dest, e, 1, (X64Reg)ext, true);
      common_x64_write8(e, (uint8_t)index.offset);
   }
   else
   {
      X64Reg operand = common_x64_oparg_get_simple_reg(index);
      common_x64_oparg_write_rex(&dest, e, bits, bits, operand);
      common_x64_write8(e, 0x0F);
      common_x64_write8(e, 0x83 + 8 * ext);
      common_x64_oparg_write_rest(&dest, e, 1, operand, true);
   }
}

/* shift can be either imm8 or cl */
/* operand can either be immediate or register */
void common_x64_oparg_write_normal_op(const x64_oparg_t *arg, x64_emitter_t *emit, bool toRM,
                                      enum x64_normal_op op, x64_oparg_t operand, int bits)
{
   X64Reg _operandReg;
   int immToWrite;
   const x64_normal_op_def_t *op_def = &normalops[((int)(op))];
   if (common_x64_oparg_is_imm(*arg))
   {
      X64_ASSERT(0, "WriteNormalOp - Imm argument, wrong order");
   }

   if (bits == 16)
      common_x64_write8(emit, 0x66);

   immToWrite = 0;

   if (common_x64_oparg_is_imm(operand))
   {
      common_x64_oparg_write_rex(arg, emit, bits, bits, -1);

      if (!toRM)
      {
         X64_ASSERT(0, "WriteNormalOp - Writing to Imm (!toRM)");
      }

      if (operand.scale == SCALE_IMM8 && bits == 8)
      {
         /* op al, imm8 */
         if (!arg->scale && arg->base_reg == AL && op_def->eaximm8 != 0xCC)
         {
            common_x64_write8(emit, op_def->eaximm8);
            common_x64_write8(emit, (uint8_t)operand.offset);
            return;
         }
         /* mov reg, imm8 */
         if (!arg->scale && op == X64_NORMAL_MOV)
         {
            common_x64_write8(emit, 0xB0 + (arg->base_reg & 7));
            common_x64_write8(emit, (uint8_t)operand.offset);
            return;
         }
         /* op r/m8, imm8 */
         common_x64_write8(emit, op_def->imm8);
         immToWrite = 8;
      }
      else if ((operand.scale == SCALE_IMM16 && bits == 16) ||
               (operand.scale == SCALE_IMM32 && bits == 32) ||
               (operand.scale == SCALE_IMM32 && bits == 64))
      {
         /* Try to save immediate size if we can, but first check to see */
         /* if the instruction supports simm8. */
         /* op r/m, imm8 */
         if (op_def->simm8 != 0xCC &&
             ((operand.scale == SCALE_IMM16 && (int16_t)operand.offset == (int8_t)operand.offset) ||
              (operand.scale == SCALE_IMM32 && (int32_t)operand.offset == (int8_t)operand.offset)))
         {
            common_x64_write8(emit, op_def->simm8);
            immToWrite = 8;
         }
         else
         {
            /* mov reg, imm */
            if (!arg->scale && op == X64_NORMAL_MOV && bits != 64)
            {
               common_x64_write8(emit, 0xB8 + (arg->base_reg & 7));
               if (bits == 16)
                  common_x64_write16(emit, (uint16_t)operand.offset);
               else
                  common_x64_write32(emit, (uint32_t)operand.offset);
               return;
            }
            /* op eax, imm */
            if (!arg->scale && arg->base_reg == EAX && op_def->eaximm32 != 0xCC)
            {
               common_x64_write8(emit, op_def->eaximm32);
               if (bits == 16)
                  common_x64_write16(emit, (uint16_t)operand.offset);
               else
                  common_x64_write32(emit, (uint32_t)operand.offset);
               return;
            }
            /* op r/m, imm */
            common_x64_write8(emit, op_def->imm32);
            immToWrite = bits == 16 ? 16 : 32;
         }
      }
      else if ((operand.scale == SCALE_IMM8 && bits == 16) ||
               (operand.scale == SCALE_IMM8 && bits == 32) ||
               (operand.scale == SCALE_IMM8 && bits == 64))
      {
         /* op r/m, imm8 */
         common_x64_write8(emit, op_def->simm8);
         immToWrite = 8;
      }
      else if (operand.scale == SCALE_IMM64 && bits == 64)
      {
         if (arg->scale)
         {
            X64_ASSERT(0, "WriteNormalOp - MOV with 64-bit imm requires register destination");
         }
         /* mov reg64, imm64 */
         else if (op == X64_NORMAL_MOV)
         {
            /* movabs reg64, imm64 (10 bytes) */
            if (((int64_t)(operand.offset)) != ((int32_t)(operand.offset)))
            {
               common_x64_write8(emit, 0xB8 + (arg->base_reg & 7));
               common_x64_write64(emit, operand.offset);
               return;
            }
            /* mov reg64, simm32 (7 bytes) */
            common_x64_write8(emit, op_def->imm32);
            immToWrite = 32;
         }
         else
         {
            X64_ASSERT(0, "WriteNormalOp - Only MOV can take 64-bit imm");
         }
      }
      else
      {
         if (!(0))
            x64_assert_failed("0", __LINE__, X64_FUNCTION, "WriteNormalOp - Unhandled case %u %d",
                              (unsigned)operand.scale, bits);
      }

      /* pass extension in REG of ModRM */
      _operandReg = ((X64Reg)(op_def->ext));
   }
   else
   {
      _operandReg = (X64Reg)operand.base_reg;
      common_x64_oparg_write_rex(arg, emit, bits, bits, _operandReg);
      /* op r/m, reg */
      if (toRM)
      {
         common_x64_write8(emit, bits == 8 ? op_def->toRm8 : op_def->toRm32);
      }
      /* op reg, r/m */
      else
      {
         common_x64_write8(emit, bits == 8 ? op_def->fromRm8 : op_def->fromRm32);
      }
   }
   common_x64_oparg_write_rest(arg, emit, immToWrite >> 3, _operandReg, true);
   switch (immToWrite)
   {
      case 0:
         break;
      case 8:
         common_x64_write8(emit, (uint8_t)operand.offset);
         break;
      case 16:
         common_x64_write16(emit, (uint16_t)operand.offset);
         break;
      case 32:
         common_x64_write32(emit, (uint32_t)operand.offset);
         break;
      default:
         X64_ASSERT(0, "WriteNormalOp - Unhandled case");
   }
}

void common_x64_write_normal_op(x64_emitter_t *e, int bits, enum x64_normal_op op, x64_oparg_t a1,
                                x64_oparg_t a2)
{
   if (common_x64_oparg_is_imm(a1))
   {
      /* Booh! Can't write to an imm */
      X64_ASSERT(0, "WriteNormalOp - a1 cannot be imm");
      return;
   }
   if (common_x64_oparg_is_imm(a2))
   {
      common_x64_oparg_write_normal_op(&a1, e, true, op, a2, bits);
   }
   else
   {
      if (common_x64_oparg_is_simple_reg(a1))
      {
         common_x64_oparg_write_normal_op(&a2, e, false, op, a1, bits);
      }
      else
      {
         X64_ASSERT(common_x64_oparg_is_simple_reg(a2) || common_x64_oparg_is_imm(a2),
                    "WriteNormalOp - a1 and a2 cannot both be memory");
         common_x64_oparg_write_normal_op(&a1, e, true, op, a2, bits);
      }
   }
}

void common_x64_add(x64_emitter_t *e, int bits, x64_oparg_t a1, x64_oparg_t a2)
{
   common_x64_check_flags(e);
   common_x64_write_normal_op(e, bits, X64_NORMAL_ADD, a1, a2);
}

void common_x64_adc(x64_emitter_t *e, int bits, x64_oparg_t a1, x64_oparg_t a2)
{
   common_x64_check_flags(e);
   common_x64_write_normal_op(e, bits, X64_NORMAL_ADC, a1, a2);
}

void common_x64_sub(x64_emitter_t *e, int bits, x64_oparg_t a1, x64_oparg_t a2)
{
   common_x64_check_flags(e);
   common_x64_write_normal_op(e, bits, X64_NORMAL_SUB, a1, a2);
}

void common_x64_sbb(x64_emitter_t *e, int bits, x64_oparg_t a1, x64_oparg_t a2)
{
   common_x64_check_flags(e);
   common_x64_write_normal_op(e, bits, X64_NORMAL_SBB, a1, a2);
}

void common_x64_and(x64_emitter_t *e, int bits, x64_oparg_t a1, x64_oparg_t a2)
{
   common_x64_check_flags(e);
   common_x64_write_normal_op(e, bits, X64_NORMAL_AND, a1, a2);
}

void common_x64_or(x64_emitter_t *e, int bits, x64_oparg_t a1, x64_oparg_t a2)
{
   common_x64_check_flags(e);
   common_x64_write_normal_op(e, bits, X64_NORMAL_OR, a1, a2);
}

void common_x64_xor(x64_emitter_t *e, int bits, x64_oparg_t a1, x64_oparg_t a2)
{
   common_x64_check_flags(e);
   common_x64_write_normal_op(e, bits, X64_NORMAL_XOR, a1, a2);
}

void common_x64_mov(x64_emitter_t *e, int bits, x64_oparg_t a1, x64_oparg_t a2)
{
   if (bits == 64 && common_x64_oparg_is_simple_reg(a1) &&
       ((a2.scale == SCALE_IMM64 && a2.offset == ((uint32_t)(a2.offset))) ||
        (a2.scale == SCALE_IMM32 && ((int32_t)(a2.offset)) >= 0)))
   {
      common_x64_write_normal_op(e, 32, X64_NORMAL_MOV, a1, common_x64_oparg_as_imm32(a2));
      return;
   }
   if (common_x64_oparg_is_simple_reg(a1) && common_x64_oparg_is_simple_reg(a2) &&
       common_x64_oparg_get_simple_reg(a1) == common_x64_oparg_get_simple_reg(a2))
      common_log(COMMON_LOG_LERROR, COMMON_LOG_DYNA_REC, __FILE__, __LINE__,
                 "Redundant MOV @ %p - bug in JIT?", ((const void *)(e->code)));
   common_x64_write_normal_op(e, bits, X64_NORMAL_MOV, a1, a2);
}

void common_x64_test(x64_emitter_t *e, int bits, x64_oparg_t a1, x64_oparg_t a2)
{
   common_x64_check_flags(e);
   common_x64_write_normal_op(e, bits, X64_NORMAL_TEST, a1, a2);
}

void common_x64_cmp(x64_emitter_t *e, int bits, x64_oparg_t a1, x64_oparg_t a2)
{
   common_x64_check_flags(e);
   common_x64_write_normal_op(e, bits, X64_NORMAL_CMP, a1, a2);
}

void common_x64_cmp_or_test(x64_emitter_t *e, int bits, x64_oparg_t a1, x64_oparg_t a2)
{
   common_x64_check_flags(e);
   if (common_x64_oparg_is_simple_reg(a1) &&
       common_x64_oparg_is_zero(a2)) /* turn 'CMP reg, 0' into shorter 'TEST reg, reg' */
   {
      common_x64_write_normal_op(e, bits, X64_NORMAL_TEST, a1, a1);
   }
   else
   {
      common_x64_write_normal_op(e, bits, X64_NORMAL_CMP, a1, a2);
   }
}

void common_x64_mov_sum(x64_emitter_t *e, int bits, X64Reg dest, x64_oparg_t a1, x64_oparg_t a2)
{
   /* This stomps on flags, so ensure they aren't locked */
   X64_DEBUG_ASSERT(!flags_locked);

   /* Zero shortcuts (note that this can generate no code in the case where a1 == dest && a2 == zero
    */
   /* or a2 == dest && a1 == zero) */
   if (common_x64_oparg_is_zero(a1))
   {
      if (!common_x64_oparg_is_simple_reg(a2) || common_x64_oparg_get_simple_reg(a2) != dest)
      {
         common_x64_mov(e, bits, common_x64_r(dest), a2);
      }
      return;
   }
   if (common_x64_oparg_is_zero(a2))
   {
      if (!common_x64_oparg_is_simple_reg(a1) || common_x64_oparg_get_simple_reg(a1) != dest)
      {
         common_x64_mov(e, bits, common_x64_r(dest), a1);
      }
      return;
   }

   /* If dest == a1 or dest == a2 we can simplify this */
   if (common_x64_oparg_is_simple_reg(a1) && common_x64_oparg_get_simple_reg(a1) == dest)
   {
      common_x64_add(e, bits, common_x64_r(dest), a2);
      return;
   }

   if (common_x64_oparg_is_simple_reg(a2) && common_x64_oparg_get_simple_reg(a2) == dest)
   {
      common_x64_add(e, bits, common_x64_r(dest), a1);
      return;
   }

   /* TODO: 32-bit optimizations may apply to other bit sizes (confirm) */
   if (bits == 32)
   {
      if (common_x64_oparg_is_imm(a1) && common_x64_oparg_is_imm(a2))
      {
         common_x64_mov(e, 32, common_x64_r(dest),
                        common_x64_imm32(common_x64_oparg_imm32(a1) + common_x64_oparg_imm32(a2)));
         return;
      }

      if (common_x64_oparg_is_simple_reg(a1) && common_x64_oparg_is_simple_reg(a2))
      {
         common_x64_lea(e, 32, dest,
                        common_x64_mreg_sum(common_x64_oparg_get_simple_reg(a1),
                                            common_x64_oparg_get_simple_reg(a2)));
         return;
      }

      if (common_x64_oparg_is_simple_reg(a1) && common_x64_oparg_is_imm(a2))
      {
         common_x64_lea(
               e, 32, dest,
               common_x64_mdisp(common_x64_oparg_get_simple_reg(a1), common_x64_oparg_imm32(a2)));
         return;
      }

      if (common_x64_oparg_is_imm(a1) && common_x64_oparg_is_simple_reg(a2))
      {
         common_x64_lea(
               e, 32, dest,
               common_x64_mdisp(common_x64_oparg_get_simple_reg(a2), common_x64_oparg_imm32(a1)));
         return;
      }
   }

   /* Fallback */
   common_x64_mov(e, bits, common_x64_r(dest), a1);
   common_x64_add(e, bits, common_x64_r(dest), a2);
}

void common_x64_imul_ri(x64_emitter_t *e, int bits, X64Reg regOp, x64_oparg_t a1, x64_oparg_t a2)
{
   common_x64_check_flags(e);
   if (bits == 8)
   {
      X64_ASSERT(0, "IMUL - illegal bit size!");
      return;
   }

   if (common_x64_oparg_is_imm(a1))
   {
      X64_ASSERT(0, "IMUL - second arg cannot be imm!");
      return;
   }

   if (!common_x64_oparg_is_imm(a2))
   {
      X64_ASSERT(0, "IMUL - third arg must be imm!");
      return;
   }

   if (bits == 16)
      common_x64_write8(e, 0x66);
   common_x64_oparg_write_rex(&a1, e, bits, bits, regOp);

   if (common_x64_oparg_get_imm_bits(a2) == 8 ||
       (common_x64_oparg_get_imm_bits(a2) == 16 && (int8_t)a2.offset == (int16_t)a2.offset) ||
       (common_x64_oparg_get_imm_bits(a2) == 32 && (int8_t)a2.offset == (int32_t)a2.offset))
   {
      common_x64_write8(e, 0x6B);
      common_x64_oparg_write_rest(&a1, e, 1, regOp, true);
      common_x64_write8(e, (uint8_t)a2.offset);
   }
   else
   {
      common_x64_write8(e, 0x69);
      if (common_x64_oparg_get_imm_bits(a2) == 16 && bits == 16)
      {
         common_x64_oparg_write_rest(&a1, e, 2, regOp, true);
         common_x64_write16(e, (uint16_t)a2.offset);
      }
      else if (common_x64_oparg_get_imm_bits(a2) == 32 && (bits == 32 || bits == 64))
      {
         common_x64_oparg_write_rest(&a1, e, 4, regOp, true);
         common_x64_write32(e, (uint32_t)a2.offset);
      }
      else
      {
         X64_ASSERT(0, "IMUL - unhandled case!");
      }
   }
}

void common_x64_imul_r(x64_emitter_t *e, int bits, X64Reg regOp, x64_oparg_t a)
{
   common_x64_check_flags(e);
   if (bits == 8)
   {
      X64_ASSERT(0, "IMUL - illegal bit size!");
      return;
   }

   if (common_x64_oparg_is_imm(a))
   {
      common_x64_imul_ri(e, bits, regOp, common_x64_r(regOp), a);
      return;
   }

   if (bits == 16)
      common_x64_write8(e, 0x66);
   common_x64_oparg_write_rex(&a, e, bits, bits, regOp);
   common_x64_write8(e, 0x0F);
   common_x64_write8(e, 0xAF);
   common_x64_oparg_write_rest(&a, e, 0, regOp, true);
}

void common_x64_write_sse_op(x64_emitter_t *e, uint8_t opPrefix, uint16_t op, X64Reg regOp,
                             x64_oparg_t arg, int extrabytes)
{
   if (opPrefix)
      common_x64_write8(e, opPrefix);
   arg.operand_reg = regOp;
   common_x64_oparg_write_rex(&arg, e, 0, 0, -1);
   common_x64_write8(e, 0x0F);
   if (op > 0xFF)
      common_x64_write8(e, (op >> 8) & 0xFF);
   common_x64_write8(e, op & 0xFF);
   common_x64_oparg_write_rest(&arg, e, extrabytes, INVALID_REG, true);
}

void common_x64_write_vex_op(x64_emitter_t *e, uint8_t opPrefix, uint16_t op, X64Reg regOp1,
                             X64Reg regOp2, x64_oparg_t arg, int W, int extrabytes)
{
   int mmmmm = GetVEXmmmmm(op);
   int pp = GetVEXpp(opPrefix);
   /* Note that mixing an XMM register with a YMM register is invalid, which isn't checked here. */
   int L = (regOp1 != INVALID_REG && regOp1 & 0x100) || (regOp2 != INVALID_REG && regOp2 & 0x100);
   common_x64_oparg_write_vex(&arg, e, regOp1, regOp2, L, pp, mmmmm, W);
   common_x64_write8(e, op & 0xFF);
   common_x64_oparg_write_rest(&arg, e, extrabytes, regOp1, true);
}

void common_x64_write_vex_op4(x64_emitter_t *e, uint8_t opPrefix, uint16_t op, X64Reg regOp1,
                              X64Reg regOp2, x64_oparg_t arg, X64Reg regOp3, int W)
{
   common_x64_write_vex_op(e, opPrefix, op, regOp1, regOp2, arg, W, 1);
   common_x64_write8(e, (uint8_t)regOp3 << 4);
}

void common_x64_write_avx_op(x64_emitter_t *e, uint8_t opPrefix, uint16_t op, X64Reg regOp1,
                             X64Reg regOp2, x64_oparg_t arg, int W, int extrabytes)
{
   CheckAVXSupport();
   common_x64_write_vex_op(e, opPrefix, op, regOp1, regOp2, arg, W, extrabytes);
}

void common_x64_write_avx_op4(x64_emitter_t *e, uint8_t opPrefix, uint16_t op, X64Reg regOp1,
                              X64Reg regOp2, x64_oparg_t arg, X64Reg regOp3, int W)
{
   CheckAVXSupport();
   common_x64_write_vex_op4(e, opPrefix, op, regOp1, regOp2, arg, regOp3, W);
}

void common_x64_write_fma3_op(x64_emitter_t *e, uint8_t op, X64Reg regOp1, X64Reg regOp2,
                              x64_oparg_t arg, int W)
{
   if (!cpu_info.bFMA)
   {
      common_msg_alert(
            false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "Trying to use FMA3 on a system that doesn't support it. Computer is v. f'n madd.");
   }
   common_x64_write_vex_op(e, 0x66, 0x3800 | op, regOp1, regOp2, arg, W, 0);
}

void common_x64_write_bmi_op(x64_emitter_t *e, int size, uint8_t opPrefix, uint16_t op,
                             X64Reg regOp1, X64Reg regOp2, x64_oparg_t arg, int extrabytes)
{
   if (common_x64_oparg_is_imm(arg))
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
                       "BMI1/2 instructions don't support immediate operands.");
   if (size != 32 && size != 64)
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
                       "BMI1/2 instructions only support 32-bit and 64-bit modes!");
   common_x64_write_vex_op(e, opPrefix, op, regOp1, regOp2, arg, size == 64, extrabytes);
}

void common_x64_write_bmi1_op(x64_emitter_t *e, int size, uint8_t opPrefix, uint16_t op,
                              X64Reg regOp1, X64Reg regOp2, x64_oparg_t arg, int extrabytes)
{
   common_x64_check_flags(e);
   if (!cpu_info.bBMI1)
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
                       "Trying to use BMI1 on a system that doesn't support it. Bad programmer.");
   common_x64_write_bmi_op(e, size, opPrefix, op, regOp1, regOp2, arg, extrabytes);
}

void common_x64_write_bmi2_op(x64_emitter_t *e, int size, uint8_t opPrefix, uint16_t op,
                              X64Reg regOp1, X64Reg regOp2, x64_oparg_t arg, int extrabytes)
{
   if (!cpu_info.bBMI2)
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
                       "Trying to use BMI2 on a system that doesn't support it. Bad programmer.");
   common_x64_write_bmi_op(e, size, opPrefix, op, regOp1, regOp2, arg, extrabytes);
}

void common_x64_movq_xmm_rm(x64_emitter_t *e, X64Reg dest, x64_oparg_t arg)
{
   /* Alternate encoding */
   /* This does not display correctly in MSVC's debugger, it thinks it's a MOVD */
   arg.operand_reg = dest;
   common_x64_write8(e, 0x66);
   common_x64_oparg_write_rex(&arg, e, 64, 0, -1);
   common_x64_write8(e, 0x0f);
   common_x64_write8(e, 0x6E);
   common_x64_oparg_write_rest(&arg, e, 0, INVALID_REG, true);
}

void common_x64_movq_xmm_mr(x64_emitter_t *e, x64_oparg_t arg, X64Reg src)
{
   if (src > 7 || common_x64_oparg_is_simple_reg(arg))
   {
      /* Alternate encoding */
      /* This does not display correctly in MSVC's debugger, it thinks it's a MOVD */
      arg.operand_reg = src;
      common_x64_write8(e, 0x66);
      common_x64_oparg_write_rex(&arg, e, 64, 0, -1);
      common_x64_write8(e, 0x0f);
      common_x64_write8(e, 0x7E);
      common_x64_oparg_write_rest(&arg, e, 0, INVALID_REG, true);
   }
   else
   {
      arg.operand_reg = src;
      common_x64_oparg_write_rex(&arg, e, 0, 0, -1);
      common_x64_write8(e, 0x66);
      common_x64_write8(e, 0x0f);
      common_x64_write8(e, 0xD6);
      common_x64_oparg_write_rest(&arg, e, 0, INVALID_REG, true);
   }
}

void common_x64_write_mxcsr(x64_emitter_t *e, x64_oparg_t arg, int ext)
{
   if (common_x64_oparg_is_imm(arg) || common_x64_oparg_is_simple_reg(arg))
      X64_ASSERT(0, "MXCSR - invalid operand");

   arg.operand_reg = ext;
   common_x64_oparg_write_rex(&arg, e, 0, 0, -1);
   common_x64_write8(e, 0x0F);
   common_x64_write8(e, 0xAE);
   common_x64_oparg_write_rest(&arg, e, 0, INVALID_REG, true);
}

void common_x64_cmpsd(x64_emitter_t *e, X64Reg regOp, x64_oparg_t arg, uint8_t compare)
{
   common_x64_write_sse_op(e, 0xF2, sseCMP, regOp, arg, 1);
   common_x64_write8(e, compare);
}

void common_x64_cmppd(x64_emitter_t *e, X64Reg regOp, x64_oparg_t arg, uint8_t compare)
{
   common_x64_write_sse_op(e, 0x66, sseCMP, regOp, arg, 1);
   common_x64_write8(e, compare);
}

void common_x64_shufps(x64_emitter_t *e, X64Reg regOp, x64_oparg_t arg, uint8_t shuffle)
{
   common_x64_write_sse_op(e, 0x00, sseSHUF, regOp, arg, 1);
   common_x64_write8(e, shuffle);
}

void common_x64_shufpd(x64_emitter_t *e, X64Reg regOp, x64_oparg_t arg, uint8_t shuffle)
{
   common_x64_write_sse_op(e, 0x66, sseSHUF, regOp, arg, 1);
   common_x64_write8(e, shuffle);
}

void common_x64_movapd_rm(x64_emitter_t *e, X64Reg regOp, x64_oparg_t arg)
{
   /* Prefer MOVAPS to MOVAPD as there is no reason to use MOVAPD over MOVAPS: */
   /* - They have equivalent functionality. */
   /* - There has never been a microarchitecture with separate single and double domains. */
   /* - MOVAPD is one byte longer than MOVAPS. */
   common_x64_movaps_rm(e, regOp, arg);
}

void common_x64_movapd_mr(x64_emitter_t *e, x64_oparg_t arg, X64Reg regOp)
{
   common_x64_movaps_mr(e, arg, regOp);
}

/* Pretty much every x86 CPU nowadays supports SSE3, */
/* but the SSE2 fallbacks are easy. */
void common_x64_movddup(x64_emitter_t *e, X64Reg regOp, x64_oparg_t arg)
{
   if (cpu_info.bSSE3)
   {
      common_x64_write_sse_op(e, 0xF2, 0x12, regOp, arg, 0);
   }
   else
   {
      if (!common_x64_oparg_is_simple_reg(arg))
      {
         common_x64_movsd_rm(e, regOp, arg);
      }
      else if (regOp != common_x64_oparg_get_simple_reg(arg))
      {
         common_x64_movapd_rm(e, regOp, arg);
      }
      common_x64_unpcklpd(e, regOp, common_x64_r(regOp));
   }
}

void common_x64_psrld(x64_emitter_t *e, X64Reg reg, uint8_t shift)
{
   common_x64_write_sse_op(e, 0x66, 0x72, (X64Reg)2, common_x64_r(reg), 0);
   common_x64_write8(e, shift);
}

void common_x64_psrlq_i(x64_emitter_t *e, X64Reg reg, uint8_t shift)
{
   common_x64_write_sse_op(e, 0x66, 0x73, (X64Reg)2, common_x64_r(reg), 0);
   common_x64_write8(e, shift);
}

void common_x64_psllq(x64_emitter_t *e, X64Reg reg, uint8_t shift)
{
   common_x64_write_sse_op(e, 0x66, 0x73, (X64Reg)6, common_x64_r(reg), 0);
   common_x64_write8(e, shift);
}

/* WARNING not REX compatible */
/* WARNING not REX compatible */
void common_x64_psrad(x64_emitter_t *e, X64Reg reg, uint8_t shift)
{
   if (reg > 7)
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
                       "The PSRAD-emitter does not support regs above 7");
   common_x64_write8(e, 0x66);
   common_x64_write8(e, 0x0f);
   common_x64_write8(e, 0x72);
   common_x64_write8(e, 0xE0 | reg);
   common_x64_write8(e, shift);
}

void common_x64_write_ssse3_op(x64_emitter_t *e, uint8_t opPrefix, uint16_t op, X64Reg regOp,
                               x64_oparg_t arg, int extrabytes)
{
   if (!cpu_info.bSSSE3)
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
                       "Trying to use SSSE3 on a system that doesn't support it. Bad programmer.");
   common_x64_write_sse_op(e, opPrefix, op, regOp, arg, extrabytes);
}

void common_x64_write_sse41_op(x64_emitter_t *e, uint8_t opPrefix, uint16_t op, X64Reg regOp,
                               x64_oparg_t arg, int extrabytes)
{
   if (!cpu_info.bSSE4_1)
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
                       "Trying to use SSE4.1 on a system that doesn't support it. Bad programmer.");
   common_x64_write_sse_op(e, opPrefix, op, regOp, arg, extrabytes);
}

void common_x64_pinsrw(x64_emitter_t *e, X64Reg dest, x64_oparg_t arg, uint8_t subreg)
{
   common_x64_write_sse_op(e, 0x66, 0xC4, dest, arg, 0);
   common_x64_write8(e, subreg);
}

void common_x64_pinsrd(x64_emitter_t *e, X64Reg dest, x64_oparg_t arg, uint8_t subreg)
{
   common_x64_write_sse41_op(e, 0x66, 0x3A22, dest, arg, 0);
   common_x64_write8(e, subreg);
}

void common_x64_pshufd(x64_emitter_t *e, X64Reg regOp, x64_oparg_t arg, uint8_t shuffle)
{
   common_x64_write_sse_op(e, 0x66, 0x70, regOp, arg, 1);
   common_x64_write8(e, shuffle);
}

void common_x64_pshuflw(x64_emitter_t *e, X64Reg regOp, x64_oparg_t arg, uint8_t shuffle)
{
   common_x64_write_sse_op(e, 0xF2, 0x70, regOp, arg, 1);
   common_x64_write8(e, shuffle);
}

void common_x64_vcmppd(x64_emitter_t *e, X64Reg regOp1, X64Reg regOp2, x64_oparg_t arg,
                       uint8_t compare)
{
   common_x64_write_avx_op(e, 0x66, sseCMP, regOp1, regOp2, arg, 0, 1);
   common_x64_write8(e, compare);
}

void common_x64_vshufpd(x64_emitter_t *e, X64Reg regOp1, X64Reg regOp2, x64_oparg_t arg,
                        uint8_t shuffle)
{
   common_x64_write_avx_op(e, 0x66, sseSHUF, regOp1, regOp2, arg, 0, 1);
   common_x64_write8(e, shuffle);
}

void common_x64_vpsllq(x64_emitter_t *e, X64Reg regOp1, X64Reg regOp2, uint8_t shift)
{
   common_x64_write_avx_op(e, 0x66, 0x73, (X64Reg)6, regOp1, common_x64_r(regOp2), 0, 0);
   common_x64_write8(e, shift);
}

void common_x64_vzeroupper(x64_emitter_t *e)
{
   CheckAVXSupport();
   common_x64_write8(e, 0xC5);
   common_x64_write8(e, 0xF8);
   common_x64_write8(e, 0x77);
}

void common_x64_rorx(x64_emitter_t *e, int bits, X64Reg regOp, x64_oparg_t arg, uint8_t rotate)
{
   common_x64_write_bmi2_op(e, bits, 0xF2, 0x3AF0, regOp, INVALID_REG, arg, 1);
   common_x64_write8(e, rotate);
}

void common_x64_lock(x64_emitter_t *e)
{
   common_x64_write8(e, 0xF0);
}

void common_x64_rep(x64_emitter_t *e)
{
   common_x64_write8(e, 0xF3);
}

static void x64_block_note_code_ptr(x64_code_block_t *block, const uint8_t *ptr)
{
   if (ptr >= block->region && ptr <= block->region + block->region_size &&
       (size_t)(ptr - block->region) > block->dirty_size)
      block->dirty_size = (size_t)(ptr - block->region);
}

void common_x64_block_alloc_code_space(x64_code_block_t *block, size_t size)
{
   block->region_size = size;
   block->total_region_size = size;
   block->dirty_size = 0;
   block->region = (uint8_t *)common_allocate_executable_memory(block->total_region_size);
   common_x64_set_code_ptr(&block->emit, block->region, block->region + size, false);
}

void common_x64_block_clear_code_space(x64_code_block_t *block)
{
   x64_block_note_code_ptr(block, block->emit.code);
   /* 0xCC = breakpoint, over what may have been written */
   memset(block->region, 0xCC, block->dirty_size);
   block->dirty_size = 0;
   common_x64_set_code_ptr(&block->emit, block->region, block->region + block->region_size, false);
}

void common_x64_block_set_code_ptr(x64_code_block_t *block, uint8_t *ptr, uint8_t *end,
                                   bool write_failed)
{
   x64_block_note_code_ptr(block, block->emit.code);
   x64_block_note_code_ptr(block, ptr);
   common_x64_set_code_ptr(&block->emit, ptr, end, write_failed);
}

void common_x64_block_free_code_space(x64_code_block_t *block)
{
   unsigned i;

   X64_ASSERT_PLAIN(!block->is_child);
   common_free_memory_pages(block->region, block->total_region_size);
   block->region = NULL;
   block->region_size = 0;
   block->total_region_size = 0;
   for (i = 0; i < block->num_children; i++)
   {
      x64_code_block_t *child = block->children[i];
      child->region = NULL;
      child->region_size = 0;
      child->total_region_size = 0;
   }
   /* they are added again with the next region */
   block->num_children = 0;
}

void common_x64_block_reset_code_ptr(x64_code_block_t *block)
{
   x64_block_note_code_ptr(block, block->emit.code);
   common_x64_set_code_ptr(&block->emit, block->region, block->region + block->region_size, false);
}

size_t common_x64_block_get_space_left(const x64_code_block_t *block)
{
   X64_ASSERT_PLAIN((size_t)(block->emit.code - block->region) < block->region_size);
   return block->region_size - (size_t)(block->emit.code - block->region);
}

uint8_t *common_x64_block_alloc_child_code_space(x64_code_block_t *block, size_t child_size)
{
   uint8_t *child_region;

   X64_ASSERT(child_size <= common_x64_block_get_space_left(block),
              "Insufficient space for child allocation.");
   child_region = block->region + block->region_size - child_size;
   block->region_size -= child_size;
   if (block->dirty_size > block->region_size)
      block->dirty_size = block->region_size;
   common_x64_block_reset_code_ptr(block);
   return child_region;
}

void common_x64_block_add_child_code_space(x64_code_block_t *block, x64_code_block_t *child,
                                           size_t child_size)
{
   size_t child_offset;
   size_t child_dirty;
   uint8_t *child_region;

   /* what of the child's part was dirty in this block stays dirty in the child's */
   x64_block_note_code_ptr(block, block->emit.code);
   child_offset = block->region_size - child_size;
   child_dirty = block->dirty_size > child_offset ? block->dirty_size - child_offset : 0;
   child_region = common_x64_block_alloc_child_code_space(block, child_size);

   child->is_child = true;
   child->region = child_region;
   child->region_size = child_size;
   child->total_region_size = child_size;
   child->dirty_size = child_dirty;
   common_x64_block_reset_code_ptr(child);
   X64_ASSERT(block->num_children < X64_CODE_BLOCK_MAX_CHILDREN, "Too many child code blocks");
   if (block->num_children < X64_CODE_BLOCK_MAX_CHILDREN)
      block->children[block->num_children++] = child;
}
