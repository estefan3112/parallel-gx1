/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_JIT64_REGCACHE_JIT_REG_CACHE_H
#define CORE_POWERPC_JIT64_REGCACHE_JIT_REG_CACHE_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "Common/x64Emitter.h"
#include "Core/PowerPC/JitCommon/ConstantPropagation.h"
#include "Core/PowerPC/JitCommon/JitBase.h"

RETRO_BEGIN_DECLS

#define RC_NUM_XREGS 16
#define RC_ALL_PREGS 0xFFFFFFFF

/* What an instruction does with a guest register */
enum rc_mode
{
   RC_READ = 1,
   RC_WRITE = 2,
   RC_READWRITE = RC_READ | RC_WRITE
};

enum rc_flush_mode
{
   /* All dirty registers get written back, and all registers get removed from the cache. */
   RC_FLUSH_FULL = 0,
   /* All dirty registers get written back and get set as no longer dirty.
    * No registers are removed from the cache. */
   RC_FLUSH_UNDIRTY
};

/* A guest register: where its value is, its place in ppc_state_t and a host register or both; in
 * neither it is discarded, or a constant. */
typedef struct rc_preg
{
   u8 host_reg; /* while in_host_reg */
   u8 in_ppc_state;
   u8 in_host_reg;
   u8 revertable;
   u8 locked; /* handles on it */
} rc_preg_t;

/* A host register: the guest register it holds unless it is free */
typedef struct rc_xreg
{
   u8 preg;
   u8 bound;
   u8 locked;
} rc_xreg_t;

/* What the handles on a guest register ask for, and once realized where it is */
typedef struct rc_constraint
{
   u8 realized; /* RC_REALIZED_* in JitRegCache.c, zero until then */
   u8 mode;     /* enum rc_mode */
   u8 kill_imm;
   u8 kill_mem;
   u8 revertable;
} rc_constraint_t;

/* The register cache of the general purpose registers, or of the floating point ones, which has
 * no constants */
typedef struct reg_cache
{
   const jit_base_t *jit;
   const_prop_t *constants; /* NULL for the floating point ones */
   x64_emitter_t *emit;
   rc_preg_t pregs[32];
   rc_xreg_t xregs[RC_NUM_XREGS];
   rc_constraint_t constraints[32];
} reg_cache_t;

/* A handle on a guest register, a host register taken as scratch, or a plain value to be used in
 * the place of one. A guest register is asked for with rc_use and its like, for every register
 * of an instruction before the first is realized; realizing puts it where it was asked to be,
 * and from then on rc_arg and rc_reg say where that is. What it is in stays put until every
 * handle on it is unlocked, which has to come before the function ends or flushes. A handle is
 * moved by assignment, the old one no longer to be used. */
typedef struct rc_reg
{
   reg_cache_t *rc; /* NULL for a value, or nothing to unlock */
   u32 value;       /* the guest register, X64Reg or immediate, as kind says */
   u8 kind;
} rc_reg_t;

/* What rc_fork kept */
typedef struct rc_fork
{
   reg_cache_t *rc; /* NULL once ended */
   rc_preg_t pregs[32];
   rc_xreg_t xregs[RC_NUM_XREGS];
} rc_fork_t;

void rc_init(reg_cache_t *rc, const jit_base_t *jit, const_prop_t *constants, x64_emitter_t *emit);
/* A block begins: every guest register is in ppc_state_t alone */
void rc_start(reg_cache_t *rc);
bool rc_sanity_check(const reg_cache_t *rc);

/* Handles: rc_use takes the register wherever it is; rc_use_no_imm as a host register or in
 * memory; rc_bind_or_imm as a host register or a constant; rc_bind in a host register. One that
 * is bound revertably keeps its old value in ppc_state_t until rc_commit or rc_revert. */
