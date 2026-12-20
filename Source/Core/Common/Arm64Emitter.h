/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_ARM64_EMITTER_H
#define COMMON_ARM64_EMITTER_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/ArmCommon.h"
#include "Common/MemoryUtil.h"

RETRO_BEGIN_DECLS

/* 010101... a common pattern used for bitmasks */
#define ARM64_BYTES_PER_INSTRUCTION 4

typedef enum ARM64Reg
{
   ARM64_REG_W0 = 0,
   ARM64_REG_W1 = 1,
   ARM64_REG_W2 = 2,
   ARM64_REG_W3 = 3,
   ARM64_REG_W4 = 4,
   ARM64_REG_W5 = 5,
   ARM64_REG_W6 = 6,
   ARM64_REG_W7 = 7,
   ARM64_REG_W8 = 8,
   ARM64_REG_W9 = 9,
   ARM64_REG_W10 = 0xA,
   ARM64_REG_W11 = 0xB,
   ARM64_REG_W12 = 0xC,
   ARM64_REG_W13 = 0xD,
   ARM64_REG_W14 = 0xE,
   ARM64_REG_W15 = 0xF,
   ARM64_REG_W16 = 0x10,
   ARM64_REG_W17 = 0x11,
   ARM64_REG_W18 = 0x12,
   ARM64_REG_W19 = 0x13,
   ARM64_REG_W20 = 0x14,
   ARM64_REG_W21 = 0x15,
   ARM64_REG_W22 = 0x16,
   ARM64_REG_W23 = 0x17,
   ARM64_REG_W24 = 0x18,
   ARM64_REG_W25 = 0x19,
   ARM64_REG_W26 = 0x1A,
   ARM64_REG_W27 = 0x1B,
   ARM64_REG_W28 = 0x1C,
   ARM64_REG_W29 = 0x1D,
   ARM64_REG_W30 = 0x1E,
   ARM64_REG_WSP = 0x1F,
   ARM64_REG_X0 = 0x20,
   ARM64_REG_X1 = 0x21,
   ARM64_REG_X2 = 0x22,
   ARM64_REG_X3 = 0x23,
   ARM64_REG_X4 = 0x24,
   ARM64_REG_X5 = 0x25,
   ARM64_REG_X6 = 0x26,
   ARM64_REG_X7 = 0x27,
   ARM64_REG_X8 = 0x28,
   ARM64_REG_X9 = 0x29,
   ARM64_REG_X10 = 0x2A,
   ARM64_REG_X11 = 0x2B,
   ARM64_REG_X12 = 0x2C,
   ARM64_REG_X13 = 0x2D,
   ARM64_REG_X14 = 0x2E,
   ARM64_REG_X15 = 0x2F,
   ARM64_REG_X16 = 0x30,
   ARM64_REG_X17 = 0x31,
   ARM64_REG_X18 = 0x32,
   ARM64_REG_X19 = 0x33,
   ARM64_REG_X20 = 0x34,
   ARM64_REG_X21 = 0x35,
   ARM64_REG_X22 = 0x36,
   ARM64_REG_X23 = 0x37,
   ARM64_REG_X24 = 0x38,
   ARM64_REG_X25 = 0x39,
   ARM64_REG_X26 = 0x3A,
   ARM64_REG_X27 = 0x3B,
   ARM64_REG_X28 = 0x3C,
   ARM64_REG_X29 = 0x3D,
   ARM64_REG_X30 = 0x3E,
   ARM64_REG_SP = 0x3F,
   ARM64_REG_S0 = 0x40,
   ARM64_REG_S1 = 0x41,
   ARM64_REG_S2 = 0x42,
   ARM64_REG_S3 = 0x43,
   ARM64_REG_S4 = 0x44,
   ARM64_REG_S5 = 0x45,
   ARM64_REG_S6 = 0x46,
   ARM64_REG_S7 = 0x47,
   ARM64_REG_S8 = 0x48,
   ARM64_REG_S9 = 0x49,
   ARM64_REG_S10 = 0x4A,
   ARM64_REG_S11 = 0x4B,
   ARM64_REG_S12 = 0x4C,
   ARM64_REG_S13 = 0x4D,
   ARM64_REG_S14 = 0x4E,
   ARM64_REG_S15 = 0x4F,
   ARM64_REG_S16 = 0x50,
   ARM64_REG_S17 = 0x51,
   ARM64_REG_S18 = 0x52,
   ARM64_REG_S19 = 0x53,
   ARM64_REG_S20 = 0x54,
   ARM64_REG_S21 = 0x55,
   ARM64_REG_S22 = 0x56,
   ARM64_REG_S23 = 0x57,
   ARM64_REG_S24 = 0x58,
   ARM64_REG_S25 = 0x59,
   ARM64_REG_S26 = 0x5A,
   ARM64_REG_S27 = 0x5B,
   ARM64_REG_S28 = 0x5C,
   ARM64_REG_S29 = 0x5D,
   ARM64_REG_S30 = 0x5E,
   ARM64_REG_S31 = 0x5F,
   ARM64_REG_D0 = 0x80,
   ARM64_REG_D1 = 0x81,
   ARM64_REG_D2 = 0x82,
   ARM64_REG_D3 = 0x83,
   ARM64_REG_D4 = 0x84,
   ARM64_REG_D5 = 0x85,
   ARM64_REG_D6 = 0x86,
   ARM64_REG_D7 = 0x87,
   ARM64_REG_D8 = 0x88,
   ARM64_REG_D9 = 0x89,
   ARM64_REG_D10 = 0x8A,
   ARM64_REG_D11 = 0x8B,
   ARM64_REG_D12 = 0x8C,
   ARM64_REG_D13 = 0x8D,
   ARM64_REG_D14 = 0x8E,
   ARM64_REG_D15 = 0x8F,
   ARM64_REG_D16 = 0x90,
   ARM64_REG_D17 = 0x91,
   ARM64_REG_D18 = 0x92,
   ARM64_REG_D19 = 0x93,
   ARM64_REG_D20 = 0x94,
   ARM64_REG_D21 = 0x95,
   ARM64_REG_D22 = 0x96,
   ARM64_REG_D23 = 0x97,
   ARM64_REG_D24 = 0x98,
   ARM64_REG_D25 = 0x99,
   ARM64_REG_D26 = 0x9A,
   ARM64_REG_D27 = 0x9B,
   ARM64_REG_D28 = 0x9C,
   ARM64_REG_D29 = 0x9D,
   ARM64_REG_D30 = 0x9E,
   ARM64_REG_D31 = 0x9F,
   ARM64_REG_Q0 = 0xC0,
   ARM64_REG_Q1 = 0xC1,
   ARM64_REG_Q2 = 0xC2,
   ARM64_REG_Q3 = 0xC3,
   ARM64_REG_Q4 = 0xC4,
   ARM64_REG_Q5 = 0xC5,
   ARM64_REG_Q6 = 0xC6,
   ARM64_REG_Q7 = 0xC7,
   ARM64_REG_Q8 = 0xC8,
   ARM64_REG_Q9 = 0xC9,
   ARM64_REG_Q10 = 0xCA,
   ARM64_REG_Q11 = 0xCB,
   ARM64_REG_Q12 = 0xCC,
   ARM64_REG_Q13 = 0xCD,
   ARM64_REG_Q14 = 0xCE,
   ARM64_REG_Q15 = 0xCF,
   ARM64_REG_Q16 = 0xD0,
   ARM64_REG_Q17 = 0xD1,
   ARM64_REG_Q18 = 0xD2,
   ARM64_REG_Q19 = 0xD3,
   ARM64_REG_Q20 = 0xD4,
   ARM64_REG_Q21 = 0xD5,
   ARM64_REG_Q22 = 0xD6,
   ARM64_REG_Q23 = 0xD7,
   ARM64_REG_Q24 = 0xD8,
   ARM64_REG_Q25 = 0xD9,
   ARM64_REG_Q26 = 0xDA,
   ARM64_REG_Q27 = 0xDB,
   ARM64_REG_Q28 = 0xDC,
   ARM64_REG_Q29 = 0xDD,
   ARM64_REG_Q30 = 0xDE,
   ARM64_REG_Q31 = 0xDF,
   ARM64_REG_PLDL1KEEP = 0,
   ARM64_REG_PLDL1STRM = 1,
   ARM64_REG_PLDL2KEEP = 2,
   ARM64_REG_PLDL2STRM = 3,
   ARM64_REG_PLDL3KEEP = 4,
   ARM64_REG_PLDL3STRM = 5,
   ARM64_REG_PLIL1KEEP = 8,
   ARM64_REG_PLIL1STRM = 9,
   ARM64_REG_PLIL2KEEP = 0xA,
   ARM64_REG_PLIL2STRM = 0xB,
   ARM64_REG_PLIL3KEEP = 0xC,
   ARM64_REG_PLIL3STRM = 0xD,
   ARM64_REG_PLTL1KEEP = 0x10,
   ARM64_REG_PLTL1STRM = 0x11,
   ARM64_REG_PLTL2KEEP = 0x12,
   ARM64_REG_PLTL2STRM = 0x13,
   ARM64_REG_PLTL3KEEP = 0x14,
   ARM64_REG_PLTL3STRM = 0x15,
   ARM64_REG_WZR = 0x1F,
   ARM64_REG_ZR = 0x3F,
   ARM64_REG_INVALID_REG = -1
} ARM64Reg;

typedef enum arm64_shiftype
{
   ARM64_SHIFT_LSL = 0,
   ARM64_SHIFT_LSR = 1,
   ARM64_SHIFT_ASR = 2,
   ARM64_SHIFT_ROR = 3
} arm64_shift_type_t;

typedef enum arm64_extend_specifier
{
   ARM64_EXTEND_UXTB = 0,
   ARM64_EXTEND_UXTH = 1,
   ARM64_EXTEND_UXTW = 2,
   ARM64_EXTEND_UXTX = 3,
   ARM64_EXTEND_SXTB = 4,
   ARM64_EXTEND_SXTH = 5,
   ARM64_EXTEND_SXTW = 6,
   ARM64_EXTEND_SXTX = 7
} arm64_extend_specifier_t;

typedef enum arm64_indexype
{
   ARM64_INDEX_UNSIGNED = 0,
   ARM64_INDEX_POST = 1,
   ARM64_INDEX_PRE = 2,
   ARM64_INDEX_SIGNED = 3
} arm64_index_type_t;

typedef enum arm64_shift_amount
{
   ARM64_SHIFT_AMOUNT_0 = 0,
   ARM64_SHIFT_AMOUNT_16 = 1,
   ARM64_SHIFT_AMOUNT_32 = 2,
   ARM64_SHIFT_AMOUNT_48 = 3
} arm64_shift_amount_t;

typedef enum arm64_rounding_mode
{
   ARM64_ROUND_A = 0,
   ARM64_ROUND_M = 1,
   ARM64_ROUND_N = 2,
   ARM64_ROUND_P = 3,
   ARM64_ROUND_Z = 4
} arm64_rounding_mode_t;

typedef enum arm64_gpr_size
{
   ARM64_GPR_B32 = 0,
   ARM64_GPR_B64 = 1
} arm64_gpr_size_t;

typedef enum arm64_fixupype
{
   ARM64_FIXUP_CBZ = 0,
   ARM64_FIXUP_CBNZ = 1,
   ARM64_FIXUP_BCONDITIONAL = 2,
   ARM64_FIXUP_TBZ = 3,
   ARM64_FIXUP_TBNZ = 4,
   ARM64_FIXUP_B = 5,
   ARM64_FIXUP_BL = 6
} arm64_fixup_type_t;

typedef enum arm64_pstate_field
{
   ARM64_PSTATE_SPSEL = 0,
   ARM64_PSTATE_DAIFSET = 1,
   ARM64_PSTATE_DAIFCLR = 2,
   ARM64_PSTATE_NZCV = 3,
   ARM64_PSTATE_PMCR_EL0 = 4,
   ARM64_PSTATE_PMCCNTR_EL0 = 5,
   ARM64_PSTATE_FPCR = 0x340,
   ARM64_PSTATE_FPSR = 0x341
} arm64_pstate_field_t;

typedef enum arm64_system_hint
{
   ARM64_HINT_NOP = 0,
   ARM64_HINT_YIELD = 1,
   ARM64_HINT_WFE = 2,
   ARM64_HINT_WFI = 3,
   ARM64_HINT_SEV = 4,
   ARM64_HINT_SEVL = 5
} arm64_system_hint_t;

