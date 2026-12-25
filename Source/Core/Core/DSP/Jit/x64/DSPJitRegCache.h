/* Copyright 2011 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_DSP_JIT_X64_DSPJITREGCACHE_H
#define CORE_DSP_JIT_X64_DSPJITREGCACHE_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Common/x64Emitter.h"

RETRO_BEGIN_DECLS

/* The registers of the DSP that are in host registers as code is recompiled */

enum
{
   /* the halves of 32 and 64 bits, past the DSP_REG_* of 16 bits */
   DSP_REG_AX0_32 = 32,
   DSP_REG_AX1_32 = 33,
   DSP_REG_ACC0_64 = 34,
   DSP_REG_ACC1_64 = 35,
   DSP_REG_PROD_64 = 36,
   DSPRC_REG_COUNT = 37,

   /* what a host register holds, other than one of them */
   DSP_REG_USED = 253,
   DSP_REG_STATIC = 254,
   DSP_REG_NONE = 255
};

enum
{
   DSPRC_EXTEND_SIGN = 0,
   DSPRC_EXTEND_ZERO,
   DSPRC_EXTEND_NONE
};

#define DSPRC_XREG_COUNT 16
/* The place of a register that is in memory */
#define DSPRC_IN_MEMORY 0xff

/* Whether a register is to be written to memory, and whether the high word written into an
 * accumulator has left the bits above its 48 for that to extend: the recompiled code extends one
 * it reads, but the interpreter doesn't. */
#define DSPRC_DIRTY 1
#define DSPRC_UNEXTENDED 2

typedef struct dsprc_reg
{
   u8 xreg; /* the host register it is in, or DSPRC_IN_MEMORY */
   u8 dirty; /* DSPRC_* */
   u8 used;
   u8 shift; /* how far a composite register is rotated, to have a part in its low word */
   int last_use_ctr;
} dsprc_reg_t;

/* Copied for branching into multiple control flows: some hundred bytes. The merge must be done
 * _before_ leaving the code branch, so we can fix up any differences in state. Some examples:
 *
 *    this does not modify the final state of gpr
 *    <code using gpr>
 *    c = *gpr;
 *    b1 = common_x64_j_cc(...);
 *       <code using gpr>
 *       dsprc_merge(gpr, &c, true);
 *       b2 = common_x64_j(...);
 *    common_x64_set_jump_target(emit, b1);
 *       <code using gpr>
 *       dsprc_merge(gpr, &c, true);
 *    common_x64_set_jump_target(emit, b2);
 *    <code using gpr>
 *
 *    nor does this
 *    <code using gpr>
 *    b = common_x64_get_code_ptr(emit);
 *       c = *gpr;
 *       <code using gpr>
 *       dsprc_merge(gpr, &c, true);
 *       common_x64_j_cc_to(emit, ..., b);
 *    <code using gpr>
 *
 * This all is not needed when gpr would not be used at all in the conditional branch. */
typedef struct dsp_reg_cache
{
   x64_emitter_t *emit;
   int use_ctr;
   dsprc_reg_t regs[DSPRC_REG_COUNT];
   u8 guest[DSPRC_XREG_COUNT]; /* what each host register holds */
   u16 pushed; /* the host registers dsprc_push put on the stack */
} dsp_reg_cache_t;

void dsprc_init(dsp_reg_cache_t *rc, x64_emitter_t *emit);

/* Brings rc to the state of cache. Without emit, the host registers in use come from cache too:
 * the code between was left. */
void dsprc_merge(dsp_reg_cache_t *rc, const dsp_reg_cache_t *cache, bool emit);

/* Prepare state so that another block can take over */
void dsprc_flush(dsp_reg_cache_t *rc);

void dsprc_load(dsp_reg_cache_t *rc, bool emit); /* Load statically allocated regs from memory */
void dsprc_save(dsp_reg_cache_t *rc);            /* Save statically allocated regs to memory */

void dsprc_push(dsp_reg_cache_t *rc); /* Save registers before ABI call */
void dsprc_pop(dsp_reg_cache_t *rc);  /* Restore registers after ABI call */

/* Gives no SCALE_RIP with abs(offset) >= 0x80000000
 * 32/64 bit writes allowed when the register has a _64 or _32 suffix
 * only 16 bit writes allowed without any suffix. */
x64_oparg_t dsprc_get(dsp_reg_cache_t *rc, int reg, bool load);
/* Done with all usages of x64_oparg_t above */
void dsprc_put(dsp_reg_cache_t *rc, int reg, bool dirty);

void dsprc_read(dsp_reg_cache_t *rc, int sreg, X64Reg host_dreg, int extend);
void dsprc_write(dsp_reg_cache_t *rc, int dreg, x64_oparg_t arg);

/* Find a free host reg, spill if used, reserve */
X64Reg dsprc_get_xreg(dsp_reg_cache_t *rc);
/* Unreserve the given host reg */
void dsprc_put_xreg(dsp_reg_cache_t *rc, X64Reg reg);

RETRO_END_DECLS

#endif
