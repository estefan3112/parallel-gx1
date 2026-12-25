/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/Arm64Emitter.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "Common/CommonFuncs.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"

#ifdef _WIN32
#include <windows.h>
#endif
#ifdef __APPLE__
#include <libkern/OSCacheControl.h>
#endif

#if defined(_MSC_VER) || defined(__GNUC__)
#define ARM64_FUNCTION __FUNCTION__
#else
#define ARM64_FUNCTION __func__
#endif

/* Asks whether to go on when cond does not hold, and stops the core when the answer is no */
#define ARM64_ASSERT(cond, message) \
   do \
   { \
      if (!(cond)) \
         arm64_assert_failed(#cond, __LINE__, ARM64_FUNCTION, "%s", message); \
   } while (0)

/* The same with no message of its own */
#define ARM64_ASSERT_PLAIN(cond) \
   do \
   { \
      if (!(cond) && \
          !common_msg_alert(true, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__, \
                            "An error occurred.\n\n  Condition: %s\n  File: %s\n  Line: %d\n" \
                            "  Function: %s\n\nIgnore and continue?", \
                            #cond, __FILE__, __LINE__, ARM64_FUNCTION)) \
         Crash(); \
   } while (0)

#if defined(_DEBUG) || defined(DEBUGFAST)
#define ARM64_DEBUG_ASSERT(cond, message) ARM64_ASSERT(cond, message)
#else
#define ARM64_DEBUG_ASSERT(cond, message) ((void)0)
#endif

typedef struct arm64_register_move
{
   ARM64Reg dst;
   ARM64Reg src;
} arm64_register_move_t;

/* Ways to build a value, by what the first instruction puts in the register */
enum arm64_imm_approach
{
   ARM64_IMM_MOVZ_BASE = 0,
   ARM64_IMM_MOVN_BASE,
   ARM64_IMM_ADR_BASE,
   ARM64_IMM_ADRP_BASE,
   ARM64_IMM_ORR_BASE
};

typedef struct arm64_imm_part
{
   arm64_shift_amount_t shift;
   uint16_t imm;
} arm64_imm_part_t;

/* The 16-bit parts left to write over a base, and how the base is made */
typedef struct arm64_imm_plan
{
   uint64_t base;
   size_t count;
   enum arm64_imm_approach approach;
   arm64_imm_part_t parts[4];
} arm64_imm_plan_t;

static void arm64_assert_failed(const char *condition, int line, const char *function,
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

static float arm64_bit_cast_float(uint32_t value)
{
   float f;
   memcpy(&f, &value, sizeof(f));
   return f;
}

static uint32_t arm64_bit_cast_uint32_t(float value)
{
   uint32_t u;
   memcpy(&u, &value, sizeof(u));
   return u;
}

/* The number of zero bits below the lowest set one: 64 for 0 */
static int arm64_ctz64(uint64_t value)
{
   int count = 0;
   if (value == 0)
      return 64;
#if defined(__GNUC__)
   count = __builtin_ctzll(value);
#else
   while (!(value & 1))
   {
      value >>= 1;
      count++;
   }
#endif
   return count;
}

static uint64_t arm64_rotr64(uint64_t value, int count)
{
   count &= 63;
   if (count == 0)
      return value;
   return (value >> count) | (value << (64 - count));
}

static int arm64_popcount32(uint32_t value)
{
   int count = 0;
   while (value)
   {
      value &= value - 1;
      count++;
   }
   return count;
}

/* Takes the lowest set bit out of bits, and returns which it was */
static int arm64_take_lowest_bit(uint32_t *bits)
{
   const int bit = arm64_ctz64(*bits);
   *bits &= *bits - 1;
   return bit;
}

/* How many registers from bit i on are set in a row: at most 4 */
static int arm64_run_length(uint32_t registers, int i)
{
   int count = 0;
   while (++count < 4 && (i + count) < 32 && ((registers >> (i + count)) & 1))
   {
   }
   return count;
}

arm64_logical_imm_t common_arm64_logical_imm(uint64_t value, arm64_gpr_size_t size)
{
   arm64_logical_imm_t imm;
   int rotation;
   int element_size;
   int ones;
   uint64_t normalized;

   imm.r = 0;
   imm.s = 0;
   imm.n = false;
   imm.valid = false;

   /* To handle 32-bit logical immediates, the very easiest thing is to repeat the input value
    * twice to make a 64-bit word. The correct encoding of that as a logical immediate will
    * also be the correct encoding of the 32-bit value. */
   if (size == ARM64_GPR_B32)
      value = (value << 32) | (value & 0xFFFFFFFF);

   if (value == 0 || (~value) == 0)
      return imm;

   /* Normalize value, rotating it such that the LSB is 1: If LSB is already one, we mask away
    * the trailing sequence of ones and pick the next sequence of ones. This ensures we get a
    * complete element that has not been cut-in-half due to rotation across the word
    * boundary. */
   rotation = arm64_ctz64(value & (value + 1));
   normalized = arm64_rotr64(value, rotation);
   element_size = arm64_ctz64(normalized & (normalized + 1));
   ones = arm64_ctz64(~normalized);

   /* Check the value is repeating; also ensures element size is a power of two. */
   if (arm64_rotr64(value, element_size) != value)
      return imm;

   /* Now we're done. We just have to encode the S output in such a way that it gives both the
    * number of set bits and the length of the repeated segment. */
   imm.r = (uint8_t)((element_size - rotation) & (element_size - 1));
   imm.s = (uint8_t)(((((uint32_t)~element_size + 1) << 1) | (uint32_t)(ones - 1)) & 0x3f);
   imm.n = ((element_size >> 6) & 1) != 0;
   imm.valid = true;
   return imm;
}

/* For ADD/SUB: the 12-bit immediate and whether it is shifted left by 12 */
static bool IsImmArithmetic(uint64_t input, uint32_t *val, bool *shift)
{
   if (input < 4096)
   {
      *val = ((uint32_t)(input));
      *shift = false;
      return true;
   }

   if ((input & 0xFFF000) == input)
   {
      *val = ((uint32_t)(input >> 12));
      *shift = true;
      return true;
   }

   return false;
}

static float FPImm8ToFloat(uint8_t bits)
{
   const uint32_t sign = bits >> 7;
   const uint32_t bit6 = (bits >> 6) & 1;
   const uint32_t exp = ((!bit6) << 7) | (0x7C * bit6) | ((bits >> 4) & 3);
   const uint32_t mantissa = (bits & 0xF) << 19;
   const uint32_t f = (sign << 31) | (exp << 23) | mantissa;

   return arm64_bit_cast_float(f);
}

static bool FPImm8FromFloat(float value, uint8_t *out)
{
   float new_float;
   uint8_t imm8;
   const uint32_t f = arm64_bit_cast_uint32_t(value);
   const uint32_t mantissa4 = (f & 0x7FFFFF) >> 19;
   const uint32_t exponent = (f >> 23) & 0xFF;
   const uint32_t sign = f >> 31;

   if ((exponent >> 7) == ((exponent >> 6) & 1))
      return false;

   imm8 = (sign << 7) | ((!(exponent >> 7)) << 6) | ((exponent & 3) << 4) | mantissa4;
   new_float = FPImm8ToFloat(imm8);

   if (new_float != value)
      return false;

   *out = imm8;
   return true;
}

void common_arm64_set_code_ptr_unsafe(arm64_emitter_t *e, uint8_t *ptr, uint8_t *end,
                                      bool write_failed)
{
   e->code = ptr;
   e->code_end = end;
   e->write_failed = write_failed;
}

void common_arm64_set_code_ptr(arm64_emitter_t *e, uint8_t *ptr, uint8_t *end, bool write_failed)
{
   common_arm64_set_code_ptr_unsafe(e, ptr, end, write_failed);
   e->last_cache_flush_end = ptr;
}

void common_arm64_reserve_code_space(arm64_emitter_t *e, uint32_t bytes)
{
   uint32_t i;
   for (i = 0; i < bytes / 4; i++)
      common_arm64_brk(e, 0);
}

uint8_t *common_arm64_align_code16(arm64_emitter_t *e)
{
   int c = (int)((uint64_t)e->code & 15);
   if (c)
      common_arm64_reserve_code_space(e, 16 - c);
   return e->code;
}

uint8_t *common_arm64_align_code_page(arm64_emitter_t *e)
{
   int c = (int)((uint64_t)e->code & 4095);
   if (c)
      common_arm64_reserve_code_space(e, 4096 - c);
   return e->code;
}

void common_arm64_write32(arm64_emitter_t *e, uint32_t value)
{
   if (e->code + sizeof(uint32_t) > e->code_end)
   {
      e->code = e->code_end;
      e->write_failed = true;
      return;
   }

   memcpy(e->code + e->writable_region_diff, &value, sizeof(uint32_t));
   e->code += sizeof(uint32_t);
}

void common_arm64_flush_icache(arm64_emitter_t *e)
{
   common_arm64_flush_icache_section(e, e->last_cache_flush_end, e->code);
   e->last_cache_flush_end = e->code;
}

void common_arm64_flush_icache_section(arm64_emitter_t *e, uint8_t *start, uint8_t *end)
{
   if (start == end)
      return;

#if defined(IOS) || defined(__APPLE__)
   /* Header file says this is equivalent to: sys_icache_invalidate(start, end - start); */
   sys_cache_control(kCacheFunctionPrepareForExecution, start, end - start);
#elif defined(WIN32)
   FlushInstructionCache(GetCurrentProcess(), start, end - start);
#elif defined(__SWITCH2__)
   common_publish_code(start, end);
#else
   /* Don't rely on GCC's __clear_cache implementation, as it caches */
   /* icache/dcache cache line sizes, that can vary between cores on */
   /* big.LITTLE architectures. */
   {
      uint64_t addr, ctr_el0;
      static size_t icache_line_size = 0xffff, dcache_line_size = 0xffff;
      size_t isize, dsize;

      __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr_el0));
      isize = 4 << ((ctr_el0 >> 0) & 0xf);
      dsize = 4 << ((ctr_el0 >> 16) & 0xf);

      /* use the global minimum cache line size */
      icache_line_size = isize = icache_line_size < isize ? icache_line_size : isize;
      dcache_line_size = dsize = dcache_line_size < dsize ? dcache_line_size : dsize;

      addr = (uint64_t)start & ~(uint64_t)(dsize - 1);
      for (; addr < (uint64_t)end; addr += dsize)
         /* use "civac" instead of "cvau", as this is the suggested workaround for */
         /* Cortex-A53 errata 819472, 826319, 827319 and 824069. */
         __asm__ volatile("dc civac, %0" : : "r"(addr) : "memory");
      __asm__ volatile("dsb ish" : : : "memory");

      addr = (uint64_t)start & ~(uint64_t)(isize - 1);
      for (; addr < (uint64_t)end; addr += isize)
         __asm__ volatile("ic ivau, %0" : : "r"(addr) : "memory");

      __asm__ volatile("dsb ish" : : : "memory");
      __asm__ volatile("isb" : : : "memory");
   }
#endif
}

/* Exception generation */
static const uint32_t ExcEnc[][3] = {
      {0, 0, 1}, /* SVC */
      {0, 0, 2}, /* HVC */
      {0, 0, 3}, /* SMC */
      {1, 0, 0}, /* BRK */
      {2, 0, 0}, /* HLT */
      {5, 0, 1}, /* DCPS1 */
      {5, 0, 2}, /* DCPS2 */
      {5, 0, 3}, /* DCPS3 */
};

/* Arithmetic generation */
static const uint32_t ArithEnc[] = {
      0x058, /* ADD */
      0x258, /* SUB */
};

/* Conditional Select */
static const uint32_t CondSelectEnc[][2] = {
      {0, 0}, /* CSEL */
      {0, 1}, /* CSINC */
      {1, 0}, /* CSINV */
      {1, 1}, /* CSNEG */
};

/* Data-Processing (1 source) */
static const uint32_t Data1SrcEnc[][2] = {
      {0, 0}, /* RBIT */
      {0, 1}, /* REV16 */
      {0, 2}, /* REV32 */
      {0, 3}, /* REV64 */
      {0, 4}, /* CLZ */
      {0, 5}, /* CLS */
};

/* Data-Processing (2 source) */
static const uint32_t Data2SrcEnc[] = {
      0x02, /* UDIV */
      0x03, /* SDIV */
      0x08, /* LSLV */
      0x09, /* LSRV */
      0x0A, /* ASRV */
      0x0B, /* RORV */
      0x10, /* CRC32B */
      0x11, /* CRC32H */
      0x12, /* CRC32W */
      0x14, /* CRC32CB */
      0x15, /* CRC32CH */
      0x16, /* CRC32CW */
      0x13, /* CRC32X (64bit Only) */
      0x17, /* XRC32CX (64bit Only) */
};

/* Data-Processing (3 source) */
static const uint32_t Data3SrcEnc[][2] = {
      {0, 0}, /* MADD */
      {0, 1}, /* MSUB */
      {1, 0}, /* SMADDL (64Bit Only) */
      {1, 1}, /* SMSUBL (64Bit Only) */
      {2, 0}, /* SMULH (64Bit Only) */
      {5, 0}, /* UMADDL (64Bit Only) */
      {5, 1}, /* UMSUBL (64Bit Only) */
      {6, 0}, /* UMULH (64Bit Only) */
};

/* Logical (shifted register) */
static const uint32_t LogicalEnc[][2] = {
      {0, 0}, /* AND */
      {0, 1}, /* BIC */
      {1, 0}, /* OOR */
      {1, 1}, /* ORN */
      {2, 0}, /* EOR */
      {2, 1}, /* EON */
      {3, 0}, /* ANDS */
      {3, 1}, /* BICS */
};

/* Load/Store Exclusive */
static const uint32_t LoadStoreExcEnc[][5] = {
      {0, 0, 0, 0, 0}, /* STXRB */
      {0, 0, 0, 0, 1}, /* STLXRB */
      {0, 0, 1, 0, 0}, /* LDXRB */
      {0, 0, 1, 0, 1}, /* LDAXRB */
      {0, 1, 0, 0, 1}, /* STLRB */
      {0, 1, 1, 0, 1}, /* LDARB */
      {1, 0, 0, 0, 0}, /* STXRH */
      {1, 0, 0, 0, 1}, /* STLXRH */
      {1, 0, 1, 0, 0}, /* LDXRH */
      {1, 0, 1, 0, 1}, /* LDAXRH */
      {1, 1, 0, 0, 1}, /* STLRH */
      {1, 1, 1, 0, 1}, /* LDARH */
      {2, 0, 0, 0, 0}, /* STXR */
      {3, 0, 0, 0, 0}, /* (64bit) STXR */
      {2, 0, 0, 0, 1}, /* STLXR */
      {3, 0, 0, 0, 1}, /* (64bit) STLXR */
      {2, 0, 0, 1, 0}, /* STXP */
      {3, 0, 0, 1, 0}, /* (64bit) STXP */
      {2, 0, 0, 1, 1}, /* STLXP */
      {3, 0, 0, 1, 1}, /* (64bit) STLXP */
      {2, 0, 1, 0, 0}, /* LDXR */
      {3, 0, 1, 0, 0}, /* (64bit) LDXR */
      {2, 0, 1, 0, 1}, /* LDAXR */
      {3, 0, 1, 0, 1}, /* (64bit) LDAXR */
      {2, 0, 1, 1, 0}, /* LDXP */
      {3, 0, 1, 1, 0}, /* (64bit) LDXP */
      {2, 0, 1, 1, 1}, /* LDAXP */
      {3, 0, 1, 1, 1}, /* (64bit) LDAXP */
      {2, 1, 0, 0, 1}, /* STLR */
      {3, 1, 0, 0, 1}, /* (64bit) STLR */
      {2, 1, 1, 0, 1}, /* LDAR */
      {3, 1, 1, 0, 1}, /* (64bit) LDAR */
};

void common_arm64_encode_compare_branch_inst(arm64_emitter_t *e, uint32_t op, ARM64Reg Rt,
                                             const void *ptr)
{
   bool b64Bit = common_arm64_is_64bit(Rt);
   int64_t distance = (int64_t)ptr - (int64_t)e->code;

   if (!(!(distance & 0x3)))
      arm64_assert_failed("!(distance & 0x3)", __LINE__, ARM64_FUNCTION,
                          "Distance must be a multiple of 4: %" PRId64, (int64_t)distance);

   distance >>= 2;

   if (!(distance >= -0x40000 && distance <= 0x3FFFF))
      arm64_assert_failed("distance >= -0x40000 && distance <= 0x3FFFF", __LINE__, ARM64_FUNCTION,
                          "Received too large distance: %" PRId64, (int64_t)distance);

   common_arm64_write32(e, (b64Bit << 31) | (0x34 << 24) | (op << 24) |
                                 (((uint32_t)distance << 5) & 0xFFFFE0) |
                                 common_arm64_decode_reg(Rt));
}

void common_arm64_encode_test_branch_inst(arm64_emitter_t *e, uint32_t op, ARM64Reg Rt,
                                          uint8_t bits, const void *ptr)
{
   uint8_t b40 = bits & 0x1F;
   uint8_t b5 = (bits >> 5) & 0x1;
   int64_t distance = (int64_t)ptr - (int64_t)e->code;

   if (!(!(distance & 0x3)))
      arm64_assert_failed("!(distance & 0x3)", __LINE__, ARM64_FUNCTION,
                          "distance must be a multiple of 4: %" PRId64, (int64_t)distance);

   distance >>= 2;

   if (!(distance >= -0x3FFF && distance < 0x3FFF))
      arm64_assert_failed("distance >= -0x3FFF && distance < 0x3FFF", __LINE__, ARM64_FUNCTION,
                          "Received too large distance: %" PRId64, (int64_t)distance);

   common_arm64_write32(e, (b5 << 31) | (0x36 << 24) | (op << 24) | (b40 << 19) |
                                 ((((uint32_t)(distance)) << 5) & 0x7FFE0) |
                                 common_arm64_decode_reg(Rt));
}

void common_arm64_encode_unconditional_branch_inst2(arm64_emitter_t *e, uint32_t op,
                                                    const void *ptr)
{
   int64_t distance = (int64_t)ptr - (int64_t)(e->code);

   if (!(!(distance & 0x3)))
      arm64_assert_failed("!(distance & 0x3)", __LINE__, ARM64_FUNCTION,
                          "distance must be a multiple of 4: %" PRId64, (int64_t)distance);

   distance >>= 2;

   if (!(distance >= -((int64_t)0x2000000) && distance <= ((int64_t)0x1FFFFFF)))
      arm64_assert_failed("distance >= -((int64_t)0x2000000) && distance <= ((int64_t)0x1FFFFFF)",
                          __LINE__, ARM64_FUNCTION, "Received too large distance: %" PRId64,
                          (int64_t)distance);

   common_arm64_write32(e, (op << 31) | (0x5 << 26) | (distance & 0x3FFFFFF));
}

void common_arm64_encode_exception_inst(arm64_emitter_t *e, uint32_t instenc, uint32_t imm)
{
   if (!(!(imm & ~0xFFFF)))
      arm64_assert_failed("!(imm & ~0xFFFF)", __LINE__, ARM64_FUNCTION,
                          "Exception instruction too large immediate: %u", imm);

   common_arm64_write32(e, (0xD4 << 24) | (ExcEnc[instenc][0] << 21) | (imm << 5) |
                                 (ExcEnc[instenc][1] << 2) | ExcEnc[instenc][2]);
}

void common_arm64_encode_arithmetic_inst(arm64_emitter_t *e, uint32_t instenc, bool flags,
                                         ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm,
                                         arm64_arith_option_t Option)
{
   bool b64Bit = common_arm64_is_64bit(Rd);

   common_arm64_write32(e, (b64Bit << 31) | (flags << 29) | (ArithEnc[instenc] << 21) |
                                 (common_arm64_arith_option_is_extended(Option) ? (1 << 21) : 0) |
                                 (common_arm64_decode_reg(Rm) << 16) |
                                 common_arm64_arith_option_get_data(Option) |
                                 (common_arm64_decode_reg(Rn) << 5) | common_arm64_decode_reg(Rd));
}

void common_arm64_encode_arithmetic_carry_inst(arm64_emitter_t *e, uint32_t op, bool flags,
                                               ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
   bool b64Bit = common_arm64_is_64bit(Rd);

   common_arm64_write32(e, (b64Bit << 31) | (op << 30) | (flags << 29) | (0xD0 << 21) |
                                 (common_arm64_decode_reg(Rm) << 16) |
                                 (common_arm64_decode_reg(Rn) << 5) | common_arm64_decode_reg(Rd));
}

void common_arm64_encode_cond_compare_imm_inst(arm64_emitter_t *e, uint32_t op, ARM64Reg Rn,
                                               uint32_t imm, uint32_t nzcv, CCFlags cond)
{
   bool b64Bit = common_arm64_is_64bit(Rn);

   if (!(!(imm & ~0x1F)))
      arm64_assert_failed("!(imm & ~0x1F)", __LINE__, ARM64_FUNCTION, "too large immediate: %u",
                          imm);
   if (!(!(nzcv & ~0xF)))
      arm64_assert_failed("!(nzcv & ~0xF)", __LINE__, ARM64_FUNCTION, "Flags out of range: %u",
                          nzcv);

   common_arm64_write32(e, (b64Bit << 31) | (op << 30) | (1 << 29) | (0xD2 << 21) | (imm << 16) |
                                 (cond << 12) | (1 << 11) | (common_arm64_decode_reg(Rn) << 5) |
                                 nzcv);
}

void common_arm64_encode_cond_compare_reg_inst(arm64_emitter_t *e, uint32_t op, ARM64Reg Rn,
                                               ARM64Reg Rm, uint32_t nzcv, CCFlags cond)
{
   bool b64Bit = common_arm64_is_64bit(Rm);

   if (!(!(nzcv & ~0xF)))
      arm64_assert_failed("!(nzcv & ~0xF)", __LINE__, ARM64_FUNCTION, "Flags out of range: %u",
                          nzcv);

   common_arm64_write32(e, (b64Bit << 31) | (op << 30) | (1 << 29) | (0xD2 << 21) |
                                 (common_arm64_decode_reg(Rm) << 16) | (cond << 12) |
                                 (common_arm64_decode_reg(Rn) << 5) | nzcv);
}

void common_arm64_encode_cond_select_inst(arm64_emitter_t *e, uint32_t instenc, ARM64Reg Rd,
                                          ARM64Reg Rn, ARM64Reg Rm, CCFlags cond)
{
   bool b64Bit = common_arm64_is_64bit(Rd);

   common_arm64_write32(e, (b64Bit << 31) | (CondSelectEnc[instenc][0] << 30) | (0xD4 << 21) |
                                 (common_arm64_decode_reg(Rm) << 16) | (cond << 12) |
                                 (CondSelectEnc[instenc][1] << 10) |
                                 (common_arm64_decode_reg(Rn) << 5) | common_arm64_decode_reg(Rd));
}

void common_arm64_encode_data1_src_inst(arm64_emitter_t *e, uint32_t instenc, ARM64Reg Rd,
                                        ARM64Reg Rn)
{
   bool b64Bit = common_arm64_is_64bit(Rd);

   common_arm64_write32(e, (b64Bit << 31) | (0x2D6 << 21) | (Data1SrcEnc[instenc][0] << 16) |
                                 (Data1SrcEnc[instenc][1] << 10) |
                                 (common_arm64_decode_reg(Rn) << 5) | common_arm64_decode_reg(Rd));
}

void common_arm64_encode_data2_src_inst(arm64_emitter_t *e, uint32_t instenc, ARM64Reg Rd,
                                        ARM64Reg Rn, ARM64Reg Rm)
{
   bool b64Bit = common_arm64_is_64bit(Rd);

   common_arm64_write32(e, (b64Bit << 31) | (0x0D6 << 21) | (common_arm64_decode_reg(Rm) << 16) |
                                 (Data2SrcEnc[instenc] << 10) | (common_arm64_decode_reg(Rn) << 5) |
                                 common_arm64_decode_reg(Rd));
}

void common_arm64_encode_data3_src_inst(arm64_emitter_t *e, uint32_t instenc, ARM64Reg Rd,
                                        ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra)
{
   bool b64Bit = common_arm64_is_64bit(Rd);

   common_arm64_write32(e, (b64Bit << 31) | (0xD8 << 21) | (Data3SrcEnc[instenc][0] << 21) |
                                 (common_arm64_decode_reg(Rm) << 16) |
                                 (Data3SrcEnc[instenc][1] << 15) |
                                 (common_arm64_decode_reg(Ra) << 10) |
                                 (common_arm64_decode_reg(Rn) << 5) | common_arm64_decode_reg(Rd));
}

void common_arm64_encode_logical_inst(arm64_emitter_t *e, uint32_t instenc, ARM64Reg Rd,
                                      ARM64Reg Rn, ARM64Reg Rm, arm64_arith_option_t Shift)
{
   bool b64Bit = common_arm64_is_64bit(Rd);

   common_arm64_write32(e, (b64Bit << 31) | (LogicalEnc[instenc][0] << 29) | (0x5 << 25) |
                                 (LogicalEnc[instenc][1] << 21) |
                                 common_arm64_arith_option_get_data(Shift) |
                                 (common_arm64_decode_reg(Rm) << 16) |
                                 (common_arm64_decode_reg(Rn) << 5) | common_arm64_decode_reg(Rd));
}

void common_arm64_encode_load_register_inst(arm64_emitter_t *e, uint32_t bitop, ARM64Reg Rt,
                                            uint32_t imm)
{
   bool b64Bit = common_arm64_is_64bit(Rt);
   bool bVec = common_arm64_is_vector(Rt);

   if (!(!(imm & 0xFFFFF)))
      arm64_assert_failed("!(imm & 0xFFFFF)", __LINE__, ARM64_FUNCTION, "offset too large %u", imm);

   if (b64Bit && bitop != 0x2) /* LDRSW(0x2) uses 64bit reg, doesn't have 64bit bit set */
      bitop |= 0x1;
   common_arm64_write32(e, (bitop << 30) | (bVec << 26) | (0x18 << 24) | (imm << 5) |
                                 common_arm64_decode_reg(Rt));
}

void common_arm64_encode_load_store_exc_inst(arm64_emitter_t *e, uint32_t instenc, ARM64Reg Rs,
                                             ARM64Reg Rt2, ARM64Reg Rn, ARM64Reg Rt)
{
   common_arm64_write32(
         e, (LoadStoreExcEnc[instenc][0] << 30) | (0x8 << 24) |
                  (LoadStoreExcEnc[instenc][1] << 23) | (LoadStoreExcEnc[instenc][2] << 22) |
                  (LoadStoreExcEnc[instenc][3] << 21) | (common_arm64_decode_reg(Rs) << 16) |
                  (LoadStoreExcEnc[instenc][4] << 15) | (common_arm64_decode_reg(Rt2) << 10) |
                  (common_arm64_decode_reg(Rn) << 5) | common_arm64_decode_reg(Rt));
}

void common_arm64_encode_load_store_paired_inst(arm64_emitter_t *e, uint32_t op, ARM64Reg Rt,
                                                ARM64Reg Rt2, ARM64Reg Rn, uint32_t imm)
{
   uint32_t opc;
   bool b64Bit = common_arm64_is_64bit(Rt);
   bool b128Bit = common_arm64_is_quad(Rt);
   bool bVec = common_arm64_is_vector(Rt);

   if (b128Bit)
   {
      if (!((imm & 0xf) == 0))
         arm64_assert_failed("(imm & 0xf) == 0", __LINE__, ARM64_FUNCTION,
                             "128-bit load/store must use aligned offset: %u", imm);
      imm >>= 4;
   }
   else if (b64Bit)
   {
      if (!((imm & 0x7) == 0))
         arm64_assert_failed("(imm & 0x7) == 0", __LINE__, ARM64_FUNCTION,
                             "64-bit load/store must use aligned offset: %u", imm);
      imm >>= 3;
   }
   else
   {
      if (!((imm & 0x3) == 0))
         arm64_assert_failed("(imm & 0x3) == 0", __LINE__, ARM64_FUNCTION,
                             "32-bit load/store must use aligned offset: %u", imm);
      imm >>= 2;
   }

   if (!((imm & ~0xF) == 0))
      arm64_assert_failed("(imm & ~0xF) == 0", __LINE__, ARM64_FUNCTION, "offset too large %u",
                          imm);

   opc = 0;
   if (b128Bit)
      opc = 2;
   else if (b64Bit && bVec)
      opc = 1;
   else if (b64Bit && !bVec)
      opc = 2;

   common_arm64_write32(e, (opc << 30) | (bVec << 26) | (op << 22) | (imm << 15) |
                                 (common_arm64_decode_reg(Rt2) << 10) |
                                 (common_arm64_decode_reg(Rn) << 5) | common_arm64_decode_reg(Rt));
}

void common_arm64_encode_load_store_indexed_inst2(arm64_emitter_t *e, uint32_t op, uint32_t op2,
                                                  ARM64Reg Rt, ARM64Reg Rn, int32_t imm)
{
   bool b64Bit = common_arm64_is_64bit(Rt);
   bool bVec = common_arm64_is_vector(Rt);

   uint32_t offset = imm & 0x1FF;

   if (!(!(imm < -256 || imm > 255)))
      arm64_assert_failed("!(imm < -256 || imm > 255)", __LINE__, ARM64_FUNCTION,
                          "offset too large %d", imm);

   common_arm64_write32(e, (b64Bit << 30) | (op << 22) | (bVec << 26) | (offset << 12) |
                                 (op2 << 10) | (common_arm64_decode_reg(Rn) << 5) |
                                 common_arm64_decode_reg(Rt));
}

void common_arm64_encode_load_store_indexed_inst1(arm64_emitter_t *e, uint32_t op, ARM64Reg Rt,
                                                  ARM64Reg Rn, int32_t imm, uint8_t size)
{
   bool b64Bit = common_arm64_is_64bit(Rt);
   bool bVec = common_arm64_is_vector(Rt);

   if (size == 64)
   {
      if (!((imm & 0x7) == 0))
         arm64_assert_failed("(imm & 0x7) == 0", __LINE__, ARM64_FUNCTION,
                             "64-bit load/store must use aligned offset: %d", imm);
      imm >>= 3;
   }
   else if (size == 32)
   {
      if (!((imm & 0x3) == 0))
         arm64_assert_failed("(imm & 0x3) == 0", __LINE__, ARM64_FUNCTION,
                             "32-bit load/store must use aligned offset: %d", imm);
      imm >>= 2;
   }
   else if (size == 16)
   {
      if (!((imm & 0x1) == 0))
         arm64_assert_failed("(imm & 0x1) == 0", __LINE__, ARM64_FUNCTION,
                             "16-bit load/store must use aligned offset: %d", imm);
      imm >>= 1;
   }

   if (!(imm >= 0))
      arm64_assert_failed("imm >= 0", __LINE__, ARM64_FUNCTION,
                          "(IndexType::Unsigned): offset must be positive %d", imm);
   if (!(!(imm & ~0xFFF)))
      arm64_assert_failed("!(imm & ~0xFFF)", __LINE__, ARM64_FUNCTION,
                          "(IndexType::Unsigned): offset too large %d", imm);

   common_arm64_write32(e, (b64Bit << 30) | (op << 22) | (bVec << 26) | (imm << 10) |
                                 (common_arm64_decode_reg(Rn) << 5) | common_arm64_decode_reg(Rt));
}

void common_arm64_encode_mov_wide_inst(arm64_emitter_t *e, uint32_t op, ARM64Reg Rd, uint32_t imm,
                                       arm64_shift_amount_t pos)
{
   bool b64Bit = common_arm64_is_64bit(Rd);

   if (!(!(imm & ~0xFFFF)))
      arm64_assert_failed("!(imm & ~0xFFFF)", __LINE__, ARM64_FUNCTION,
                          "immediate out of range: %u", imm);

   common_arm64_write32(e, (b64Bit << 31) | (op << 29) | (0x25 << 23) | (((uint32_t)(pos)) << 21) |
                                 (imm << 5) | common_arm64_decode_reg(Rd));
}

void common_arm64_encode_bitfield_mov_inst(arm64_emitter_t *e, uint32_t op, ARM64Reg Rd,
                                           ARM64Reg Rn, uint32_t immr, uint32_t imms)
{
   bool b64Bit = common_arm64_is_64bit(Rd);

   common_arm64_write32(e, (b64Bit << 31) | (op << 29) | (0x26 << 23) | (b64Bit << 22) |
                                 (immr << 16) | (imms << 10) | (common_arm64_decode_reg(Rn) << 5) |
                                 common_arm64_decode_reg(Rd));
}

void common_arm64_encode_load_store_register_offset(arm64_emitter_t *e, uint32_t size, uint32_t opc,
                                                    ARM64Reg Rt, ARM64Reg Rn,
                                                    arm64_arith_option_t Rm)
{
   const int decoded_Rm = common_arm64_decode_reg(common_arm64_arith_option_get_reg(Rm));

   common_arm64_write32(e, (size << 30) | (opc << 22) | (0x1C1 << 21) | (decoded_Rm << 16) |
                                 common_arm64_arith_option_get_data(Rm) | (1 << 11) |
                                 (common_arm64_decode_reg(Rn) << 5) | common_arm64_decode_reg(Rt));
}

void common_arm64_encode_add_sub_imm_inst(arm64_emitter_t *e, uint32_t op, bool flags,
                                          uint32_t shift, uint32_t imm, ARM64Reg Rn, ARM64Reg Rd)
{
   bool b64Bit = common_arm64_is_64bit(Rd);

   if (!(!(imm & ~0xFFF)))
      arm64_assert_failed("!(imm & ~0xFFF)", __LINE__, ARM64_FUNCTION, "immediate too large: %u",
                          imm);

   common_arm64_write32(e, (b64Bit << 31) | (op << 30) | (flags << 29) | (0x11 << 24) |
                                 (shift << 22) | (imm << 10) | (common_arm64_decode_reg(Rn) << 5) |
                                 common_arm64_decode_reg(Rd));
}

void common_arm64_encode_logical_imm_inst(arm64_emitter_t *e, uint32_t op, ARM64Reg Rd, ARM64Reg Rn,
                                          arm64_logical_imm_t imm)
{
   bool b64Bit;
   ARM64_ASSERT(imm.valid, "Invalid logical immediate");

   /* Sometimes Rd is fixed to SP, but can still be 32bit or 64bit. */
   /* Use Rn to determine bitness here. */
   b64Bit = common_arm64_is_64bit(Rn);

   ARM64_ASSERT(b64Bit || !imm.n, "64-bit logical immediate does not fit in 32-bit register");

   common_arm64_write32(e, (b64Bit << 31) | (op << 29) | (0x24 << 23) | (imm.n << 22) |
                                 (imm.r << 16) | (imm.s << 10) |
                                 (common_arm64_decode_reg(Rn) << 5) | common_arm64_decode_reg(Rd));
}

void common_arm64_encode_load_store_pair(arm64_emitter_t *e, uint32_t op, uint32_t load,
                                         arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rt2,
                                         ARM64Reg Rn, int32_t imm)
{
   bool b64Bit = common_arm64_is_64bit(Rt);
   uint32_t type_encode = 0;

   switch (type)
   {
      case ARM64_INDEX_SIGNED:
         type_encode = 0x2;
         break;
      case ARM64_INDEX_POST:
         type_encode = 0x1;
         break;
      case ARM64_INDEX_PRE:
         type_encode = 0x3;
         break;
      case ARM64_INDEX_UNSIGNED:
         ARM64_ASSERT(false, "IndexType::Unsigned is not supported!");
         break;
   }

   if (b64Bit)
   {
      op |= 0x2;
      if (!((imm & 0x7) == 0))
         arm64_assert_failed("(imm & 0x7) == 0", __LINE__, ARM64_FUNCTION,
                             "64-bit load/store must use aligned offset: %d", imm);
      imm >>= 3;
   }
   else
   {
      if (!((imm & 0x3) == 0))
         arm64_assert_failed("(imm & 0x3) == 0", __LINE__, ARM64_FUNCTION,
                             "32-bit load/store must use aligned offset: %d", imm);
      imm >>= 2;
   }

   if (!(imm >= -64 && imm < 64))
      arm64_assert_failed("imm >= -64 && imm < 64", __LINE__, ARM64_FUNCTION,
                          "imm too large for load/store pair! %d", imm);

   common_arm64_write32(e, (op << 30) | (0x5 << 27) | (type_encode << 23) | (load << 22) |
                                 ((imm & 0x7F) << 15) | (common_arm64_decode_reg(Rt2) << 10) |
                                 (common_arm64_decode_reg(Rn) << 5) | common_arm64_decode_reg(Rt));
}
void common_arm64_encode_address_inst(arm64_emitter_t *e, uint32_t op, ARM64Reg Rd, int32_t imm)
{
   common_arm64_write32(e, (op << 31) | ((imm & 0x3) << 29) | (0x10 << 24) |
                                 ((imm & 0x1FFFFC) << 3) | common_arm64_decode_reg(Rd));
}

void common_arm64_encode_load_store_unscaled(arm64_emitter_t *e, uint32_t size, uint32_t op,
                                             ARM64Reg Rt, ARM64Reg Rn, int32_t imm)
{
   if (!(!(imm < -256 || imm > 255)))
      arm64_assert_failed("!(imm < -256 || imm > 255)", __LINE__, ARM64_FUNCTION,
                          "offset too large: %d", imm);

   common_arm64_write32(e, (size << 30) | (0x7 << 27) | (op << 22) | ((imm & 0x1FF) << 12) |
                                 (common_arm64_decode_reg(Rn) << 5) | common_arm64_decode_reg(Rt));
}

static bool IsInRangeImm19(int64_t distance)
{
   return (distance >= -0x40000 && distance <= 0x3FFFF);
}

static bool IsInRangeImm14(int64_t distance)
{
   return (distance >= -0x2000 && distance <= 0x1FFF);
}

static bool IsInRangeImm26(int64_t distance)
{
   return (distance >= -0x2000000 && distance <= 0x1FFFFFF);
}

static uint32_t MaskImm19(int64_t distance)
{
   return distance & 0x7FFFF;
}

static uint32_t MaskImm14(int64_t distance)
{
   return distance & 0x3FFF;
}

static uint32_t MaskImm26(int64_t distance)
{
   return distance & 0x3FFFFFF;
}

/* arm64_fixup_branch_t branching */
void common_arm64_set_jump_target(arm64_emitter_t *e, arm64_fixup_branch_t branch)
{
   int64_t distance;
   uint32_t inst;
   bool Not;
   if (!branch.ptr)
      return;

   Not = false;
   inst = 0;
   distance = (int64_t)(e->code - branch.ptr);
   distance >>= 2;

   switch (branch.type)
   {
      case ARM64_FIXUP_CBNZ:
         Not = true;
         /* fallthrough */
      case ARM64_FIXUP_CBZ:
      {
         bool b64Bit;
         if (!(IsInRangeImm19(distance)))
            arm64_assert_failed("IsInRangeImm19(distance)", __LINE__, ARM64_FUNCTION,
                                "Branch type %d: Received too large distance: %" PRId64,
                                ((int)(branch.type)), (int64_t)distance);
         b64Bit = common_arm64_is_64bit(branch.reg);
         inst = (b64Bit << 31) | (0x1A << 25) | (Not << 24) | (MaskImm19(distance) << 5) |
                common_arm64_decode_reg(branch.reg);
      }
      break;
      case ARM64_FIXUP_BCONDITIONAL:
         if (!(IsInRangeImm19(distance)))
            arm64_assert_failed("IsInRangeImm19(distance)", __LINE__, ARM64_FUNCTION,
                                "Branch type %d: Received too large distance: %" PRId64,
                                ((int)(branch.type)), (int64_t)distance);
         inst = (0x2A << 25) | (MaskImm19(distance) << 5) | branch.cond;
         break;
      case ARM64_FIXUP_TBNZ:
         Not = true;
         /* fallthrough */
      case ARM64_FIXUP_TBZ:
      {
         if (!(IsInRangeImm14(distance)))
            arm64_assert_failed("IsInRangeImm14(distance)", __LINE__, ARM64_FUNCTION,
                                "Branch type %d: Received too large distance: %" PRId64,
                                ((int)(branch.type)), (int64_t)distance);
         inst = ((branch.bit & 0x20) << 26) | (0x1B << 25) | (Not << 24) |
                ((branch.bit & 0x1F) << 19) | (MaskImm14(distance) << 5) |
                common_arm64_decode_reg(branch.reg);
      }
      break;
      case ARM64_FIXUP_B:
         if (!(IsInRangeImm26(distance)))
            arm64_assert_failed("IsInRangeImm26(distance)", __LINE__, ARM64_FUNCTION,
                                "Branch type %d: Received too large distance: %" PRId64,
                                ((int)(branch.type)), (int64_t)distance);
         inst = (0x5 << 26) | MaskImm26(distance);
         break;
      case ARM64_FIXUP_BL:
         if (!(IsInRangeImm26(distance)))
            arm64_assert_failed("IsInRangeImm26(distance)", __LINE__, ARM64_FUNCTION,
                                "Branch type %d: Received too large distance: %" PRId64,
                                ((int)(branch.type)), (int64_t)distance);
         inst = (0x25 << 26) | MaskImm26(distance);
         break;
   }

   memcpy(branch.ptr + e->writable_region_diff, &inst, sizeof(inst));
}

arm64_fixup_branch_t common_arm64_write_fixup_branch(arm64_emitter_t *e)
{
   arm64_fixup_branch_t branch = {0};
   branch.ptr = e->code;
   common_arm64_brk(e, 0);

   /* If we couldn't write the full jump instruction, indicate that in the returned
    * arm64_fixup_branch_t by */
   /* setting the branch's address to null. This will prevent a later SetJumpTarget() from writing
    * to */
   /* invalid memory. */
   if (e->write_failed)
      branch.ptr = NULL;

   return branch;
}

arm64_fixup_branch_t common_arm64_cbz(arm64_emitter_t *e, ARM64Reg Rt)
{
   arm64_fixup_branch_t branch = common_arm64_write_fixup_branch(e);
   branch.type = ARM64_FIXUP_CBZ;
   branch.reg = Rt;
   return branch;
}
arm64_fixup_branch_t common_arm64_cbnz(arm64_emitter_t *e, ARM64Reg Rt)
{
   arm64_fixup_branch_t branch = common_arm64_write_fixup_branch(e);
   branch.type = ARM64_FIXUP_CBNZ;
   branch.reg = Rt;
   return branch;
}
arm64_fixup_branch_t common_arm64_b_cc(arm64_emitter_t *e, CCFlags cond)
{
   arm64_fixup_branch_t branch = common_arm64_write_fixup_branch(e);
   branch.type = ARM64_FIXUP_BCONDITIONAL;
   branch.cond = cond;
   return branch;
}
arm64_fixup_branch_t common_arm64_tbz(arm64_emitter_t *e, ARM64Reg Rt, uint8_t bit)
{
   arm64_fixup_branch_t branch = common_arm64_write_fixup_branch(e);
   branch.type = ARM64_FIXUP_TBZ;
   branch.reg = Rt;
   branch.bit = bit;
   return branch;
}
arm64_fixup_branch_t common_arm64_tbnz(arm64_emitter_t *e, ARM64Reg Rt, uint8_t bit)
{
   arm64_fixup_branch_t branch = common_arm64_write_fixup_branch(e);
   branch.type = ARM64_FIXUP_TBNZ;
   branch.reg = Rt;
   branch.bit = bit;
   return branch;
}
arm64_fixup_branch_t common_arm64_b(arm64_emitter_t *e)
{
   arm64_fixup_branch_t branch = common_arm64_write_fixup_branch(e);
   branch.type = ARM64_FIXUP_B;
   return branch;
}
arm64_fixup_branch_t common_arm64_bl(arm64_emitter_t *e)
{
   arm64_fixup_branch_t branch = common_arm64_write_fixup_branch(e);
   branch.type = ARM64_FIXUP_BL;
   return branch;
}

/* Conditional Branch */
void common_arm64_b_cc_to(arm64_emitter_t *e, CCFlags cond, const void *ptr)
{
   int64_t distance = (int64_t)ptr - (int64_t)e->code;

   distance >>= 2;

   if (!(IsInRangeImm19(distance)))
      arm64_assert_failed("IsInRangeImm19(distance)", __LINE__, ARM64_FUNCTION,
                          "Received too large distance: %p->%p (dist %" PRId64 " %#" PRIx64 ")",
                          ((const void *)(e->code)), ((const void *)(ptr)), (int64_t)distance,
                          (uint64_t)(uint64_t)distance);
   common_arm64_write32(e, (0x54 << 24) | (MaskImm19(distance) << 5) | cond);
}

void common_arm64_quick_call_function(arm64_emitter_t *e, ARM64Reg scratchreg, const void *func)
{
   int64_t distance = (int64_t)func - (int64_t)e->code;
   distance >>= 2; /* Can only branch to opcode-aligned (4) addresses */
   if (!IsInRangeImm26(distance))
   {
      common_arm64_movi2r(e, scratchreg, (uintptr_t)func);
      common_arm64_blr(e, scratchreg);
   }
   else
   {
      common_arm64_bl_to(e, func);
   }
}

/* System */
void common_arm64_msr_imm(arm64_emitter_t *e, arm64_pstate_field_t field, uint8_t imm)
{
   uint32_t op1 = 0, op2 = 0;
   switch (field)
   {
      case ARM64_PSTATE_SPSEL:
         op1 = 0;
         op2 = 5;
         break;
      case ARM64_PSTATE_DAIFSET:
         op1 = 3;
         op2 = 6;
         break;
      case ARM64_PSTATE_DAIFCLR:
         op1 = 3;
         op2 = 7;
         break;
      default:
         ARM64_ASSERT(false, "Invalid PStateField to do a imm move to");
         break;
   }
   common_arm64_encode_system_inst(e, 0, op1, 4, imm, op2, ARM64_REG_WSP);
}

static void GetSystemReg(arm64_pstate_field_t field, int *o0, int *op1, int *CRn, int *CRm,
                         int *op2)
{
   switch (field)
   {
      case ARM64_PSTATE_NZCV:
         *o0 = 3;
         *op1 = 3;
         *CRn = 4;
         *CRm = 2;
         *op2 = 0;
         break;
      case ARM64_PSTATE_FPCR:
         *o0 = 3;
         *op1 = 3;
         *CRn = 4;
         *CRm = 4;
         *op2 = 0;
         break;
      case ARM64_PSTATE_FPSR:
         *o0 = 3;
         *op1 = 3;
         *CRn = 4;
         *CRm = 4;
         *op2 = 1;
         break;
      case ARM64_PSTATE_PMCR_EL0:
         *o0 = 3;
         *op1 = 3;
         *CRn = 9;
         *CRm = 6;
         *op2 = 0;
         break;
      case ARM64_PSTATE_PMCCNTR_EL0:
         *o0 = 3;
         *op1 = 3;
         *CRn = 9;
         *CRm = 7;
         *op2 = 0;
         break;
      default:
         ARM64_ASSERT(false, "Invalid PStateField to do a register move from/to");
         break;
   }
}

void common_arm64_msr(arm64_emitter_t *e, arm64_pstate_field_t field, ARM64Reg Rt)
{
   int o0 = 0, op1 = 0, CRn = 0, CRm = 0, op2 = 0;
   ARM64_ASSERT(common_arm64_is_64bit(Rt), "MSR: Rt must be 64-bit");
   GetSystemReg(field, &o0, &op1, &CRn, &CRm, &op2);
   common_arm64_encode_system_inst(e, o0, op1, CRn, CRm, op2, Rt);
}

void common_arm64_mrs(arm64_emitter_t *e, ARM64Reg Rt, arm64_pstate_field_t field)
{
   int o0 = 0, op1 = 0, CRn = 0, CRm = 0, op2 = 0;
   ARM64_ASSERT(common_arm64_is_64bit(Rt), "MRS: Rt must be 64-bit");
   GetSystemReg(field, &o0, &op1, &CRn, &CRm, &op2);
   common_arm64_encode_system_inst(e, o0 | 4, op1, CRn, CRm, op2, Rt);
}

void common_arm64_cntvct(arm64_emitter_t *e, ARM64Reg Rt)
{
   ARM64_ASSERT(common_arm64_is_64bit(Rt), "CNTVCT: Rt must be 64-bit");

   /* MRS <Xt>, CNTVCT_EL0 ; Read CNTVCT_EL0 into Xt */
   common_arm64_encode_system_inst(e, 3 | 4, 3, 0xe, 0, 2, Rt);
}

/* Add/Subtract (extended register) */
void common_arm64_add(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
   common_arm64_add_opt(e, Rd, Rn, Rm, common_arm64_arith_option_shift(Rd, ARM64_SHIFT_LSL, 0));
}

void common_arm64_adds(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
   common_arm64_encode_arithmetic_inst(e, 0, true, Rd, Rn, Rm,
                                       common_arm64_arith_option_shift(Rd, ARM64_SHIFT_LSL, 0));
}

void common_arm64_sub(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
   common_arm64_sub_opt(e, Rd, Rn, Rm, common_arm64_arith_option_shift(Rd, ARM64_SHIFT_LSL, 0));
}

void common_arm64_subs(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
   common_arm64_encode_arithmetic_inst(e, 1, true, Rd, Rn, Rm,
                                       common_arm64_arith_option_shift(Rd, ARM64_SHIFT_LSL, 0));
}

void common_arm64_cmn(arm64_emitter_t *e, ARM64Reg Rn, ARM64Reg Rm)
{
   common_arm64_cmn_opt(e, Rn, Rm, common_arm64_arith_option_shift(Rn, ARM64_SHIFT_LSL, 0));
}

void common_arm64_cmn_opt(arm64_emitter_t *e, ARM64Reg Rn, ARM64Reg Rm, arm64_arith_option_t Option)
{
   common_arm64_encode_arithmetic_inst(
         e, 0, true, common_arm64_is_64bit(Rn) ? ARM64_REG_ZR : ARM64_REG_WZR, Rn, Rm, Option);
}

void common_arm64_cmp(arm64_emitter_t *e, ARM64Reg Rn, ARM64Reg Rm)
{
   common_arm64_cmp_opt(e, Rn, Rm, common_arm64_arith_option_shift(Rn, ARM64_SHIFT_LSL, 0));
}

void common_arm64_cmp_opt(arm64_emitter_t *e, ARM64Reg Rn, ARM64Reg Rm, arm64_arith_option_t Option)
{
   common_arm64_encode_arithmetic_inst(
         e, 1, true, common_arm64_is_64bit(Rn) ? ARM64_REG_ZR : ARM64_REG_WZR, Rn, Rm, Option);
}

void common_arm64_mov_opt(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rm, arm64_arith_option_t Shift)
{
   common_arm64_orr_opt(e, Rd, common_arm64_is_64bit(Rd) ? ARM64_REG_ZR : ARM64_REG_WZR, Rm, Shift);
}

void common_arm64_mov(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rm)
{
   if (common_arm64_is_gpr(Rd) && common_arm64_is_gpr(Rm))
      common_arm64_orr_opt(e, Rd, common_arm64_is_64bit(Rd) ? ARM64_REG_ZR : ARM64_REG_WZR, Rm,
                           common_arm64_arith_option_shift(Rm, ARM64_SHIFT_LSL, 0));
   else
      ARM64_ASSERT(false, "Non-GPRs not supported in MOV");
}
void common_arm64_mvn(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rm)
{
   common_arm64_orn_opt(e, Rd, common_arm64_is_64bit(Rd) ? ARM64_REG_ZR : ARM64_REG_WZR, Rm,
                        common_arm64_arith_option_shift(Rm, ARM64_SHIFT_LSL, 0));
}
void common_arm64_lsl(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rm, int shift)
{
   int bits = common_arm64_is_64bit(Rd) ? 64 : 32;
   common_arm64_ubfm(e, Rd, Rm, (bits - shift) & (bits - 1), bits - shift - 1);
}
void common_arm64_lsr(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rm, int shift)
{
   int bits = common_arm64_is_64bit(Rd) ? 64 : 32;
   common_arm64_ubfm(e, Rd, Rm, shift, bits - 1);
}
void common_arm64_asr(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rm, int shift)
{
   int bits = common_arm64_is_64bit(Rd) ? 64 : 32;
   common_arm64_sbfm(e, Rd, Rm, shift, bits - 1);
}
void common_arm64_ror(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rm, int shift)
{
   common_arm64_extr(e, Rd, Rm, Rm, shift);
}

void common_arm64_tst_imm(arm64_emitter_t *e, ARM64Reg Rn, arm64_logical_imm_t imm)
{
   common_arm64_encode_logical_imm_inst(
         e, 3, common_arm64_is_64bit(Rn) ? ARM64_REG_ZR : ARM64_REG_WZR, Rn, imm);
}

void common_arm64_cmp_imm(arm64_emitter_t *e, ARM64Reg Rn, uint32_t imm, bool shift)
{
   common_arm64_encode_add_sub_imm_inst(e, 1, true, shift, imm, Rn,
                                        common_arm64_is_64bit(Rn) ? ARM64_REG_SP : ARM64_REG_WSP);
}
void common_arm64_cmn_imm(arm64_emitter_t *e, ARM64Reg Rn, uint32_t imm, bool shift)
{
   common_arm64_encode_add_sub_imm_inst(e, 0, true, shift, imm, Rn,
                                        common_arm64_is_64bit(Rn) ? ARM64_REG_SP : ARM64_REG_WSP);
}

void common_arm64_bfi(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint32_t lsb, uint32_t width)
{
   uint32_t size = common_arm64_is_64bit(Rn) ? 64 : 32;
   if (!(lsb < size && width >= 1 && width <= size - lsb))
      arm64_assert_failed(
            "lsb < size && width >= 1 && width <= size - lsb", __LINE__, ARM64_FUNCTION,
            "lsb %u and width %u is greater than the register size %u!", lsb, width, size);
   common_arm64_bfm(e, Rd, Rn, (size - lsb) % size, width - 1);
}
void common_arm64_bfxil(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint32_t lsb, uint32_t width)
{
   uint32_t size = common_arm64_is_64bit(Rn) ? 64 : 32;
   if (!(lsb < size && width >= 1 && width <= size - lsb))
      arm64_assert_failed(
            "lsb < size && width >= 1 && width <= size - lsb", __LINE__, ARM64_FUNCTION,
            "lsb %u and width %u is greater than the register size %u!", lsb, width, size);
   common_arm64_bfm(e, Rd, Rn, lsb, lsb + width - 1);
}
void common_arm64_ubfiz(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint32_t lsb, uint32_t width)
{
   uint32_t size = common_arm64_is_64bit(Rn) ? 64 : 32;
   if (!(lsb < size && width >= 1 && width <= size - lsb))
      arm64_assert_failed(
            "lsb < size && width >= 1 && width <= size - lsb", __LINE__, ARM64_FUNCTION,
            "lsb %u and width %u is greater than the register size %u!", lsb, width, size);
   common_arm64_ubfm(e, Rd, Rn, (size - lsb) % size, width - 1);
}
void common_arm64_extr(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, uint32_t shift)
{
   bool sf = common_arm64_is_64bit(Rd);
   bool N = sf;

   common_arm64_write32(e, (sf << 31) | (0x27 << 23) | (N << 22) |
                                 (common_arm64_decode_reg(Rm) << 16) | (shift << 10) |
                                 (common_arm64_decode_reg(Rm) << 5) | common_arm64_decode_reg(Rd));
}
void common_arm64_sxtw(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn)
{
   ARM64_ASSERT(common_arm64_is_64bit(Rd), "64bit register required as destination");
   common_arm64_sbfm(e, Rd, Rn, 0, 31);
}

void common_arm64_stxr(arm64_emitter_t *e, ARM64Reg Rs, ARM64Reg Rt, ARM64Reg Rn)
{
   common_arm64_encode_load_store_exc_inst(e, 12 + common_arm64_is_64bit(Rt), Rs, ARM64_REG_SP, Rt,
                                           Rn);
}
void common_arm64_stlxr(arm64_emitter_t *e, ARM64Reg Rs, ARM64Reg Rt, ARM64Reg Rn)
{
   common_arm64_encode_load_store_exc_inst(e, 14 + common_arm64_is_64bit(Rt), Rs, ARM64_REG_SP, Rt,
                                           Rn);
}
void common_arm64_stxp(arm64_emitter_t *e, ARM64Reg Rs, ARM64Reg Rt, ARM64Reg Rt2, ARM64Reg Rn)
{
   common_arm64_encode_load_store_exc_inst(e, 16 + common_arm64_is_64bit(Rt), Rs, Rt2, Rt, Rn);
}
void common_arm64_stlxp(arm64_emitter_t *e, ARM64Reg Rs, ARM64Reg Rt, ARM64Reg Rt2, ARM64Reg Rn)
{
   common_arm64_encode_load_store_exc_inst(e, 18 + common_arm64_is_64bit(Rt), Rs, Rt2, Rt, Rn);
}
void common_arm64_ldxr(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rn)
{
   common_arm64_encode_load_store_exc_inst(e, 20 + common_arm64_is_64bit(Rt), ARM64_REG_SP,
                                           ARM64_REG_SP, Rt, Rn);
}
void common_arm64_ldaxr(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rn)
{
   common_arm64_encode_load_store_exc_inst(e, 22 + common_arm64_is_64bit(Rt), ARM64_REG_SP,
                                           ARM64_REG_SP, Rt, Rn);
}
void common_arm64_ldxp(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rt2, ARM64Reg Rn)
{
   common_arm64_encode_load_store_exc_inst(e, 24 + common_arm64_is_64bit(Rt), ARM64_REG_SP, Rt2, Rt,
                                           Rn);
}
void common_arm64_ldaxp(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rt2, ARM64Reg Rn)
{
   common_arm64_encode_load_store_exc_inst(e, 26 + common_arm64_is_64bit(Rt), ARM64_REG_SP, Rt2, Rt,
                                           Rn);
}
void common_arm64_stlr(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rn)
{
   common_arm64_encode_load_store_exc_inst(e, 28 + common_arm64_is_64bit(Rt), ARM64_REG_SP,
                                           ARM64_REG_SP, Rt, Rn);
}
void common_arm64_ldar(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rn)
{
   common_arm64_encode_load_store_exc_inst(e, 30 + common_arm64_is_64bit(Rt), ARM64_REG_SP,
                                           ARM64_REG_SP, Rt, Rn);
}

/* Load/Store register (immediate post-indexed) */
/* XXX: Most of these support vectors */
void common_arm64_strb(arm64_emitter_t *e, arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rn,
                       int32_t imm)
{
   if (type == ARM64_INDEX_UNSIGNED)
      common_arm64_encode_load_store_indexed_inst1(e, 0x0E4, Rt, Rn, imm, 8);
   else
      common_arm64_encode_load_store_indexed_inst2(e, 0x0E0, type == ARM64_INDEX_POST ? 1 : 3, Rt,
                                                   Rn, imm);
}
void common_arm64_ldrb(arm64_emitter_t *e, arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rn,
                       int32_t imm)
{
   if (type == ARM64_INDEX_UNSIGNED)
      common_arm64_encode_load_store_indexed_inst1(e, 0x0E5, Rt, Rn, imm, 8);
   else
      common_arm64_encode_load_store_indexed_inst2(e, 0x0E1, type == ARM64_INDEX_POST ? 1 : 3, Rt,
                                                   Rn, imm);
}
void common_arm64_ldrsb(arm64_emitter_t *e, arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rn,
                        int32_t imm)
{
   if (type == ARM64_INDEX_UNSIGNED)
      common_arm64_encode_load_store_indexed_inst1(e, common_arm64_is_64bit(Rt) ? 0x0E6 : 0x0E7, Rt,
                                                   Rn, imm, 8);
   else
      common_arm64_encode_load_store_indexed_inst2(e, common_arm64_is_64bit(Rt) ? 0x0E2 : 0x0E3,
                                                   type == ARM64_INDEX_POST ? 1 : 3, Rt, Rn, imm);
}
void common_arm64_strh(arm64_emitter_t *e, arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rn,
                       int32_t imm)
{
   if (type == ARM64_INDEX_UNSIGNED)
      common_arm64_encode_load_store_indexed_inst1(e, 0x1E4, Rt, Rn, imm, 16);
   else
      common_arm64_encode_load_store_indexed_inst2(e, 0x1E0, type == ARM64_INDEX_POST ? 1 : 3, Rt,
                                                   Rn, imm);
}
void common_arm64_ldrh(arm64_emitter_t *e, arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rn,
                       int32_t imm)
{
   if (type == ARM64_INDEX_UNSIGNED)
      common_arm64_encode_load_store_indexed_inst1(e, 0x1E5, Rt, Rn, imm, 16);
   else
      common_arm64_encode_load_store_indexed_inst2(e, 0x1E1, type == ARM64_INDEX_POST ? 1 : 3, Rt,
                                                   Rn, imm);
}
void common_arm64_ldrsh(arm64_emitter_t *e, arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rn,
                        int32_t imm)
{
   if (type == ARM64_INDEX_UNSIGNED)
      common_arm64_encode_load_store_indexed_inst1(e, common_arm64_is_64bit(Rt) ? 0x1E6 : 0x1E7, Rt,
                                                   Rn, imm, 16);
   else
      common_arm64_encode_load_store_indexed_inst2(e, common_arm64_is_64bit(Rt) ? 0x1E2 : 0x1E3,
                                                   type == ARM64_INDEX_POST ? 1 : 3, Rt, Rn, imm);
}
void common_arm64_str(arm64_emitter_t *e, arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rn,
                      int32_t imm)
{
   if (type == ARM64_INDEX_UNSIGNED)
      common_arm64_encode_load_store_indexed_inst1(e, common_arm64_is_64bit(Rt) ? 0x3E4 : 0x2E4, Rt,
                                                   Rn, imm, common_arm64_is_64bit(Rt) ? 64 : 32);
   else
      common_arm64_encode_load_store_indexed_inst2(e, common_arm64_is_64bit(Rt) ? 0x3E0 : 0x2E0,
                                                   type == ARM64_INDEX_POST ? 1 : 3, Rt, Rn, imm);
}
void common_arm64_ldr(arm64_emitter_t *e, arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rn,
                      int32_t imm)
{
   if (type == ARM64_INDEX_UNSIGNED)
      common_arm64_encode_load_store_indexed_inst1(e, common_arm64_is_64bit(Rt) ? 0x3E5 : 0x2E5, Rt,
                                                   Rn, imm, common_arm64_is_64bit(Rt) ? 64 : 32);
   else
      common_arm64_encode_load_store_indexed_inst2(e, common_arm64_is_64bit(Rt) ? 0x3E1 : 0x2E1,
                                                   type == ARM64_INDEX_POST ? 1 : 3, Rt, Rn, imm);
}
void common_arm64_ldrsw(arm64_emitter_t *e, arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rn,
                        int32_t imm)
{
   if (type == ARM64_INDEX_UNSIGNED)
      common_arm64_encode_load_store_indexed_inst1(e, 0x2E6, Rt, Rn, imm, 32);
   else
      common_arm64_encode_load_store_indexed_inst2(e, 0x2E2, type == ARM64_INDEX_POST ? 1 : 3, Rt,
                                                   Rn, imm);
}

void common_arm64_ldrsb_reg(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rn, arm64_arith_option_t Rm)
{
   bool b64Bit = common_arm64_is_64bit(Rt);
   common_arm64_encode_load_store_register_offset(e, 0, 3 - b64Bit, Rt, Rn, Rm);
}
void common_arm64_ldrsh_reg(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rn, arm64_arith_option_t Rm)
{
   bool b64Bit = common_arm64_is_64bit(Rt);
   common_arm64_encode_load_store_register_offset(e, 1, 3 - b64Bit, Rt, Rn, Rm);
}
void common_arm64_str_reg(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rn, arm64_arith_option_t Rm)
{
   bool b64Bit = common_arm64_is_64bit(Rt);
   common_arm64_encode_load_store_register_offset(e, 2 + b64Bit, 0, Rt, Rn, Rm);
}
void common_arm64_ldr_reg(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rn, arm64_arith_option_t Rm)
{
   bool b64Bit = common_arm64_is_64bit(Rt);
   common_arm64_encode_load_store_register_offset(e, 2 + b64Bit, 1, Rt, Rn, Rm);
}

void common_arm64_ldursb(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rn, int32_t imm)
{
   common_arm64_encode_load_store_unscaled(e, 0, common_arm64_is_64bit(Rt) ? 2 : 3, Rt, Rn, imm);
}
void common_arm64_ldursh(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rn, int32_t imm)
{
   common_arm64_encode_load_store_unscaled(e, 1, common_arm64_is_64bit(Rt) ? 2 : 3, Rt, Rn, imm);
}
void common_arm64_stur(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rn, int32_t imm)
{
   common_arm64_encode_load_store_unscaled(e, common_arm64_is_64bit(Rt) ? 3 : 2, 0, Rt, Rn, imm);
}
void common_arm64_ldur(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rn, int32_t imm)
{
   common_arm64_encode_load_store_unscaled(e, common_arm64_is_64bit(Rt) ? 3 : 2, 1, Rt, Rn, imm);
}
void common_arm64_ldursw(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rn, int32_t imm)
{
   ARM64_ASSERT(!common_arm64_is_64bit(Rt), "Must have a 64bit destination register!");
   common_arm64_encode_load_store_unscaled(e, 2, 2, Rt, Rn, imm);
}

bool common_arm64_movi2r2(arm64_emitter_t *e, ARM64Reg Rd, uint64_t imm1, uint64_t imm2)
{
   bool element;
   int size2;
   int size1;
   /* TODO: Also optimize for performance, not just for code size. */
   uint8_t *start_pointer = e->code;

   common_arm64_movi2r(e, Rd, imm1);
   size1 = common_arm64_get_code_ptr(e) - start_pointer;

   e->code = start_pointer;

   common_arm64_movi2r(e, Rd, imm2);
   size2 = common_arm64_get_code_ptr(e) - start_pointer;

   e->code = start_pointer;

   element = size1 > size2;

   common_arm64_movi2r(e, Rd, element ? imm2 : imm1);

   return element;
}

/* Float Emitter */
void common_arm64_fp_emit_load_store_immediate(arm64_emitter_t *e, uint8_t size, uint32_t opc,
                                               arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rn,
                                               int32_t imm)
{
   uint32_t encoded_size = 0;
   uint32_t encoded_imm = 0;

   if (size == 8)
      encoded_size = 0;
   else if (size == 16)
      encoded_size = 1;
   else if (size == 32)
      encoded_size = 2;
   else if (size == 64)
      encoded_size = 3;
   else if (size == 128)
      encoded_size = 0;

   if (type == ARM64_INDEX_UNSIGNED)
   {
      if (!(imm >= 0))
         arm64_assert_failed("imm >= 0", __LINE__, ARM64_FUNCTION,
                             "(IndexType::Unsigned) immediate offset must be positive! (%d)", imm);
      if (size == 16)
      {
         if (!((imm & 0x1) == 0))
            arm64_assert_failed("(imm & 0x1) == 0", __LINE__, ARM64_FUNCTION,
                                "16-bit load/store must use aligned offset: %d", imm);
         imm >>= 1;
      }
      else if (size == 32)
      {
         if (!((imm & 0x3) == 0))
            arm64_assert_failed("(imm & 0x3) == 0", __LINE__, ARM64_FUNCTION,
                                "32-bit load/store must use aligned offset: %d", imm);
         imm >>= 2;
      }
      else if (size == 64)
      {
         if (!((imm & 0x7) == 0))
            arm64_assert_failed("(imm & 0x7) == 0", __LINE__, ARM64_FUNCTION,
                                "64-bit load/store must use aligned offset: %d", imm);
         imm >>= 3;
      }
      else if (size == 128)
      {
         if (!((imm & 0xf) == 0))
            arm64_assert_failed("(imm & 0xf) == 0", __LINE__, ARM64_FUNCTION,
                                "128-bit load/store must use aligned offset: %d", imm);
         imm >>= 4;
      }
      if (!(imm <= 0xFFF))
         arm64_assert_failed("imm <= 0xFFF", __LINE__, ARM64_FUNCTION,
                             "Immediate value is too big: %d", imm);
      encoded_imm = (imm & 0xFFF);
   }
   else
   {
      if (!(!(imm < -256 || imm > 255)))
         arm64_assert_failed("!(imm < -256 || imm > 255)", __LINE__, ARM64_FUNCTION,
                             "immediate offset must be within range of -256 to 256! %d", imm);
      encoded_imm = (imm & 0x1FF) << 2;
      if (type == ARM64_INDEX_POST)
         encoded_imm |= 1;
      else
         encoded_imm |= 3;
   }

   common_arm64_write32(e, (encoded_size << 30) | (0xF << 26) |
                                 (type == ARM64_INDEX_UNSIGNED ? (1 << 24) : 0) |
                                 (size == 128 ? (1 << 23) : 0) | (opc << 22) | (encoded_imm << 10) |
                                 (common_arm64_decode_reg(Rn) << 5) | common_arm64_decode_reg(Rt));
}

void common_arm64_fp_emit_scalar2_source(arm64_emitter_t *e, bool M, bool S, uint32_t type,
                                         uint32_t opcode, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
   ARM64_ASSERT(!common_arm64_is_quad(Rd), "Only double and single registers are supported!");

   common_arm64_write32(e, (M << 31) | (S << 29) | (0xF1 << 21) | (type << 22) |
                                 (common_arm64_decode_reg(Rm) << 16) | (opcode << 12) | (1 << 11) |
                                 (common_arm64_decode_reg(Rn) << 5) | common_arm64_decode_reg(Rd));
}

void common_arm64_fp_emit_scalar_three_same(arm64_emitter_t *e, bool U, uint32_t size,
                                            uint32_t opcode, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
   ARM64_ASSERT(!common_arm64_is_quad(Rd), "Only double and single registers are supported!");

   common_arm64_write32(e, (1 << 30) | (U << 29) | (0xF1 << 21) | (size << 22) |
                                 (common_arm64_decode_reg(Rm) << 16) | (opcode << 11) | (1 << 10) |
                                 (common_arm64_decode_reg(Rn) << 5) | common_arm64_decode_reg(Rd));
}

void common_arm64_fp_emit_three_same(arm64_emitter_t *e, bool U, uint32_t size, uint32_t opcode,
                                     ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
   bool quad;
   ARM64_ASSERT(!common_arm64_is_single(Rd), "Singles are not supported!");
   quad = common_arm64_is_quad(Rd);

   common_arm64_write32(e, (quad << 30) | (U << 29) | (0x71 << 21) | (size << 22) |
                                 (common_arm64_decode_reg(Rm) << 16) | (opcode << 11) | (1 << 10) |
                                 (common_arm64_decode_reg(Rn) << 5) | common_arm64_decode_reg(Rd));
}

void common_arm64_fp_emit2_reg_misc(arm64_emitter_t *e, bool Q, bool U, uint32_t size,
                                    uint32_t opcode, ARM64Reg Rd, ARM64Reg Rn)
{
   ARM64_ASSERT(!common_arm64_is_single(Rd), "Singles are not supported!");

   common_arm64_write32(e, (Q << 30) | (U << 29) | (0x71 << 21) | (size << 22) | (opcode << 12) |
                                 (1 << 11) | (common_arm64_decode_reg(Rn) << 5) |
                                 common_arm64_decode_reg(Rd));
}

void common_arm64_fp_emit_load_store_single_structure(arm64_emitter_t *e, bool L, bool R,
                                                      uint32_t opcode, bool S, uint32_t size,
                                                      ARM64Reg Rt, ARM64Reg Rn)
{
   bool quad;
   ARM64_ASSERT(!common_arm64_is_single(Rt), "Singles are not supported!");
   quad = common_arm64_is_quad(Rt);

   common_arm64_write32(e, (quad << 30) | (0xD << 24) | (L << 22) | (R << 21) | (opcode << 13) |
                                 (S << 12) | (size << 10) | (common_arm64_decode_reg(Rn) << 5) |
                                 common_arm64_decode_reg(Rt));
}

void common_arm64_fp_emit_load_store_single_structure_post(arm64_emitter_t *e, bool L, bool R,
                                                           uint32_t opcode, bool S, uint32_t size,
                                                           ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm)
{
   bool quad;
   ARM64_ASSERT(!common_arm64_is_single(Rt), "Singles are not supported!");
   quad = common_arm64_is_quad(Rt);

   common_arm64_write32(e, (quad << 30) | (0x1B << 23) | (L << 22) | (R << 21) |
                                 (common_arm64_decode_reg(Rm) << 16) | (opcode << 13) | (S << 12) |
                                 (size << 10) | (common_arm64_decode_reg(Rn) << 5) |
                                 common_arm64_decode_reg(Rt));
}

void common_arm64_fp_emit1_source(arm64_emitter_t *e, bool M, bool S, uint32_t type,
                                  uint32_t opcode, ARM64Reg Rd, ARM64Reg Rn)
{
   ARM64_ASSERT(!common_arm64_is_quad(Rd), "Vector is not supported!");

   common_arm64_write32(e, (M << 31) | (S << 29) | (0xF1 << 21) | (type << 22) | (opcode << 15) |
                                 (1 << 14) | (common_arm64_decode_reg(Rn) << 5) |
                                 common_arm64_decode_reg(Rd));
}

void common_arm64_fp_emit_conversion(arm64_emitter_t *e, bool sf, bool S, uint32_t type,
                                     uint32_t rmode, uint32_t opcode, ARM64Reg Rd, ARM64Reg Rn)
{
   ARM64_ASSERT(Rn <= ARM64_REG_SP, "Only GPRs are supported as source!");

   common_arm64_write32(e, (sf << 31) | (S << 29) | (0xF1 << 21) | (type << 22) | (rmode << 19) |
                                 (opcode << 16) | (common_arm64_decode_reg(Rn) << 5) |
                                 common_arm64_decode_reg(Rd));
}

void common_arm64_fp_emit_convert_scalar_to_int(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn,
                                                arm64_rounding_mode_t round, bool sign)
{
   ARM64_DEBUG_ASSERT(common_arm64_is_scalar(Rn), "fcvts: Rn must be floating point");
   if (common_arm64_is_gpr(Rd))
   {
      /* Use the encoding that transfers the result to a GPR. */
      const bool sf = common_arm64_is_64bit(Rd);
      const int type = common_arm64_is_double(Rn) ? 1 : 0;
      int opcode = (sign ? 1 : 0);
      int rmode = 0;
      switch (round)
      {
         case ARM64_ROUND_A:
            rmode = 0;
            opcode |= 4;
            break;
         case ARM64_ROUND_P:
            rmode = 1;
            break;
         case ARM64_ROUND_M:
            rmode = 2;
            break;
         case ARM64_ROUND_Z:
            rmode = 3;
            break;
         case ARM64_ROUND_N:
            rmode = 0;
            break;
      }
      common_arm64_fp_emit_conversion2(e, sf, 0, true, type, rmode, opcode, 0, Rd, Rn);
   }
   else
   {
      /* Use the encoding (vector, single) that keeps the result in the fp register. */
      int sz = common_arm64_is_double(Rn);
      int opcode = 0;
      switch (round)
      {
         case ARM64_ROUND_A:
            opcode = 0x1C;
            break;
         case ARM64_ROUND_N:
            opcode = 0x1A;
            break;
         case ARM64_ROUND_M:
            opcode = 0x1B;
            break;
         case ARM64_ROUND_P:
            opcode = 0x1A;
            sz |= 2;
            break;
         case ARM64_ROUND_Z:
            opcode = 0x1B;
            sz |= 2;
            break;
      }
      common_arm64_write32(
            e, (0x5E << 24) | (sign << 29) | (sz << 22) | (1 << 21) | (opcode << 12) | (2 << 10) |
                     (common_arm64_decode_reg(Rn) << 5) | common_arm64_decode_reg(Rd));
   }
}

void common_arm64_fp_emit_compare(arm64_emitter_t *e, bool M, bool S, uint32_t op, uint32_t opcode2,
                                  ARM64Reg Rn, ARM64Reg Rm)
{
   bool is_double;
   ARM64_ASSERT(!common_arm64_is_quad(Rn), "Vector is not supported!");
   is_double = common_arm64_is_double(Rn);

   common_arm64_write32(e, (M << 31) | (S << 29) | (0xF1 << 21) | (is_double << 22) |
                                 (common_arm64_decode_reg(Rm) << 16) | (op << 14) | (1 << 13) |
                                 (common_arm64_decode_reg(Rn) << 5) | opcode2);
}

void common_arm64_fp_emit_cond_select(arm64_emitter_t *e, bool M, bool S, CCFlags cond, ARM64Reg Rd,
                                      ARM64Reg Rn, ARM64Reg Rm)
{
   bool is_double;
   ARM64_ASSERT(!common_arm64_is_quad(Rd), "Vector is not supported!");
   is_double = common_arm64_is_double(Rd);

   common_arm64_write32(e, (M << 31) | (S << 29) | (0xF1 << 21) | (is_double << 22) |
                                 (common_arm64_decode_reg(Rm) << 16) | (cond << 12) | (3 << 10) |
                                 (common_arm64_decode_reg(Rn) << 5) | common_arm64_decode_reg(Rd));
}

void common_arm64_fp_emit_permute(arm64_emitter_t *e, uint32_t size, uint32_t op, ARM64Reg Rd,
                                  ARM64Reg Rn, ARM64Reg Rm)
{
   uint32_t encoded_size;
   bool quad;
   ARM64_ASSERT(!common_arm64_is_single(Rd), "Singles are not supported!");

   quad = common_arm64_is_quad(Rd);

   encoded_size = 0;
   if (size == 16)
      encoded_size = 1;
   else if (size == 32)
      encoded_size = 2;
   else if (size == 64)
      encoded_size = 3;

   common_arm64_write32(e, (quad << 30) | (7 << 25) | (encoded_size << 22) |
                                 (common_arm64_decode_reg(Rm) << 16) | (op << 12) | (1 << 11) |
                                 (common_arm64_decode_reg(Rn) << 5) | common_arm64_decode_reg(Rd));
}

void common_arm64_fp_emit_extract(arm64_emitter_t *e, uint32_t imm4, uint32_t op, ARM64Reg Rd,
                                  ARM64Reg Rn, ARM64Reg Rm)
{
   bool quad;
   ARM64_ASSERT(!common_arm64_is_single(Rd), "Singles are not supported!");

   quad = common_arm64_is_quad(Rd);

   common_arm64_write32(e, (quad << 30) | (23 << 25) | (op << 22) |
                                 (common_arm64_decode_reg(Rm) << 16) | (imm4 << 11) |
                                 (common_arm64_decode_reg(Rn) << 5) | common_arm64_decode_reg(Rd));
}

void common_arm64_fp_emit_scalar_imm(arm64_emitter_t *e, bool M, bool S, uint32_t type,
                                     uint32_t imm5, ARM64Reg Rd, uint32_t imm8)
{
   bool is_double;
   ARM64_ASSERT(!common_arm64_is_quad(Rd), "Vector is not supported!");

   is_double = !common_arm64_is_single(Rd);

   common_arm64_write32(e, (M << 31) | (S << 29) | (0xF1 << 21) | (is_double << 22) | (type << 22) |
                                 (imm8 << 13) | (1 << 12) | (imm5 << 5) |
                                 common_arm64_decode_reg(Rd));
}

void common_arm64_fp_emit_shift_imm(arm64_emitter_t *e, bool Q, bool U, uint32_t imm,
                                    uint32_t opcode, ARM64Reg Rd, ARM64Reg Rn)
{
   ARM64_ASSERT((imm & 0x78) != 0, "Can't have zero immh");

   common_arm64_write32(e, (Q << 30) | (U << 29) | (0xF << 24) | (imm << 16) | (opcode << 11) |
                                 (1 << 10) | (common_arm64_decode_reg(Rn) << 5) |
                                 common_arm64_decode_reg(Rd));
}

void common_arm64_fp_emit_load_store_multiple_structure(arm64_emitter_t *e, uint32_t size, bool L,
                                                        uint32_t opcode, ARM64Reg Rt, ARM64Reg Rn)
{
   bool quad = common_arm64_is_quad(Rt);
   uint32_t encoded_size = 0;

   if (size == 16)
      encoded_size = 1;
   else if (size == 32)
      encoded_size = 2;
   else if (size == 64)
      encoded_size = 3;

   common_arm64_write32(e, (quad << 30) | (3 << 26) | (L << 22) | (opcode << 12) |
                                 (encoded_size << 10) | (common_arm64_decode_reg(Rn) << 5) |
                                 common_arm64_decode_reg(Rt));
}

void common_arm64_fp_emit_load_store_multiple_structure_post(arm64_emitter_t *e, uint32_t size,
                                                             bool L, uint32_t opcode, ARM64Reg Rt,
                                                             ARM64Reg Rn, ARM64Reg Rm)
{
   bool quad = common_arm64_is_quad(Rt);
   uint32_t encoded_size = 0;

   if (size == 16)
      encoded_size = 1;
   else if (size == 32)
      encoded_size = 2;
   else if (size == 64)
      encoded_size = 3;

   common_arm64_write32(e, (quad << 30) | (0x19 << 23) | (L << 22) |
                                 (common_arm64_decode_reg(Rm) << 16) | (opcode << 12) |
                                 (encoded_size << 10) | (common_arm64_decode_reg(Rn) << 5) |
                                 common_arm64_decode_reg(Rt));
}

void common_arm64_fp_emit_scalar1_source(arm64_emitter_t *e, bool M, bool S, uint32_t type,
                                         uint32_t opcode, ARM64Reg Rd, ARM64Reg Rn)
{
   ARM64_ASSERT(!common_arm64_is_quad(Rd), "Vector is not supported!");

   common_arm64_write32(e, (M << 31) | (S << 29) | (0xF1 << 21) | (type << 22) | (opcode << 15) |
                                 (1 << 14) | (common_arm64_decode_reg(Rn) << 5) |
                                 common_arm64_decode_reg(Rd));
}

void common_arm64_fp_emit_vectorx_element(arm64_emitter_t *e, bool U, uint32_t size, bool L,
                                          uint32_t opcode, bool H, ARM64Reg Rd, ARM64Reg Rn,
                                          ARM64Reg Rm)
{
   bool quad = common_arm64_is_quad(Rd);

   common_arm64_write32(e, (quad << 30) | (U << 29) | (0xF << 24) | (size << 22) | (L << 21) |
                                 (common_arm64_decode_reg(Rm) << 16) | (opcode << 12) | (H << 11) |
                                 (common_arm64_decode_reg(Rn) << 5) | common_arm64_decode_reg(Rd));
}

void common_arm64_fp_emit_load_store_unscaled(arm64_emitter_t *e, uint32_t size, uint32_t op,
                                              ARM64Reg Rt, ARM64Reg Rn, int32_t imm)
{
   if (!(!(imm < -256 || imm > 255)))
      arm64_assert_failed("!(imm < -256 || imm > 255)", __LINE__, ARM64_FUNCTION,
                          "received too large offset: %d", imm);

   common_arm64_write32(e, (size << 30) | (0xF << 26) | (op << 22) | ((imm & 0x1FF) << 12) |
                                 (common_arm64_decode_reg(Rn) << 5) | common_arm64_decode_reg(Rt));
}

void common_arm64_fp_encode_load_store_pair(arm64_emitter_t *e, uint32_t size, bool load,
                                            arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rt2,
                                            ARM64Reg Rn, int32_t imm)
{
   uint32_t type_encode = 0;
   uint32_t opc = 0;

   switch (type)
   {
      case ARM64_INDEX_SIGNED:
         type_encode = 0x2;
         break;
      case ARM64_INDEX_POST:
         type_encode = 0x1;
         break;
      case ARM64_INDEX_PRE:
         type_encode = 0x3;
         break;
      case ARM64_INDEX_UNSIGNED:
         ARM64_ASSERT(false, "IndexType::Unsigned is unsupported!");
         break;
   }

   if (size == 128)
   {
      if (!(!(imm & 0xF)))
         arm64_assert_failed("!(imm & 0xF)", __LINE__, ARM64_FUNCTION,
                             "Invalid offset %#x! (size %u)", (unsigned)imm, size);
      opc = 2;
      imm >>= 4;
   }
   else if (size == 64)
   {
      if (!(!(imm & 0x7)))
         arm64_assert_failed("!(imm & 0x7)", __LINE__, ARM64_FUNCTION,
                             "Invalid offset %#x! (size %u)", (unsigned)imm, size);
      opc = 1;
      imm >>= 3;
   }
   else if (size == 32)
   {
      if (!(!(imm & 0x3)))
         arm64_assert_failed("!(imm & 0x3)", __LINE__, ARM64_FUNCTION,
                             "Invalid offset %#x! (size %u)", (unsigned)imm, size);
      opc = 0;
      imm >>= 2;
   }

   if (!(imm >= -64 && imm < 64))
      arm64_assert_failed("imm >= -64 && imm < 64", __LINE__, ARM64_FUNCTION,
                          "imm too large for load/store pair! %d", imm);

   common_arm64_write32(e, (opc << 30) | (0xB << 26) | (type_encode << 23) | (load << 22) |
                                 ((imm & 0x7F) << 15) | (common_arm64_decode_reg(Rt2) << 10) |
                                 (common_arm64_decode_reg(Rn) << 5) | common_arm64_decode_reg(Rt));
}

void common_arm64_fp_encode_load_store_register_offset(arm64_emitter_t *e, uint32_t size, bool load,
                                                       ARM64Reg Rt, ARM64Reg Rn,
                                                       arm64_arith_option_t Rm)
{
   int decoded_Rm;
   uint32_t encoded_op;
   uint32_t encoded_size;
   ARM64_ASSERT(common_arm64_arith_option_is_extended(Rm), "Must contain an extended reg as Rm!");

   encoded_size = 0;
   encoded_op = 0;

   if (size == 8)
   {
      encoded_size = 0;
      encoded_op = 0;
   }
   else if (size == 16)
   {
      encoded_size = 1;
      encoded_op = 0;
   }
   else if (size == 32)
   {
      encoded_size = 2;
      encoded_op = 0;
   }
   else if (size == 64)
   {
      encoded_size = 3;
      encoded_op = 0;
   }
   else if (size == 128)
   {
      encoded_size = 0;
      encoded_op = 2;
   }

   if (load)
      encoded_op |= 1;

   decoded_Rm = common_arm64_decode_reg(common_arm64_arith_option_get_reg(Rm));

   common_arm64_write32(e, (encoded_size << 30) | (encoded_op << 22) | (0x1E1 << 21) |
                                 (decoded_Rm << 16) | common_arm64_arith_option_get_data(Rm) |
                                 (1 << 11) | (common_arm64_decode_reg(Rn) << 5) |
                                 common_arm64_decode_reg(Rt));
}

void common_arm64_fp_encode_mod_imm(arm64_emitter_t *e, bool Q, uint8_t op, uint8_t cmode,
                                    uint8_t o2, ARM64Reg Rd, uint8_t abcdefgh)
{
   common_arm64_write32(e, (Q << 30) | (op << 29) | (0xF << 24) | (((abcdefgh >> 5) & 7) << 16) |
                                 (cmode << 12) | (o2 << 11) | (1 << 10) | ((abcdefgh & 0x1F) << 5) |
                                 common_arm64_decode_reg(Rd));
}

/* Loadstore unscaled */
void common_arm64_fp_ldur(arm64_emitter_t *e, uint8_t size, ARM64Reg Rt, ARM64Reg Rn, int32_t imm)
{
   uint32_t encoded_size = 0;
   uint32_t encoded_op = 0;

   if (size == 8)
   {
      encoded_size = 0;
      encoded_op = 1;
   }
   else if (size == 16)
   {
      encoded_size = 1;
      encoded_op = 1;
   }
   else if (size == 32)
   {
      encoded_size = 2;
      encoded_op = 1;
   }
   else if (size == 64)
   {
      encoded_size = 3;
      encoded_op = 1;
   }
   else if (size == 128)
   {
      encoded_size = 0;
      encoded_op = 3;
   }

   common_arm64_fp_emit_load_store_unscaled(e, encoded_size, encoded_op, Rt, Rn, imm);
}
void common_arm64_fp_stur(arm64_emitter_t *e, uint8_t size, ARM64Reg Rt, ARM64Reg Rn, int32_t imm)
{
   uint32_t encoded_size = 0;
   uint32_t encoded_op = 0;

   if (size == 8)
   {
      encoded_size = 0;
      encoded_op = 0;
   }
   else if (size == 16)
   {
      encoded_size = 1;
      encoded_op = 0;
   }
   else if (size == 32)
   {
      encoded_size = 2;
      encoded_op = 0;
   }
   else if (size == 64)
   {
      encoded_size = 3;
      encoded_op = 0;
   }
   else if (size == 128)
   {
      encoded_size = 0;
      encoded_op = 2;
   }

   common_arm64_fp_emit_load_store_unscaled(e, encoded_size, encoded_op, Rt, Rn, imm);
}

/* Loadstore single structure */
void common_arm64_fp_ld1_lane(arm64_emitter_t *e, uint8_t size, ARM64Reg Rt, uint8_t index,
                              ARM64Reg Rn)
{
   bool S = 0;
   uint32_t opcode = 0;
   uint32_t encoded_size = 0;
   ARM64Reg encoded_reg = ARM64_REG_INVALID_REG;

   if (size == 8)
   {
      S = (index & 4) != 0;
      opcode = 0;
      encoded_size = index & 3;
      if (index & 8)
         encoded_reg = common_arm64_encode_reg_to_quad(Rt);
      else
         encoded_reg = common_arm64_encode_reg_to_double(Rt);
   }
   else if (size == 16)
   {
      S = (index & 2) != 0;
      opcode = 2;
      encoded_size = (index & 1) << 1;
      if (index & 4)
         encoded_reg = common_arm64_encode_reg_to_quad(Rt);
      else
         encoded_reg = common_arm64_encode_reg_to_double(Rt);
   }
   else if (size == 32)
   {
      S = (index & 1) != 0;
      opcode = 4;
      encoded_size = 0;
      if (index & 2)
         encoded_reg = common_arm64_encode_reg_to_quad(Rt);
      else
         encoded_reg = common_arm64_encode_reg_to_double(Rt);
   }
   else if (size == 64)
   {
      S = 0;
      opcode = 4;
      encoded_size = 1;
      if (index == 1)
         encoded_reg = common_arm64_encode_reg_to_quad(Rt);
      else
         encoded_reg = common_arm64_encode_reg_to_double(Rt);
   }

   common_arm64_fp_emit_load_store_single_structure(e, 1, 0, opcode, S, encoded_size, encoded_reg,
                                                    Rn);
}

void common_arm64_fp_ld1_lane_post(arm64_emitter_t *e, uint8_t size, ARM64Reg Rt, uint8_t index,
                                   ARM64Reg Rn, ARM64Reg Rm)
{
   bool S = 0;
   uint32_t opcode = 0;
   uint32_t encoded_size = 0;
   ARM64Reg encoded_reg = ARM64_REG_INVALID_REG;

   if (size == 8)
   {
      S = (index & 4) != 0;
      opcode = 0;
      encoded_size = index & 3;
      if (index & 8)
         encoded_reg = common_arm64_encode_reg_to_quad(Rt);
      else
         encoded_reg = common_arm64_encode_reg_to_double(Rt);
   }
   else if (size == 16)
   {
      S = (index & 2) != 0;
      opcode = 2;
      encoded_size = (index & 1) << 1;
      if (index & 4)
         encoded_reg = common_arm64_encode_reg_to_quad(Rt);
      else
         encoded_reg = common_arm64_encode_reg_to_double(Rt);
   }
   else if (size == 32)
   {
      S = (index & 1) != 0;
      opcode = 4;
      encoded_size = 0;
      if (index & 2)
         encoded_reg = common_arm64_encode_reg_to_quad(Rt);
      else
         encoded_reg = common_arm64_encode_reg_to_double(Rt);
   }
   else if (size == 64)
   {
      S = 0;
      opcode = 4;
      encoded_size = 1;
      if (index == 1)
         encoded_reg = common_arm64_encode_reg_to_quad(Rt);
      else
         encoded_reg = common_arm64_encode_reg_to_double(Rt);
   }

   common_arm64_fp_emit_load_store_single_structure_post(e, 1, 0, opcode, S, encoded_size,
                                                         encoded_reg, Rn, Rm);
}

void common_arm64_fp_st1_lane(arm64_emitter_t *e, uint8_t size, ARM64Reg Rt, uint8_t index,
                              ARM64Reg Rn)
{
   bool S = 0;
   uint32_t opcode = 0;
   uint32_t encoded_size = 0;
   ARM64Reg encoded_reg = ARM64_REG_INVALID_REG;

   if (size == 8)
   {
      S = (index & 4) != 0;
      opcode = 0;
      encoded_size = index & 3;
      if (index & 8)
         encoded_reg = common_arm64_encode_reg_to_quad(Rt);
      else
         encoded_reg = common_arm64_encode_reg_to_double(Rt);
   }
   else if (size == 16)
   {
      S = (index & 2) != 0;
      opcode = 2;
      encoded_size = (index & 1) << 1;
      if (index & 4)
         encoded_reg = common_arm64_encode_reg_to_quad(Rt);
      else
         encoded_reg = common_arm64_encode_reg_to_double(Rt);
   }
   else if (size == 32)
   {
      S = (index & 1) != 0;
      opcode = 4;
      encoded_size = 0;
      if (index & 2)
         encoded_reg = common_arm64_encode_reg_to_quad(Rt);
      else
         encoded_reg = common_arm64_encode_reg_to_double(Rt);
   }
   else if (size == 64)
   {
      S = 0;
      opcode = 4;
      encoded_size = 1;
      if (index == 1)
         encoded_reg = common_arm64_encode_reg_to_quad(Rt);
      else
         encoded_reg = common_arm64_encode_reg_to_double(Rt);
   }

   common_arm64_fp_emit_load_store_single_structure(e, 0, 0, opcode, S, encoded_size, encoded_reg,
                                                    Rn);
}

void common_arm64_fp_st1_lane_post(arm64_emitter_t *e, uint8_t size, ARM64Reg Rt, uint8_t index,
                                   ARM64Reg Rn, ARM64Reg Rm)
{
   bool S = 0;
   uint32_t opcode = 0;
   uint32_t encoded_size = 0;
   ARM64Reg encoded_reg = ARM64_REG_INVALID_REG;

   if (size == 8)
   {
      S = (index & 4) != 0;
      opcode = 0;
      encoded_size = index & 3;
      if (index & 8)
         encoded_reg = common_arm64_encode_reg_to_quad(Rt);
      else
         encoded_reg = common_arm64_encode_reg_to_double(Rt);
   }
   else if (size == 16)
   {
      S = (index & 2) != 0;
      opcode = 2;
      encoded_size = (index & 1) << 1;
      if (index & 4)
         encoded_reg = common_arm64_encode_reg_to_quad(Rt);
      else
         encoded_reg = common_arm64_encode_reg_to_double(Rt);
   }
   else if (size == 32)
   {
      S = (index & 1) != 0;
      opcode = 4;
      encoded_size = 0;
      if (index & 2)
         encoded_reg = common_arm64_encode_reg_to_quad(Rt);
      else
         encoded_reg = common_arm64_encode_reg_to_double(Rt);
   }
   else if (size == 64)
   {
      S = 0;
      opcode = 4;
      encoded_size = 1;
      if (index == 1)
         encoded_reg = common_arm64_encode_reg_to_quad(Rt);
      else
         encoded_reg = common_arm64_encode_reg_to_double(Rt);
   }

   common_arm64_fp_emit_load_store_single_structure_post(e, 0, 0, opcode, S, encoded_size,
                                                         encoded_reg, Rn, Rm);
}

/* Loadstore multiple structure */
void common_arm64_fp_ld1(arm64_emitter_t *e, uint8_t size, uint8_t count, ARM64Reg Rt, ARM64Reg Rn)
{
   uint32_t opcode;
   if (!(!(count == 0 || count > 4)))
      arm64_assert_failed("!(count == 0 || count > 4)", __LINE__, ARM64_FUNCTION,
                          "Must have a count of 1 to 4 registers! (%u)", (unsigned)count);
   opcode = 0;
   if (count == 1)
      opcode = 0x7;
   else if (count == 2)
      opcode = 0xA;
   else if (count == 3)
      opcode = 0x6;
   else if (count == 4)
      opcode = 0x2;
   common_arm64_fp_emit_load_store_multiple_structure(e, size, 1, opcode, Rt, Rn);
}
void common_arm64_fp_ld1_post(arm64_emitter_t *e, uint8_t size, uint8_t count,
                              arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm)
{
   uint32_t opcode;
   if (!(!(count == 0 || count > 4)))
      arm64_assert_failed("!(count == 0 || count > 4)", __LINE__, ARM64_FUNCTION,
                          "Must have a count of 1 to 4 registers! (%u)", (unsigned)count);
   ARM64_ASSERT(type == ARM64_INDEX_POST, "Only post indexing is supported!");

   opcode = 0;
   if (count == 1)
      opcode = 0x7;
   else if (count == 2)
      opcode = 0xA;
   else if (count == 3)
      opcode = 0x6;
   else if (count == 4)
      opcode = 0x2;
   common_arm64_fp_emit_load_store_multiple_structure_post(e, size, 1, opcode, Rt, Rn, Rm);
}
void common_arm64_fp_st1(arm64_emitter_t *e, uint8_t size, uint8_t count, ARM64Reg Rt, ARM64Reg Rn)
{
   uint32_t opcode;
   if (!(!(count == 0 || count > 4)))
      arm64_assert_failed("!(count == 0 || count > 4)", __LINE__, ARM64_FUNCTION,
                          "Must have a count of 1 to 4 registers! (%u)", (unsigned)count);
   opcode = 0;
   if (count == 1)
      opcode = 0x7;
   else if (count == 2)
      opcode = 0xA;
   else if (count == 3)
      opcode = 0x6;
   else if (count == 4)
      opcode = 0x2;
   common_arm64_fp_emit_load_store_multiple_structure(e, size, 0, opcode, Rt, Rn);
}
void common_arm64_fp_st1_post(arm64_emitter_t *e, uint8_t size, uint8_t count,
                              arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm)
{
   uint32_t opcode;
   if (!(!(count == 0 || count > 4)))
      arm64_assert_failed("!(count == 0 || count > 4)", __LINE__, ARM64_FUNCTION,
                          "Must have a count of 1 to 4 registers! (%u)", (unsigned)count);
   ARM64_ASSERT(type == ARM64_INDEX_POST, "Only post indexing is supported!");

   opcode = 0;
   if (count == 1)
      opcode = 0x7;
   else if (count == 2)
      opcode = 0xA;
   else if (count == 3)
      opcode = 0x6;
   else if (count == 4)
      opcode = 0x2;
   common_arm64_fp_emit_load_store_multiple_structure_post(e, size, 0, opcode, Rt, Rn, Rm);
}

/* Scalar - 1 Source */
void common_arm64_fp_fmov(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, bool top)
{
   if (common_arm64_is_scalar(Rd) && common_arm64_is_scalar(Rn))
   {
      common_arm64_fp_emit_scalar1_source(e, 0, 0, common_arm64_is_double(Rd), 0, Rd, Rn);
   }
   else if (common_arm64_is_gpr(Rd) != common_arm64_is_gpr(Rn))
   {
      const ARM64Reg gpr = common_arm64_is_gpr(Rn) ? Rn : Rd;
      const ARM64Reg fpr = common_arm64_is_gpr(Rn) ? Rd : Rn;

      const int sf = common_arm64_is_64bit(gpr) ? 1 : 0;
      const int type = common_arm64_is_64bit(gpr) ? (top ? 2 : 1) : 0;
      const int rmode = top ? 1 : 0;
      const int opcode = common_arm64_is_gpr(Rn) ? 7 : 6;

      ARM64_ASSERT(!top || common_arm64_is_quad(fpr), "FMOV: top can only be used with quads");

      /* TODO: Should this check be more lenient? Sometimes you do want to do things like */
      /* read the lower 32 bits of a double */
      ARM64_ASSERT((!common_arm64_is_64bit(gpr) && common_arm64_is_single(fpr)) ||
                         (common_arm64_is_64bit(gpr) && ((common_arm64_is_double(fpr) && !top) ||
                                                         (common_arm64_is_quad(fpr) && top))),
                   "FMOV: Mismatched sizes");

      common_arm64_write32(e, (sf << 31) | (0x1e << 24) | (type << 22) | (1 << 21) | (rmode << 19) |
                                    (opcode << 16) | (common_arm64_decode_reg(Rn) << 5) |
                                    common_arm64_decode_reg(Rd));
   }
   else
   {
      ARM64_ASSERT(0, "FMOV: Unsupported case");
   }
}

void common_arm64_fp_fabs(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit_scalar1_source(e, 0, 0, common_arm64_is_double(Rd), 1, Rd, Rn);
}
void common_arm64_fp_fneg(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit_scalar1_source(e, 0, 0, common_arm64_is_double(Rd), 2, Rd, Rn);
}
void common_arm64_fp_fsqrt(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit_scalar1_source(e, 0, 0, common_arm64_is_double(Rd), 3, Rd, Rn);
}
void common_arm64_fp_frinti(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit_scalar1_source(e, 0, 0, common_arm64_is_double(Rd), 15, Rd, Rn);
}

void common_arm64_fp_frecpe(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit_scalar2_reg_misc(e, 0, common_arm64_is_double(Rd) ? 3 : 2, 0x1D, Rd, Rn);
}
void common_arm64_fp_frsqrte(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit_scalar2_reg_misc(e, 1, common_arm64_is_double(Rd) ? 3 : 2, 0x1D, Rd, Rn);
}

/* Scalar - pairwise */
void common_arm64_fp_faddp(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit_scalar_pairwise(e, 1, common_arm64_is_double(Rd), 0xD, Rd, Rn);
}
void common_arm64_fp_fmaxp(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit_scalar_pairwise(e, 1, common_arm64_is_double(Rd), 0xF, Rd, Rn);
}
void common_arm64_fp_fminp(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit_scalar_pairwise(e, 1, common_arm64_is_double(Rd) ? 3 : 2, 0xF, Rd, Rn);
}
void common_arm64_fp_fmaxnmp(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit_scalar_pairwise(e, 1, common_arm64_is_double(Rd), 0xC, Rd, Rn);
}
void common_arm64_fp_fminnmp(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit_scalar_pairwise(e, 1, common_arm64_is_double(Rd) ? 3 : 2, 0xC, Rd, Rn);
}

/* Scalar - 2 Source */
void common_arm64_fp_add(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
   ARM64_ASSERT(common_arm64_is_double(Rd), "Only double registers are supported!");
   common_arm64_fp_emit_scalar_three_same(e, 0, 3, 0x10, Rd, Rn, Rm);
}
void common_arm64_fp_fadd(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
   common_arm64_fp_emit_scalar2_source(e, 0, 0, common_arm64_is_double(Rd), 2, Rd, Rn, Rm);
}
void common_arm64_fp_fmul(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
   common_arm64_fp_emit_scalar2_source(e, 0, 0, common_arm64_is_double(Rd), 0, Rd, Rn, Rm);
}
void common_arm64_fp_fsub(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
   common_arm64_fp_emit_scalar2_source(e, 0, 0, common_arm64_is_double(Rd), 3, Rd, Rn, Rm);
}
void common_arm64_fp_fdiv(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
   common_arm64_fp_emit_scalar2_source(e, 0, 0, common_arm64_is_double(Rd), 1, Rd, Rn, Rm);
}
void common_arm64_fp_fmax(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
   common_arm64_fp_emit_scalar2_source(e, 0, 0, common_arm64_is_double(Rd), 4, Rd, Rn, Rm);
}
void common_arm64_fp_fmin(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
   common_arm64_fp_emit_scalar2_source(e, 0, 0, common_arm64_is_double(Rd), 5, Rd, Rn, Rm);
}
void common_arm64_fp_fmaxnm(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
   common_arm64_fp_emit_scalar2_source(e, 0, 0, common_arm64_is_double(Rd), 6, Rd, Rn, Rm);
}
void common_arm64_fp_fminnm(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
   common_arm64_fp_emit_scalar2_source(e, 0, 0, common_arm64_is_double(Rd), 7, Rd, Rn, Rm);
}
void common_arm64_fp_fnmul(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
   common_arm64_fp_emit_scalar2_source(e, 0, 0, common_arm64_is_double(Rd), 8, Rd, Rn, Rm);
}

void common_arm64_fp_fmadd(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra)
{
   common_arm64_fp_emit_scalar3_source(e, common_arm64_is_double(Rd), Rd, Rn, Rm, Ra, 0);
}
void common_arm64_fp_fmsub(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra)
{
   common_arm64_fp_emit_scalar3_source(e, common_arm64_is_double(Rd), Rd, Rn, Rm, Ra, 1);
}
void common_arm64_fp_fnmadd(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra)
{
   common_arm64_fp_emit_scalar3_source(e, common_arm64_is_double(Rd), Rd, Rn, Rm, Ra, 2);
}
void common_arm64_fp_fnmsub(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra)
{
   common_arm64_fp_emit_scalar3_source(e, common_arm64_is_double(Rd), Rd, Rn, Rm, Ra, 3);
}

void common_arm64_fp_emit_scalar3_source(arm64_emitter_t *e, bool isDouble, ARM64Reg Rd,
                                         ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra, int opcode)
{
   int type = isDouble ? 1 : 0;
   int o1 = opcode >> 1;
   int o0 = opcode & 1;
   common_arm64_write32(e, (0x1F << 24) | (type << 22) | (o1 << 21) |
                                 (common_arm64_decode_reg(Rm) << 16) | (o0 << 15) |
                                 (common_arm64_decode_reg(Ra) << 10) |
                                 (common_arm64_decode_reg(Rn) << 5) | common_arm64_decode_reg(Rd));
}

void common_arm64_fp_dup_elem(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn,
                              uint8_t index)
{
   uint32_t imm5 = 0;

   if (size == 8)
   {
      imm5 = 1;
      imm5 |= index << 1;
   }
   else if (size == 16)
   {
      imm5 = 2;
      imm5 |= index << 2;
   }
   else if (size == 32)
   {
      imm5 = 4;
      imm5 |= index << 3;
   }
   else if (size == 64)
   {
      imm5 = 8;
      imm5 |= index << 4;
   }

   common_arm64_fp_emit_copy(e, common_arm64_is_quad(Rd), 0, imm5, 0, Rd, Rn);
}
void common_arm64_fp_fabs_v(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit2_reg_misc(e, common_arm64_is_quad(Rd), 0, 2 | (size >> 6), 0xF, Rd, Rn);
}
void common_arm64_fp_fcvtn(arm64_emitter_t *e, uint8_t dest_size, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit2_reg_misc(e, common_arm64_is_quad(Rd), 0, dest_size >> 5, 0x16, Rd, Rn);
}
void common_arm64_fp_fcvtzs(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit2_reg_misc(e, common_arm64_is_quad(Rd), 0, 2 | (size >> 6), 0x1B, Rd, Rn);
}
void common_arm64_fp_fcvtzu(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit2_reg_misc(e, common_arm64_is_quad(Rd), 1, 2 | (size >> 6), 0x1B, Rd, Rn);
}
void common_arm64_fp_fneg_v(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit2_reg_misc(e, common_arm64_is_quad(Rd), 1, 2 | (size >> 6), 0xF, Rd, Rn);
}
void common_arm64_fp_frecpe_v(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit2_reg_misc(e, common_arm64_is_quad(Rd), 0, 2 | (size >> 6), 0x1D, Rd, Rn);
}
void common_arm64_fp_frsqrte_v(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit2_reg_misc(e, common_arm64_is_quad(Rd), 1, 2 | (size >> 6), 0x1D, Rd, Rn);
}
void common_arm64_fp_not(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit2_reg_misc(e, common_arm64_is_quad(Rd), 1, 0, 5, Rd, Rn);
}
void common_arm64_fp_rev16(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit2_reg_misc(e, common_arm64_is_quad(Rd), 0, common_arm64_int_log2(size) - 3,
                                  1, Rd, Rn);
}
void common_arm64_fp_rev32(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit2_reg_misc(e, common_arm64_is_quad(Rd), 1, common_arm64_int_log2(size) - 3,
                                  0, Rd, Rn);
}
void common_arm64_fp_rev64(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit2_reg_misc(e, common_arm64_is_quad(Rd), 0, common_arm64_int_log2(size) - 3,
                                  0, Rd, Rn);
}
void common_arm64_fp_scvtf_v(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit2_reg_misc(e, common_arm64_is_quad(Rd), 0, size >> 6, 0x1D, Rd, Rn);
}
void common_arm64_fp_ucvtf_v(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit2_reg_misc(e, common_arm64_is_quad(Rd), 1, size >> 6, 0x1D, Rd, Rn);
}
void common_arm64_fp_scvtf_v_fixed(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn,
                                   int scale)
{
   common_arm64_fp_emit_shift_imm(e, common_arm64_is_quad(Rd), 0, size * 2 - scale, 0x1C, Rd, Rn);
}
void common_arm64_fp_ucvtf_v_fixed(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn,
                                   int scale)
{
   common_arm64_fp_emit_shift_imm(e, common_arm64_is_quad(Rd), 1, size * 2 - scale, 0x1C, Rd, Rn);
}

/* Move */
void common_arm64_fp_dup(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn)
{
   uint32_t imm5 = 0;

   if (size == 8)
      imm5 = 1;
   else if (size == 16)
      imm5 = 2;
   else if (size == 32)
      imm5 = 4;
   else if (size == 64)
      imm5 = 8;

   common_arm64_fp_emit_copy(e, common_arm64_is_quad(Rd), 0, imm5, 1, Rd, Rn);
}
void common_arm64_fp_ins(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, uint8_t index, ARM64Reg Rn)
{
   uint32_t imm5 = 0;

   if (size == 8)
   {
      imm5 = 1;
      imm5 |= index << 1;
   }
   else if (size == 16)
   {
      imm5 = 2;
      imm5 |= index << 2;
   }
   else if (size == 32)
   {
      imm5 = 4;
      imm5 |= index << 3;
   }
   else if (size == 64)
   {
      imm5 = 8;
      imm5 |= index << 4;
   }

   common_arm64_fp_emit_copy(e, 1, 0, imm5, 3, Rd, Rn);
}
void common_arm64_fp_ins_elem(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, uint8_t index1,
                              ARM64Reg Rn, uint8_t index2)
{
   uint32_t imm5 = 0, imm4 = 0;

   if (size == 8)
   {
      imm5 = 1;
      imm5 |= index1 << 1;
      imm4 = index2;
   }
   else if (size == 16)
   {
      imm5 = 2;
      imm5 |= index1 << 2;
      imm4 = index2 << 1;
   }
   else if (size == 32)
   {
      imm5 = 4;
      imm5 |= index1 << 3;
      imm4 = index2 << 2;
   }
   else if (size == 64)
   {
      imm5 = 8;
      imm5 |= index1 << 4;
      imm4 = index2 << 3;
   }

   common_arm64_fp_emit_copy(e, 1, 1, imm5, imm4, Rd, Rn);
}

void common_arm64_fp_umov(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn, uint8_t index)
{
   uint32_t imm5;
   bool b64Bit = common_arm64_is_64bit(Rd);
   ARM64_ASSERT(Rd < ARM64_REG_SP, "Destination must be a GPR!");
   ARM64_ASSERT(!(b64Bit && size != 64), "Must have a size of 64 when destination is 64bit!");
   imm5 = 0;

   if (size == 8)
   {
      imm5 = 1;
      imm5 |= index << 1;
   }
   else if (size == 16)
   {
      imm5 = 2;
      imm5 |= index << 2;
   }
   else if (size == 32)
   {
      imm5 = 4;
      imm5 |= index << 3;
   }
   else if (size == 64)
   {
      imm5 = 8;
      imm5 |= index << 4;
   }

   common_arm64_fp_emit_copy(e, b64Bit, 0, imm5, 7, Rd, Rn);
}
void common_arm64_fp_smov(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn, uint8_t index)
{
   uint32_t imm5;
   bool b64Bit = common_arm64_is_64bit(Rd);
   ARM64_ASSERT(Rd < ARM64_REG_SP, "Destination must be a GPR!");
   ARM64_ASSERT(size != 64, "SMOV doesn't support 64bit destination. Use UMOV!");
   imm5 = 0;

   if (size == 8)
   {
      imm5 = 1;
      imm5 |= index << 1;
   }
   else if (size == 16)
   {
      imm5 = 2;
      imm5 |= index << 2;
   }
   else if (size == 32)
   {
      imm5 = 4;
      imm5 |= index << 3;
   }

   common_arm64_fp_emit_copy(e, b64Bit, 0, imm5, 5, Rd, Rn);
}

/* One source */
void common_arm64_fp_fcvt(arm64_emitter_t *e, uint8_t size_to, uint8_t size_from, ARM64Reg Rd,
                          ARM64Reg Rn)
{
   uint32_t dst_encoding = 0;
   uint32_t src_encoding = 0;

   if (size_to == 16)
      dst_encoding = 3;
   else if (size_to == 32)
      dst_encoding = 0;
   else if (size_to == 64)
      dst_encoding = 1;

   if (size_from == 16)
      src_encoding = 3;
   else if (size_from == 32)
      src_encoding = 0;
   else if (size_from == 64)
      src_encoding = 1;

   common_arm64_fp_emit1_source(e, 0, 0, src_encoding, 4 | dst_encoding, Rd, Rn);
}

void common_arm64_fp_scvtf(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn)
{
   if (common_arm64_is_scalar(Rn))
   {
      /* Source is in FP register (like destination!). We must use a vector encoding. */
      bool sign = false;
      int sz = common_arm64_is_double(Rn);
      common_arm64_write32(e, (0x5e << 24) | (sign << 29) | (sz << 22) | (0x876 << 10) |
                                    (common_arm64_decode_reg(Rn) << 5) |
                                    common_arm64_decode_reg(Rd));
   }
   else
   {
      bool sf = common_arm64_is_64bit(Rn);
      uint32_t type = 0;
      if (common_arm64_is_double(Rd))
         type = 1;
      common_arm64_fp_emit_conversion(e, sf, 0, type, 0, 2, Rd, Rn);
   }
}

void common_arm64_fp_ucvtf(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn)
{
   if (common_arm64_is_scalar(Rn))
   {
      /* Source is in FP register (like destination!). We must use a vector encoding. */
      bool sign = true;
      int sz = common_arm64_is_double(Rn);
      common_arm64_write32(e, (0x5e << 24) | (sign << 29) | (sz << 22) | (0x876 << 10) |
                                    (common_arm64_decode_reg(Rn) << 5) |
                                    common_arm64_decode_reg(Rd));
   }
   else
   {
      bool sf = common_arm64_is_64bit(Rn);
      uint32_t type = 0;
      if (common_arm64_is_double(Rd))
         type = 1;

      common_arm64_fp_emit_conversion(e, sf, 0, type, 0, 3, Rd, Rn);
   }
}

void common_arm64_fp_scvtf_fixed(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, int scale)
{
   bool sf = common_arm64_is_64bit(Rn);
   uint32_t type = 0;
   if (common_arm64_is_double(Rd))
      type = 1;

   common_arm64_fp_emit_conversion2(e, sf, 0, false, type, 0, 2, 64 - scale, Rd, Rn);
}

void common_arm64_fp_ucvtf_fixed(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, int scale)
{
   bool sf = common_arm64_is_64bit(Rn);
   uint32_t type = 0;
   if (common_arm64_is_double(Rd))
      type = 1;

   common_arm64_fp_emit_conversion2(e, sf, 0, false, type, 0, 3, 64 - scale, Rd, Rn);
}

void common_arm64_fp_cmeq_zero(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit2_reg_misc(e, common_arm64_is_quad(Rd), 0, common_arm64_int_log2(size) - 3,
                                  0x9, Rd, Rn);
}
void common_arm64_fp_cmge_zero(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit2_reg_misc(e, common_arm64_is_quad(Rd), 1, common_arm64_int_log2(size) - 3,
                                  0x8, Rd, Rn);
}
void common_arm64_fp_cmgt_zero(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit2_reg_misc(e, common_arm64_is_quad(Rd), 0, common_arm64_int_log2(size) - 3,
                                  0x8, Rd, Rn);
}
void common_arm64_fp_cmle(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit2_reg_misc(e, common_arm64_is_quad(Rd), 1, common_arm64_int_log2(size) - 3,
                                  0x9, Rd, Rn);
}
void common_arm64_fp_cmlt(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit2_reg_misc(e, common_arm64_is_quad(Rd), 0, common_arm64_int_log2(size) - 3,
                                  0xA, Rd, Rn);
}

void common_arm64_fp_fcmeq_zero(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit2_reg_misc(e, common_arm64_is_quad(Rd), 0, 2 | (size >> 6), 0xD, Rd, Rn);
}
void common_arm64_fp_fcmge_zero(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit2_reg_misc(e, common_arm64_is_quad(Rd), 1, 2 | (size >> 6), 0x0C, Rd, Rn);
}
void common_arm64_fp_fcmgt_zero(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit2_reg_misc(e, common_arm64_is_quad(Rd), 0, 2 | (size >> 6), 0x0C, Rd, Rn);
}
void common_arm64_fp_fcmle(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit2_reg_misc(e, common_arm64_is_quad(Rd), 1, 2 | (size >> 6), 0xD, Rd, Rn);
}
void common_arm64_fp_fcmlt(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_emit2_reg_misc(e, common_arm64_is_quad(Rd), 0, 2 | (size >> 6), 0xE, Rd, Rn);
}

/* Scalar shift by immediate */
void common_arm64_fp_shl(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint32_t shift)
{
   size_t src_size = 64;
   ARM64_ASSERT(common_arm64_is_double(Rd), "Only double registers are supported!");
   if (!(shift < src_size))
      arm64_assert_failed("shift < src_size", __LINE__, ARM64_FUNCTION,
                          "Shift amount must be less than the element size! %u %" PRIu64, shift,
                          (uint64_t)src_size);
   common_arm64_fp_emit_scalar_shift_imm(e, 0, src_size | shift, 0xA, Rd, Rn);
}

void common_arm64_fp_urshr(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint32_t shift)
{
   size_t src_size = 64;
   ARM64_ASSERT(common_arm64_is_double(Rd), "Only double registers are supported!");
   if (!(shift < src_size))
      arm64_assert_failed("shift < src_size", __LINE__, ARM64_FUNCTION,
                          "Shift amount must be less than the element size! %u %" PRIu64, shift,
                          (uint64_t)src_size);
   common_arm64_fp_emit_scalar_shift_imm(e, 1, src_size * 2 - shift, 0x4, Rd, Rn);
}

void common_arm64_fp_shl_v(arm64_emitter_t *e, uint8_t src_size, ARM64Reg Rd, ARM64Reg Rn,
                           uint32_t shift)
{
   if (!(shift < src_size))
      arm64_assert_failed("shift < src_size", __LINE__, ARM64_FUNCTION,
                          "Shift amount must be less than the element size! %u %u", shift,
                          (unsigned)src_size);
   common_arm64_fp_emit_shift_imm(e, common_arm64_is_quad(Rd), 0, src_size | shift, 0xA, Rd, Rn);
}

void common_arm64_fp_sshll_part(arm64_emitter_t *e, uint8_t src_size, ARM64Reg Rd, ARM64Reg Rn,
                                uint32_t shift, bool upper)
{
   if (!(shift < src_size))
      arm64_assert_failed("shift < src_size", __LINE__, ARM64_FUNCTION,
                          "Shift amount must be less than the element size! %u %u", shift,
                          (unsigned)src_size);
   common_arm64_fp_emit_shift_imm(e, upper, 0, src_size | shift, 0x14, Rd, Rn);
}

void common_arm64_fp_sshr(arm64_emitter_t *e, uint8_t src_size, ARM64Reg Rd, ARM64Reg Rn,
                          uint32_t shift)
{
   if (!(shift < src_size))
      arm64_assert_failed("shift < src_size", __LINE__, ARM64_FUNCTION,
                          "Shift amount must be less than the element size! %u %u", shift,
                          (unsigned)src_size);
   common_arm64_fp_emit_shift_imm(e, common_arm64_is_quad(Rd), 0, src_size * 2 - shift, 0x0, Rd,
                                  Rn);
}

void common_arm64_fp_urshr_v(arm64_emitter_t *e, uint8_t src_size, ARM64Reg Rd, ARM64Reg Rn,
                             uint32_t shift)
{
   if (!(shift < src_size))
      arm64_assert_failed("shift < src_size", __LINE__, ARM64_FUNCTION,
                          "Shift amount must be less than the element size! %u %u", shift,
                          (unsigned)src_size);
   common_arm64_fp_emit_shift_imm(e, common_arm64_is_quad(Rd), 1, src_size * 2 - shift, 0x4, Rd,
                                  Rn);
}

void common_arm64_fp_ushll_part(arm64_emitter_t *e, uint8_t src_size, ARM64Reg Rd, ARM64Reg Rn,
                                uint32_t shift, bool upper)
{
   if (!(shift < src_size))
      arm64_assert_failed("shift < src_size", __LINE__, ARM64_FUNCTION,
                          "Shift amount must be less than the element size! %u %u", shift,
                          (unsigned)src_size);
   common_arm64_fp_emit_shift_imm(e, upper, 1, src_size | shift, 0x14, Rd, Rn);
}

void common_arm64_fp_shrn_part(arm64_emitter_t *e, uint8_t dest_size, ARM64Reg Rd, ARM64Reg Rn,
                               uint32_t shift, bool upper)
{
   if (!(shift < dest_size))
      arm64_assert_failed("shift < dest_size", __LINE__, ARM64_FUNCTION,
                          "Shift amount must be less than the element size! %u %u", shift,
                          (unsigned)dest_size);
   common_arm64_fp_emit_shift_imm(e, upper, 1, dest_size * 2 - shift, 0x10, Rd, Rn);
}

/* vector x indexed element */
void common_arm64_fp_fmul_v_elem(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn,
                                 ARM64Reg Rm, uint8_t index)
{
   bool H;
   bool L;
   if (!(size == 32 || size == 64))
      arm64_assert_failed("size == 32 || size == 64", __LINE__, ARM64_FUNCTION,
                          "Only 32bit or 64bit sizes are supported! %u", (unsigned)size);

   L = false;
   H = false;
   if (size == 32)
   {
      L = index & 1;
      H = (index >> 1) & 1;
   }
   else if (size == 64)
   {
      H = index == 1;
   }

   common_arm64_fp_emit_vectorx_element(e, 0, 2 | (size >> 6), L, 0x9, H, Rd, Rn, Rm);
}

void common_arm64_fp_fmla_elem(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn,
                               ARM64Reg Rm, uint8_t index)
{
   bool H;
   bool L;
   if (!(size == 32 || size == 64))
      arm64_assert_failed("size == 32 || size == 64", __LINE__, ARM64_FUNCTION,
                          "Only 32bit or 64bit sizes are supported! %u", (unsigned)size);

   L = false;
   H = false;
   if (size == 32)
   {
      L = index & 1;
      H = (index >> 1) & 1;
   }
   else if (size == 64)
   {
      H = index == 1;
   }

   common_arm64_fp_emit_vectorx_element(e, 0, 2 | (size >> 6), L, 1, H, Rd, Rn, Rm);
}

/* Modified Immediate */
void common_arm64_fp_movi(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, uint64_t imm,
                          uint8_t shift)
{
   bool Q = common_arm64_is_quad(Rd);
   uint8_t cmode = 0;
   uint8_t op = 0;
   uint8_t abcdefgh = imm & 0xFF;
   if (size == 8)
   {
      if (!(shift == 0))
         arm64_assert_failed("shift == 0", __LINE__, ARM64_FUNCTION,
                             "size8 doesn't support shift! (%u)", (unsigned)shift);
      if (!(!(imm & ~((uint64_t)0xFF))))
         arm64_assert_failed("!(imm & ~((uint64_t)0xFF))", __LINE__, ARM64_FUNCTION,
                             "size8 only supports 8bit values! (%" PRIu64 ")", (uint64_t)imm);
   }
   else if (size == 16)
   {
      if (!(shift == 0 || shift == 8))
         arm64_assert_failed("shift == 0 || shift == 8", __LINE__, ARM64_FUNCTION,
                             "size16 only supports shift of 0 or 8! (%u)", (unsigned)shift);
      if (!(!(imm & ~((uint64_t)0xFF))))
         arm64_assert_failed("!(imm & ~((uint64_t)0xFF))", __LINE__, ARM64_FUNCTION,
                             "size16 only supports 8bit values! (%" PRIu64 ")", (uint64_t)imm);

      if (shift == 8)
         cmode |= 2;
   }
   else if (size == 32)
   {
      if (!(shift == 0 || shift == 8 || shift == 16 || shift == 24))
         arm64_assert_failed("shift == 0 || shift == 8 || shift == 16 || shift == 24", __LINE__,
                             ARM64_FUNCTION, "size32 only supports shift of 0, 8, 16, or 24! (%u)",
                             (unsigned)shift);
      /* XXX: Implement support for MOVI - shifting ones variant */
      if (!(!(imm & ~((uint64_t)0xFF))))
         arm64_assert_failed("!(imm & ~((uint64_t)0xFF))", __LINE__, ARM64_FUNCTION,
                             "size32 only supports 8bit values! (%" PRIu64 ")", (uint64_t)imm);
      switch (shift)
      {
         case 8:
            cmode |= 2;
            break;
         case 16:
            cmode |= 4;
            break;
         case 24:
            cmode |= 6;
            break;
         default:
            break;
      }
   }
   else /* 64 */
   {
      int i;
      if (!(shift == 0))
         arm64_assert_failed("shift == 0", __LINE__, ARM64_FUNCTION,
                             "size64 doesn't support shift! (%u)", (unsigned)shift);

      op = 1;
      cmode = 0xE;
      abcdefgh = 0;
      for (i = 0; i < 8; ++i)
      {
         uint8_t tmp = (imm >> (i << 3)) & 0xFF;
         if (!(tmp == 0xFF || tmp == 0))
            arm64_assert_failed("tmp == 0xFF || tmp == 0", __LINE__, ARM64_FUNCTION,
                                "size64 Invalid immediate! (%" PRIu64 " -> %u)", (uint64_t)imm,
                                (unsigned)tmp);
         if (tmp == 0xFF)
            abcdefgh |= (1 << i);
      }
   }
   common_arm64_fp_encode_mod_imm(e, Q, op, cmode, 0, Rd, abcdefgh);
}

void common_arm64_fp_orr_bic(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, uint8_t imm,
                             uint8_t shift, uint8_t op)
{
   bool Q = common_arm64_is_quad(Rd);
   uint8_t cmode = 1;
   if (size == 16)
   {
      if (!(shift == 0 || shift == 8))
         arm64_assert_failed("shift == 0 || shift == 8", __LINE__, ARM64_FUNCTION,
                             "size16 only supports shift of 0 or 8! %u", (unsigned)shift);

      /* 16-bit lanes: cmode 10x1 */
      cmode |= 8;
      if (shift == 8)
         cmode |= 2;
   }
   else if (size == 32)
   {
      if (!(shift == 0 || shift == 8 || shift == 16 || shift == 24))
         arm64_assert_failed("shift == 0 || shift == 8 || shift == 16 || shift == 24", __LINE__,
                             ARM64_FUNCTION, "size32 only supports shift of 0, 8, 16, or 24! (%u)",
                             (unsigned)shift);
      /* XXX: Implement support for MOVI - shifting ones variant */
      switch (shift)
      {
         case 8:
            cmode |= 2;
            break;
         case 16:
            cmode |= 4;
            break;
         case 24:
            cmode |= 6;
            break;
         default:
            break;
      }
   }
   else
   {
      if (!(false))
         arm64_assert_failed("false", __LINE__, ARM64_FUNCTION,
                             "Only size of 16 or 32 is supported! (%u)", (unsigned)size);
   }
   common_arm64_fp_encode_mod_imm(e, Q, op, cmode, 0, Rd, imm);
}

void common_arm64_andi2r(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint64_t imm,
                         ARM64Reg scratch)
{
   arm64_logical_imm_t result;
   if (!common_arm64_is_64bit(Rn))
   {
      /* To handle 32-bit logical immediates, the very easiest thing is to repeat */
      /* the input value twice to make a 64-bit word. The correct encoding of that */
      /* as a logical immediate will also be the correct encoding of the 32-bit */
      /* value. */
      /*  */
      /* Doing this here instead of in the arm64_logical_imm_t constructor makes it easier */
      /* to check if the input is all ones. */

      imm = (imm << 32) | (imm & 0xFFFFFFFF);
   }

   if (imm == 0)
   {
      common_arm64_movz(e, Rd, 0, ARM64_SHIFT_AMOUNT_0);
   }
   else if ((~imm) == 0)
   {
      if (Rd != Rn)
         common_arm64_mov(e, Rd, Rn);
   }
   else if ((result = common_arm64_logical_imm(imm, ARM64_GPR_B64)).valid)
   {
      common_arm64_and_imm(e, Rd, Rn, result);
   }
   else
   {
      if (!(scratch != ARM64_REG_INVALID_REG))
         arm64_assert_failed("scratch != ARM64Reg::INVALID_REG", __LINE__, ARM64_FUNCTION,
                             "ANDI2R - failed to construct logical immediate value from %#10" PRIx64
                             ", need scratch",
                             (uint64_t)imm);
      common_arm64_movi2r(e, scratch, imm);
      common_arm64_and(e, Rd, Rn, scratch);
   }
}

void common_arm64_orri2r(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint64_t imm,
                         ARM64Reg scratch)
{
   arm64_logical_imm_t result;
   if (!common_arm64_is_64bit(Rn))
   {
      /* To handle 32-bit logical immediates, the very easiest thing is to repeat */
      /* the input value twice to make a 64-bit word. The correct encoding of that */
      /* as a logical immediate will also be the correct encoding of the 32-bit */
      /* value. */
      /*  */
      /* Doing this here instead of in the arm64_logical_imm_t constructor makes it easier */
      /* to check if the input is all ones. */

      imm = (imm << 32) | (imm & 0xFFFFFFFF);
   }

   if (imm == 0)
   {
      if (Rd != Rn)
         common_arm64_mov(e, Rd, Rn);
   }
   else if ((~imm) == 0)
   {
      common_arm64_movn(e, Rd, 0, ARM64_SHIFT_AMOUNT_0);
   }
   else if ((result = common_arm64_logical_imm(imm, ARM64_GPR_B64)).valid)
   {
      common_arm64_orr_imm(e, Rd, Rn, result);
   }
   else
   {
      if (!(scratch != ARM64_REG_INVALID_REG))
         arm64_assert_failed("scratch != ARM64Reg::INVALID_REG", __LINE__, ARM64_FUNCTION,
                             "ORRI2R - failed to construct logical immediate value from %#10" PRIx64
                             ", need scratch",
                             (uint64_t)imm);
      common_arm64_movi2r(e, scratch, imm);
      common_arm64_orr(e, Rd, Rn, scratch);
   }
}

void common_arm64_eori2r(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint64_t imm,
                         ARM64Reg scratch)
{
   arm64_logical_imm_t result;
   if (!common_arm64_is_64bit(Rn))
   {
      /* To handle 32-bit logical immediates, the very easiest thing is to repeat */
      /* the input value twice to make a 64-bit word. The correct encoding of that */
      /* as a logical immediate will also be the correct encoding of the 32-bit */
      /* value. */
      /*  */
      /* Doing this here instead of in the arm64_logical_imm_t constructor makes it easier */
      /* to check if the input is all ones. */

      imm = (imm << 32) | (imm & 0xFFFFFFFF);
   }

   if (imm == 0)
   {
      if (Rd != Rn)
         common_arm64_mov(e, Rd, Rn);
   }
   else if ((~imm) == 0)
   {
      common_arm64_mvn(e, Rd, Rn);
   }
   else if ((result = common_arm64_logical_imm(imm, ARM64_GPR_B64)).valid)
   {
      common_arm64_eor_imm(e, Rd, Rn, result);
   }
   else
   {
      if (!(scratch != ARM64_REG_INVALID_REG))
         arm64_assert_failed("scratch != ARM64Reg::INVALID_REG", __LINE__, ARM64_FUNCTION,
                             "EORI2R - failed to construct logical immediate value from %#10" PRIx64
                             ", need scratch",
                             (uint64_t)imm);
      common_arm64_movi2r(e, scratch, imm);
      common_arm64_eor(e, Rd, Rn, scratch);
   }
}

void common_arm64_andsi2r(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint64_t imm,
                          ARM64Reg scratch)
{
   arm64_logical_imm_t result;
   if (!common_arm64_is_64bit(Rn))
   {
      /* To handle 32-bit logical immediates, the very easiest thing is to repeat */
      /* the input value twice to make a 64-bit word. The correct encoding of that */
      /* as a logical immediate will also be the correct encoding of the 32-bit */
      /* value. */
      /*  */
      /* Doing this here instead of in the arm64_logical_imm_t constructor makes it easier */
      /* to check if the input is all ones. */

      imm = (imm << 32) | (imm & 0xFFFFFFFF);
   }

   if (imm == 0)
   {
      common_arm64_ands(e, Rd, common_arm64_is_64bit(Rn) ? ARM64_REG_ZR : ARM64_REG_WZR,
                        common_arm64_is_64bit(Rn) ? ARM64_REG_ZR : ARM64_REG_WZR);
   }
   else if ((~imm) == 0)
   {
      common_arm64_ands(e, Rd, Rn, Rn);
   }
   else if ((result = common_arm64_logical_imm(imm, ARM64_GPR_B64)).valid)
   {
      common_arm64_ands_imm(e, Rd, Rn, result);
   }
   else
   {
      if (!(scratch != ARM64_REG_INVALID_REG))
         arm64_assert_failed(
               "scratch != ARM64Reg::INVALID_REG", __LINE__, ARM64_FUNCTION,
               "ANDSI2R - failed to construct logical immediate value from %#10" PRIx64
               ", need scratch",
               (uint64_t)imm);
      common_arm64_movi2r(e, scratch, imm);
      common_arm64_ands(e, Rd, Rn, scratch);
   }
}

void common_arm64_add_immediate(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint64_t imm,
                                bool shift, bool negative, bool flags)
{
   if (!negative)
   {
      if (!flags)
         common_arm64_add_imm(e, Rd, Rn, imm, shift);
      else
         common_arm64_adds_imm(e, Rd, Rn, imm, shift);
   }
   else
   {
      if (!flags)
         common_arm64_sub_imm(e, Rd, Rn, imm, shift);
      else
         common_arm64_subs_imm(e, Rd, Rn, imm, shift);
   }
}

void common_arm64_addi2_r_internal(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint64_t imm,
                                   bool negative, bool flags, ARM64Reg scratch)
{
   bool neg_neg;
   uint64_t imm_neg;
   bool has_scratch;
   ARM64_DEBUG_ASSERT(common_arm64_is_64bit(Rd) == common_arm64_is_64bit(Rn), "");

   if (!common_arm64_is_64bit(Rd))
      imm &= ((uint64_t)0xFFFFFFFFu);

   has_scratch = scratch != ARM64_REG_INVALID_REG;
   imm_neg = common_arm64_is_64bit(Rd) ? (uint64_t)(-(int64_t)(imm))
                                       : (uint64_t)(-(int64_t)(imm)) & ((uint64_t)0xFFFFFFFFu);
   neg_neg = negative ? false : true;

   /* Special path for zeroes */
   if (imm == 0 && !flags)
   {
      if (Rd == Rn)
      {
         return;
      }
      else if (common_arm64_decode_reg(Rd) != common_arm64_decode_reg(ARM64_REG_SP) &&
               common_arm64_decode_reg(Rn) != common_arm64_decode_reg(ARM64_REG_SP))
      {
         common_arm64_mov(e, Rd, Rn);
         return;
      }
   }

   /* Regular fast paths, aarch64 immediate instructions */
   /* Try them all first */
   if (imm <= 0xFFF)
   {
      common_arm64_add_immediate(e, Rd, Rn, imm, false, negative, flags);
      return;
   }
   if (imm <= 0xFFFFFF && (imm & 0xFFF) == 0)
   {
      common_arm64_add_immediate(e, Rd, Rn, imm >> 12, true, negative, flags);
      return;
   }
   if (imm_neg <= 0xFFF)
   {
      common_arm64_add_immediate(e, Rd, Rn, imm_neg, false, neg_neg, flags);
      return;
   }
   if (imm_neg <= 0xFFFFFF && (imm_neg & 0xFFF) == 0)
   {
      common_arm64_add_immediate(e, Rd, Rn, imm_neg >> 12, true, neg_neg, flags);
      return;
   }

   /* ADD+ADD is slower than MOVK+ADD, but inplace. */
   /* But it supports a few more bits, so use it to avoid MOVK+MOVK+ADD. */
   /* As this splits the addition in two parts, this must not be done on setting flags. */
   if (!flags && (imm >= 0x10000u || !has_scratch) && imm < 0x1000000u)
   {
      common_arm64_add_immediate(e, Rd, Rn, imm & 0xFFF, false, negative, false);
      common_arm64_add_immediate(e, Rd, Rd, imm >> 12, true, negative, false);
      return;
   }
   if (!flags && (imm_neg >= 0x10000u || !has_scratch) && imm_neg < 0x1000000u)
   {
      common_arm64_add_immediate(e, Rd, Rn, imm_neg & 0xFFF, false, neg_neg, false);
      common_arm64_add_immediate(e, Rd, Rd, imm_neg >> 12, true, neg_neg, false);
      return;
   }

   if (!(has_scratch))
      arm64_assert_failed("has_scratch", __LINE__, ARM64_FUNCTION,
                          "ADDI2R - failed to construct arithmetic immediate value from %#10" PRIx64
                          ", need scratch",
                          (uint64_t)imm);

   negative ^= common_arm64_movi2r2(e, scratch, imm, imm_neg);
   if (!negative)
   {
      if (!flags)
         common_arm64_add(e, Rd, Rn, scratch);
      else
         common_arm64_adds(e, Rd, Rn, scratch);
   }
   else
   {
      if (!flags)
         common_arm64_sub(e, Rd, Rn, scratch);
      else
         common_arm64_subs(e, Rd, Rn, scratch);
   }
}

void common_arm64_cmpi2r(arm64_emitter_t *e, ARM64Reg Rn, uint64_t imm, ARM64Reg scratch)
{
   common_arm64_addi2_r_internal(e, common_arm64_is_64bit(Rn) ? ARM64_REG_ZR : ARM64_REG_WZR, Rn,
                                 imm, true, true, scratch);
}

bool common_arm64_try_addi2r(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint64_t imm)
{
   uint32_t val;
   bool shift;
   if (IsImmArithmetic(imm, &val, &shift))
   {
      common_arm64_add_imm(e, Rd, Rn, val, shift);
      return true;
   }

   return false;
}

bool common_arm64_try_subi2r(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint64_t imm)
{
   uint32_t val;
   bool shift;
   if (IsImmArithmetic(imm, &val, &shift))
   {
      common_arm64_sub_imm(e, Rd, Rn, val, shift);
      return true;
   }

   return false;
}

bool common_arm64_try_cmpi2r(arm64_emitter_t *e, ARM64Reg Rn, uint64_t imm)
{
   uint32_t val;
   bool shift;
   if (IsImmArithmetic(imm, &val, &shift))
   {
      common_arm64_cmp_imm(e, Rn, val, shift);
      return true;
   }

   return false;
}

bool common_arm64_try_andi2r(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint64_t imm)
{
   arm64_logical_imm_t result;
   if ((result = common_arm64_logical_imm(imm, common_arm64_is_64bit(Rd) ? ARM64_GPR_B64
                                                                         : ARM64_GPR_B32))
             .valid)
   {
      common_arm64_and_imm(e, Rd, Rn, result);
      return true;
   }

   return false;
}

bool common_arm64_try_orri2r(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint64_t imm)
{
   arm64_logical_imm_t result;
   if ((result = common_arm64_logical_imm(imm, common_arm64_is_64bit(Rd) ? ARM64_GPR_B64
                                                                         : ARM64_GPR_B32))
             .valid)
   {
      common_arm64_orr_imm(e, Rd, Rn, result);
      return true;
   }

   return false;
}

bool common_arm64_try_eori2r(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint64_t imm)
{
   arm64_logical_imm_t result;
   if ((result = common_arm64_logical_imm(imm, common_arm64_is_64bit(Rd) ? ARM64_GPR_B64
                                                                         : ARM64_GPR_B32))
             .valid)
   {
      common_arm64_eor_imm(e, Rd, Rn, result);
      return true;
   }

   return false;
}

void common_arm64_fp_movi2f(arm64_emitter_t *e, ARM64Reg Rd, float value, ARM64Reg scratch,
                            bool negate)
{
   uint8_t imm;
   ARM64_ASSERT(!common_arm64_is_double(Rd), "MOVI2F does not yet support double precision");

   if (value == 0.0f)
   {
      common_arm64_fp_fmov(e, Rd, common_arm64_is_double(Rd) ? ARM64_REG_ZR : ARM64_REG_WZR, false);
      if (negate)
         common_arm64_fp_fneg(e, Rd, Rd);
      /* TODO: There are some other values we could generate with the float-imm instruction, like */
      /* 1.0... */
   }
   else if (FPImm8FromFloat(value, &imm))
   {
      common_arm64_fp_fmov_imm(e, Rd, imm);
   }
   else
   {
      uint32_t ival;
      if (!(scratch != ARM64_REG_INVALID_REG))
         arm64_assert_failed("scratch != ARM64Reg::INVALID_REG", __LINE__, ARM64_FUNCTION,
                             "Failed to find a way to generate FP immediate %g without scratch",
                             (double)value);
      if (negate)
         value = -value;

      ival = arm64_bit_cast_uint32_t(value);
      common_arm64_movi2r(e, scratch, ival);
      common_arm64_fp_fmov(e, Rd, scratch, false);
   }
}

/* TODO: Quite a few values could be generated easily using the MOVI instruction and friends. */
void common_arm64_fp_movi2fdup(arm64_emitter_t *e, ARM64Reg Rd, float value, ARM64Reg scratch)
{
   /* TODO: Make it work with more element sizes */
   /* TODO: Optimize - there are shorter solution for many values */
   ARM64Reg s = ARM64_REG_S0 + common_arm64_decode_reg(Rd);
   common_arm64_fp_movi2f(e, s, value, scratch, false);
   common_arm64_fp_dup_elem(e, 32, Rd, Rd, 0);
}

/* This is using a hand-rolled algorithm. The goal is zero memory allocations, not necessarily
 * the best JIT-time time complexity. (The number of moves is usually very small.) */
static void arm64_parallel_moves(arm64_emitter_t *e, arm64_register_move_t *begin,
                                 arm64_register_move_t *end, uint8_t *source_gpr_usages)
{
   /* X0-X7 are used for passing arguments.
    * X18-X31 are either callee saved or used for special purposes. */
   const size_t temp_reg_begin = 8;
   const size_t temp_reg_end = 18;

   while (begin != end)
   {
      bool removed_moves_during_this_loop_iteration = false;
      arm64_register_move_t *current_move = end;

      while (current_move != begin)
      {
         arm64_register_move_t *prev_move = current_move;
         --current_move;
         if (source_gpr_usages[common_arm64_decode_reg(current_move->dst)] == 0)
         {
            common_arm64_mov(e, current_move->dst, current_move->src);
            source_gpr_usages[common_arm64_decode_reg(current_move->src)]--;
            memmove(current_move, prev_move, (size_t)(end - prev_move) * sizeof(*prev_move));
            --end;
            removed_moves_during_this_loop_iteration = true;
         }
      }

      if (!removed_moves_during_this_loop_iteration)
      {
         /* We need to break a cycle using a temporary register. */
         size_t temp_reg = temp_reg_begin;
         ARM64Reg src;
         ARM64Reg dst;
         arm64_register_move_t *move;

         while (source_gpr_usages[temp_reg] != 0)
         {
            ++temp_reg;
            ARM64_ASSERT(temp_reg != temp_reg_end, "Out of registers");
         }

         src = begin->src;
         dst = common_arm64_is_64bit(src) ? common_arm64_encode_reg_to_64((ARM64Reg)temp_reg)
                                          : common_arm64_encode_reg_to_32((ARM64Reg)temp_reg);
         common_arm64_mov(e, dst, src);
         source_gpr_usages[common_arm64_decode_reg(dst)] =
               source_gpr_usages[common_arm64_decode_reg(src)];
         source_gpr_usages[common_arm64_decode_reg(src)] = 0;

         for (move = begin; move != end; ++move)
         {
            if (move->src == src)
               move->src = dst;
         }
      }
   }
}

void common_arm64_abi_call_function(arm64_emitter_t *e, const void *func,
                                    const arm64_call_arg_t *args, size_t count)
{
   uint8_t source_gpr_uses[32];
   arm64_register_move_t pending_moves[8];
   size_t num_pending = 0;
   size_t i;

   memset(source_gpr_uses, 0, sizeof(source_gpr_uses));
   ARM64_ASSERT(count <= 8, "Passing arguments on the stack is not supported");

   for (i = 0; i < count; i++)
   {
      if (args[i].size == 0)
      {
         ARM64_ASSERT_PLAIN(common_arm64_is_gpr(args[i].reg));
         source_gpr_uses[common_arm64_decode_reg(args[i].reg)]++;
      }
   }

   for (i = 0; i < count; i++)
   {
      if (args[i].size == 0)
      {
         const ARM64Reg arg = args[i].reg;
         const ARM64Reg dst_reg = common_arm64_is_64bit(arg)
                                        ? common_arm64_encode_reg_to_64((ARM64Reg)i)
                                        : common_arm64_encode_reg_to_32((ARM64Reg)i);
         if (dst_reg == arg)
         {
            /* The value is already in the right register. */
            source_gpr_uses[common_arm64_decode_reg(arg)]--;
         }
         else if (source_gpr_uses[i] == 0)
         {
            /* The destination register isn't used as the source of another move.
             * We can go ahead and do the move right away. */
            common_arm64_mov(e, dst_reg, arg);
            source_gpr_uses[common_arm64_decode_reg(arg)]--;
         }
         else
         {
            /* The destination register is used as the source of a move we haven't gotten to
             * yet. Let's record that we need to deal with this move later. */
            pending_moves[num_pending].dst = dst_reg;
            pending_moves[num_pending].src = arg;
            num_pending++;
         }
      }
   }

   if (num_pending)
      arm64_parallel_moves(e, pending_moves, pending_moves + num_pending, source_gpr_uses);

   for (i = 0; i < count; i++)
   {
      if (args[i].size != 0)
         common_arm64_movi2r(e,
                             args[i].size == 8 ? common_arm64_encode_reg_to_64((ARM64Reg)i)
                                               : common_arm64_encode_reg_to_32((ARM64Reg)i),
                             args[i].imm);
   }

   common_arm64_quick_call_function(e, ARM64_REG_X8, func);
}

void common_arm64_movp2r(arm64_emitter_t *e, ARM64Reg Rd, const void *ptr)
{
   ARM64_ASSERT(common_arm64_is_64bit(Rd), "Can't store pointers in 32-bit registers");
   common_arm64_movi2r(e, Rd, (uint64_t)(uintptr_t)ptr);
}

int32_t common_arm64_movpage2r(arm64_emitter_t *e, ARM64Reg Rd, const void *ptr)
{
   ARM64_ASSERT(common_arm64_is_64bit(Rd), "Can't store pointers in 32-bit registers");
   common_arm64_movi2r(e, Rd, (uint64_t)(uintptr_t)ptr & ~(uint64_t)0xFFF);
   return (int32_t)((uintptr_t)ptr & 0xFFF);
}

/* Keeps the plan that takes the fewest instructions: base, and the parts of imm that differ
 * from it */
static void arm64_imm_try_base(arm64_imm_plan_t *best, uint64_t imm, uint64_t base,
                               size_t max_parts, enum arm64_imm_approach approach, bool first_time)
{
   arm64_imm_part_t parts[4];
   size_t count = 0;
   size_t i;

   for (i = 0; i < max_parts; ++i)
   {
      const size_t shift = i * 16;
      const uint16_t imm_shifted = (uint16_t)(imm >> shift);
      const uint16_t base_shifted = (uint16_t)(base >> shift);
      if (imm_shifted != base_shifted)
      {
         parts[count].imm = imm_shifted;
         parts[count].shift = (arm64_shift_amount_t)i;
         count++;
      }
   }

   if (first_time || count + (approach > ARM64_IMM_MOVN_BASE) <
                           best->count + (best->approach > ARM64_IMM_MOVN_BASE))
   {
      for (i = 0; i < count; i++)
         best->parts[i] = parts[i];
      best->count = count;
      best->approach = approach;
      best->base = base;
   }
}

#define ARM64_IMM_INSTRUCTIONS(plan) ((plan).count + ((plan).approach > ARM64_IMM_MOVN_BASE))

static int64_t arm64_sext_21_bit(uint64_t x)
{
   return (int64_t)((x & 0x1FFFFF) | ((x & 0x100000) ? ~(uint64_t)0x1FFFFF : 0));
}

/* Puts imm into Rd: is_64 for a 64-bit register, where imm has no bits above bit 31
 * otherwise */
static void arm64_movi2r_impl(arm64_emitter_t *e, ARM64Reg Rd, uint64_t imm, bool is_64)
{
   const size_t max_parts = is_64 ? 4 : 2;
   const uint64_t all_ones = is_64 ? ~(uint64_t)0 : 0xFFFFFFFF;
   const uint64_t pc = (uint64_t)(uintptr_t)common_arm64_get_code_ptr(e);
   const int64_t adrp_offset =
         (int64_t)((uint64_t)arm64_sext_21_bit((imm >> 12) - (pc >> 12)) << 12);
   const int64_t adr_offset = arm64_sext_21_bit(imm - pc);
   const uint64_t adrp_base = (pc & ~(uint64_t)0xFFF) + (uint64_t)adrp_offset;
   const uint64_t adr_base = pc + (uint64_t)adr_offset;
   size_t parts_uploaded = 0;
   arm64_imm_plan_t best;

   best.base = 0;
   best.count = 0;
   best.approach = ARM64_IMM_MOVZ_BASE;

   /* Try MOVZ/MOVN */
   arm64_imm_try_base(&best, imm, 0, max_parts, ARM64_IMM_MOVZ_BASE, true);
   arm64_imm_try_base(&best, imm, all_ones, max_parts, ARM64_IMM_MOVN_BASE, false);

   /* Try PC-relative approaches */
   if (is_64)
   {
      arm64_imm_try_base(&best, imm, adrp_base, max_parts, ARM64_IMM_ADRP_BASE, false);
      arm64_imm_try_base(&best, imm, adr_base, max_parts, ARM64_IMM_ADR_BASE, false);
   }

   /* Try ORR (or skip it if we already have a 1-instruction encoding - these tests are
    * non-trivial) */
   if (ARM64_IMM_INSTRUCTIONS(best) > 1)
   {
      if (is_64)
      {
         uint64_t orr_imms[4];
         size_t i;

         orr_imms[0] = imm;
         orr_imms[1] = (imm << 32) | (imm & 0x00000000FFFFFFFF);
         orr_imms[2] = (imm & ((uint64_t)0xFFFFFFFF << 32)) | (imm >> 32);
         orr_imms[3] = (imm << 48) | (imm & ((uint64_t)0xFFFFFFFF << 16)) | (imm >> 48);
         for (i = 0; i < 4; i++)
         {
            if (common_arm64_logical_imm(orr_imms[i], ARM64_GPR_B64).valid)
            {
               arm64_imm_try_base(&best, imm, orr_imms[i], max_parts, ARM64_IMM_ORR_BASE, false);
               if (ARM64_IMM_INSTRUCTIONS(best) <= 1)
                  break;
            }
         }
      }
      else if (common_arm64_logical_imm(imm, ARM64_GPR_B32).valid)
         arm64_imm_try_base(&best, imm, imm, max_parts, ARM64_IMM_ORR_BASE, false);
   }

   /* To kill any dependencies, we start with an instruction that overwrites the entire
    * register */
   switch (best.approach)
   {
      case ARM64_IMM_MOVZ_BASE:
         if (best.count == 0)
         {
            best.parts[0].imm = 0;
            best.parts[0].shift = ARM64_SHIFT_AMOUNT_0;
            best.count = 1;
         }
         common_arm64_movz(e, Rd, best.parts[0].imm, best.parts[0].shift);
         ++parts_uploaded;
         break;
      case ARM64_IMM_MOVN_BASE:
         if (best.count == 0)
         {
            best.parts[0].imm = 0xFFFF;
            best.parts[0].shift = ARM64_SHIFT_AMOUNT_0;
            best.count = 1;
         }
         common_arm64_movn(e, Rd, (uint16_t)(~best.parts[0].imm), best.parts[0].shift);
         ++parts_uploaded;
         break;
      case ARM64_IMM_ADR_BASE:
         common_arm64_adr(e, Rd, adr_offset);
         break;
      case ARM64_IMM_ADRP_BASE:
         common_arm64_adrp(e, Rd, adrp_offset);
         break;
      case ARM64_IMM_ORR_BASE:
      {
         const bool success =
               common_arm64_try_orri2r(e, Rd, is_64 ? ARM64_REG_ZR : ARM64_REG_WZR, best.base);
         ARM64_ASSERT_PLAIN(success);
         break;
      }
   }

   /* And then we use MOVK for the remaining parts */
   for (; parts_uploaded < best.count; ++parts_uploaded)
   {
      const arm64_imm_part_t *part = &best.parts[parts_uploaded];

      if (best.approach == ARM64_IMM_ADRP_BASE && part->shift == ARM64_SHIFT_AMOUNT_0)
      {
         /* The combination of ADRP followed by ADD immediate is specifically optimized in
          * hardware */
         ARM64_ASSERT_PLAIN(part->imm == (adrp_base & 0xF000) + (part->imm & 0xFFF));
         common_arm64_add_imm(e, Rd, Rd, part->imm & 0xFFF, false);
      }
      else
         common_arm64_movk(e, Rd, part->imm, part->shift);
   }
}

void common_arm64_movi2r(arm64_emitter_t *e, ARM64Reg Rd, uint64_t imm)
{
   if (common_arm64_is_64bit(Rd))
      arm64_movi2r_impl(e, Rd, imm, true);
   else
      arm64_movi2r_impl(e, Rd, (uint32_t)imm, false);
}

void common_arm64_abi_push_registers(arm64_emitter_t *e, uint32_t registers)
{
   const int num_regs = arm64_popcount32(registers);
   const int stack_size = (num_regs + (num_regs & 1)) * 8;
   uint32_t bits = registers;
   int i;

   if (!num_regs)
      return;

   /* 8 byte per register, but 16 byte alignment, so we may have to pad one register.
    * Only update the SP on the last write to avoid the dependency between those stores. */

   /* The first push must adjust the SP, else a context switch may invalidate everything below
    * SP. */
   if (num_regs & 1)
   {
      const ARM64Reg reg = (ARM64Reg)(ARM64_REG_X0 + arm64_take_lowest_bit(&bits));
      common_arm64_str(e, ARM64_INDEX_PRE, reg, ARM64_REG_SP, -stack_size);
   }
   else
   {
      const ARM64Reg first_reg = (ARM64Reg)(ARM64_REG_X0 + arm64_take_lowest_bit(&bits));
      const ARM64Reg second_reg = (ARM64Reg)(ARM64_REG_X0 + arm64_take_lowest_bit(&bits));
      common_arm64_stp(e, ARM64_INDEX_PRE, first_reg, second_reg, ARM64_REG_SP, -stack_size);
   }

   /* Fast store for all other registers, this is always an even number. */
   for (i = 0; i < (num_regs - 1) / 2; i++)
   {
      const ARM64Reg odd_reg = (ARM64Reg)(ARM64_REG_X0 + arm64_take_lowest_bit(&bits));
      const ARM64Reg even_reg = (ARM64Reg)(ARM64_REG_X0 + arm64_take_lowest_bit(&bits));
      common_arm64_stp(e, ARM64_INDEX_SIGNED, odd_reg, even_reg, ARM64_REG_SP, 16 * (i + 1));
   }

   if (bits != 0)
      arm64_assert_failed("it == registers.end()", __LINE__, ARM64_FUNCTION,
                          "Registers don't match: %#llx", (unsigned long long)registers);
}

void common_arm64_abi_pop_registers(arm64_emitter_t *e, uint32_t registers, uint32_t ignore_mask)
{
   const int num_regs = arm64_popcount32(registers);
   const int stack_size = (num_regs + (num_regs & 1)) * 8;
   uint32_t bits = registers;
   ARM64Reg first;
   ARM64Reg second;
   int i;

   (void)ignore_mask;
   if (!num_regs)
      return;

   /* We must adjust the SP in the end, so load the first (two) registers at least. */
   first = (ARM64Reg)(ARM64_REG_X0 + arm64_take_lowest_bit(&bits));
   if (!(num_regs & 1))
      second = (ARM64Reg)(ARM64_REG_X0 + arm64_take_lowest_bit(&bits));
   else
      second = (ARM64Reg)0;

   /* 8 byte per register, but 16 byte alignment, so we may have to pad one register.
    * Only update the SP on the last load to avoid the dependency between those loads. */

   /* Fast load for all but the first (two) registers, this is always an even number. */
   for (i = 0; i < (num_regs - 1) / 2; i++)
   {
      const ARM64Reg odd_reg = (ARM64Reg)(ARM64_REG_X0 + arm64_take_lowest_bit(&bits));
      const ARM64Reg even_reg = (ARM64Reg)(ARM64_REG_X0 + arm64_take_lowest_bit(&bits));
      common_arm64_ldp(e, ARM64_INDEX_SIGNED, odd_reg, even_reg, ARM64_REG_SP, 16 * (i + 1));
   }

   /* Post loading the first (two) registers. */
   if (num_regs & 1)
      common_arm64_ldr(e, ARM64_INDEX_POST, first, ARM64_REG_SP, stack_size);
   else
      common_arm64_ldp(e, ARM64_INDEX_POST, first, second, ARM64_REG_SP, stack_size);

   if (bits != 0)
      arm64_assert_failed("it == registers.end()", __LINE__, ARM64_FUNCTION,
                          "Registers don't match: %#llx", (unsigned long long)registers);
}

/* Whether any of the registers are next to each other, which one instruction can store */
static bool arm64_has_register_run(uint32_t registers)
{
   int i;
   for (i = 0; i < 32; ++i)
   {
      if (((registers >> i) & 1) && arm64_run_length(registers, i) > 1)
         return true;
   }
   return false;
}

void common_arm64_fp_abi_push_registers(arm64_emitter_t *e, uint32_t registers, ARM64Reg tmp)
{
   ARM64Reg pair_regs[2];
   int num_pair = 0;
   int i;

   if (arm64_has_register_run(registers) && tmp != ARM64_REG_INVALID_REG)
   {
      const int num_regs = arm64_popcount32(registers);
      ARM64Reg island_regs[32];
      int num_islands = 0;

      ARM64_DEBUG_ASSERT(common_arm64_is_64bit(tmp), "Expected a 64-bit temporary register!");

      common_arm64_sub_imm(e, ARM64_REG_SP, ARM64_REG_SP, num_regs * 16, false);
      common_arm64_add_imm(e, tmp, ARM64_REG_SP, 0, false);

      for (i = 0; i < 32; ++i)
      {
         int count;
         if (!((registers >> i) & 1))
            continue;
         count = arm64_run_length(registers, i);

         if (count == 1)
            island_regs[num_islands++] = (ARM64Reg)(ARM64_REG_Q0 + i);
         else
            common_arm64_fp_st1_post(e, 64, count, ARM64_INDEX_POST, (ARM64Reg)(ARM64_REG_Q0 + i),
                                     tmp, ARM64_REG_SP);
         i += count - 1;
      }

      /* Handle island registers */
      for (i = 0; i < num_islands; i++)
      {
         pair_regs[num_pair++] = island_regs[i];
         if (num_pair == 2)
         {
            common_arm64_fp_stp(e, 128, ARM64_INDEX_POST, pair_regs[0], pair_regs[1], tmp, 32);
            num_pair = 0;
         }
      }
      if (num_pair)
         common_arm64_fp_str(e, 128, ARM64_INDEX_POST, pair_regs[0], tmp, 16);
   }
   else
   {
      uint32_t bits = registers;
      while (bits)
      {
         pair_regs[num_pair++] = (ARM64Reg)(ARM64_REG_Q0 + arm64_take_lowest_bit(&bits));
         if (num_pair == 2)
         {
            common_arm64_fp_stp(e, 128, ARM64_INDEX_PRE, pair_regs[0], pair_regs[1], ARM64_REG_SP,
                                -32);
            num_pair = 0;
         }
      }
      if (num_pair)
         common_arm64_fp_str(e, 128, ARM64_INDEX_PRE, pair_regs[0], ARM64_REG_SP, -16);
   }
}

void common_arm64_fp_abi_pop_registers(arm64_emitter_t *e, uint32_t registers, ARM64Reg tmp)
{
   const int num_regs = arm64_popcount32(registers);
   ARM64Reg pair_regs[2];
   int num_pair = 0;
   int i;

   if (arm64_has_register_run(registers) && tmp != ARM64_REG_INVALID_REG)
   {
      /* The temporary register is only used to indicate that we can use this code path */
      ARM64Reg island_regs[32];
      int num_islands = 0;

      for (i = 0; i < 32; ++i)
      {
         int count;
         if (!((registers >> i) & 1))
            continue;
         count = arm64_run_length(registers, i);

         if (count == 1)
            island_regs[num_islands++] = (ARM64Reg)(ARM64_REG_Q0 + i);
         else
            common_arm64_fp_ld1_post(e, 64, count, ARM64_INDEX_POST, (ARM64Reg)(ARM64_REG_Q0 + i),
                                     ARM64_REG_SP, ARM64_REG_SP);
         i += count - 1;
      }

      /* Handle island registers */
      for (i = 0; i < num_islands; i++)
      {
         pair_regs[num_pair++] = island_regs[i];
         if (num_pair == 2)
         {
            common_arm64_fp_ldp(e, 128, ARM64_INDEX_POST, pair_regs[0], pair_regs[1], ARM64_REG_SP,
                                32);
            num_pair = 0;
         }
      }
      if (num_pair)
         common_arm64_fp_ldr(e, 128, ARM64_INDEX_POST, pair_regs[0], ARM64_REG_SP, 16);
   }
   else
   {
      bool odd = (num_regs % 2) != 0;

      for (i = 31; i >= 0; --i)
      {
         if (!((registers >> i) & 1))
            continue;

         if (odd)
         {
            /* First load must be a regular LDR if odd */
            odd = false;
            common_arm64_fp_ldr(e, 128, ARM64_INDEX_POST, (ARM64Reg)(ARM64_REG_Q0 + i),
                                ARM64_REG_SP, 16);
         }
         else
         {
            pair_regs[num_pair++] = (ARM64Reg)(ARM64_REG_Q0 + i);
            if (num_pair == 2)
            {
               common_arm64_fp_ldp(e, 128, ARM64_INDEX_POST, pair_regs[1], pair_regs[0],
                                   ARM64_REG_SP, 32);
               num_pair = 0;
            }
         }
      }
   }
}

static void arm64_block_note_code_ptr(arm64_code_block_t *block, const uint8_t *ptr)
{
   /* a pointer into where the region is writable is one into the region */
   if (block->writable_region_diff && ptr >= block->region + block->writable_region_diff &&
       ptr <= block->region + block->writable_region_diff + block->region_size)
      ptr -= block->writable_region_diff;
   if (ptr >= block->region && ptr <= block->region + block->region_size &&
       (size_t)(ptr - block->region) > block->dirty_size)
      block->dirty_size = (size_t)(ptr - block->region);
}

void common_arm64_block_alloc_code_space(arm64_code_block_t *block, size_t size)
{
   block->region_size = size;
   block->total_region_size = size;
   block->dirty_size = 0;
   block->region = (uint8_t *)common_allocate_executable_memory(block->total_region_size);
   common_arm64_set_code_ptr(&block->emit, block->region, block->region + size, false);
#if defined(IPHONEOS) || defined(__SWITCH__)
   block->writable_region_diff = common_allocate_writable_region_and_get_diff(block->region, size);
#endif
   block->emit.writable_region_diff = block->writable_region_diff;
}

void common_arm64_block_clear_code_space(arm64_code_block_t *block)
{
   arm64_block_note_code_ptr(block, block->emit.code);
   {
      /* BRK #0 over all of it */
      const uint32_t brk_0 = 0xD4200000;
      size_t i;
      for (i = 0; i < block->region_size; i += sizeof(uint32_t))
         memcpy(block->region + block->writable_region_diff + i, &brk_0, sizeof(uint32_t));
   }
   block->dirty_size = 0;
   common_arm64_set_code_ptr(&block->emit, block->region, block->region + block->region_size,
                             false);
}

void common_arm64_block_set_code_ptr(arm64_code_block_t *block, uint8_t *ptr, uint8_t *end,
                                     bool write_failed)
{
   arm64_block_note_code_ptr(block, block->emit.code);
   arm64_block_note_code_ptr(block, ptr);
   common_arm64_set_code_ptr(&block->emit, ptr, end, write_failed);
}

void common_arm64_block_free_code_space(arm64_code_block_t *block)
{
   unsigned i;

   ARM64_ASSERT_PLAIN(!block->is_child);
#if defined(IPHONEOS) || defined(__SWITCH__)
   common_free_writable_region(block->region, block->total_region_size,
                               block->writable_region_diff);
   common_free_executable_memory(block->region, block->total_region_size);
#else
   common_free_memory_pages(block->region, block->total_region_size);
#endif
   block->region = NULL;
   block->region_size = 0;
   block->total_region_size = 0;
   block->writable_region_diff = 0;
   for (i = 0; i < block->num_children; i++)
   {
      arm64_code_block_t *child = block->children[i];
      child->region = NULL;
      child->region_size = 0;
      child->total_region_size = 0;
      child->writable_region_diff = 0;
   }
   /* they are added again with the next region */
   block->num_children = 0;
}

void common_arm64_block_reset_code_ptr(arm64_code_block_t *block)
{
   arm64_block_note_code_ptr(block, block->emit.code);
   common_arm64_set_code_ptr(&block->emit, block->region, block->region + block->region_size,
                             false);
}

size_t common_arm64_block_get_space_left(const arm64_code_block_t *block)
{
   ARM64_ASSERT_PLAIN((size_t)(block->emit.code - block->region) < block->region_size);
   return block->region_size - (size_t)(block->emit.code - block->region);
}

uint8_t *common_arm64_block_alloc_child_code_space(arm64_code_block_t *block, size_t child_size)
{
   uint8_t *child_region;

   ARM64_ASSERT(child_size <= common_arm64_block_get_space_left(block),
                "Insufficient space for child allocation.");
   child_region = block->region + block->region_size - child_size;
   block->region_size -= child_size;
   if (block->dirty_size > block->region_size)
      block->dirty_size = block->region_size;
   common_arm64_block_reset_code_ptr(block);
   return child_region;
}

void common_arm64_block_add_child_code_space(arm64_code_block_t *block, arm64_code_block_t *child,
                                             size_t child_size)
{
   size_t child_offset;
   size_t child_dirty;
   uint8_t *child_region;

   /* what of the child's part was dirty in this block stays dirty in the child's */
   arm64_block_note_code_ptr(block, block->emit.code);
   child_offset = block->region_size - child_size;
   child_dirty = block->dirty_size > child_offset ? block->dirty_size - child_offset : 0;
   child_region = common_arm64_block_alloc_child_code_space(block, child_size);

   child->is_child = true;
   child->region = child_region;
   child->region_size = child_size;
   child->total_region_size = child_size;
   child->dirty_size = child_dirty;
   child->writable_region_diff = block->writable_region_diff;
   common_arm64_block_reset_code_ptr(child);
   ARM64_ASSERT(block->num_children < ARM64_CODE_BLOCK_MAX_CHILDREN, "Too many child code blocks");
   if (block->num_children < ARM64_CODE_BLOCK_MAX_CHILDREN)
      block->children[block->num_children++] = child;
}
