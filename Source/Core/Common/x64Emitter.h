/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* WARNING - THIS LIBRARY IS NOT THREAD SAFE!!! */

#ifndef COMMON_X64_EMITTER_H
#define COMMON_X64_EMITTER_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <boolean.h>
#include <retro_inline.h>

#include "Common/MemoryUtil.h"
#include "Common/x64ABI.h"
#include "Common/x64Reg.h"

#ifdef __cplusplus
extern "C"
{
#endif

typedef enum CCFlags
{
   CC_O = 0,
   CC_NO = 1,
   CC_B = 2,
   CC_C = 2,
   CC_NAE = 2,
   CC_NB = 3,
   CC_NC = 3,
   CC_AE = 3,
   CC_Z = 4,
   CC_E = 4,
   CC_NZ = 5,
   CC_NE = 5,
   CC_BE = 6,
   CC_NA = 6,
   CC_NBE = 7,
   CC_A = 7,
   CC_S = 8,
   CC_NS = 9,
   CC_P = 0xA,
   CC_PE = 0xA,
   CC_NP = 0xB,
   CC_PO = 0xB,
   CC_L = 0xC,
   CC_NGE = 0xC,
   CC_NL = 0xD,
   CC_GE = 0xD,
   CC_LE = 0xE,
   CC_NG = 0xE,
   CC_NLE = 0xF,
   CC_G = 0xF
} CCFlags;

enum
{
   NUMGPRs = 16,
   NUMXMMs = 16
};

enum
{
   SCALE_NONE = 0,
   SCALE_1 = 1,
   SCALE_2 = 2,
   SCALE_4 = 4,
   SCALE_8 = 8,
   SCALE_ATREG = 16,
   /* SCALE_NOBASE_1 is not supported and can be replaced with SCALE_ATREG */
   SCALE_NOBASE_2 = 34,
   SCALE_NOBASE_4 = 36,
   SCALE_NOBASE_8 = 40,
   SCALE_RIP = 0xFF,
   SCALE_IMM8 = 0xF0,
   SCALE_IMM16 = 0xF1,
   SCALE_IMM32 = 0xF2,
   SCALE_IMM64 = 0xF3
};

typedef enum SSECompare
{
   CMP_EQ = 0,
   CMP_LT = 1,
   CMP_LE = 2,
   CMP_UNORD = 3,
   CMP_NEQ = 4,
   CMP_NLT = 5,
   CMP_NLE = 6,
   CMP_ORD = 7
} SSECompare;

enum x64_normal_op
{
   X64_NORMAL_ADD,
   X64_NORMAL_ADC,
   X64_NORMAL_SUB,
   X64_NORMAL_SBB,
   X64_NORMAL_AND,
   X64_NORMAL_OR,
   X64_NORMAL_XOR,
   X64_NORMAL_MOV,
   X64_NORMAL_TEST,
   X64_NORMAL_CMP,
   X64_NORMAL_XCHG
};

enum x64_float_op
{
   X64_FLOAT_LD = 0,
   X64_FLOAT_ST = 2,
   X64_FLOAT_STP = 3,
   X64_FLOAT_LD80 = 5,
   X64_FLOAT_STP80 = 7,
   X64_FLOAT_INVALID = -1
};

enum x64_jump
{
   X64_JUMP_SHORT,
   X64_JUMP_NEAR
};

enum x64_fixup_type
{
   X64_FIXUP_8BIT,
   X64_FIXUP_32BIT
};

enum x64_prefetch_level
{
   X64_PREFETCH_NTA = 0, /* Non-temporal (data used once and only once) */
   X64_PREFETCH_T0 = 1,  /* All cache levels */
   X64_PREFETCH_T1 = 2,  /* Levels 2+ (aliased to T0 on AMD) */
   X64_PREFETCH_T2 = 3   /* Levels 3+ (aliased to T0 on AMD) */
};

enum x64_sse_op
{
   sseCMP = 0xC2,
   sseADD = 0x58,
   sseSUB = 0x5C,
   sseAND = 0x54,
   sseANDN = 0x55,
   sseOR = 0x56,
   sseXOR = 0x57,
   sseMUL = 0x59,
   sseDIV = 0x5E,
   sseMIN = 0x5D,
   sseMAX = 0x5F,
   sseCOMIS = 0x2F,
   sseUCOMIS = 0x2E,
   sseSQRT = 0x51,
   sseRCP = 0x53,
   sseRSQRT = 0x52, /* no double precision */
   sseMOVAPfromRM = 0x28,
   sseMOVAPtoRM = 0x29,
   sseMOVUPfromRM = 0x10,
   sseMOVUPtoRM = 0x11,
   sseMOVLPfromRM = 0x12,
   sseMOVLPtoRM = 0x13,
   sseMOVHPfromRM = 0x16,
   sseMOVHPtoRM = 0x17,
   sseMOVHLPS = 0x12,
   sseMOVLHPS = 0x16,
   sseMOVDQfromRM = 0x6F,
   sseMOVDQtoRM = 0x7F,
   sseMASKMOVDQU = 0xF7,
   sseLDDQU = 0xF0,
   sseSHUF = 0xC6,
   sseMOVNTDQ = 0xE7,
   sseMOVNTP = 0x2B
};

#define X64_SHORT_JMP_LEN 2
#define X64_NEAR_JMP_LEN 5

/* Where code is emitted. A write that would reach code_end is refused and sets write_failed
 * instead, which stays set until common_x64_set_code_ptr: code that was emitted while it is
 * set must not be called. */
typedef struct x64_emitter
{
   uint8_t *code;
   /* Past the end of the memory region we're allowed to emit to. */
   uint8_t *code_end;
   bool flags_locked;
   bool write_failed;
} x64_emitter_t;

/* Where the next instruction goes, as code to be run. */
#define common_x64_get_code_ptr(e) ((const uint8_t *)(e)->code)

/* An operand: a register, memory or an immediate. RIP addressing does not benefit from micro
 * op fusion on Core arch. */
typedef struct x64_oparg
{
   uint64_t offset; /* Also used to store immediates. */
   uint16_t base_reg;
   uint16_t index_reg;
   uint16_t operand_reg;
   uint8_t scale;
} x64_oparg_t;

/* Information about a generated MOV op */
typedef struct x64_mov_info
{
   uint8_t *address;
   /* valid iff non_atomic_swap_store is true */
   X64Reg non_atomic_swap_store_src;
   bool non_atomic_swap_store;
} x64_mov_info_t;

typedef struct x64_fixup_branch
{
   uint8_t *ptr;
   enum x64_fixup_type type;
} x64_fixup_branch_t;

static INLINE x64_oparg_t common_x64_oparg_make(uint64_t offset, int scale, X64Reg rm_reg,
                                                X64Reg scaled_reg)
{
   x64_oparg_t arg;
   arg.offset = offset;
   arg.base_reg = (uint16_t)rm_reg;
   arg.index_reg = (uint16_t)scaled_reg;
   arg.operand_reg = 0;
   arg.scale = (uint8_t)scale;
   return arg;
}

#define common_x64_m(ptr) common_x64_oparg_make((uint64_t)(const void *)(ptr), SCALE_RIP, RAX, RAX)
#define common_x64_r(value) common_x64_oparg_make(0, SCALE_NONE, (value), RAX)
#define common_x64_mat_r(value) common_x64_oparg_make(0, SCALE_ATREG, (value), RAX)
#define common_x64_mdisp(value, offset) \
   common_x64_oparg_make((uint32_t)(offset), SCALE_ATREG, (value), RAX)
#define common_x64_mcomplex(base, scaled, scale, offset) \
   common_x64_oparg_make((uint64_t)(int64_t)(int)(offset), (scale), (base), (scaled))
#define common_x64_mreg_sum(base, offset) common_x64_mcomplex((base), (offset), 1, 0)
#define common_x64_imm8(imm) common_x64_oparg_make((uint8_t)(imm), SCALE_IMM8, RAX, RAX)
#define common_x64_imm16(imm) common_x64_oparg_make((uint16_t)(imm), SCALE_IMM16, RAX, RAX)
#define common_x64_imm32(imm) common_x64_oparg_make((uint32_t)(imm), SCALE_IMM32, RAX, RAX)
#define common_x64_imm64(imm) common_x64_oparg_make((uint64_t)(imm), SCALE_IMM64, RAX, RAX)
#define common_x64_imm_ptr(imm) common_x64_imm64((uint64_t)(const void *)(imm))

static INLINE x64_oparg_t common_x64_mscaled(X64Reg scaled, int scale, int offset)
{
   if (scale == SCALE_1)
      return common_x64_oparg_make((uint64_t)(int64_t)offset, SCALE_ATREG, scaled, RAX);
   return common_x64_oparg_make((uint64_t)(int64_t)offset, scale | 0x20, RAX, scaled);
}

/* The distance of ptr from base, which must fit in 32 bits */
uint32_t common_x64_ptr_offset(const void *ptr, const void *base);

static INLINE bool common_x64_oparg_equals(x64_oparg_t a, x64_oparg_t b)
{
   return a.scale == b.scale && a.base_reg == b.base_reg && a.index_reg == b.index_reg &&
          a.offset == b.offset && a.operand_reg == b.operand_reg;
}

static INLINE bool common_x64_oparg_is_imm(x64_oparg_t arg)
{
   return arg.scale == SCALE_IMM8 || arg.scale == SCALE_IMM16 || arg.scale == SCALE_IMM32 ||
          arg.scale == SCALE_IMM64;
}

static INLINE bool common_x64_oparg_is_simple_reg(x64_oparg_t arg)
{
   return arg.scale == SCALE_NONE;
}

static INLINE X64Reg common_x64_oparg_get_simple_reg(x64_oparg_t arg)
{
   if (arg.scale == SCALE_NONE)
      return (X64Reg)arg.base_reg;
   return INVALID_REG;
}

static INLINE bool common_x64_oparg_is_simple_reg_eq(x64_oparg_t arg, X64Reg reg)
{
   return arg.scale == SCALE_NONE && (X64Reg)arg.base_reg == reg;
}

static INLINE bool common_x64_oparg_is_zero(x64_oparg_t arg)
{
   return common_x64_oparg_is_imm(arg) && arg.offset == 0;
}

static INLINE int common_x64_oparg_get_imm_bits(x64_oparg_t arg)
{
   switch (arg.scale)
   {
      case SCALE_IMM8:
         return 8;
      case SCALE_IMM16:
         return 16;
      case SCALE_IMM32:
         return 32;
      case SCALE_IMM64:
         return 64;
      default:
         break;
   }
   return -1;
}

/* The immediate an operand holds, at the width named; and the operand at another width */
#define common_x64_oparg_imm64(arg) ((uint64_t)(arg).offset)
#define common_x64_oparg_imm32(arg) ((uint32_t)(arg).offset)
#define common_x64_oparg_imm16(arg) ((uint16_t)(arg).offset)
#define common_x64_oparg_imm8(arg) ((uint8_t)(arg).offset)
#define common_x64_oparg_simm64(arg) ((int64_t)(arg).offset)
#define common_x64_oparg_simm32(arg) ((int32_t)(arg).offset)
#define common_x64_oparg_simm16(arg) ((int16_t)(arg).offset)
#define common_x64_oparg_simm8(arg) ((int8_t)(arg).offset)
#define common_x64_oparg_as_imm64(arg) common_x64_imm64((arg).offset)
#define common_x64_oparg_as_imm32(arg) common_x64_imm32((arg).offset)
#define common_x64_oparg_as_imm16(arg) common_x64_imm16((arg).offset)
#define common_x64_oparg_as_imm8(arg) common_x64_imm8((arg).offset)

/* Moves the memory an operand addresses by val bytes */
#define common_x64_oparg_add_mem_offset(arg, val) ((void)((arg)->offset += (val)))

void common_x64_set_code_ptr(x64_emitter_t *e, uint8_t *ptr, uint8_t *end, bool write_failed);
void common_x64_write8(x64_emitter_t *e, uint8_t value);
void common_x64_write16(x64_emitter_t *e, uint16_t value);
void common_x64_write32(x64_emitter_t *e, uint32_t value);
void common_x64_write64(x64_emitter_t *e, uint64_t value);
void common_x64_reserve_code_space(x64_emitter_t *e, int bytes);
uint8_t *common_x64_align_code_to(x64_emitter_t *e, size_t alignment);
/* This operation modifies flags; check to see the flags are locked. */
/* If the flags are locked, we should immediately and loudly fail before */
/* causing a subtle JIT bug. */
void common_x64_check_flags(x64_emitter_t *e);
void common_x64_write_mod_rm(x64_emitter_t *e, int mod, int reg, int rm);
void common_x64_oparg_write_rex(const x64_oparg_t *arg, x64_emitter_t *emit, int opBits, int bits,
                                int customOp);
void common_x64_oparg_write_vex(const x64_oparg_t *arg, x64_emitter_t *emit, X64Reg regOp1,
                                X64Reg regOp2, int L, int pp, int mmmmm, int W);
void common_x64_oparg_write_rest(const x64_oparg_t *arg, x64_emitter_t *emit, int extraBytes,
                                 X64Reg _operandReg, bool warn_64bit_offset);
/* W = operand extended width (1 if 64-bit) */
/* R = register# upper bit */
/* X = scale amnt upper bit */
/* B = base register# upper bit */
void common_x64_rex(x64_emitter_t *e, int w, int r, int x, int b);
void common_x64_jmp(x64_emitter_t *e, const uint8_t *addr, bool force_near_padding);
void common_x64_jmpptr(x64_emitter_t *e, x64_oparg_t arg2);
/* Can be used to trap other processors, before overwriting their code */
/* not used in Dolphin */
void common_x64_callptr(x64_emitter_t *e, x64_oparg_t arg);
void common_x64_call(x64_emitter_t *e, const void *fnptr);
x64_fixup_branch_t common_x64_call_forward(x64_emitter_t *e);
x64_fixup_branch_t common_x64_j(x64_emitter_t *e, const enum x64_jump jump);
x64_fixup_branch_t common_x64_j_cc(x64_emitter_t *e, CCFlags conditionCode,
                                   const enum x64_jump jump);
void common_x64_j_cc_to(x64_emitter_t *e, CCFlags conditionCode, const uint8_t *addr);
void common_x64_set_jump_target(x64_emitter_t *e, x64_fixup_branch_t branch);
/* Single byte opcodes */
/* There is no PUSHAD/POPAD in 64-bit mode. */
void common_x64_int3(x64_emitter_t *e);
void common_x64_ret(x64_emitter_t *e);
/* The first sign of decadence: optimized NOPs. */
void common_x64_nop(x64_emitter_t *e, size_t size);
void common_x64_clc(x64_emitter_t *e);
void common_x64_cmc(x64_emitter_t *e);
void common_x64_stc(x64_emitter_t *e);
/* TODO: xchg ah, al ??? */
/* These two can not be executed on early Intel 64-bit CPU:s, only on AMD! */
void common_x64_write_simple1_byte(x64_emitter_t *e, int bits, uint8_t byte, X64Reg reg);
void common_x64_write_simple2_byte(x64_emitter_t *e, int bits, uint8_t byte1, uint8_t byte2,
                                   X64Reg reg);
void common_x64_cwd(x64_emitter_t *e, int bits);
void common_x64_cbw(x64_emitter_t *e, int bits);
void common_x64_push(x64_emitter_t *e, int bits, x64_oparg_t reg);
void common_x64_pop(x64_emitter_t *e, int bits, x64_oparg_t reg);
void common_x64_bswap(x64_emitter_t *e, int bits, X64Reg reg);
/* Undefined opcode - reserved */
/* If we ever need a way to always cause a non-breakpoint hard exception... */
void common_x64_ud2(x64_emitter_t *e);
void common_x64_setcc(x64_emitter_t *e, CCFlags flag, x64_oparg_t dest);
void common_x64_cmovcc(x64_emitter_t *e, int bits, X64Reg dest, x64_oparg_t src, CCFlags flag);
void common_x64_write_mul_div_type(x64_emitter_t *e, int bits, x64_oparg_t src, int ext);
void common_x64_write_bit_search_type(x64_emitter_t *e, int bits, X64Reg dest, x64_oparg_t src,
                                      uint8_t byte2, bool rep);
void common_x64_lzcnt(x64_emitter_t *e, int bits, X64Reg dest, x64_oparg_t src);
void common_x64_movsx(x64_emitter_t *e, int dbits, int sbits, X64Reg dest, x64_oparg_t src);
void common_x64_movzx(x64_emitter_t *e, int dbits, int sbits, X64Reg dest, x64_oparg_t src);
void common_x64_write_movbe(x64_emitter_t *e, int bits, uint8_t op, X64Reg reg, x64_oparg_t arg);
void common_x64_load_and_swap(x64_emitter_t *e, int size, X64Reg dst, x64_oparg_t src,
                              bool sign_extend, x64_mov_info_t *info);
void common_x64_swap_and_store(x64_emitter_t *e, int size, x64_oparg_t dst, X64Reg src,
                               x64_mov_info_t *info);
void common_x64_lea(x64_emitter_t *e, int bits, X64Reg dest, x64_oparg_t src);
/* shift can be either imm8 or cl */
void common_x64_write_shift(x64_emitter_t *e, int bits, x64_oparg_t dest, x64_oparg_t shift,
                            int ext);
/* index can be either imm8 or register, don't use memory destination because it's slow */
void common_x64_write_bit_test(x64_emitter_t *e, int bits, x64_oparg_t dest, x64_oparg_t index,
                               int ext);
/* shift can be either imm8 or cl */
/* operand can either be immediate or register */
void common_x64_oparg_write_normal_op(const x64_oparg_t *arg, x64_emitter_t *emit, bool toRM,
                                      enum x64_normal_op op, x64_oparg_t operand, int bits);
void common_x64_write_normal_op(x64_emitter_t *e, int bits, enum x64_normal_op op, x64_oparg_t a1,
                                x64_oparg_t a2);
void common_x64_add(x64_emitter_t *e, int bits, x64_oparg_t a1, x64_oparg_t a2);
void common_x64_adc(x64_emitter_t *e, int bits, x64_oparg_t a1, x64_oparg_t a2);
void common_x64_sub(x64_emitter_t *e, int bits, x64_oparg_t a1, x64_oparg_t a2);
void common_x64_sbb(x64_emitter_t *e, int bits, x64_oparg_t a1, x64_oparg_t a2);
void common_x64_and(x64_emitter_t *e, int bits, x64_oparg_t a1, x64_oparg_t a2);
void common_x64_or(x64_emitter_t *e, int bits, x64_oparg_t a1, x64_oparg_t a2);
void common_x64_xor(x64_emitter_t *e, int bits, x64_oparg_t a1, x64_oparg_t a2);
void common_x64_mov(x64_emitter_t *e, int bits, x64_oparg_t a1, x64_oparg_t a2);
void common_x64_test(x64_emitter_t *e, int bits, x64_oparg_t a1, x64_oparg_t a2);
void common_x64_cmp(x64_emitter_t *e, int bits, x64_oparg_t a1, x64_oparg_t a2);
void common_x64_cmp_or_test(x64_emitter_t *e, int bits, x64_oparg_t a1, x64_oparg_t a2);
void common_x64_mov_sum(x64_emitter_t *e, int bits, X64Reg dest, x64_oparg_t a1, x64_oparg_t a2);
void common_x64_imul_ri(x64_emitter_t *e, int bits, X64Reg regOp, x64_oparg_t a1, x64_oparg_t a2);
void common_x64_imul_r(x64_emitter_t *e, int bits, X64Reg regOp, x64_oparg_t a);
void common_x64_write_sse_op(x64_emitter_t *e, uint8_t opPrefix, uint16_t op, X64Reg regOp,
                             x64_oparg_t arg, int extrabytes);
void common_x64_write_vex_op(x64_emitter_t *e, uint8_t opPrefix, uint16_t op, X64Reg regOp1,
                             X64Reg regOp2, x64_oparg_t arg, int W, int extrabytes);
void common_x64_write_vex_op4(x64_emitter_t *e, uint8_t opPrefix, uint16_t op, X64Reg regOp1,
                              X64Reg regOp2, x64_oparg_t arg, X64Reg regOp3, int W);
void common_x64_write_avx_op(x64_emitter_t *e, uint8_t opPrefix, uint16_t op, X64Reg regOp1,
                             X64Reg regOp2, x64_oparg_t arg, int W, int extrabytes);
void common_x64_write_avx_op4(x64_emitter_t *e, uint8_t opPrefix, uint16_t op, X64Reg regOp1,
                              X64Reg regOp2, x64_oparg_t arg, X64Reg regOp3, int W);
void common_x64_write_fma3_op(x64_emitter_t *e, uint8_t op, X64Reg regOp1, X64Reg regOp2,
                              x64_oparg_t arg, int W);
void common_x64_write_bmi_op(x64_emitter_t *e, int size, uint8_t opPrefix, uint16_t op,
                             X64Reg regOp1, X64Reg regOp2, x64_oparg_t arg, int extrabytes);
void common_x64_write_bmi1_op(x64_emitter_t *e, int size, uint8_t opPrefix, uint16_t op,
                              X64Reg regOp1, X64Reg regOp2, x64_oparg_t arg, int extrabytes);
void common_x64_write_bmi2_op(x64_emitter_t *e, int size, uint8_t opPrefix, uint16_t op,
                              X64Reg regOp1, X64Reg regOp2, x64_oparg_t arg, int extrabytes);
void common_x64_movq_xmm_rm(x64_emitter_t *e, X64Reg dest, x64_oparg_t arg);
void common_x64_movq_xmm_mr(x64_emitter_t *e, x64_oparg_t arg, X64Reg src);
void common_x64_write_mxcsr(x64_emitter_t *e, x64_oparg_t arg, int ext);
void common_x64_cmpsd(x64_emitter_t *e, X64Reg regOp, x64_oparg_t arg, uint8_t compare);
void common_x64_cmppd(x64_emitter_t *e, X64Reg regOp, x64_oparg_t arg, uint8_t compare);
void common_x64_shufps(x64_emitter_t *e, X64Reg regOp, x64_oparg_t arg, uint8_t shuffle);
void common_x64_shufpd(x64_emitter_t *e, X64Reg regOp, x64_oparg_t arg, uint8_t shuffle);
void common_x64_movapd_rm(x64_emitter_t *e, X64Reg regOp, x64_oparg_t arg);
void common_x64_movapd_mr(x64_emitter_t *e, x64_oparg_t arg, X64Reg regOp);
/* Pretty much every x86 CPU nowadays supports SSE3, */
/* but the SSE2 fallbacks are easy. */
void common_x64_movddup(x64_emitter_t *e, X64Reg regOp, x64_oparg_t arg);
void common_x64_psrld(x64_emitter_t *e, X64Reg reg, uint8_t shift);
void common_x64_psrlq_i(x64_emitter_t *e, X64Reg reg, uint8_t shift);
void common_x64_psllq(x64_emitter_t *e, X64Reg reg, uint8_t shift);
/* WARNING not REX compatible */
/* WARNING not REX compatible */
void common_x64_psrad(x64_emitter_t *e, X64Reg reg, uint8_t shift);
void common_x64_write_ssse3_op(x64_emitter_t *e, uint8_t opPrefix, uint16_t op, X64Reg regOp,
                               x64_oparg_t arg, int extrabytes);
void common_x64_write_sse41_op(x64_emitter_t *e, uint8_t opPrefix, uint16_t op, X64Reg regOp,
                               x64_oparg_t arg, int extrabytes);
void common_x64_pinsrw(x64_emitter_t *e, X64Reg dest, x64_oparg_t arg, uint8_t subreg);
void common_x64_pinsrd(x64_emitter_t *e, X64Reg dest, x64_oparg_t arg, uint8_t subreg);
void common_x64_pshufd(x64_emitter_t *e, X64Reg regOp, x64_oparg_t arg, uint8_t shuffle);
void common_x64_pshuflw(x64_emitter_t *e, X64Reg regOp, x64_oparg_t arg, uint8_t shuffle);
void common_x64_vcmppd(x64_emitter_t *e, X64Reg regOp1, X64Reg regOp2, x64_oparg_t arg,
                       uint8_t compare);
void common_x64_vshufpd(x64_emitter_t *e, X64Reg regOp1, X64Reg regOp2, x64_oparg_t arg,
                        uint8_t shuffle);
void common_x64_vpsllq(x64_emitter_t *e, X64Reg regOp1, X64Reg regOp2, uint8_t shift);
void common_x64_vzeroupper(x64_emitter_t *e);
void common_x64_rorx(x64_emitter_t *e, int bits, X64Reg regOp, x64_oparg_t arg, uint8_t rotate);
void common_x64_lock(x64_emitter_t *e);
void common_x64_rep(x64_emitter_t *e);

#define common_x64_align_code4(e) common_x64_align_code_to((e), 4)

#define common_x64_align_code16(e) common_x64_align_code_to((e), 16)

#define common_x64_align_code_page(e) common_x64_align_code_to((e), 4096)

#define common_x64_push_r(e, reg) common_x64_write_simple1_byte((e), 32, 0x50, (reg))

#define common_x64_pop_r(e, reg) common_x64_write_simple1_byte((e), 32, 0x58, (reg))

#define common_x64_mul(e, bits, src) common_x64_write_mul_div_type((e), (bits), (src), 4)

#define common_x64_div(e, bits, src) common_x64_write_mul_div_type((e), (bits), (src), 6)

#define common_x64_imul(e, bits, src) common_x64_write_mul_div_type((e), (bits), (src), 5)

#define common_x64_idiv(e, bits, src) common_x64_write_mul_div_type((e), (bits), (src), 7)

#define common_x64_neg(e, bits, src) common_x64_write_mul_div_type((e), (bits), (src), 3)

#define common_x64_not(e, bits, src) common_x64_write_mul_div_type((e), (bits), (src), 2)

#define common_x64_bsr(e, bits, dest, src) \
   common_x64_write_bit_search_type((e), (bits), (dest), (src), 0xBD, false)

#define common_x64_movbe_rm(e, bits, dest, src) \
   common_x64_write_movbe((e), (bits), 0xF0, (dest), (src))

#define common_x64_movbe_mr(e, bits, dest, src) \
   common_x64_write_movbe((e), (bits), 0xF1, (src), (dest))

#define common_x64_rol(e, bits, dest, shift) common_x64_write_shift((e), (bits), (dest), (shift), 0)

#define common_x64_ror(e, bits, dest, shift) common_x64_write_shift((e), (bits), (dest), (shift), 1)

#define common_x64_shl(e, bits, dest, shift) common_x64_write_shift((e), (bits), (dest), (shift), 4)

#define common_x64_shr(e, bits, dest, shift) common_x64_write_shift((e), (bits), (dest), (shift), 5)

#define common_x64_sar(e, bits, dest, shift) common_x64_write_shift((e), (bits), (dest), (shift), 7)

#define common_x64_bt(e, bits, dest, index) \
   common_x64_write_bit_test((e), (bits), (dest), (index), 4)

#define common_x64_bts(e, bits, dest, index) \
   common_x64_write_bit_test((e), (bits), (dest), (index), 5)

#define common_x64_btr(e, bits, dest, index) \
   common_x64_write_bit_test((e), (bits), (dest), (index), 6)

#define common_x64_xchg(e, bits, a1, a2) \
   common_x64_write_normal_op((e), (bits), X64_NORMAL_XCHG, (a1), (a2))

#define common_x64_movd_xmm_rm(e, dest, arg) \
   common_x64_write_sse_op((e), 0x66, 0x6E, (dest), (arg), 0)

#define common_x64_movd_xmm_mr(e, arg, src) \
   common_x64_write_sse_op((e), 0x66, 0x7E, (src), (arg), 0)

#define common_x64_ldmxcsr(e, memloc) common_x64_write_mxcsr((e), (memloc), 2)

#define common_x64_addsd(e, regOp, arg) \
   common_x64_write_sse_op((e), 0xF2, sseADD, (regOp), (arg), 0)

#define common_x64_subsd(e, regOp, arg) \
   common_x64_write_sse_op((e), 0xF2, sseSUB, (regOp), (arg), 0)

#define common_x64_mulss(e, regOp, arg) \
   common_x64_write_sse_op((e), 0xF3, sseMUL, (regOp), (arg), 0)

#define common_x64_mulsd(e, regOp, arg) \
   common_x64_write_sse_op((e), 0xF2, sseMUL, (regOp), (arg), 0)

#define common_x64_divsd(e, regOp, arg) \
   common_x64_write_sse_op((e), 0xF2, sseDIV, (regOp), (arg), 0)

#define common_x64_minss(e, regOp, arg) \
   common_x64_write_sse_op((e), 0xF3, sseMIN, (regOp), (arg), 0)

#define common_x64_minsd(e, regOp, arg) \
   common_x64_write_sse_op((e), 0xF2, sseMIN, (regOp), (arg), 0)

#define common_x64_maxss(e, regOp, arg) \
   common_x64_write_sse_op((e), 0xF3, sseMAX, (regOp), (arg), 0)

#define common_x64_addpd(e, regOp, arg) \
   common_x64_write_sse_op((e), 0x66, sseADD, (regOp), (arg), 0)

#define common_x64_subpd(e, regOp, arg) \
   common_x64_write_sse_op((e), 0x66, sseSUB, (regOp), (arg), 0)

#define common_x64_andpd(e, regOp, arg) \
   common_x64_write_sse_op((e), 0x66, sseAND, (regOp), (arg), 0)

#define common_x64_andnpd(e, regOp, arg) \
   common_x64_write_sse_op((e), 0x66, sseANDN, (regOp), (arg), 0)

#define common_x64_orpd(e, regOp, arg) common_x64_write_sse_op((e), 0x66, sseOR, (regOp), (arg), 0)

#define common_x64_xorps(e, regOp, arg) \
   common_x64_write_sse_op((e), 0x00, sseXOR, (regOp), (arg), 0)

#define common_x64_xorpd(e, regOp, arg) \
   common_x64_write_sse_op((e), 0x66, sseXOR, (regOp), (arg), 0)

#define common_x64_mulps(e, regOp, arg) \
   common_x64_write_sse_op((e), 0x00, sseMUL, (regOp), (arg), 0)

#define common_x64_mulpd(e, regOp, arg) \
   common_x64_write_sse_op((e), 0x66, sseMUL, (regOp), (arg), 0)

#define common_x64_divpd(e, regOp, arg) \
   common_x64_write_sse_op((e), 0x66, sseDIV, (regOp), (arg), 0)

#define common_x64_minps(e, regOp, arg) \
   common_x64_write_sse_op((e), 0x00, sseMIN, (regOp), (arg), 0)

#define common_x64_maxps(e, regOp, arg) \
   common_x64_write_sse_op((e), 0x00, sseMAX, (regOp), (arg), 0)

#define common_x64_ucomiss(e, regOp, arg) \
   common_x64_write_sse_op((e), 0x00, sseUCOMIS, (regOp), (arg), 0)

#define common_x64_ucomisd(e, regOp, arg) \
   common_x64_write_sse_op((e), 0x66, sseUCOMIS, (regOp), (arg), 0)

#define common_x64_movaps_rm(e, regOp, arg) \
   common_x64_write_sse_op((e), 0x00, sseMOVAPfromRM, (regOp), (arg), 0)

#define common_x64_movaps_mr(e, arg, regOp) \
   common_x64_write_sse_op((e), 0x00, sseMOVAPtoRM, (regOp), (arg), 0)

#define common_x64_movups_rm(e, regOp, arg) \
   common_x64_write_sse_op((e), 0x00, sseMOVUPfromRM, (regOp), (arg), 0)

#define common_x64_movups_mr(e, arg, regOp) \
   common_x64_write_sse_op((e), 0x00, sseMOVUPtoRM, (regOp), (arg), 0)

#define common_x64_movdqu_rm(e, regOp, arg) \
   common_x64_write_sse_op((e), 0xF3, sseMOVDQfromRM, (regOp), (arg), 0)

#define common_x64_movdqu_mr(e, arg, regOp) \
   common_x64_write_sse_op((e), 0xF3, sseMOVDQtoRM, (regOp), (arg), 0)

#define common_x64_movss_rm(e, regOp, arg) \
   common_x64_write_sse_op((e), 0xF3, sseMOVUPfromRM, (regOp), (arg), 0)

#define common_x64_movsd_rm(e, regOp, arg) \
   common_x64_write_sse_op((e), 0xF2, sseMOVUPfromRM, (regOp), (arg), 0)

#define common_x64_movss_mr(e, arg, regOp) \
   common_x64_write_sse_op((e), 0xF3, sseMOVUPtoRM, (regOp), (arg), 0)

#define common_x64_movsd_mr(e, arg, regOp) \
   common_x64_write_sse_op((e), 0xF2, sseMOVUPtoRM, (regOp), (arg), 0)

#define common_x64_movlps_rm(e, regOp, arg) \
   common_x64_write_sse_op((e), 0x00, sseMOVLPfromRM, (regOp), (arg), 0)

#define common_x64_movlpd_rm(e, regOp, arg) \
   common_x64_write_sse_op((e), 0x66, sseMOVLPfromRM, (regOp), (arg), 0)

#define common_x64_movlps_mr(e, arg, regOp) \
   common_x64_write_sse_op((e), 0x00, sseMOVLPtoRM, (regOp), (arg), 0)

#define common_x64_movlpd_mr(e, arg, regOp) \
   common_x64_write_sse_op((e), 0x66, sseMOVLPtoRM, (regOp), (arg), 0)

#define common_x64_movhlps(e, regOp1, regOp2) \
   common_x64_write_sse_op((e), 0x00, sseMOVHLPS, (regOp1), common_x64_r((regOp2)), 0)

#define common_x64_movlhps(e, regOp1, regOp2) \
   common_x64_write_sse_op((e), 0x00, sseMOVLHPS, (regOp1), common_x64_r((regOp2)), 0)

#define common_x64_cvtps2pd(e, regOp, arg) \
   common_x64_write_sse_op((e), 0x00, 0x5A, (regOp), (arg), 0)

#define common_x64_cvtpd2ps(e, regOp, arg) \
   common_x64_write_sse_op((e), 0x66, 0x5A, (regOp), (arg), 0)

#define common_x64_cvtsd2ss(e, regOp, arg) \
   common_x64_write_sse_op((e), 0xF2, 0x5A, (regOp), (arg), 0)

#define common_x64_cvtss2sd(e, regOp, arg) \
   common_x64_write_sse_op((e), 0xF3, 0x5A, (regOp), (arg), 0)

#define common_x64_cvtss2si(e, regOp, arg) \
   common_x64_write_sse_op((e), 0xF3, 0x2D, (regOp), (arg), 0)

#define common_x64_cvtsi2ss(e, regOp, arg) \
   common_x64_write_sse_op((e), 0xF3, 0x2A, (regOp), (arg), 0)

#define common_x64_cvtdq2ps(e, regOp, arg) \
   common_x64_write_sse_op((e), 0x00, 0x5B, (regOp), (arg), 0)

#define common_x64_cvtpd2dq(e, regOp, arg) \
   common_x64_write_sse_op((e), 0xF2, 0xE6, (regOp), (arg), 0)

#define common_x64_cvttss2si(e, regOp, arg) \
   common_x64_write_sse_op((e), 0xF3, 0x2C, (regOp), (arg), 0)

#define common_x64_cvttps2dq(e, regOp, arg) \
   common_x64_write_sse_op((e), 0xF3, 0x5B, (regOp), (arg), 0)

#define common_x64_cvttpd2dq(e, regOp, arg) \
   common_x64_write_sse_op((e), 0x66, 0xE6, (regOp), (arg), 0)

#define common_x64_movmskpd(e, dest, arg) common_x64_write_sse_op((e), 0x66, 0x50, (dest), (arg), 0)

#define common_x64_unpcklps(e, dest, arg) common_x64_write_sse_op((e), 0x00, 0x14, (dest), (arg), 0)

#define common_x64_unpcklpd(e, dest, arg) common_x64_write_sse_op((e), 0x66, 0x14, (dest), (arg), 0)

#define common_x64_unpckhpd(e, dest, arg) common_x64_write_sse_op((e), 0x66, 0x15, (dest), (arg), 0)

#define common_x64_packssdw(e, dest, arg) common_x64_write_sse_op((e), 0x66, 0x6B, (dest), (arg), 0)

#define common_x64_packsswb(e, dest, arg) common_x64_write_sse_op((e), 0x66, 0x63, (dest), (arg), 0)

#define common_x64_packuswb(e, dest, arg) common_x64_write_sse_op((e), 0x66, 0x67, (dest), (arg), 0)

#define common_x64_punpcklbw(e, dest, arg) \
   common_x64_write_sse_op((e), 0x66, 0x60, (dest), (arg), 0)

#define common_x64_punpcklwd(e, dest, arg) \
   common_x64_write_sse_op((e), 0x66, 0x61, (dest), (arg), 0)

#define common_x64_punpcklqdq(e, dest, arg) \
   common_x64_write_sse_op((e), 0x66, 0x6C, (dest), (arg), 0)

#define common_x64_psrlq(e, reg, arg) common_x64_write_sse_op((e), 0x66, 0xd3, (reg), (arg), 0)

#define common_x64_pshufb(e, dest, arg) \
   common_x64_write_ssse3_op((e), 0x66, 0x3800, (dest), (arg), 0)

#define common_x64_ptest(e, dest, arg) \
   common_x64_write_sse41_op((e), 0x66, 0x3817, (dest), (arg), 0)

#define common_x64_packusdw(e, dest, arg) \
   common_x64_write_sse41_op((e), 0x66, 0x382b, (dest), (arg), 0)

#define common_x64_pmovsxbd(e, dest, arg) \
   common_x64_write_sse41_op((e), 0x66, 0x3821, (dest), (arg), 0)

#define common_x64_pmovsxwd(e, dest, arg) \
   common_x64_write_sse41_op((e), 0x66, 0x3823, (dest), (arg), 0)

#define common_x64_pmovzxbd(e, dest, arg) \
   common_x64_write_sse41_op((e), 0x66, 0x3831, (dest), (arg), 0)

#define common_x64_pmovzxwd(e, dest, arg) \
   common_x64_write_sse41_op((e), 0x66, 0x3833, (dest), (arg), 0)

#define common_x64_blendvpd(e, dest, arg) \
   common_x64_write_sse41_op((e), 0x66, 0x3815, (dest), (arg), 0)

#define common_x64_pcmpeqq(e, dest, arg) \
   common_x64_write_sse41_op((e), 0x66, 0x3829, (dest), (arg), 0)

#define common_x64_pand(e, dest, arg) common_x64_write_sse_op((e), 0x66, 0xDB, (dest), (arg), 0)

#define common_x64_pandn(e, dest, arg) common_x64_write_sse_op((e), 0x66, 0xDF, (dest), (arg), 0)

#define common_x64_pxor(e, dest, arg) common_x64_write_sse_op((e), 0x66, 0xEF, (dest), (arg), 0)

#define common_x64_por(e, dest, arg) common_x64_write_sse_op((e), 0x66, 0xEB, (dest), (arg), 0)

#define common_x64_paddq(e, dest, arg) common_x64_write_sse_op((e), 0x66, 0xD4, (dest), (arg), 0)

#define common_x64_pcmpeqw(e, dest, arg) common_x64_write_sse_op((e), 0x66, 0x75, (dest), (arg), 0)

#define common_x64_pmovmskb(e, dest, arg) common_x64_write_sse_op((e), 0x66, 0xD7, (dest), (arg), 0)

#define common_x64_vaddsd(e, regOp1, regOp2, arg) \
   common_x64_write_avx_op((e), 0xF2, sseADD, (regOp1), (regOp2), (arg), 0, 0)

#define common_x64_vsubsd(e, regOp1, regOp2, arg) \
   common_x64_write_avx_op((e), 0xF2, sseSUB, (regOp1), (regOp2), (arg), 0, 0)

#define common_x64_vmulsd(e, regOp1, regOp2, arg) \
   common_x64_write_avx_op((e), 0xF2, sseMUL, (regOp1), (regOp2), (arg), 0, 0)

#define common_x64_vdivsd(e, regOp1, regOp2, arg) \
   common_x64_write_avx_op((e), 0xF2, sseDIV, (regOp1), (regOp2), (arg), 0, 0)

#define common_x64_vaddpd(e, regOp1, regOp2, arg) \
   common_x64_write_avx_op((e), 0x66, sseADD, (regOp1), (regOp2), (arg), 0, 0)

#define common_x64_vsubpd(e, regOp1, regOp2, arg) \
   common_x64_write_avx_op((e), 0x66, sseSUB, (regOp1), (regOp2), (arg), 0, 0)

#define common_x64_vmulpd(e, regOp1, regOp2, arg) \
   common_x64_write_avx_op((e), 0x66, sseMUL, (regOp1), (regOp2), (arg), 0, 0)

#define common_x64_vdivpd(e, regOp1, regOp2, arg) \
   common_x64_write_avx_op((e), 0x66, sseDIV, (regOp1), (regOp2), (arg), 0, 0)

#define common_x64_vunpcklpd(e, regOp1, regOp2, arg) \
   common_x64_write_avx_op((e), 0x66, 0x14, (regOp1), (regOp2), (arg), 0, 0)

#define common_x64_vunpckhpd(e, regOp1, regOp2, arg) \
   common_x64_write_avx_op((e), 0x66, 0x15, (regOp1), (regOp2), (arg), 0, 0)

#define common_x64_vblendvpd(e, regOp1, regOp2, arg, regOp3) \
   common_x64_write_avx_op4((e), 0x66, 0x3A4B, (regOp1), (regOp2), (arg), (regOp3), 0)

#define common_x64_vandpd(e, regOp1, regOp2, arg) \
   common_x64_write_avx_op((e), 0x66, sseAND, (regOp1), (regOp2), (arg), 0, 0)

#define common_x64_vorpd(e, regOp1, regOp2, arg) \
   common_x64_write_avx_op((e), 0x66, sseOR, (regOp1), (regOp2), (arg), 0, 0)

#define common_x64_vxorps(e, regOp1, regOp2, arg) \
   common_x64_write_avx_op((e), 0x00, sseXOR, (regOp1), (regOp2), (arg), 0, 0)

#define common_x64_vxorpd(e, regOp1, regOp2, arg) \
   common_x64_write_avx_op((e), 0x66, sseXOR, (regOp1), (regOp2), (arg), 0, 0)

#define common_x64_vpand(e, regOp1, regOp2, arg) \
   common_x64_write_avx_op((e), 0x66, 0xDB, (regOp1), (regOp2), (arg), 0, 0)

#define common_x64_vmovaps(e, arg, regOp) \
   common_x64_write_avx_op((e), 0x00, 0x29, (regOp), INVALID_REG, (arg), 0, 0)

#define common_x64_vfmadd132pd(e, regOp1, regOp2, arg) \
   common_x64_write_fma3_op((e), 0x98, (regOp1), (regOp2), (arg), 1)

#define common_x64_vfmadd132sd(e, regOp1, regOp2, arg) \
   common_x64_write_fma3_op((e), 0x99, (regOp1), (regOp2), (arg), 1)

#define common_x64_vfmsub132pd(e, regOp1, regOp2, arg) \
   common_x64_write_fma3_op((e), 0x9A, (regOp1), (regOp2), (arg), 1)

#define common_x64_vfmsub231pd(e, regOp1, regOp2, arg) \
   common_x64_write_fma3_op((e), 0xBA, (regOp1), (regOp2), (arg), 1)

#define common_x64_vfmsub132sd(e, regOp1, regOp2, arg) \
   common_x64_write_fma3_op((e), 0x9B, (regOp1), (regOp2), (arg), 1)

#define common_x64_vfmsub231sd(e, regOp1, regOp2, arg) \
   common_x64_write_fma3_op((e), 0xBB, (regOp1), (regOp2), (arg), 1)

#define common_x64_sarx(e, bits, regOp1, arg, regOp2) \
   common_x64_write_bmi2_op((e), (bits), 0xF3, 0x38F7, (regOp1), (regOp2), (arg), 0)

#define common_x64_shlx(e, bits, regOp1, arg, regOp2) \
   common_x64_write_bmi2_op((e), (bits), 0x66, 0x38F7, (regOp1), (regOp2), (arg), 0)

#define common_x64_shrx(e, bits, regOp1, arg, regOp2) \
   common_x64_write_bmi2_op((e), (bits), 0xF2, 0x38F7, (regOp1), (regOp2), (arg), 0)

#define common_x64_pext(e, bits, regOp1, regOp2, arg) \
   common_x64_write_bmi2_op((e), (bits), 0xF3, 0x38F5, (regOp1), (regOp2), (arg), 0)

#define common_x64_pdep(e, bits, regOp1, regOp2, arg) \
   common_x64_write_bmi2_op((e), (bits), 0xF2, 0x38F5, (regOp1), (regOp2), (arg), 0)

#define common_x64_mulx(e, bits, regOp1, regOp2, arg) \
   common_x64_write_bmi2_op((e), (bits), 0xF2, 0x38F6, (regOp2), (regOp1), (arg), 0)

#define common_x64_bextr(e, bits, regOp1, arg, regOp2) \
   common_x64_write_bmi1_op((e), (bits), 0x00, 0x38F7, (regOp1), (regOp2), (arg), 0)

#define common_x64_andn(e, bits, regOp1, regOp2, arg) \
   common_x64_write_bmi1_op((e), (bits), 0x00, 0x38F2, (regOp1), (regOp2), (arg), 0)

/* Extend EAX into EDX in various ways */
#define common_x64_cdq(e) common_x64_cwd((e), 32)
#define common_x64_cqo(e) common_x64_cwd((e), 64)
#define common_x64_cwde(e) common_x64_cbw((e), 16)
#define common_x64_cdqe(e) common_x64_cbw((e), 32)

/* A region of executable memory with the emitter that writes into it. Everything that
 * generates code holds one. A block can hand the end of its region to child blocks, which
 * are freed with it. */
#define X64_CODE_BLOCK_MAX_CHILDREN 4

typedef struct x64_code_block
{
   x64_emitter_t emit;
   uint8_t *region;
   /* Size of region we can use. */
   size_t region_size;
   /* Original size of the region we allocated. */
   size_t total_region_size;
   /* How far into the region code may have been written since it was last poisoned:
    * everything written lies below a pointer this block's emitter wrote up to, or was handed,
    * so a clear poisons that much and leaves the untouched rest, untouched since, alone. */
   size_t dirty_size;
   struct x64_code_block *children[X64_CODE_BLOCK_MAX_CHILDREN];
   unsigned num_children;
   bool is_child;
} x64_code_block_t;

/* Call this before you generate any code. */
void common_x64_block_alloc_code_space(x64_code_block_t *block, size_t size);
/* Always clear code space with breakpoints, so that if someone accidentally executes
 * uninitialized, it just breaks into the debugger. */
void common_x64_block_clear_code_space(x64_code_block_t *block);
/* The emitter's own, noting where this block's code may have been written up to: the pointer
 * left behind, and the one taken up, which another emitter may have written up to. */
void common_x64_block_set_code_ptr(x64_code_block_t *block, uint8_t *ptr, uint8_t *end,
                                   bool write_failed);
/* Call this when shutting down. */
void common_x64_block_free_code_space(x64_code_block_t *block);
void common_x64_block_reset_code_ptr(x64_code_block_t *block);
size_t common_x64_block_get_space_left(const x64_code_block_t *block);
uint8_t *common_x64_block_alloc_child_code_space(x64_code_block_t *block, size_t child_size);
void common_x64_block_add_child_code_space(x64_code_block_t *block, x64_code_block_t *child,
                                           size_t child_size);

static INLINE bool common_x64_block_is_in_space(const x64_code_block_t *block, const void *ptr)
{
   const uint8_t *p = (const uint8_t *)ptr;
   return p >= block->region && p < block->region + block->region_size;
}

static INLINE bool common_x64_block_is_in_space_or_child_space(const x64_code_block_t *block,
                                                               const void *ptr)
{
   const uint8_t *p = (const uint8_t *)ptr;
   return p >= block->region && p < block->region + block->total_region_size;
}

#define common_x64_block_write_protect(block, allow_execute) \
   common_write_protect_memory((block)->region, (block)->region_size, (allow_execute))
#define common_x64_block_un_write_protect(block, allow_execute) \
   common_unwrite_protect_memory((block)->region, (block)->region_size, (allow_execute))
/* This should be bigger than the biggest block ever. */
#define common_x64_block_is_almost_full(block) (common_x64_block_get_space_left(block) < 0x10000)
#define common_x64_block_has_children(block) ((block)->region_size != (block)->total_region_size)

/* Calling functions: each aligns the stack where appropriate, which a plain CALL does not.
 * The letters name the parameters passed: C a 32-bit constant, C16 a 16-bit one, P a pointer,
 * R a register and A an operand. */
void common_x64_abi_call_function(x64_emitter_t *e, const void *func);
void common_x64_abi_call_function_c16(x64_emitter_t *e, const void *func, uint16_t param1);
void common_x64_abi_call_function_cc16(x64_emitter_t *e, const void *func, uint32_t param1,
                                       uint16_t param2);
void common_x64_abi_call_function_c(x64_emitter_t *e, const void *func, uint32_t param1);
void common_x64_abi_call_function_cc(x64_emitter_t *e, const void *func, uint32_t param1,
                                     uint32_t param2);
void common_x64_abi_call_function_cp(x64_emitter_t *e, const void *func, uint32_t param1,
                                     const void *param2);
void common_x64_abi_call_function_ccc(x64_emitter_t *e, const void *func, uint32_t param1,
                                      uint32_t param2, uint32_t param3);
void common_x64_abi_call_function_ccp(x64_emitter_t *e, const void *func, uint32_t param1,
                                      uint32_t param2, const void *param3);
void common_x64_abi_call_function_cccp(x64_emitter_t *e, const void *func, uint32_t param1,
                                       uint32_t param2, uint32_t param3, const void *param4);
void common_x64_abi_call_function_p(x64_emitter_t *e, const void *func, const void *param1);
void common_x64_abi_call_function_pp(x64_emitter_t *e, const void *func, const void *param1,
                                     const void *param2);
void common_x64_abi_call_function_pc(x64_emitter_t *e, const void *func, const void *param1,
                                     uint32_t param2);
void common_x64_abi_call_function_ppc(x64_emitter_t *e, const void *func, const void *param1,
                                      const void *param2, uint32_t param3);
/* Pass a register as a parameter. */
void common_x64_abi_call_function_r(x64_emitter_t *e, const void *func, X64Reg reg1);
/* Pass a pointer and register as a parameter. */
void common_x64_abi_call_function_pr(x64_emitter_t *e, const void *func, const void *ptr,
                                     X64Reg reg1);
/* Pass two registers as parameters. */
void common_x64_abi_call_function_rr(x64_emitter_t *e, const void *func, X64Reg reg1, X64Reg reg2);
/* Pass a pointer and two registers as parameters. */
void common_x64_abi_call_function_prr(x64_emitter_t *e, const void *func, const void *ptr,
                                      X64Reg reg1, X64Reg reg2);
void common_x64_abi_call_function_ac(x64_emitter_t *e, int bits, const void *func, x64_oparg_t arg1,
                                     uint32_t param2);
void common_x64_abi_call_function_pac(x64_emitter_t *e, int bits, const void *func,
                                      const void *ptr1, x64_oparg_t arg2, uint32_t param3);
void common_x64_abi_call_function_a(x64_emitter_t *e, int bits, const void *func, x64_oparg_t arg1);

/* Helper for the functions above. May be used by itself as well. */
void common_x64_movtwo(x64_emitter_t *e, int bits, X64Reg dst1, X64Reg src1, int32_t offset,
                       X64Reg dst2, X64Reg src2);

/* Saves/restores the registers of mask and adjusts the stack to be aligned as required by the
 * ABI, where the previous alignment was as specified. Push returns the size of the shadow
 * space, i.e. the offset of the frame. */
size_t common_x64_abi_push_registers_and_adjust_stack(x64_emitter_t *e, uint32_t mask,
                                                      size_t rsp_alignment,
                                                      size_t needed_frame_size);
void common_x64_abi_pop_registers_and_adjust_stack(x64_emitter_t *e, uint32_t mask,
                                                   size_t rsp_alignment, size_t needed_frame_size);

#ifdef __cplusplus
}
#endif

#endif
