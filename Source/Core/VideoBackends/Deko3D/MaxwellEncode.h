/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Machine code of the second generation Maxwell GPUs (GM20x, the Tegra X1's
 * GM20B among them): one instruction as its fields, a list of them turned
 * into the 64-bit words the GPU runs, with the scheduling word that leads
 * every three instructions.
 *
 * The encodings follow what the nouveau project documents (envytools'
 * envydis/gm107.c and Mesa's gm107 emitter, both under the MIT licence); the
 * latencies and the use of the six dependency barriers follow Mesa's
 * gm107 target. Tools/deko3d/maxwell_test.sh compares both with envydis. */

#ifndef VIDEOBACKENDS_DEKO3D_MAXWELLENCODE_H
#define VIDEOBACKENDS_DEKO3D_MAXWELLENCODE_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

#define MXW_RZ 255u  /* reads as zero, writes go nowhere */
#define MXW_PT 7u    /* the predicate that is always true */

enum mxw_op
{
   MXW_NOP = 0,
   /* d = b */
   MXW_MOV,
   /* d = a op b */
   MXW_FADD, MXW_FMUL, MXW_FMNMX, MXW_IADD, MXW_IMNMX, MXW_SHL, MXW_SHR, MXW_LOP, MXW_BFE,
   /* d = sub_c(a.half * b.half) + c, by MXW_XMAD_* */
   MXW_XMAD,
   /* d = p ? a : b */
   MXW_SEL,
   /* d = f(b) */
   MXW_RRO, MXW_F2F, MXW_F2I, MXW_I2F,
   /* d = f(a) */
   MXW_MUFU,
   /* pd = a cond b */
   MXW_FSETP, MXW_ISETP,
   /* pd = (p op p2), p and p2 as they are given */
   MXW_PSETP,
   /* d = c[cb][a + imm] */
   MXW_LDC,
   /* d = attribute imm; attribute imm = b */
   MXW_ALD, MXW_AST,
   /* d = varying imm, times a's register where it is perspective */
   MXW_IPA,
   /* textures: d..d+3 by mask, a.. the first operand's registers, b.. the second's */
   MXW_TEX, MXW_TLD, MXW_TXQ,
   /* d = the value of a in another pixel of the quad; d = a and b by quad signs */
   MXW_SHFL, MXW_FSWZADD,
   /* d = memory[a:a+1 + imm]; an atomic operation of b on it, d what it held */
   MXW_LDG, MXW_ATOM,
   /* control flow */
   MXW_KIL, MXW_EXIT, MXW_BRA, MXW_SSY, MXW_SYNC, MXW_PBK, MXW_BRK, MXW_PCNT, MXW_CONT,
   MXW_PRET, MXW_RET,
   MXW_OP_COUNT
};

/* What b is */
enum mxw_b_kind
{
   MXW_B_REG = 0,
   MXW_B_CB,   /* c[cb][imm] */
   MXW_B_IMM
};

/* aux: modifiers */
#define MXW_NEG_A   0x01u
#define MXW_ABS_A   0x02u
#define MXW_NEG_B   0x04u
#define MXW_ABS_B   0x08u
#define MXW_SAT     0x10u
#define MXW_CC      0x20u  /* IADD: the carry out goes to the condition code */
#define MXW_X       0x40u  /* IADD: the carry in comes from it */
#define MXW_SIGNED  0x80u
/* and what the operation is, from bit 8 */
#define MXW_SUB_SHIFT 8
#define MXW_SUB(x)    ((uint32_t)(x) << MXW_SUB_SHIFT)
#define MXW_SUB_OF(x) ((x) >> MXW_SUB_SHIFT)

/* FMUL: zero times anything is zero */
#define MXW_FMUL_FMZ 1u
/* FMNMX, IMNMX */
#define MXW_MNMX_MIN 0u
#define MXW_MNMX_MAX 1u
/* LOP, PSETP */
#define MXW_LOP_AND 0u
#define MXW_LOP_OR  1u
#define MXW_LOP_XOR 2u
/* MUFU */
#define MXW_MUFU_EX2  2u
#define MXW_MUFU_LG2  3u
#define MXW_MUFU_RCP  4u
#define MXW_MUFU_RSQ  5u
/* F2F and F2I rounding */
#define MXW_RND_NEAREST 0u
#define MXW_RND_FLOOR   1u
#define MXW_RND_CEIL    2u
#define MXW_RND_TRUNC   3u
#define MXW_RND_NONE    4u  /* F2F: no rounding to an integer */
/* F2I: 16-bit result */
#define MXW_F2I_16      8u
/* FSETP and ISETP conditions; FSETP's with MXW_COND_U hold for NaN too */
#define MXW_COND_LT 1u
#define MXW_COND_EQ 2u
#define MXW_COND_LE 3u
#define MXW_COND_GT 4u
#define MXW_COND_NE 5u
#define MXW_COND_GE 6u
#define MXW_COND_U  8u
/* XMAD */
#define MXW_XMAD_PSL   1u  /* the product shifted left by 16 */
#define MXW_XMAD_MRG   2u  /* the result's high half is b's low half */
#define MXW_XMAD_CBCC  4u  /* c + (b << 16) in place of c */
#define MXW_XMAD_HA    8u  /* a's high half */
#define MXW_XMAD_HB   16u  /* b's high half */
#define MXW_XMAD_SA   32u  /* a's half is signed */
#define MXW_XMAD_SB   64u  /* b's half is signed */
/* IPA */
#define MXW_IPA_PASS        0u
#define MXW_IPA_PERSPECTIVE 1u
#define MXW_IPA_CONSTANT    2u
#define MXW_IPA_CENTROID    4u
/* TEX: the level (TLD: level zero or given) */
#define MXW_TEX_LOD_AUTO 0u
#define MXW_TEX_LOD_ZERO 1u
#define MXW_TEX_LOD_BIAS 2u
#define MXW_TEX_LOD_GIVEN 3u
#define MXW_TEX_ARRAY     4u
#define MXW_TEX_OFFSETS   8u
#define MXW_TEX_1D        16u  /* else 2D */
#define MXW_TEX_BINDLESS  32u  /* the handle is b's first register, not a constant */
/* ATOM */
#define MXW_ATOM_ADD 0u
#define MXW_ATOM_MIN 1u
#define MXW_ATOM_MAX 2u
#define MXW_ATOM_AND 5u
#define MXW_ATOM_OR  6u
#define MXW_ATOM_XOR 7u
#define MXW_ATOM_XCHG 8u

/* One instruction */
struct mxw_ins
{
   uint32_t imm;     /* b's immediate or constant buffer offset; an address, an attribute */
   uint32_t aux;     /* modifiers and MXW_SUB() */
   uint32_t sched;   /* mxw_schedule fills it */
   int32_t  target;  /* the instruction a branch or a push goes to */
   uint16_t handle;  /* textures: the handle's word in the driver's constant buffer */
   uint8_t  op;      /* enum mxw_op */
   uint8_t  d;       /* registers */
   uint8_t  a;
   uint8_t  b;
   uint8_t  c;
   uint8_t  nd;      /* how many from d, a and b on: 0 for none */
   uint8_t  na;
   uint8_t  nb;
   uint8_t  b_kind;  /* enum mxw_b_kind */
   uint8_t  cb;      /* b's constant buffer */
   uint8_t  mask;    /* textures: components written */
   uint8_t  guard;   /* the predicate it runs under, | 8 for not */
   uint8_t  p;       /* a predicate read, | 8 for not */
   uint8_t  p2;
   uint8_t  pd;      /* the predicate written */
};

/* An instruction with nothing set but op: registers RZ, predicates PT */
void mxw_ins_init(struct mxw_ins *ins, unsigned op);

/* Whether imm is one the operation's short form holds as b (20 bits:
 * a float's high ones, an integer's sign extended) */
bool mxw_imm_is_short(uint32_t imm, bool is_float);

/* The byte offset instruction i is at */
#define mxw_offset(i) ((uint32_t)((i) / 3) * 32u + 8u + (uint32_t)((i) % 3) * 8u)
/* Bytes n instructions take, padded to 64 */
uint32_t mxw_code_size(uint32_t n);

/* Fills every sched: issue delays for the operations of fixed latency,
 * barriers for the others. */
void mxw_schedule(struct mxw_ins *ins, uint32_t n);

/* Writes mxw_code_size(n) bytes: n scheduled instructions, padded with a
 * branch to itself and NOPs. False where a field does not hold its value. */
bool mxw_encode(const struct mxw_ins *ins, uint32_t n, uint8_t *out);

RETRO_END_DECLS

#endif