typedef enum arm64_barrierype
{
   ARM64_BARRIER_OSHLD = 1,
   ARM64_BARRIER_OSHST = 2,
   ARM64_BARRIER_OSH = 3,
   ARM64_BARRIER_NSHLD = 5,
   ARM64_BARRIER_NSHST = 6,
   ARM64_BARRIER_NSH = 7,
   ARM64_BARRIER_ISHLD = 9,
   ARM64_BARRIER_ISHST = 0xA,
   ARM64_BARRIER_ISH = 0xB,
   ARM64_BARRIER_LD = 0xD,
   ARM64_BARRIER_ST = 0xE,
   ARM64_BARRIER_SY = 0xF
} arm64_barrier_type_t;

typedef enum arm64_width_specifier
{
   ARM64_WIDTH_DEFAULT = 0,
   ARM64_WIDTH_WIDTH32_BIT = 1,
   ARM64_WIDTH_WIDTH64_BIT = 2
} arm64_width_specifier_t;

typedef enum arm64_arithype
{
   ARM64_ARITH_TYPE_EXTENDED_REG = 0,
   ARM64_ARITH_TYPE_IMMEDIATE = 1,
   ARM64_ARITH_TYPE_SHIFTED_REG = 2
} arm64_arith_type_t;

#define common_arm64_is_64bit(reg) (((int)(reg) & 0x20) != 0)
#define common_arm64_is_single(reg) (((int)(reg) & 0xC0) == 0x40)
#define common_arm64_is_double(reg) (((int)(reg) & 0xC0) == 0x80)
#define common_arm64_is_quad(reg) (((int)(reg) & 0xC0) == 0xC0)
#define common_arm64_is_vector(reg) (((int)(reg) & 0xC0) != 0)
#define common_arm64_is_gpr(reg) ((int)(reg) < 0x40)
#define common_arm64_decode_reg(reg) ((int)(reg) & 0x1F)
/* These are functions, as callers choose between them by address */
static INLINE ARM64Reg common_arm64_encode_reg_to_32(ARM64Reg reg)
{
   return (ARM64Reg)common_arm64_decode_reg(reg);
}

static INLINE ARM64Reg common_arm64_encode_reg_to_64(ARM64Reg reg)
{
   return (ARM64Reg)((int)reg | 0x20);
}

static INLINE ARM64Reg common_arm64_encode_reg_to_single(ARM64Reg reg)
{
   return (ARM64Reg)((int)ARM64_REG_S0 | common_arm64_decode_reg(reg));
}

static INLINE ARM64Reg common_arm64_encode_reg_to_double(ARM64Reg reg)
{
   return (ARM64Reg)(((int)reg & ~0xC0) | 0x80);
}

static INLINE ARM64Reg common_arm64_encode_reg_to_quad(ARM64Reg reg)
{
   return (ARM64Reg)((int)reg | 0xC0);
}

static INLINE bool common_arm64_is_scalar(ARM64Reg reg)
{
   return common_arm64_is_single(reg) || common_arm64_is_double(reg);
}

/* The position of the highest set bit: -1 for 0 */
static INLINE int common_arm64_int_log2(uint64_t value)
{
   int log = 0;
   if (!value)
      return -1;
   while (value >>= 1)
      log++;
   return log;
}

/* A branch whose target is set later, with common_arm64_set_jump_target */
typedef struct arm64_fixup_branch
{
   uint8_t *ptr;
   arm64_fixup_type_t type;
   /* Used with B.cond */
   CCFlags cond;
   /* Used with CBZ/CBNZ/TBZ/TBNZ */
   ARM64Reg reg;
   /* Used with TBZ/TBNZ */
   uint8_t bit;
} arm64_fixup_branch_t;

/* How the last register of an instruction is extended or shifted */
typedef struct arm64_arith_option
{
   ARM64Reg dest_reg;
   arm64_width_specifier_t width;
   arm64_extend_specifier_t extend;
   arm64_arith_type_t type;
   arm64_shift_type_t shifttype;
   uint32_t shift;
} arm64_arith_option_t;

/* Indexed registers only work with a 0 or a shift of the access size:
 * index selects that shift (the access size's, encoded as 1 here). */
static INLINE arm64_arith_option_t common_arm64_arith_option(ARM64Reg rd, bool index)
{
   arm64_arith_option_t opt;
   opt.shift = index ? 4 : 0;
   opt.dest_reg = rd;
   opt.type = ARM64_ARITH_TYPE_EXTENDED_REG;
   if (common_arm64_is_64bit(rd))
   {
      opt.width = ARM64_WIDTH_WIDTH64_BIT;
      opt.extend = ARM64_EXTEND_UXTX;
   }
   else
   {
      opt.width = ARM64_WIDTH_WIDTH32_BIT;
      opt.extend = ARM64_EXTEND_UXTW;
   }
   opt.shifttype = ARM64_SHIFT_LSL;
   return opt;
}

static INLINE arm64_arith_option_t
common_arm64_arith_option_extend(ARM64Reg rd, arm64_extend_specifier_t extend_type, uint32_t shift)
{
   arm64_arith_option_t opt;
   opt.dest_reg = rd;
   opt.width = common_arm64_is_64bit(rd) ? ARM64_WIDTH_WIDTH64_BIT : ARM64_WIDTH_WIDTH32_BIT;
   opt.extend = extend_type;
   opt.type = ARM64_ARITH_TYPE_EXTENDED_REG;
   opt.shifttype = ARM64_SHIFT_LSL;
   opt.shift = shift;
   return opt;
}

static INLINE arm64_arith_option_t common_arm64_arith_option_shift(ARM64Reg rd,
                                                                   arm64_shift_type_t shift_type,
                                                                   uint32_t shift)
{
   arm64_arith_option_t opt;
   opt.dest_reg = rd;
   opt.shift = shift;
   opt.shifttype = shift_type;
   opt.type = ARM64_ARITH_TYPE_SHIFTED_REG;
   if (common_arm64_is_64bit(rd))
   {
      opt.width = ARM64_WIDTH_WIDTH64_BIT;
      if (shift == 64)
         opt.shift = 0;
      opt.extend = ARM64_EXTEND_UXTX;
   }
   else
   {
      opt.width = ARM64_WIDTH_WIDTH32_BIT;
      if (shift == 32)
         opt.shift = 0;
      opt.extend = ARM64_EXTEND_UXTW;
   }
   return opt;
}

#define common_arm64_arith_option_get_reg(opt) ((opt).dest_reg)
#define common_arm64_arith_option_is_extended(opt) ((opt).type == ARM64_ARITH_TYPE_EXTENDED_REG)

static INLINE uint32_t common_arm64_arith_option_get_data(arm64_arith_option_t opt)
{
   switch (opt.type)
   {
      case ARM64_ARITH_TYPE_EXTENDED_REG:
         return ((uint32_t)opt.extend << 13) | (opt.shift << 10);
      case ARM64_ARITH_TYPE_SHIFTED_REG:
         return ((uint32_t)opt.shifttype << 22) | (opt.shift << 10);
      default:
         break;
   }
   return 0;
}

/* The encoding of a bitmask immediate; valid is false for a value that has none */
typedef struct arm64_logical_imm
{
   uint8_t r;
   uint8_t s;
   bool n;
   bool valid;
} arm64_logical_imm_t;

static INLINE arm64_logical_imm_t common_arm64_logical_imm_make(uint8_t r, uint8_t s, bool n)
{
   arm64_logical_imm_t imm;
   imm.r = r;
   imm.s = s;
   imm.n = n;
   imm.valid = true;
   return imm;
}

/* Finds the encoding of value for a register of the given size:
 *
 *    N   imms    immr    size        S             R
 *    1  ssssss  rrrrrr    64    UInt(ssssss)  UInt(rrrrrr)
 *    0  0sssss  xrrrrr    32    UInt(sssss)   UInt(rrrrr)
 *    0  10ssss  xxrrrr    16    UInt(ssss)    UInt(rrrr)
 *    0  110sss  xxxrrr     8    UInt(sss)     UInt(rrr)
 *    0  1110ss  xxxxrr     4    UInt(ss)      UInt(rr)
 *    0  11110s  xxxxxr     2    UInt(s)       UInt(r)
 * (s bits must not be all set)
 *
 * A pattern is constructed of size bits, where the least significant S+1 bits are set. The
 * pattern is rotated right by R, and repeated across a 32 or 64-bit value, depending on
 * destination register width. */
arm64_logical_imm_t common_arm64_logical_imm(uint64_t value, arm64_gpr_size_t size);

typedef struct arm64_emitter
{
   /* Where code will be emitted to, as it will run. */
   uint8_t *code;
   /* Past the end of the memory region we're allowed to emit to. Writes that would reach this
    * memory are refused and will set the write_failed flag instead. */
   uint8_t *code_end;
   uint8_t *last_cache_flush_end;
   /* Where the same memory is writable, as a distance from where it runs. */
   ptrdiff_t writable_region_diff;
   /* Set to true when a write would reach code_end. Must be cleared with
    * common_arm64_set_code_ptr() afterwards. */
   bool write_failed;
} arm64_emitter_t;

/* An argument of a called function: a register, or a value for its register */
typedef struct arm64_call_arg
{
   uint64_t imm;
   ARM64Reg reg;
   /* 0: a register, 4 or 8: a value of that many bytes */
   uint8_t size;
} arm64_call_arg_t;

static INLINE arm64_call_arg_t common_arm64_arg_reg(ARM64Reg reg)
{
   arm64_call_arg_t arg;
   arg.imm = 0;
   arg.reg = reg;
   arg.size = 0;
   return arg;
}

static INLINE arm64_call_arg_t common_arm64_arg_imm32(uint64_t imm)
{
   arm64_call_arg_t arg;
   arg.imm = imm;
   arg.reg = ARM64_REG_INVALID_REG;
   arg.size = 4;
   return arg;
}

static INLINE arm64_call_arg_t common_arm64_arg_imm64(uint64_t imm)
{
   arm64_call_arg_t arg;
   arg.imm = imm;
   arg.reg = ARM64_REG_INVALID_REG;
   arg.size = 8;
   return arg;
}

#define common_arm64_arg_ptr(ptr) common_arm64_arg_imm64((uint64_t)(uintptr_t)(const void *)(ptr))

/* An emitter writing to [code, code_end), where the code also runs */
static INLINE arm64_emitter_t common_arm64_emitter(uint8_t *code, uint8_t *code_end)
{
   arm64_emitter_t e;
   e.code = code;
   e.code_end = code_end;
   e.last_cache_flush_end = code;
   e.writable_region_diff = 0;
   e.write_failed = false;
   return e;
}

#define common_arm64_get_code_ptr(e) ((const uint8_t *)(e)->code)

void common_arm64_set_code_ptr_unsafe(arm64_emitter_t *e, uint8_t *ptr, uint8_t *end,
                                      bool write_failed);
void common_arm64_set_code_ptr(arm64_emitter_t *e, uint8_t *ptr, uint8_t *end, bool write_failed);
void common_arm64_reserve_code_space(arm64_emitter_t *e, uint32_t bytes);
uint8_t *common_arm64_align_code16(arm64_emitter_t *e);
uint8_t *common_arm64_align_code_page(arm64_emitter_t *e);
void common_arm64_write32(arm64_emitter_t *e, uint32_t value);
void common_arm64_flush_icache(arm64_emitter_t *e);
void common_arm64_flush_icache_section(arm64_emitter_t *e, uint8_t *start, uint8_t *end);
void common_arm64_encode_compare_branch_inst(arm64_emitter_t *e, uint32_t op, ARM64Reg Rt,
                                             const void *ptr);
void common_arm64_encode_test_branch_inst(arm64_emitter_t *e, uint32_t op, ARM64Reg Rt,
                                          uint8_t bits, const void *ptr);
void common_arm64_encode_unconditional_branch_inst2(arm64_emitter_t *e, uint32_t op,
                                                    const void *ptr);
void common_arm64_encode_exception_inst(arm64_emitter_t *e, uint32_t instenc, uint32_t imm);
void common_arm64_encode_arithmetic_inst(arm64_emitter_t *e, uint32_t instenc, bool flags,
                                         ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm,
                                         arm64_arith_option_t Option);