rc_reg_t rc_use(reg_cache_t *rc, u32 preg, enum rc_mode mode);
rc_reg_t rc_use_no_imm(reg_cache_t *rc, u32 preg, enum rc_mode mode);
rc_reg_t rc_bind_or_imm(reg_cache_t *rc, u32 preg, enum rc_mode mode);
rc_reg_t rc_bind(reg_cache_t *rc, u32 preg, enum rc_mode mode);
rc_reg_t rc_revertable_bind(reg_cache_t *rc, u32 preg, enum rc_mode mode);
/* A free host register, or this one, whatever it held written back */
rc_reg_t rc_scratch(reg_cache_t *rc);
rc_reg_t rc_scratch_xreg(reg_cache_t *rc, X64Reg xreg);
/* A handle on nothing; a value: an immediate, or a register that is not the cache's */
rc_reg_t rc_none(void);
rc_reg_t rc_imm(u32 imm);
rc_reg_t rc_xreg(X64Reg xreg);

void rc_realize(rc_reg_t *a);
void rc_realize2(rc_reg_t *a, rc_reg_t *b);
void rc_realize3(rc_reg_t *a, rc_reg_t *b, rc_reg_t *c);
void rc_realize4(rc_reg_t *a, rc_reg_t *b, rc_reg_t *c, rc_reg_t *d);
void rc_realize5(rc_reg_t *a, rc_reg_t *b, rc_reg_t *c, rc_reg_t *d, rc_reg_t *f);
/* Nothing for a handle on nothing, as one is once it was unlocked */
void rc_unlock(rc_reg_t *a);
void rc_unlock2(rc_reg_t *a, rc_reg_t *b);
void rc_unlock3(rc_reg_t *a, rc_reg_t *b, rc_reg_t *c);
void rc_unlock4(rc_reg_t *a, rc_reg_t *b, rc_reg_t *c, rc_reg_t *d);
void rc_unlock5(rc_reg_t *a, rc_reg_t *b, rc_reg_t *c, rc_reg_t *d, rc_reg_t *f);

/* Where a handle's register is, and the host register it is in */
x64_oparg_t rc_arg(const rc_reg_t *a);
X64Reg rc_reg(const rc_reg_t *a);

static INLINE bool rc_is_simple_reg(const rc_reg_t *a)
{
   return common_x64_oparg_is_simple_reg(rc_arg(a));
}
static INLINE bool rc_is_reg(const rc_reg_t *a, X64Reg reg)
{
   return common_x64_oparg_is_simple_reg_eq(rc_arg(a), reg);
}
static INLINE bool rc_is_imm(const rc_reg_t *a)
{
   return common_x64_oparg_is_imm(rc_arg(a));
}
static INLINE u32 rc_imm32(const rc_reg_t *a)
{
   return common_x64_oparg_imm32(rc_arg(a));
}

static INLINE bool rc_is_zero(const rc_reg_t *a)
{
   return rc_is_imm(a) && rc_imm32(a) == 0;
}

/* A guest register that is a constant, and its value */
static INLINE bool rc_preg_is_imm(const reg_cache_t *rc, u32 preg)
{
   return rc->constants && const_prop_has(rc->constants, preg);
}
static INLINE u32 rc_preg_imm32(const reg_cache_t *rc, u32 preg)
{
   return const_prop_get(rc->constants, preg);
}
/* Makes one a constant. dirty can be false to avoid redundantly flushing an immediate when
 * processing speculative constants. */
void rc_set_imm32(reg_cache_t *rc, u32 preg, u32 imm, bool dirty);

static INLINE bool rc_is_bound(const reg_cache_t *rc, u32 preg)
{
   return rc->pregs[preg].in_host_reg != 0;
}

/* Keeps the state for code on a path of its own, which rc_end_fork goes back to; that does
 * nothing the second time */
void rc_fork(reg_cache_t *rc, rc_fork_t *fork);
void rc_end_fork(rc_fork_t *fork);

/* pregs: a mask of guest registers */
void rc_discard(reg_cache_t *rc, u32 pregs);
void rc_flush(reg_cache_t *rc, u32 pregs, enum rc_flush_mode mode);
/* The same, for code where a register that was discarded is not read */
void rc_flush_ignore_discarded(reg_cache_t *rc, u32 pregs);
void rc_reset(reg_cache_t *rc, u32 pregs);
void rc_revert(reg_cache_t *rc);
void rc_commit(reg_cache_t *rc);

bool rc_is_all_unlocked(const reg_cache_t *rc);

void rc_preload(reg_cache_t *rc, u32 pregs);
/* The host registers it has something in, a mask */
u32 rc_xregs_in_use(const reg_cache_t *rc);

RETRO_END_DECLS

#endif