void common_arm64_encode_arithmetic_carry_inst(arm64_emitter_t *e, uint32_t op, bool flags,
                                               ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_encode_cond_compare_imm_inst(arm64_emitter_t *e, uint32_t op, ARM64Reg Rn,
                                               uint32_t imm, uint32_t nzcv, CCFlags cond);
void common_arm64_encode_cond_compare_reg_inst(arm64_emitter_t *e, uint32_t op, ARM64Reg Rn,
                                               ARM64Reg Rm, uint32_t nzcv, CCFlags cond);
void common_arm64_encode_cond_select_inst(arm64_emitter_t *e, uint32_t instenc, ARM64Reg Rd,
                                          ARM64Reg Rn, ARM64Reg Rm, CCFlags cond);
void common_arm64_encode_data1_src_inst(arm64_emitter_t *e, uint32_t instenc, ARM64Reg Rd,
                                        ARM64Reg Rn);
void common_arm64_encode_data2_src_inst(arm64_emitter_t *e, uint32_t instenc, ARM64Reg Rd,
                                        ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_encode_data3_src_inst(arm64_emitter_t *e, uint32_t instenc, ARM64Reg Rd,
                                        ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra);
void common_arm64_encode_logical_inst(arm64_emitter_t *e, uint32_t instenc, ARM64Reg Rd,
                                      ARM64Reg Rn, ARM64Reg Rm, arm64_arith_option_t Shift);
void common_arm64_encode_load_register_inst(arm64_emitter_t *e, uint32_t bitop, ARM64Reg Rt,
                                            uint32_t imm);
void common_arm64_encode_load_store_exc_inst(arm64_emitter_t *e, uint32_t instenc, ARM64Reg Rs,
                                             ARM64Reg Rt2, ARM64Reg Rn, ARM64Reg Rt);
void common_arm64_encode_load_store_paired_inst(arm64_emitter_t *e, uint32_t op, ARM64Reg Rt,
                                                ARM64Reg Rt2, ARM64Reg Rn, uint32_t imm);
void common_arm64_encode_load_store_indexed_inst2(arm64_emitter_t *e, uint32_t op, uint32_t op2,
                                                  ARM64Reg Rt, ARM64Reg Rn, int32_t imm);
void common_arm64_encode_load_store_indexed_inst1(arm64_emitter_t *e, uint32_t op, ARM64Reg Rt,
                                                  ARM64Reg Rn, int32_t imm, uint8_t size);
void common_arm64_encode_mov_wide_inst(arm64_emitter_t *e, uint32_t op, ARM64Reg Rd, uint32_t imm,
                                       arm64_shift_amount_t pos);
void common_arm64_encode_bitfield_mov_inst(arm64_emitter_t *e, uint32_t op, ARM64Reg Rd,
                                           ARM64Reg Rn, uint32_t immr, uint32_t imms);
void common_arm64_encode_load_store_register_offset(arm64_emitter_t *e, uint32_t size, uint32_t opc,
                                                    ARM64Reg Rt, ARM64Reg Rn,
                                                    arm64_arith_option_t Rm);
void common_arm64_encode_add_sub_imm_inst(arm64_emitter_t *e, uint32_t op, bool flags,
                                          uint32_t shift, uint32_t imm, ARM64Reg Rn, ARM64Reg Rd);
void common_arm64_encode_logical_imm_inst(arm64_emitter_t *e, uint32_t op, ARM64Reg Rd, ARM64Reg Rn,
                                          arm64_logical_imm_t imm);
void common_arm64_encode_load_store_pair(arm64_emitter_t *e, uint32_t op, uint32_t load,
                                         arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rt2,
                                         ARM64Reg Rn, int32_t imm);
void common_arm64_encode_address_inst(arm64_emitter_t *e, uint32_t op, ARM64Reg Rd, int32_t imm);
void common_arm64_encode_load_store_unscaled(arm64_emitter_t *e, uint32_t size, uint32_t op,
                                             ARM64Reg Rt, ARM64Reg Rn, int32_t imm);
/* arm64_fixup_branch_t branching */
void common_arm64_set_jump_target(arm64_emitter_t *e, arm64_fixup_branch_t branch);
arm64_fixup_branch_t common_arm64_write_fixup_branch(arm64_emitter_t *e);
arm64_fixup_branch_t common_arm64_cbz(arm64_emitter_t *e, ARM64Reg Rt);
arm64_fixup_branch_t common_arm64_cbnz(arm64_emitter_t *e, ARM64Reg Rt);
arm64_fixup_branch_t common_arm64_b_cc(arm64_emitter_t *e, CCFlags cond);
arm64_fixup_branch_t common_arm64_tbz(arm64_emitter_t *e, ARM64Reg Rt, uint8_t bit);
arm64_fixup_branch_t common_arm64_tbnz(arm64_emitter_t *e, ARM64Reg Rt, uint8_t bit);
arm64_fixup_branch_t common_arm64_b(arm64_emitter_t *e);
arm64_fixup_branch_t common_arm64_bl(arm64_emitter_t *e);
/* Conditional Branch */
void common_arm64_b_cc_to(arm64_emitter_t *e, CCFlags cond, const void *ptr);
void common_arm64_quick_call_function(arm64_emitter_t *e, ARM64Reg scratchreg, const void *func);
/* System */
void common_arm64_msr_imm(arm64_emitter_t *e, arm64_pstate_field_t field, uint8_t imm);
void common_arm64_msr(arm64_emitter_t *e, arm64_pstate_field_t field, ARM64Reg Rt);
void common_arm64_mrs(arm64_emitter_t *e, ARM64Reg Rt, arm64_pstate_field_t field);
void common_arm64_cntvct(arm64_emitter_t *e, ARM64Reg Rt);
/* Add/Subtract (extended register) */
void common_arm64_add(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_adds(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_sub(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_subs(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_cmn(arm64_emitter_t *e, ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_cmn_opt(arm64_emitter_t *e, ARM64Reg Rn, ARM64Reg Rm,
                          arm64_arith_option_t Option);
void common_arm64_cmp(arm64_emitter_t *e, ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_cmp_opt(arm64_emitter_t *e, ARM64Reg Rn, ARM64Reg Rm,
                          arm64_arith_option_t Option);
void common_arm64_mov_opt(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rm, arm64_arith_option_t Shift);
void common_arm64_mov(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rm);
void common_arm64_mvn(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rm);
void common_arm64_lsl(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rm, int shift);
void common_arm64_lsr(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rm, int shift);
void common_arm64_asr(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rm, int shift);
void common_arm64_ror(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rm, int shift);
void common_arm64_tst_imm(arm64_emitter_t *e, ARM64Reg Rn, arm64_logical_imm_t imm);
void common_arm64_cmp_imm(arm64_emitter_t *e, ARM64Reg Rn, uint32_t imm, bool shift);
void common_arm64_cmn_imm(arm64_emitter_t *e, ARM64Reg Rn, uint32_t imm, bool shift);
void common_arm64_bfi(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint32_t lsb, uint32_t width);
void common_arm64_bfxil(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint32_t lsb, uint32_t width);
void common_arm64_ubfiz(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint32_t lsb, uint32_t width);
void common_arm64_extr(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, uint32_t shift);
void common_arm64_sxtw(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_stxr(arm64_emitter_t *e, ARM64Reg Rs, ARM64Reg Rt, ARM64Reg Rn);
void common_arm64_stlxr(arm64_emitter_t *e, ARM64Reg Rs, ARM64Reg Rt, ARM64Reg Rn);
void common_arm64_stxp(arm64_emitter_t *e, ARM64Reg Rs, ARM64Reg Rt, ARM64Reg Rt2, ARM64Reg Rn);
void common_arm64_stlxp(arm64_emitter_t *e, ARM64Reg Rs, ARM64Reg Rt, ARM64Reg Rt2, ARM64Reg Rn);
void common_arm64_ldxr(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rn);
void common_arm64_ldaxr(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rn);
void common_arm64_ldxp(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rt2, ARM64Reg Rn);
void common_arm64_ldaxp(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rt2, ARM64Reg Rn);
void common_arm64_stlr(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rn);
void common_arm64_ldar(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rn);
/* Load/Store register (immediate post-indexed) */
/* XXX: Most of these support vectors */
void common_arm64_strb(arm64_emitter_t *e, arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rn,
                       int32_t imm);
void common_arm64_ldrb(arm64_emitter_t *e, arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rn,
                       int32_t imm);
void common_arm64_ldrsb(arm64_emitter_t *e, arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rn,
                        int32_t imm);
void common_arm64_strh(arm64_emitter_t *e, arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rn,
                       int32_t imm);
void common_arm64_ldrh(arm64_emitter_t *e, arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rn,
                       int32_t imm);
void common_arm64_ldrsh(arm64_emitter_t *e, arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rn,
                        int32_t imm);
void common_arm64_str(arm64_emitter_t *e, arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rn,
                      int32_t imm);
void common_arm64_ldr(arm64_emitter_t *e, arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rn,
                      int32_t imm);
void common_arm64_ldrsw(arm64_emitter_t *e, arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rn,
                        int32_t imm);
void common_arm64_ldrsb_reg(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rn, arm64_arith_option_t Rm);
void common_arm64_ldrsh_reg(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rn, arm64_arith_option_t Rm);
void common_arm64_str_reg(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rn, arm64_arith_option_t Rm);
void common_arm64_ldr_reg(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rn, arm64_arith_option_t Rm);
void common_arm64_ldursb(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rn, int32_t imm);
void common_arm64_ldursh(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rn, int32_t imm);
void common_arm64_stur(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rn, int32_t imm);
void common_arm64_ldur(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rn, int32_t imm);
void common_arm64_ldursw(arm64_emitter_t *e, ARM64Reg Rt, ARM64Reg Rn, int32_t imm);
/* This is using a hand-rolled algorithm. The goal is zero memory allocations, not necessarily */
/* the best JIT-time time complexity. (The number of moves is usually very small.) */
void common_arm64_movi2r(arm64_emitter_t *e, ARM64Reg Rd, uint64_t imm);
bool common_arm64_movi2r2(arm64_emitter_t *e, ARM64Reg Rd, uint64_t imm1, uint64_t imm2);
void common_arm64_abi_push_registers(arm64_emitter_t *e, uint32_t registers);
void common_arm64_abi_pop_registers(arm64_emitter_t *e, uint32_t registers, uint32_t ignore_mask);
/* Float Emitter */
void common_arm64_fp_emit_load_store_immediate(arm64_emitter_t *e, uint8_t size, uint32_t opc,
                                               arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rn,
                                               int32_t imm);
void common_arm64_fp_emit_scalar2_source(arm64_emitter_t *e, bool M, bool S, uint32_t type,
                                         uint32_t opcode, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_fp_emit_scalar_three_same(arm64_emitter_t *e, bool U, uint32_t size,
                                            uint32_t opcode, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_fp_emit_three_same(arm64_emitter_t *e, bool U, uint32_t size, uint32_t opcode,
                                     ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_fp_emit2_reg_misc(arm64_emitter_t *e, bool Q, bool U, uint32_t size,
                                    uint32_t opcode, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_emit_load_store_single_structure(arm64_emitter_t *e, bool L, bool R,
                                                      uint32_t opcode, bool S, uint32_t size,
                                                      ARM64Reg Rt, ARM64Reg Rn);
void common_arm64_fp_emit_load_store_single_structure_post(arm64_emitter_t *e, bool L, bool R,
                                                           uint32_t opcode, bool S, uint32_t size,
                                                           ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_fp_emit1_source(arm64_emitter_t *e, bool M, bool S, uint32_t type,
                                  uint32_t opcode, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_emit_conversion(arm64_emitter_t *e, bool sf, bool S, uint32_t type,
                                     uint32_t rmode, uint32_t opcode, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_emit_convert_scalar_to_int(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn,
                                                arm64_rounding_mode_t round, bool sign);
void common_arm64_fp_emit_compare(arm64_emitter_t *e, bool M, bool S, uint32_t op, uint32_t opcode2,
                                  ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_fp_emit_cond_select(arm64_emitter_t *e, bool M, bool S, CCFlags cond, ARM64Reg Rd,
                                      ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_fp_emit_permute(arm64_emitter_t *e, uint32_t size, uint32_t op, ARM64Reg Rd,
                                  ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_fp_emit_extract(arm64_emitter_t *e, uint32_t imm4, uint32_t op, ARM64Reg Rd,
                                  ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_fp_emit_scalar_imm(arm64_emitter_t *e, bool M, bool S, uint32_t type,
                                     uint32_t imm5, ARM64Reg Rd, uint32_t imm8);
void common_arm64_fp_emit_shift_imm(arm64_emitter_t *e, bool Q, bool U, uint32_t imm,
                                    uint32_t opcode, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_emit_load_store_multiple_structure(arm64_emitter_t *e, uint32_t size, bool L,
                                                        uint32_t opcode, ARM64Reg Rt, ARM64Reg Rn);
void common_arm64_fp_emit_load_store_multiple_structure_post(arm64_emitter_t *e, uint32_t size,
                                                             bool L, uint32_t opcode, ARM64Reg Rt,
                                                             ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_fp_emit_scalar1_source(arm64_emitter_t *e, bool M, bool S, uint32_t type,
                                         uint32_t opcode, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_emit_vectorx_element(arm64_emitter_t *e, bool U, uint32_t size, bool L,
                                          uint32_t opcode, bool H, ARM64Reg Rd, ARM64Reg Rn,
                                          ARM64Reg Rm);
void common_arm64_fp_emit_load_store_unscaled(arm64_emitter_t *e, uint32_t size, uint32_t op,
                                              ARM64Reg Rt, ARM64Reg Rn, int32_t imm);
void common_arm64_fp_encode_load_store_pair(arm64_emitter_t *e, uint32_t size, bool load,
                                            arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rt2,
                                            ARM64Reg Rn, int32_t imm);
void common_arm64_fp_encode_load_store_register_offset(arm64_emitter_t *e, uint32_t size, bool load,
                                                       ARM64Reg Rt, ARM64Reg Rn,
                                                       arm64_arith_option_t Rm);
void common_arm64_fp_encode_mod_imm(arm64_emitter_t *e, bool Q, uint8_t op, uint8_t cmode,
                                    uint8_t o2, ARM64Reg Rd, uint8_t abcdefgh);
/* Loadstore unscaled */
void common_arm64_fp_ldur(arm64_emitter_t *e, uint8_t size, ARM64Reg Rt, ARM64Reg Rn, int32_t imm);
void common_arm64_fp_stur(arm64_emitter_t *e, uint8_t size, ARM64Reg Rt, ARM64Reg Rn, int32_t imm);
/* Loadstore single structure */
void common_arm64_fp_ld1_lane(arm64_emitter_t *e, uint8_t size, ARM64Reg Rt, uint8_t index,
                              ARM64Reg Rn);
void common_arm64_fp_ld1_lane_post(arm64_emitter_t *e, uint8_t size, ARM64Reg Rt, uint8_t index,
                                   ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_fp_st1_lane(arm64_emitter_t *e, uint8_t size, ARM64Reg Rt, uint8_t index,
                              ARM64Reg Rn);
void common_arm64_fp_st1_lane_post(arm64_emitter_t *e, uint8_t size, ARM64Reg Rt, uint8_t index,
                                   ARM64Reg Rn, ARM64Reg Rm);
/* Loadstore multiple structure */
void common_arm64_fp_ld1(arm64_emitter_t *e, uint8_t size, uint8_t count, ARM64Reg Rt, ARM64Reg Rn);
void common_arm64_fp_ld1_post(arm64_emitter_t *e, uint8_t size, uint8_t count,
                              arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_fp_st1(arm64_emitter_t *e, uint8_t size, uint8_t count, ARM64Reg Rt, ARM64Reg Rn);
void common_arm64_fp_st1_post(arm64_emitter_t *e, uint8_t size, uint8_t count,
                              arm64_index_type_t type, ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm);
/* Scalar - 1 Source */
void common_arm64_fp_fmov(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, bool top);
void common_arm64_fp_fabs(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_fneg(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_fsqrt(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_frinti(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_frecpe(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_frsqrte(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn);
/* Scalar - pairwise */
void common_arm64_fp_faddp(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_fmaxp(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_fminp(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_fmaxnmp(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_fminnmp(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn);
/* Scalar - 2 Source */
void common_arm64_fp_add(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_fp_fadd(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_fp_fmul(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_fp_fsub(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_fp_fdiv(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_fp_fmax(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_fp_fmin(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_fp_fmaxnm(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_fp_fminnm(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_fp_fnmul(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
void common_arm64_fp_fmadd(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra);
void common_arm64_fp_fmsub(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra);
void common_arm64_fp_fnmadd(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra);
void common_arm64_fp_fnmsub(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra);
void common_arm64_fp_emit_scalar3_source(arm64_emitter_t *e, bool isDouble, ARM64Reg Rd,
                                         ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra, int opcode);
void common_arm64_fp_dup_elem(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn,
                              uint8_t index);
void common_arm64_fp_fabs_v(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_fcvtn(arm64_emitter_t *e, uint8_t dest_size, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_fcvtzs(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_fcvtzu(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_fneg_v(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_frecpe_v(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_frsqrte_v(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_not(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_rev16(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_rev32(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_rev64(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_scvtf_v(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_ucvtf_v(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_scvtf_v_fixed(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn,
                                   int scale);
void common_arm64_fp_ucvtf_v_fixed(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn,
                                   int scale);
/* Move */
void common_arm64_fp_dup(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_ins(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, uint8_t index, ARM64Reg Rn);
void common_arm64_fp_ins_elem(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, uint8_t index1,
                              ARM64Reg Rn, uint8_t index2);
void common_arm64_fp_umov(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn,
                          uint8_t index);
void common_arm64_fp_smov(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn,
                          uint8_t index);
/* One source */
void common_arm64_fp_fcvt(arm64_emitter_t *e, uint8_t size_to, uint8_t size_from, ARM64Reg Rd,
                          ARM64Reg Rn);
void common_arm64_fp_scvtf(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_ucvtf(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_scvtf_fixed(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, int scale);
void common_arm64_fp_ucvtf_fixed(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, int scale);
void common_arm64_fp_cmeq_zero(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_cmge_zero(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_cmgt_zero(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_cmle(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_cmlt(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_fcmeq_zero(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_fcmge_zero(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_fcmgt_zero(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_fcmle(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn);
void common_arm64_fp_fcmlt(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn);
/* Scalar shift by immediate */
void common_arm64_fp_shl(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint32_t shift);
void common_arm64_fp_urshr(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint32_t shift);
void common_arm64_fp_shl_v(arm64_emitter_t *e, uint8_t src_size, ARM64Reg Rd, ARM64Reg Rn,
                           uint32_t shift);
void common_arm64_fp_sshll_part(arm64_emitter_t *e, uint8_t src_size, ARM64Reg Rd, ARM64Reg Rn,
                                uint32_t shift, bool upper);
void common_arm64_fp_sshr(arm64_emitter_t *e, uint8_t src_size, ARM64Reg Rd, ARM64Reg Rn,
                          uint32_t shift);
void common_arm64_fp_urshr_v(arm64_emitter_t *e, uint8_t src_size, ARM64Reg Rd, ARM64Reg Rn,
                             uint32_t shift);
void common_arm64_fp_ushll_part(arm64_emitter_t *e, uint8_t src_size, ARM64Reg Rd, ARM64Reg Rn,
                                uint32_t shift, bool upper);
void common_arm64_fp_shrn_part(arm64_emitter_t *e, uint8_t dest_size, ARM64Reg Rd, ARM64Reg Rn,
                               uint32_t shift, bool upper);
/* vector x indexed element */
void common_arm64_fp_fmul_v_elem(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn,
                                 ARM64Reg Rm, uint8_t index);
void common_arm64_fp_fmla_elem(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, ARM64Reg Rn,
                               ARM64Reg Rm, uint8_t index);
/* Modified Immediate */
void common_arm64_fp_movi(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, uint64_t imm,
                          uint8_t shift);
void common_arm64_fp_orr_bic(arm64_emitter_t *e, uint8_t size, ARM64Reg Rd, uint8_t imm,
                             uint8_t shift, uint8_t op);
void common_arm64_fp_abi_push_registers(arm64_emitter_t *e, uint32_t registers, ARM64Reg tmp);
void common_arm64_fp_abi_pop_registers(arm64_emitter_t *e, uint32_t registers, ARM64Reg tmp);
void common_arm64_andi2r(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint64_t imm,
                         ARM64Reg scratch);
void common_arm64_orri2r(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint64_t imm,
                         ARM64Reg scratch);
void common_arm64_eori2r(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint64_t imm,
                         ARM64Reg scratch);
void common_arm64_andsi2r(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint64_t imm,
                          ARM64Reg scratch);
void common_arm64_add_immediate(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint64_t imm,
                                bool shift, bool negative, bool flags);
void common_arm64_addi2_r_internal(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint64_t imm,
                                   bool negative, bool flags, ARM64Reg scratch);
void common_arm64_cmpi2r(arm64_emitter_t *e, ARM64Reg Rn, uint64_t imm, ARM64Reg scratch);
bool common_arm64_try_addi2r(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint64_t imm);
bool common_arm64_try_subi2r(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint64_t imm);
bool common_arm64_try_cmpi2r(arm64_emitter_t *e, ARM64Reg Rn, uint64_t imm);
bool common_arm64_try_andi2r(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint64_t imm);
bool common_arm64_try_orri2r(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint64_t imm);
bool common_arm64_try_eori2r(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, uint64_t imm);
void common_arm64_fp_movi2f(arm64_emitter_t *e, ARM64Reg Rd, float value, ARM64Reg scratch,
                            bool negate);
/* TODO: Quite a few values could be generated easily using the MOVI instruction and friends. */
void common_arm64_fp_movi2fdup(arm64_emitter_t *e, ARM64Reg Rd, float value, ARM64Reg scratch);

#define common_arm64_encode_unconditional_branch_inst1(e, opc, op2, op3, op4, Rn) \
   common_arm64_write32((e), (0x6B << 25) | ((opc) << 21) | ((op2) << 16) | ((op3) << 10) | \
                                   (common_arm64_decode_reg((Rn)) << 5) | (op4))

#define common_arm64_encode_system_inst(e, op0, op1, CRn, CRm, op2, Rt) \
   common_arm64_write32((e), (0x354 << 22) | ((op0) << 19) | ((op1) << 16) | ((CRn) << 12) | \
                                   ((CRm) << 8) | ((op2) << 5) | common_arm64_decode_reg((Rt)))

/* Compare and Branch */
#define common_arm64_cbz_to(e, Rt, ptr) common_arm64_encode_compare_branch_inst((e), 0, (Rt), (ptr))

#define common_arm64_cbnz_to(e, Rt, ptr) \
   common_arm64_encode_compare_branch_inst((e), 1, (Rt), (ptr))

/* Test and Branch */
#define common_arm64_tbz_to(e, Rt, bits, ptr) \
   common_arm64_encode_test_branch_inst((e), 0, (Rt), (bits), (ptr))

#define common_arm64_tbnz_to(e, Rt, bits, ptr) \
   common_arm64_encode_test_branch_inst((e), 1, (Rt), (bits), (ptr))

/* Unconditional Branch */
#define common_arm64_b_to(e, ptr) common_arm64_encode_unconditional_branch_inst2((e), 0, (ptr))

#define common_arm64_bl_to(e, ptr) common_arm64_encode_unconditional_branch_inst2((e), 1, (ptr))

/* Unconditional Branch (register) */
#define common_arm64_br(e, Rn) \
   common_arm64_encode_unconditional_branch_inst1((e), 0, 0x1F, 0, 0, (Rn))

#define common_arm64_blr(e, Rn) \
   common_arm64_encode_unconditional_branch_inst1((e), 1, 0x1F, 0, 0, (Rn))

#define common_arm64_ret(e, Rn) \
   common_arm64_encode_unconditional_branch_inst1((e), 2, 0x1F, 0, 0, (Rn))

#define common_arm64_eret(e) \
   common_arm64_encode_unconditional_branch_inst1((e), 4, 0x1F, 0, 0, ARM64_REG_SP)

#define common_arm64_drps(e) \
   common_arm64_encode_unconditional_branch_inst1((e), 5, 0x1F, 0, 0, ARM64_REG_SP)

/* Exception generation */
#define common_arm64_svc(e, imm) common_arm64_encode_exception_inst((e), 0, (imm))

#define common_arm64_hvc(e, imm) common_arm64_encode_exception_inst((e), 1, (imm))

#define common_arm64_smc(e, imm) common_arm64_encode_exception_inst((e), 2, (imm))

#define common_arm64_brk(e, imm) common_arm64_encode_exception_inst((e), 3, (imm))

#define common_arm64_hlt(e, imm) common_arm64_encode_exception_inst((e), 4, (imm))

#define common_arm64_dcps1(e, imm) common_arm64_encode_exception_inst((e), 5, (imm))

#define common_arm64_dcps2(e, imm) common_arm64_encode_exception_inst((e), 6, (imm))

#define common_arm64_dcps3(e, imm) common_arm64_encode_exception_inst((e), 7, (imm))

#define common_arm64_hint(e, op) \
   common_arm64_encode_system_inst((e), 0, 3, 2, 0, ((uint32_t)((op))), ARM64_REG_WSP)

#define common_arm64_clrex(e) common_arm64_encode_system_inst((e), 0, 3, 3, 0, 2, ARM64_REG_WSP)

#define common_arm64_dsb(e, type) \
   common_arm64_encode_system_inst((e), 0, 3, 3, ((uint32_t)((type))), 4, ARM64_REG_WSP)

#define common_arm64_dmb(e, type) \
   common_arm64_encode_system_inst((e), 0, 3, 3, ((uint32_t)((type))), 5, ARM64_REG_WSP)

#define common_arm64_isb(e, type) \
   common_arm64_encode_system_inst((e), 0, 3, 3, ((uint32_t)((type))), 6, ARM64_REG_WSP)

#define common_arm64_add_opt(e, Rd, Rn, Rm, Option) \
   common_arm64_encode_arithmetic_inst((e), 0, false, (Rd), (Rn), (Rm), (Option))

#define common_arm64_adds_opt(e, Rd, Rn, Rm, Option) \
   common_arm64_encode_arithmetic_inst((e), 0, true, (Rd), (Rn), (Rm), (Option))

#define common_arm64_sub_opt(e, Rd, Rn, Rm, Option) \
   common_arm64_encode_arithmetic_inst((e), 1, false, (Rd), (Rn), (Rm), (Option))

#define common_arm64_subs_opt(e, Rd, Rn, Rm, Option) \
   common_arm64_encode_arithmetic_inst((e), 1, true, (Rd), (Rn), (Rm), (Option))

/* Add/Subtract (with carry) */
#define common_arm64_adc(e, Rd, Rn, Rm) \
   common_arm64_encode_arithmetic_carry_inst((e), 0, false, (Rd), (Rn), (Rm))

#define common_arm64_adcs(e, Rd, Rn, Rm) \
   common_arm64_encode_arithmetic_carry_inst((e), 0, true, (Rd), (Rn), (Rm))

#define common_arm64_sbc(e, Rd, Rn, Rm) \
   common_arm64_encode_arithmetic_carry_inst((e), 1, false, (Rd), (Rn), (Rm))

#define common_arm64_sbcs(e, Rd, Rn, Rm) \
   common_arm64_encode_arithmetic_carry_inst((e), 1, true, (Rd), (Rn), (Rm))

/* Conditional Compare (immediate) */
#define common_arm64_ccmn_imm(e, Rn, imm, nzcv, cond) \
   common_arm64_encode_cond_compare_imm_inst((e), 0, (Rn), (imm), (nzcv), (cond))

#define common_arm64_ccmp_imm(e, Rn, imm, nzcv, cond) \
   common_arm64_encode_cond_compare_imm_inst((e), 1, (Rn), (imm), (nzcv), (cond))

/* Conditiona Compare (register) */
#define common_arm64_ccmn(e, Rn, Rm, nzcv, cond) \
   common_arm64_encode_cond_compare_reg_inst((e), 0, (Rn), (Rm), (nzcv), (cond))

#define common_arm64_ccmp(e, Rn, Rm, nzcv, cond) \
   common_arm64_encode_cond_compare_reg_inst((e), 1, (Rn), (Rm), (nzcv), (cond))

/* Conditional Select */
#define common_arm64_csel(e, Rd, Rn, Rm, cond) \
   common_arm64_encode_cond_select_inst((e), 0, (Rd), (Rn), (Rm), (cond))

#define common_arm64_csinc(e, Rd, Rn, Rm, cond) \
   common_arm64_encode_cond_select_inst((e), 1, (Rd), (Rn), (Rm), (cond))

#define common_arm64_csinv(e, Rd, Rn, Rm, cond) \
   common_arm64_encode_cond_select_inst((e), 2, (Rd), (Rn), (Rm), (cond))

#define common_arm64_csneg(e, Rd, Rn, Rm, cond) \
   common_arm64_encode_cond_select_inst((e), 3, (Rd), (Rn), (Rm), (cond))

/* Data-Processing 1 source */
#define common_arm64_rbit(e, Rd, Rn) common_arm64_encode_data1_src_inst((e), 0, (Rd), (Rn))

#define common_arm64_rev16(e, Rd, Rn) common_arm64_encode_data1_src_inst((e), 1, (Rd), (Rn))

#define common_arm64_rev32(e, Rd, Rn) common_arm64_encode_data1_src_inst((e), 2, (Rd), (Rn))

#define common_arm64_rev64(e, Rd, Rn) common_arm64_encode_data1_src_inst((e), 3, (Rd), (Rn))

#define common_arm64_clz(e, Rd, Rn) common_arm64_encode_data1_src_inst((e), 4, (Rd), (Rn))

#define common_arm64_cls(e, Rd, Rn) common_arm64_encode_data1_src_inst((e), 5, (Rd), (Rn))

/* Data-Processing 2 source */
#define common_arm64_udiv(e, Rd, Rn, Rm) \
   common_arm64_encode_data2_src_inst((e), 0, (Rd), (Rn), (Rm))

#define common_arm64_sdiv(e, Rd, Rn, Rm) \
   common_arm64_encode_data2_src_inst((e), 1, (Rd), (Rn), (Rm))

#define common_arm64_lslv(e, Rd, Rn, Rm) \
   common_arm64_encode_data2_src_inst((e), 2, (Rd), (Rn), (Rm))

#define common_arm64_lsrv(e, Rd, Rn, Rm) \
   common_arm64_encode_data2_src_inst((e), 3, (Rd), (Rn), (Rm))

#define common_arm64_asrv(e, Rd, Rn, Rm) \
   common_arm64_encode_data2_src_inst((e), 4, (Rd), (Rn), (Rm))

#define common_arm64_rorv(e, Rd, Rn, Rm) \
   common_arm64_encode_data2_src_inst((e), 5, (Rd), (Rn), (Rm))

#define common_arm64_crc32b(e, Rd, Rn, Rm) \
   common_arm64_encode_data2_src_inst((e), 6, (Rd), (Rn), (Rm))

#define common_arm64_crc32h(e, Rd, Rn, Rm) \
   common_arm64_encode_data2_src_inst((e), 7, (Rd), (Rn), (Rm))

#define common_arm64_crc32w(e, Rd, Rn, Rm) \
   common_arm64_encode_data2_src_inst((e), 8, (Rd), (Rn), (Rm))

#define common_arm64_crc32cb(e, Rd, Rn, Rm) \
   common_arm64_encode_data2_src_inst((e), 9, (Rd), (Rn), (Rm))

#define common_arm64_crc32ch(e, Rd, Rn, Rm) \
   common_arm64_encode_data2_src_inst((e), 10, (Rd), (Rn), (Rm))

#define common_arm64_crc32cw(e, Rd, Rn, Rm) \
   common_arm64_encode_data2_src_inst((e), 11, (Rd), (Rn), (Rm))

#define common_arm64_crc32x(e, Rd, Rn, Rm) \
   common_arm64_encode_data2_src_inst((e), 12, (Rd), (Rn), (Rm))

#define common_arm64_crc32cx(e, Rd, Rn, Rm) \
   common_arm64_encode_data2_src_inst((e), 13, (Rd), (Rn), (Rm))

/* Data-Processing 3 source */
#define common_arm64_madd(e, Rd, Rn, Rm, Ra) \
   common_arm64_encode_data3_src_inst((e), 0, (Rd), (Rn), (Rm), (Ra))

#define common_arm64_msub(e, Rd, Rn, Rm, Ra) \
   common_arm64_encode_data3_src_inst((e), 1, (Rd), (Rn), (Rm), (Ra))

#define common_arm64_smaddl(e, Rd, Rn, Rm, Ra) \
   common_arm64_encode_data3_src_inst((e), 2, (Rd), (Rn), (Rm), (Ra))

#define common_arm64_smull(e, Rd, Rn, Rm) common_arm64_smaddl((e), (Rd), (Rn), (Rm), ARM64_REG_SP)

#define common_arm64_smsubl(e, Rd, Rn, Rm, Ra) \
   common_arm64_encode_data3_src_inst((e), 3, (Rd), (Rn), (Rm), (Ra))

#define common_arm64_smulh(e, Rd, Rn, Rm) \
   common_arm64_encode_data3_src_inst((e), 4, (Rd), (Rn), (Rm), ARM64_REG_SP)

#define common_arm64_umaddl(e, Rd, Rn, Rm, Ra) \
   common_arm64_encode_data3_src_inst((e), 5, (Rd), (Rn), (Rm), (Ra))

#define common_arm64_umull(e, Rd, Rn, Rm) common_arm64_umaddl((e), (Rd), (Rn), (Rm), ARM64_REG_SP)

#define common_arm64_umsubl(e, Rd, Rn, Rm, Ra) \
   common_arm64_encode_data3_src_inst((e), 6, (Rd), (Rn), (Rm), (Ra))

#define common_arm64_umulh(e, Rd, Rn, Rm) \
   common_arm64_encode_data3_src_inst((e), 7, (Rd), (Rn), (Rm), ARM64_REG_SP)

#define common_arm64_mul(e, Rd, Rn, Rm) \
   common_arm64_encode_data3_src_inst((e), 0, (Rd), (Rn), (Rm), ARM64_REG_SP)

#define common_arm64_mneg(e, Rd, Rn, Rm) \
   common_arm64_encode_data3_src_inst((e), 1, (Rd), (Rn), (Rm), ARM64_REG_SP)

/* Logical (shifted register) */
#define common_arm64_and_opt(e, Rd, Rn, Rm, Shift) \
   common_arm64_encode_logical_inst((e), 0, (Rd), (Rn), (Rm), (Shift))

#define common_arm64_bic_opt(e, Rd, Rn, Rm, Shift) \
   common_arm64_encode_logical_inst((e), 1, (Rd), (Rn), (Rm), (Shift))

#define common_arm64_orr_opt(e, Rd, Rn, Rm, Shift) \
   common_arm64_encode_logical_inst((e), 2, (Rd), (Rn), (Rm), (Shift))

#define common_arm64_orn_opt(e, Rd, Rn, Rm, Shift) \
   common_arm64_encode_logical_inst((e), 3, (Rd), (Rn), (Rm), (Shift))

#define common_arm64_eor_opt(e, Rd, Rn, Rm, Shift) \
   common_arm64_encode_logical_inst((e), 4, (Rd), (Rn), (Rm), (Shift))

#define common_arm64_eon_opt(e, Rd, Rn, Rm, Shift) \
   common_arm64_encode_logical_inst((e), 5, (Rd), (Rn), (Rm), (Shift))

#define common_arm64_ands_opt(e, Rd, Rn, Rm, Shift) \
   common_arm64_encode_logical_inst((e), 6, (Rd), (Rn), (Rm), (Shift))

#define common_arm64_bics_opt(e, Rd, Rn, Rm, Shift) \
   common_arm64_encode_logical_inst((e), 7, (Rd), (Rn), (Rm), (Shift))

/* Logical (immediate) */
#define common_arm64_and_imm(e, Rd, Rn, imm) \
   common_arm64_encode_logical_imm_inst((e), 0, (Rd), (Rn), (imm))

#define common_arm64_ands_imm(e, Rd, Rn, imm) \
   common_arm64_encode_logical_imm_inst((e), 3, (Rd), (Rn), (imm))

#define common_arm64_eor_imm(e, Rd, Rn, imm) \
   common_arm64_encode_logical_imm_inst((e), 2, (Rd), (Rn), (imm))

#define common_arm64_orr_imm(e, Rd, Rn, imm) \
   common_arm64_encode_logical_imm_inst((e), 1, (Rd), (Rn), (imm))

/* Add/subtract (immediate) */
#define common_arm64_add_imm(e, Rd, Rn, imm, shift) \
   common_arm64_encode_add_sub_imm_inst((e), 0, false, (shift), (imm), (Rn), (Rd))

#define common_arm64_adds_imm(e, Rd, Rn, imm, shift) \
   common_arm64_encode_add_sub_imm_inst((e), 0, true, (shift), (imm), (Rn), (Rd))

#define common_arm64_sub_imm(e, Rd, Rn, imm, shift) \
   common_arm64_encode_add_sub_imm_inst((e), 1, false, (shift), (imm), (Rn), (Rd))

#define common_arm64_subs_imm(e, Rd, Rn, imm, shift) \
   common_arm64_encode_add_sub_imm_inst((e), 1, true, (shift), (imm), (Rn), (Rd))

/* Data Processing (Immediate) */
#define common_arm64_movz(e, Rd, imm, pos) \
   common_arm64_encode_mov_wide_inst((e), 2, (Rd), (imm), (pos))

#define common_arm64_movn(e, Rd, imm, pos) \
   common_arm64_encode_mov_wide_inst((e), 0, (Rd), (imm), (pos))

#define common_arm64_movk(e, Rd, imm, pos) \
   common_arm64_encode_mov_wide_inst((e), 3, (Rd), (imm), (pos))

/* Bitfield move */
#define common_arm64_bfm(e, Rd, Rn, immr, imms) \
   common_arm64_encode_bitfield_mov_inst((e), 1, (Rd), (Rn), (immr), (imms))

#define common_arm64_sbfm(e, Rd, Rn, immr, imms) \
   common_arm64_encode_bitfield_mov_inst((e), 0, (Rd), (Rn), (immr), (imms))

#define common_arm64_ubfm(e, Rd, Rn, immr, imms) \
   common_arm64_encode_bitfield_mov_inst((e), 2, (Rd), (Rn), (immr), (imms))

#define common_arm64_sxtb(e, Rd, Rn) common_arm64_sbfm((e), (Rd), (Rn), 0, 7)

#define common_arm64_sxth(e, Rd, Rn) common_arm64_sbfm((e), (Rd), (Rn), 0, 15)

#define common_arm64_uxtb(e, Rd, Rn) common_arm64_ubfm((e), (Rd), (Rn), 0, 7)

#define common_arm64_uxth(e, Rd, Rn) common_arm64_ubfm((e), (Rd), (Rn), 0, 15)

/* Load Register (Literal) */
#define common_arm64_ldr_literal(e, Rt, imm) \
   common_arm64_encode_load_register_inst((e), 0, (Rt), (imm))

#define common_arm64_ldrsw_literal(e, Rt, imm) \
   common_arm64_encode_load_register_inst((e), 2, (Rt), (imm))

#define common_arm64_prfm_literal(e, Rt, imm) \
   common_arm64_encode_load_register_inst((e), 3, (Rt), (imm))

/* Load/Store pair */
#define common_arm64_ldp(e, type, Rt, Rt2, Rn, imm) \
   common_arm64_encode_load_store_pair((e), 0, 1, (type), (Rt), (Rt2), (Rn), (imm))

#define common_arm64_ldpsw(e, type, Rt, Rt2, Rn, imm) \
   common_arm64_encode_load_store_pair((e), 1, 1, (type), (Rt), (Rt2), (Rn), (imm))

#define common_arm64_stp(e, type, Rt, Rt2, Rn, imm) \
   common_arm64_encode_load_store_pair((e), 0, 0, (type), (Rt), (Rt2), (Rn), (imm))

/* Load/Store Exclusive */
#define common_arm64_stxrb(e, Rs, Rt, Rn) \
   common_arm64_encode_load_store_exc_inst((e), 0, (Rs), ARM64_REG_SP, (Rt), (Rn))

#define common_arm64_stlxrb(e, Rs, Rt, Rn) \
   common_arm64_encode_load_store_exc_inst((e), 1, (Rs), ARM64_REG_SP, (Rt), (Rn))

#define common_arm64_ldxrb(e, Rt, Rn) \
   common_arm64_encode_load_store_exc_inst((e), 2, ARM64_REG_SP, ARM64_REG_SP, (Rt), (Rn))

#define common_arm64_ldaxrb(e, Rt, Rn) \
   common_arm64_encode_load_store_exc_inst((e), 3, ARM64_REG_SP, ARM64_REG_SP, (Rt), (Rn))

#define common_arm64_stlrb(e, Rt, Rn) \
   common_arm64_encode_load_store_exc_inst((e), 4, ARM64_REG_SP, ARM64_REG_SP, (Rt), (Rn))

#define common_arm64_ldarb(e, Rt, Rn) \
   common_arm64_encode_load_store_exc_inst((e), 5, ARM64_REG_SP, ARM64_REG_SP, (Rt), (Rn))

#define common_arm64_stxrh(e, Rs, Rt, Rn) \
   common_arm64_encode_load_store_exc_inst((e), 6, (Rs), ARM64_REG_SP, (Rt), (Rn))

#define common_arm64_stlxrh(e, Rs, Rt, Rn) \
   common_arm64_encode_load_store_exc_inst((e), 7, (Rs), ARM64_REG_SP, (Rt), (Rn))

#define common_arm64_ldxrh(e, Rt, Rn) \
   common_arm64_encode_load_store_exc_inst((e), 8, ARM64_REG_SP, ARM64_REG_SP, (Rt), (Rn))

#define common_arm64_ldaxrh(e, Rt, Rn) \
   common_arm64_encode_load_store_exc_inst((e), 9, ARM64_REG_SP, ARM64_REG_SP, (Rt), (Rn))

#define common_arm64_stlrh(e, Rt, Rn) \
   common_arm64_encode_load_store_exc_inst((e), 10, ARM64_REG_SP, ARM64_REG_SP, (Rt), (Rn))

#define common_arm64_ldarh(e, Rt, Rn) \
   common_arm64_encode_load_store_exc_inst((e), 11, ARM64_REG_SP, ARM64_REG_SP, (Rt), (Rn))

/* Load/Store no-allocate pair (offset) */
#define common_arm64_stnp(e, Rt, Rt2, Rn, imm) \
   common_arm64_encode_load_store_paired_inst((e), 0xA0, (Rt), (Rt2), (Rn), (imm))

#define common_arm64_ldnp(e, Rt, Rt2, Rn, imm) \
   common_arm64_encode_load_store_paired_inst((e), 0xA1, (Rt), (Rt2), (Rn), (imm))

/* Load/Store register (register offset) */
#define common_arm64_strb_reg(e, Rt, Rn, Rm) \
   common_arm64_encode_load_store_register_offset((e), 0, 0, (Rt), (Rn), (Rm))

#define common_arm64_ldrb_reg(e, Rt, Rn, Rm) \
   common_arm64_encode_load_store_register_offset((e), 0, 1, (Rt), (Rn), (Rm))

#define common_arm64_strh_reg(e, Rt, Rn, Rm) \
   common_arm64_encode_load_store_register_offset((e), 1, 0, (Rt), (Rn), (Rm))

#define common_arm64_ldrh_reg(e, Rt, Rn, Rm) \
   common_arm64_encode_load_store_register_offset((e), 1, 1, (Rt), (Rn), (Rm))

#define common_arm64_ldrsw_reg(e, Rt, Rn, Rm) \
   common_arm64_encode_load_store_register_offset((e), 2, 2, (Rt), (Rn), (Rm))

#define common_arm64_prfm_reg(e, Rt, Rn, Rm) \
   common_arm64_encode_load_store_register_offset((e), 3, 2, (Rt), (Rn), (Rm))

/* Load/Store register (unscaled offset) */
#define common_arm64_sturb(e, Rt, Rn, imm) \
   common_arm64_encode_load_store_unscaled((e), 0, 0, (Rt), (Rn), (imm))

#define common_arm64_ldurb(e, Rt, Rn, imm) \
   common_arm64_encode_load_store_unscaled((e), 0, 1, (Rt), (Rn), (imm))

#define common_arm64_sturh(e, Rt, Rn, imm) \
   common_arm64_encode_load_store_unscaled((e), 1, 0, (Rt), (Rn), (imm))

#define common_arm64_ldurh(e, Rt, Rn, imm) \
   common_arm64_encode_load_store_unscaled((e), 1, 1, (Rt), (Rn), (imm))

/* Address of label/page PC-relative */
#define common_arm64_adr(e, Rd, imm) common_arm64_encode_address_inst((e), 0, (Rd), (imm))

#define common_arm64_adrp(e, Rd, imm) \
   common_arm64_encode_address_inst((e), 1, (Rd), ((int32_t)((imm) >> 12)))

#define common_arm64_fp_emit_copy(e, Q, op, imm5, imm4, Rd, Rn) \
   common_arm64_write32((e), ((Q) << 30) | ((op) << 29) | (0x7 << 25) | ((imm5) << 16) | \
                                   ((imm4) << 11) | (1 << 10) | \
                                   (common_arm64_decode_reg((Rn)) << 5) | \
                                   common_arm64_decode_reg((Rd)))

#define common_arm64_fp_emit_scalar2_reg_misc(e, U, size, opcode, Rd, Rn) \
   common_arm64_write32((e), (1 << 30) | ((U) << 29) | (0xF1 << 21) | ((size) << 22) | \
                                   ((opcode) << 12) | (1 << 11) | \
                                   (common_arm64_decode_reg((Rn)) << 5) | \
                                   common_arm64_decode_reg((Rd)))

#define common_arm64_fp_emit_scalar_pairwise(e, U, size, opcode, Rd, Rn) \
   common_arm64_write32((e), (1 << 30) | ((U) << 29) | (0x1E3 << 20) | ((size) << 22) | \
                                   ((opcode) << 12) | (1 << 11) | \
                                   (common_arm64_decode_reg((Rn)) << 5) | \
                                   common_arm64_decode_reg((Rd)))

#define common_arm64_fp_fcvts(e, Rd, Rn, round) \
   common_arm64_fp_emit_convert_scalar_to_int((e), (Rd), (Rn), (round), false)

#define common_arm64_fp_fcvtu(e, Rd, Rn, round) \
   common_arm64_fp_emit_convert_scalar_to_int((e), (Rd), (Rn), (round), true)

#define common_arm64_fp_emit_conversion2(e, sf, S, direction, type, rmode, opcode, scale, Rd, Rn) \
   common_arm64_write32((e), ((sf) << 31) | ((S) << 29) | (0xF0 << 21) | ((direction) << 21) | \
                                   ((type) << 22) | ((rmode) << 19) | ((opcode) << 16) | \
                                   ((scale) << 10) | (common_arm64_decode_reg((Rn)) << 5) | \
                                   common_arm64_decode_reg((Rd)))

#define common_arm64_fp_emit_scalar_shift_imm(e, U, imm, opcode, Rd, Rn) \
   common_arm64_write32((e), (1 << 30) | ((U) << 29) | (0x3E << 23) | ((imm) << 16) | \
                                   ((opcode) << 11) | (1 << 10) | \
                                   (common_arm64_decode_reg((Rn)) << 5) | \
                                   common_arm64_decode_reg((Rd)))

#define common_arm64_fp_ldr(e, size, type, Rt, Rn, imm) \
   common_arm64_fp_emit_load_store_immediate((e), (size), 1, (type), (Rt), (Rn), (imm))

#define common_arm64_fp_str(e, size, type, Rt, Rn, imm) \
   common_arm64_fp_emit_load_store_immediate((e), (size), 0, (type), (Rt), (Rn), (imm))

#define common_arm64_fp_ld1r(e, size, Rt, Rn) \
   common_arm64_fp_emit_load_store_single_structure((e), 1, 0, 6, 0, \
                                                    common_arm64_int_log2((size)) - 3, (Rt), (Rn))

#define common_arm64_fp_ld2r(e, size, Rt, Rn) \
   common_arm64_fp_emit_load_store_single_structure((e), 1, 1, 6, 0, \
                                                    common_arm64_int_log2((size)) - 3, (Rt), (Rn))

#define common_arm64_fp_ld1r_post(e, size, Rt, Rn, Rm) \
   common_arm64_fp_emit_load_store_single_structure_post( \
         (e), 1, 0, 6, 0, common_arm64_int_log2((size)) - 3, (Rt), (Rn), (Rm))

#define common_arm64_fp_ld2r_post(e, size, Rt, Rn, Rm) \
   common_arm64_fp_emit_load_store_single_structure_post( \
         (e), 1, 1, 6, 0, common_arm64_int_log2((size)) - 3, (Rt), (Rn), (Rm))

/* Loadstore paired */
#define common_arm64_fp_ldp(e, size, type, Rt, Rt2, Rn, imm) \
   common_arm64_fp_encode_load_store_pair((e), (size), true, (type), (Rt), (Rt2), (Rn), (imm))

#define common_arm64_fp_stp(e, size, type, Rt, Rt2, Rn, imm) \
   common_arm64_fp_encode_load_store_pair((e), (size), false, (type), (Rt), (Rt2), (Rn), (imm))

/* Loadstore register offset */
#define common_arm64_fp_str_reg(e, size, Rt, Rn, Rm) \
   common_arm64_fp_encode_load_store_register_offset((e), (size), false, (Rt), (Rn), (Rm))

#define common_arm64_fp_ldr_reg(e, size, Rt, Rn, Rm) \
   common_arm64_fp_encode_load_store_register_offset((e), (size), true, (Rt), (Rn), (Rm))

/* Scalar floating point immediate */
#define common_arm64_fp_fmov_imm(e, Rd, imm8) \
   common_arm64_fp_emit_scalar_imm((e), 0, 0, 0, 0, (Rd), (imm8))

/* Vector */
#define common_arm64_fp_add_v(e, size, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 0, common_arm64_int_log2((size)) - 3, 0x10, (Rd), (Rn), \
                                   (Rm))

#define common_arm64_fp_and(e, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 0, 0, 3, (Rd), (Rn), (Rm))

#define common_arm64_fp_bic(e, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 0, 1, 3, (Rd), (Rn), (Rm))

#define common_arm64_fp_bif(e, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 1, 3, 3, (Rd), (Rn), (Rm))

#define common_arm64_fp_bit(e, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 1, 2, 3, (Rd), (Rn), (Rm))

#define common_arm64_fp_bsl(e, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 1, 1, 3, (Rd), (Rn), (Rm))

#define common_arm64_fp_eor(e, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 1, 0, 3, (Rd), (Rn), (Rm))

#define common_arm64_fp_fadd_v(e, size, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 0, (size) >> 6, 0x1A, (Rd), (Rn), (Rm))

#define common_arm64_fp_fmax_v(e, size, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 0, (size) >> 6, 0x1E, (Rd), (Rn), (Rm))

#define common_arm64_fp_fmla(e, size, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 0, (size) >> 6, 0x19, (Rd), (Rn), (Rm))

#define common_arm64_fp_fmin_v(e, size, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 0, 2 | (size) >> 6, 0x1E, (Rd), (Rn), (Rm))

#define common_arm64_fp_fcvtl(e, size, Rd, Rn) \
   common_arm64_fp_emit2_reg_misc((e), false, 0, (size) >> 6, 0x17, (Rd), (Rn))

#define common_arm64_fp_fcvtl2(e, size, Rd, Rn) \
   common_arm64_fp_emit2_reg_misc((e), true, 0, (size) >> 6, 0x17, (Rd), (Rn))

#define common_arm64_fp_fdiv_v(e, size, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 1, (size) >> 6, 0x1F, (Rd), (Rn), (Rm))

#define common_arm64_fp_fmul_v(e, size, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 1, (size) >> 6, 0x1B, (Rd), (Rn), (Rm))

#define common_arm64_fp_fsub_v(e, size, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 0, 2 | ((size) >> 6), 0x1A, (Rd), (Rn), (Rm))

#define common_arm64_fp_fmls(e, size, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 0, 2 | ((size) >> 6), 0x19, (Rd), (Rn), (Rm))

#define common_arm64_fp_orr(e, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 0, 2, 3, (Rd), (Rn), (Rm))

#define common_arm64_fp_orn(e, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 0, 3, 3, (Rd), (Rn), (Rm))

#define common_arm64_fp_sqxtn(e, dest_size, Rd, Rn) \
   common_arm64_fp_emit2_reg_misc((e), false, 0, common_arm64_int_log2((dest_size)) - 3, 0x14, \
                                  (Rd), (Rn))

#define common_arm64_fp_sqxtn2(e, dest_size, Rd, Rn) \
   common_arm64_fp_emit2_reg_misc((e), true, 0, common_arm64_int_log2((dest_size)) - 3, 0x14, \
                                  (Rd), (Rn))

#define common_arm64_fp_uqxtn(e, dest_size, Rd, Rn) \
   common_arm64_fp_emit2_reg_misc((e), false, 1, common_arm64_int_log2((dest_size)) - 3, 0x14, \
                                  (Rd), (Rn))

#define common_arm64_fp_uqxtn2(e, dest_size, Rd, Rn) \
   common_arm64_fp_emit2_reg_misc((e), true, 1, common_arm64_int_log2((dest_size)) - 3, 0x14, \
                                  (Rd), (Rn))

#define common_arm64_fp_xtn(e, dest_size, Rd, Rn) \
   common_arm64_fp_emit2_reg_misc((e), false, 0, common_arm64_int_log2((dest_size)) - 3, 0x12, \
                                  (Rd), (Rn))

#define common_arm64_fp_xtn2(e, dest_size, Rd, Rn) \
   common_arm64_fp_emit2_reg_misc((e), true, 0, common_arm64_int_log2((dest_size)) - 3, 0x12, \
                                  (Rd), (Rn))

/* Comparison */
#define common_arm64_fp_cmeq(e, size, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 1, common_arm64_int_log2((size)) - 3, 0x11, (Rd), (Rn), \
                                   (Rm))

#define common_arm64_fp_cmge(e, size, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 0, common_arm64_int_log2((size)) - 3, 0x7, (Rd), (Rn), (Rm))

#define common_arm64_fp_cmgt(e, size, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 0, common_arm64_int_log2((size)) - 3, 0x6, (Rd), (Rn), (Rm))

#define common_arm64_fp_cmhi(e, size, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 1, common_arm64_int_log2((size)) - 3, 0x6, (Rd), (Rn), (Rm))

#define common_arm64_fp_cmhs(e, size, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 1, common_arm64_int_log2((size)) - 3, 0x7, (Rd), (Rn), (Rm))

#define common_arm64_fp_cmtst(e, size, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 0, common_arm64_int_log2((size)) - 3, 0x11, (Rd), (Rn), \
                                   (Rm))

/* Float comparison */
#define common_arm64_fp_fcmp(e, Rn, Rm) common_arm64_fp_emit_compare((e), 0, 0, 0, 0, (Rn), (Rm))

#define common_arm64_fp_fcmp_zero(e, Rn) \
   common_arm64_fp_emit_compare((e), 0, 0, 0, 8, (Rn), (ARM64Reg)0)

#define common_arm64_fp_fcmpe(e, Rn, Rm) \
   common_arm64_fp_emit_compare((e), 0, 0, 0, 0x10, (Rn), (Rm))

#define common_arm64_fp_fcmpe_zero(e, Rn) \
   common_arm64_fp_emit_compare((e), 0, 0, 0, 0x18, (Rn), (ARM64Reg)0)

#define common_arm64_fp_fcmeq(e, size, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 0, (size) >> 6, 0x1C, (Rd), (Rn), (Rm))

#define common_arm64_fp_fcmge(e, size, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 1, (size) >> 6, 0x1C, (Rd), (Rn), (Rm))

#define common_arm64_fp_fcmgt(e, size, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 1, 2 | ((size) >> 6), 0x1C, (Rd), (Rn), (Rm))

#define common_arm64_fp_facge(e, size, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 1, (size) >> 6, 0x1D, (Rd), (Rn), (Rm))

#define common_arm64_fp_facgt(e, size, Rd, Rn, Rm) \
   common_arm64_fp_emit_three_same((e), 1, 2 | ((size) >> 6), 0x1D, (Rd), (Rn), (Rm))

#define common_arm64_fp_fcsel(e, Rd, Rn, Rm, cond) \
   common_arm64_fp_emit_cond_select((e), 0, 0, (cond), (Rd), (Rn), (Rm))

/* Permute */
#define common_arm64_fp_uzp1(e, size, Rd, Rn, Rm) \
   common_arm64_fp_emit_permute((e), (size), 0x1, (Rd), (Rn), (Rm))

#define common_arm64_fp_trn1(e, size, Rd, Rn, Rm) \
   common_arm64_fp_emit_permute((e), (size), 0x2, (Rd), (Rn), (Rm))

#define common_arm64_fp_zip1(e, size, Rd, Rn, Rm) \
   common_arm64_fp_emit_permute((e), (size), 0x3, (Rd), (Rn), (Rm))

#define common_arm64_fp_uzp2(e, size, Rd, Rn, Rm) \
   common_arm64_fp_emit_permute((e), (size), 0x5, (Rd), (Rn), (Rm))

#define common_arm64_fp_trn2(e, size, Rd, Rn, Rm) \
   common_arm64_fp_emit_permute((e), (size), 0x6, (Rd), (Rn), (Rm))

#define common_arm64_fp_zip2(e, size, Rd, Rn, Rm) \
   common_arm64_fp_emit_permute((e), (size), 0x7, (Rd), (Rn), (Rm))

/* Extract */
#define common_arm64_fp_ext(e, Rd, Rn, Rm, index) \
   common_arm64_fp_emit_extract((e), (index), 0, (Rd), (Rn), (Rm))

/* Vector shift by immediate */
#define common_arm64_fp_sshll(e, src_size, Rd, Rn, shift) \
   common_arm64_fp_sshll_part((e), (src_size), (Rd), (Rn), (shift), false)

#define common_arm64_fp_sshll2(e, src_size, Rd, Rn, shift) \
   common_arm64_fp_sshll_part((e), (src_size), (Rd), (Rn), (shift), true)

#define common_arm64_fp_shrn(e, dest_size, Rd, Rn, shift) \
   common_arm64_fp_shrn_part((e), (dest_size), (Rd), (Rn), (shift), false)

#define common_arm64_fp_shrn2(e, dest_size, Rd, Rn, shift) \
   common_arm64_fp_shrn_part((e), (dest_size), (Rd), (Rn), (shift), true)

#define common_arm64_fp_ushll(e, src_size, Rd, Rn, shift) \
   common_arm64_fp_ushll_part((e), (src_size), (Rd), (Rn), (shift), false)

#define common_arm64_fp_ushll2(e, src_size, Rd, Rn, shift) \
   common_arm64_fp_ushll_part((e), (src_size), (Rd), (Rn), (shift), true)

#define common_arm64_fp_sxtl(e, src_size, Rd, Rn) \
   common_arm64_fp_sxtl_part((e), (src_size), (Rd), (Rn), false)

#define common_arm64_fp_sxtl2(e, src_size, Rd, Rn) \
   common_arm64_fp_sxtl_part((e), (src_size), (Rd), (Rn), true)

#define common_arm64_fp_uxtl(e, src_size, Rd, Rn) \
   common_arm64_fp_uxtl_part((e), (src_size), (Rd), (Rn), false)

#define common_arm64_fp_uxtl2(e, src_size, Rd, Rn) \
   common_arm64_fp_uxtl_part((e), (src_size), (Rd), (Rn), true)

#define common_arm64_fp_sxtl_part(e, src_size, Rd, Rn, upper) \
   common_arm64_fp_sshll_part((e), (src_size), (Rd), (Rn), 0, (upper))

#define common_arm64_fp_uxtl_part(e, src_size, Rd, Rn, upper) \
   common_arm64_fp_ushll_part((e), (src_size), (Rd), (Rn), 0, (upper))

#define common_arm64_fp_orr_imm(e, size, Rd, imm, shift) \
   common_arm64_fp_orr_bic((e), (size), (Rd), (imm), (shift), 0)

#define common_arm64_fp_bic_imm(e, size, Rd, imm, shift) \
   common_arm64_fp_orr_bic((e), (size), (Rd), (imm), (shift), 1)

#define common_arm64_addi2r(e, Rd, Rn, imm, scratch) \
   common_arm64_addi2_r_internal((e), (Rd), (Rn), (imm), false, false, (scratch))

#define common_arm64_addsi2r(e, Rd, Rn, imm, scratch) \
   common_arm64_addi2_r_internal((e), (Rd), (Rn), (imm), false, true, (scratch))

#define common_arm64_subi2r(e, Rd, Rn, imm, scratch) \
   common_arm64_addi2_r_internal((e), (Rd), (Rn), (imm), true, false, (scratch))

#define common_arm64_subsi2r(e, Rd, Rn, imm, scratch) \
   common_arm64_addi2_r_internal((e), (Rd), (Rn), (imm), true, true, (scratch))

#define common_arm64_nop(e) common_arm64_hint((e), ARM64_HINT_NOP)

#define common_arm64_sev(e) common_arm64_hint((e), ARM64_HINT_SEV)

#define common_arm64_sevl(e) common_arm64_hint((e), ARM64_HINT_SEVL)

#define common_arm64_wfe(e) common_arm64_hint((e), ARM64_HINT_WFE)

#define common_arm64_wfi(e) common_arm64_hint((e), ARM64_HINT_WFI)

#define common_arm64_yield(e) common_arm64_hint((e), ARM64_HINT_YIELD)

static INLINE void common_arm64_cset(arm64_emitter_t *e, ARM64Reg Rd, CCFlags cond);
static INLINE void common_arm64_csetm(arm64_emitter_t *e, ARM64Reg Rd, CCFlags cond);
static INLINE void common_arm64_cneg(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, CCFlags cond);
static INLINE void common_arm64_neg(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rs);
static INLINE void common_arm64_neg_opt(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rs,
                                        arm64_arith_option_t Option);
static INLINE void common_arm64_negs(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rs);
static INLINE void common_arm64_negs_opt(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rs,
                                         arm64_arith_option_t Option);
static INLINE void common_arm64_tst(arm64_emitter_t *e, ARM64Reg Rn, ARM64Reg Rm);
static INLINE void common_arm64_tst_opt(arm64_emitter_t *e, ARM64Reg Rn, ARM64Reg Rm,
                                        arm64_arith_option_t Shift);
static INLINE void common_arm64_and(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
static INLINE void common_arm64_bic(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
static INLINE void common_arm64_orr(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
static INLINE void common_arm64_orn(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
static INLINE void common_arm64_eor(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
static INLINE void common_arm64_eon(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
static INLINE void common_arm64_ands(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
static INLINE void common_arm64_bics(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm);
static INLINE void common_arm64_ubfx(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, int lsb,
                                     int width);
static INLINE void common_arm64_tsti2r(arm64_emitter_t *e, ARM64Reg Rn, uint64_t imm,
                                       ARM64Reg scratch);
static INLINE void common_arm64_fp_mov(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn);

static INLINE void common_arm64_cset(arm64_emitter_t *e, ARM64Reg Rd, CCFlags cond)
{
   ARM64Reg zr = common_arm64_is_64bit(Rd) ? ARM64_REG_ZR : ARM64_REG_WZR;
   common_arm64_csinc(e, Rd, zr, zr, (CCFlags)((uint32_t)cond ^ 1));
}

static INLINE void common_arm64_csetm(arm64_emitter_t *e, ARM64Reg Rd, CCFlags cond)
{
   ARM64Reg zr = common_arm64_is_64bit(Rd) ? ARM64_REG_ZR : ARM64_REG_WZR;
   common_arm64_csinv(e, Rd, zr, zr, (CCFlags)((uint32_t)cond ^ 1));
}

static INLINE void common_arm64_cneg(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, CCFlags cond)
{
   common_arm64_csneg(e, Rd, Rn, Rn, (CCFlags)((uint32_t)cond ^ 1));
}

static INLINE void common_arm64_neg(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rs)
{
   common_arm64_sub(e, Rd, common_arm64_is_64bit(Rd) ? ARM64_REG_ZR : ARM64_REG_WZR, Rs);
}

static INLINE void common_arm64_neg_opt(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rs,
                                        arm64_arith_option_t Option)
{
   common_arm64_sub_opt(e, Rd, common_arm64_is_64bit(Rd) ? ARM64_REG_ZR : ARM64_REG_WZR, Rs,
                        Option);
}

static INLINE void common_arm64_negs(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rs)
{
   common_arm64_subs(e, Rd, common_arm64_is_64bit(Rd) ? ARM64_REG_ZR : ARM64_REG_WZR, Rs);
}

static INLINE void common_arm64_negs_opt(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rs,
                                         arm64_arith_option_t Option)
{
   common_arm64_subs_opt(e, Rd, common_arm64_is_64bit(Rd) ? ARM64_REG_ZR : ARM64_REG_WZR, Rs,
                         Option);
}

static INLINE void common_arm64_tst(arm64_emitter_t *e, ARM64Reg Rn, ARM64Reg Rm)
{
   common_arm64_ands(e, common_arm64_is_64bit(Rn) ? ARM64_REG_ZR : ARM64_REG_WZR, Rn, Rm);
}

static INLINE void common_arm64_tst_opt(arm64_emitter_t *e, ARM64Reg Rn, ARM64Reg Rm,
                                        arm64_arith_option_t Shift)
{
   common_arm64_ands_opt(e, common_arm64_is_64bit(Rn) ? ARM64_REG_ZR : ARM64_REG_WZR, Rn, Rm,
                         Shift);
}

static INLINE void common_arm64_and(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
   common_arm64_and_opt(e, Rd, Rn, Rm, common_arm64_arith_option_shift(Rd, ARM64_SHIFT_LSL, 0));
}

static INLINE void common_arm64_bic(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
   common_arm64_bic_opt(e, Rd, Rn, Rm, common_arm64_arith_option_shift(Rd, ARM64_SHIFT_LSL, 0));
}

static INLINE void common_arm64_orr(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
   common_arm64_orr_opt(e, Rd, Rn, Rm, common_arm64_arith_option_shift(Rd, ARM64_SHIFT_LSL, 0));
}

static INLINE void common_arm64_orn(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
   common_arm64_orn_opt(e, Rd, Rn, Rm, common_arm64_arith_option_shift(Rd, ARM64_SHIFT_LSL, 0));
}

static INLINE void common_arm64_eor(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
   common_arm64_eor_opt(e, Rd, Rn, Rm, common_arm64_arith_option_shift(Rd, ARM64_SHIFT_LSL, 0));
}

static INLINE void common_arm64_eon(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
   common_arm64_eon_opt(e, Rd, Rn, Rm, common_arm64_arith_option_shift(Rd, ARM64_SHIFT_LSL, 0));
}

static INLINE void common_arm64_ands(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
   common_arm64_ands_opt(e, Rd, Rn, Rm, common_arm64_arith_option_shift(Rd, ARM64_SHIFT_LSL, 0));
}

static INLINE void common_arm64_bics(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
   common_arm64_bics_opt(e, Rd, Rn, Rm, common_arm64_arith_option_shift(Rd, ARM64_SHIFT_LSL, 0));
}

static INLINE void common_arm64_ubfx(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn, int lsb,
                                     int width)
{
   common_arm64_ubfm(e, Rd, Rn, lsb, lsb + width - 1);
}

static INLINE void common_arm64_tsti2r(arm64_emitter_t *e, ARM64Reg Rn, uint64_t imm,
                                       ARM64Reg scratch)
{
   common_arm64_andsi2r(e, common_arm64_is_64bit(Rn) ? ARM64_REG_ZR : ARM64_REG_WZR, Rn, imm,
                        scratch);
}

static INLINE void common_arm64_fp_mov(arm64_emitter_t *e, ARM64Reg Rd, ARM64Reg Rn)
{
   common_arm64_fp_orr(e, Rd, Rn, Rn);
}

/* Given an address, stores it into a register. */
void common_arm64_movp2r(arm64_emitter_t *e, ARM64Reg Rd, const void *ptr);

/* Given an address, stores the page address into a register and returns the page-relative
 * offset. */
int32_t common_arm64_movpage2r(arm64_emitter_t *e, ARM64Reg Rd, const void *ptr);

/* Calls func with the arguments moved into the registers the calling convention gives them,
 * in order: at most eight, none of them floating point. Clobbers X8. */
void common_arm64_abi_call_function(arm64_emitter_t *e, const void *func,
                                    const arm64_call_arg_t *args, size_t count);

#define common_arm64_abi_call_function0(e, func) \
   common_arm64_abi_call_function((e), (func), NULL, 0)

static INLINE void common_arm64_abi_call_function1(arm64_emitter_t *e, const void *func,
                                                   arm64_call_arg_t a0)
{
   common_arm64_abi_call_function(e, func, &a0, 1);
}

static INLINE void common_arm64_abi_call_function2(arm64_emitter_t *e, const void *func,
                                                   arm64_call_arg_t a0, arm64_call_arg_t a1)
{
   arm64_call_arg_t args[2];
   args[0] = a0;
   args[1] = a1;
   common_arm64_abi_call_function(e, func, args, 2);
}

static INLINE void common_arm64_abi_call_function3(arm64_emitter_t *e, const void *func,
                                                   arm64_call_arg_t a0, arm64_call_arg_t a1,
                                                   arm64_call_arg_t a2)
{
   arm64_call_arg_t args[3];
   args[0] = a0;
   args[1] = a1;
   args[2] = a2;
   common_arm64_abi_call_function(e, func, args, 3);
}

static INLINE void common_arm64_abi_call_function4(arm64_emitter_t *e, const void *func,
                                                   arm64_call_arg_t a0, arm64_call_arg_t a1,
                                                   arm64_call_arg_t a2, arm64_call_arg_t a3)
{
   arm64_call_arg_t args[4];
   args[0] = a0;
   args[1] = a1;
   args[2] = a2;
   args[3] = a3;
   common_arm64_abi_call_function(e, func, args, 4);
}

/* A region of executable memory with the emitter that writes into it. Everything that
 * generates code holds one. A block can hand the end of its region to child blocks, which
 * are freed with it. */
#define ARM64_CODE_BLOCK_MAX_CHILDREN 4

typedef struct arm64_code_block
{
   arm64_emitter_t emit;
   uint8_t *region;
   /* Where the region is writable, as a distance from where it runs: 0 where it is both. */
   ptrdiff_t writable_region_diff;
   /* Size of region we can use. */
   size_t region_size;
   /* Original size of the region we allocated. */
   size_t total_region_size;
   /* How far into the region code may have been written since it was last cleared. */
   size_t dirty_size;
   struct arm64_code_block *children[ARM64_CODE_BLOCK_MAX_CHILDREN];
   unsigned num_children;
   bool is_child;
} arm64_code_block_t;

/* Call this before you generate any code. */
void common_arm64_block_alloc_code_space(arm64_code_block_t *block, size_t size);
/* Always clear code space with breakpoints, so that if someone accidentally executes
 * uninitialized, it just breaks into the debugger. */
void common_arm64_block_clear_code_space(arm64_code_block_t *block);
void common_arm64_block_set_code_ptr(arm64_code_block_t *block, uint8_t *ptr, uint8_t *end,
                                     bool write_failed);
/* Call this when shutting down. */
void common_arm64_block_free_code_space(arm64_code_block_t *block);
void common_arm64_block_reset_code_ptr(arm64_code_block_t *block);
size_t common_arm64_block_get_space_left(const arm64_code_block_t *block);
uint8_t *common_arm64_block_alloc_child_code_space(arm64_code_block_t *block, size_t child_size);
void common_arm64_block_add_child_code_space(arm64_code_block_t *block, arm64_code_block_t *child,
                                             size_t child_size);

static INLINE bool common_arm64_block_is_in_space(const arm64_code_block_t *block, const void *ptr)
{
   const uint8_t *p = (const uint8_t *)ptr;
   return p >= block->region && p < block->region + block->region_size;
}

static INLINE bool common_arm64_block_is_in_space_or_child_space(const arm64_code_block_t *block,
                                                                 const void *ptr)
{
   const uint8_t *p = (const uint8_t *)ptr;
   return p >= block->region && p < block->region + block->total_region_size;
}

static INLINE void common_arm64_block_write_protect(arm64_code_block_t *block, bool allow_execute)
{
   common_write_protect_memory(block->region, block->region_size, allow_execute);
}

static INLINE void common_arm64_block_un_write_protect(arm64_code_block_t *block,
                                                       bool allow_execute)
{
   common_unwrite_protect_memory(block->region, block->region_size, allow_execute);
}

/* This should be bigger than the biggest block ever. */
#define common_arm64_block_is_almost_full(block) \
   (common_arm64_block_get_space_left(block) < 0x10000)

static INLINE bool common_arm64_block_has_children(const arm64_code_block_t *block)
{
   return block->region_size != block->total_region_size;
}

/* The registers a called function may change */
#define ARM64_CALLER_SAVED_GPRS 0x4007FFFFu
#define ARM64_CALLER_SAVED_FPRS 0xFFFF00FFu

RETRO_END_DECLS

#endif
