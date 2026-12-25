/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The register caches of JitArm64: which host registers hold which guest ones as a block is
 * compiled. One is of the GPRs and the CR fields, the other of the FPRs. */

#ifndef CORE_POWERPC_JITARM64_JIT_ARM64_REG_CACHE_H
#define CORE_POWERPC_JITARM64_JIT_ARM64_REG_CACHE_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/Arm64Emitter.h"
#include "Common/BitUtils.h"
#include "Common/CommonTypes.h"
#include "Core/PowerPC/PowerPC.h"

RETRO_BEGIN_DECLS

struct jit_arm64;

/* Dedicated host registers */

/* memory base register */
#define MEM_REG ARM64_REG_X28
/* ppcState pointer */
#define PPC_REG ARM64_REG_X29
/* PC register when calling the dispatcher */
#define DISPATCHER_PC ARM64_REG_W26

#define PPCSTATE_OFF(elem) offsetof(ppc_state_t, elem)
#define PPCSTATE_OFF_ARRAY(elem, i) \
   (offsetof(ppc_state_t, elem) + sizeof(((ppc_state_t *)0)->elem[0]) * (i))
#define PPCSTATE_OFF_GPR(i) PPCSTATE_OFF_ARRAY(gpr, i)
#define PPCSTATE_OFF_CR(i) PPCSTATE_OFF_ARRAY(cr, i)
#define PPCSTATE_OFF_SR(i) PPCSTATE_OFF_ARRAY(sr, i)
#define PPCSTATE_OFF_SPR(i) PPCSTATE_OFF_ARRAY(spr, i)
#define PPCSTATE_OFF_PS0(i) (PPCSTATE_OFF_ARRAY(ps, i) + offsetof(ppc_ps_t, ps0))
#define PPCSTATE_OFF_PS1(i) (PPCSTATE_OFF_ARRAY(ps, i) + offsetof(ppc_ps_t, ps1))

/* What a host register holds of an FPR */
enum arm64_fpr_type
{
   ARM64_FPR_REGISTER,          /* PS0 and PS1, each 64-bit */
   ARM64_FPR_LOWER_PAIR,        /* PS0 only, 64-bit */
   ARM64_FPR_DUPLICATED,        /* PS0 and PS1 are identical, one lane is stored (64-bit) */
   ARM64_FPR_SINGLE,            /* PS0 and PS1, each 32-bit */
   ARM64_FPR_LOWER_PAIR_SINGLE, /* PS0 only, 32-bit */
   ARM64_FPR_DUPLICATED_SINGLE  /* PS0 and PS1 are identical, one lane is stored (32-bit) */
};

enum arm64_flush_mode
{
   /* All dirty registers get written back, and all registers get removed from the cache. */
   ARM64_FLUSH_FULL,
   /* All dirty registers get written back, but the state of the cache is untouched.
    * The host registers may get clobbered. This is intended for use when doing a block exit
    * after a conditional branch. */
   ARM64_FLUSH_MAINTAIN_STATE,
   /* Most dirty registers get written back and get set as no longer dirty.
    * No registers are removed from the cache. */
   ARM64_FLUSH_UNDIRTY
};

/* The guest registers of a cache: the GPRs then the CR fields, or the FPRs */
#define ARM64_GUEST_REGS 40
#define ARM64_GUEST_CR 32

/* Where the value of a guest register is */
typedef struct arm64_guest_reg
{
   ARM64Reg host_reg; /* invalid when in none */
   u32 used_at;       /* the cache's clock when it was last used */
   u8 type;           /* enum arm64_fpr_type, for an FPR */
   bool in_ppc_state; /* what the PPC state has is its value */
   bool in_host_reg;
} arm64_guest_reg_t;

typedef struct arm64_reg_cache
{
   struct jit_arm64 *jit;
   arm64_emitter_t *emit;
   bool is_fpr;
   /* A bit for each host register: those the cache hands out, and those of them that hold a guest
    * register or are in use by the instruction compiled */
   u32 available;
   u32 locked;
   u32 clock;
   arm64_guest_reg_t guest[ARM64_GUEST_REGS];
} arm64_reg_cache_t;

void arm64_rc_init(arm64_reg_cache_t *rc, struct jit_arm64 *jit, bool is_fpr);

/* A temporary register, W or Q, until it is unlocked. Dumps the most stale guest register when
 * there is none left. */
ARM64Reg arm64_rc_get_reg(arm64_reg_cache_t *rc);
/* Gives back one of arm64_rc_get_reg, or does nothing with ARM64_REG_INVALID_REG */
void arm64_rc_unlock_reg(arm64_reg_cache_t *rc, ARM64Reg reg);
/* Takes certain registers, a bit each, so that the cache cannot use them: for function calls. The
 * guest registers in them are flushed, from the lowest. */
void arm64_rc_lock(arm64_reg_cache_t *rc, u32 host_regs);
void arm64_rc_unlock(arm64_reg_cache_t *rc, u32 host_regs);
/* How many more arm64_rc_get_reg has without dumping a guest register */
u32 arm64_rc_num_unlocked(const arm64_reg_cache_t *rc);
/* The registers in use that a call to C would change */
u32 arm64_rc_caller_saved_used(const arm64_reg_cache_t *rc);

/* The values of guest registers are not needed any more */
void arm64_rc_discard(arm64_reg_cache_t *rc, u32 regs);
/* Guest registers in no host register have been written in the PPC state */
void arm64_rc_reset(arm64_reg_cache_t *rc, u32 regs);
/* Before an instruction is compiled: the guest registers it uses */
void arm64_rc_update_last_used(arm64_reg_cache_t *rc, u32 regs_used);

/* ---- GPRs and CR fields. tmp_reg: a temporary register, to be given with
 * ARM64_FLUSH_MAINTAIN_STATE, else it can be ARM64_REG_INVALID_REG. */

void arm64_gpr_flush(arm64_reg_cache_t *rc, enum arm64_flush_mode mode, ARM64Reg tmp_reg);
void arm64_gpr_flush_regs(
      arm64_reg_cache_t *rc, u32 regs, enum arm64_flush_mode mode, ARM64Reg tmp_reg);
void arm64_gpr_flush_crs(
      arm64_reg_cache_t *rc, u32 regs, enum arm64_flush_mode mode, ARM64Reg tmp_reg);
/* Written back and removed, but for those that were discarded */
void arm64_gpr_flush_ignore_discarded(arm64_reg_cache_t *rc);
void arm64_gpr_discard_crs(arm64_reg_cache_t *rc, u32 regs);
void arm64_gpr_reset_crs(arm64_reg_cache_t *rc, u32 regs);

/* A guest GPR, or a CR field, inside of a host register. Will dump an immediate to the host
 * register as well. */
ARM64Reg arm64_gpr_r(arm64_reg_cache_t *rc, u32 preg);
ARM64Reg arm64_gpr_cr(arm64_reg_cache_t *rc, u32 field);

/* The immediate that a guest GPR is known to be */
void arm64_gpr_set_imm(arm64_reg_cache_t *rc, u32 preg, u32 imm);
bool arm64_gpr_is_imm(const arm64_reg_cache_t *rc, u32 preg);
bool arm64_gpr_is_imm_value(const arm64_reg_cache_t *rc, u32 preg, u32 imm);
u32 arm64_gpr_imm(const arm64_reg_cache_t *rc, u32 preg);

/* Binds a guest GPR, or a CR field, to a host register, optionally loading its value.
 *
 * will_read: Whether the caller intends to read from the register.
 * will_write: Whether the caller intends to write to the register.
 *
 * Normally, you should call this function if you intend to write to a register, and shouldn't
 * call this function if you don't intend to write to a register. There is however one situation
 * where calling this function with will_write = false is a useful trick: When emulating a memory
 * load that might have to be rolled back.
 *
 * By calling this function with will_write = false before performing the load, this function
 * guarantees that the guest register will be marked as dirty (needing to be written back to
 * ppcState) only if the guest register previously contained a value that needs to be written back
 * to ppcState. This trick prevents the following problem that otherwise would happen:
 *
 * 1. The caller calls this function with will_read = false and will_write = true.
 * 2. The guest register didn't have a host register allocated, so this function allocates one.
 * 3. This function does *not* write anything to the host register, since will_read was false.
 * 4. The caller emits code for the load.
 * 5. The caller flushes (to emit code for jumping to an exception handler).
 * 6. The flush writes the value in the host register to ppcState, even though it was a stale value.
 *
 * By calling this function with will_write = false before the flush, no stale values will be
 * flushed. Just remember to call this function again with will_write = true after the flush. */
void arm64_gpr_bind(arm64_reg_cache_t *rc, u32 preg, bool will_read, bool will_write);
void arm64_gpr_bind_cr(arm64_reg_cache_t *rc, u32 field, bool will_read, bool will_write);

/* ---- FPRs. tmp_reg can be ARM64_REG_INVALID_REG when convenient for the caller. */

void arm64_fpr_flush(arm64_reg_cache_t *rc, enum arm64_flush_mode mode, ARM64Reg tmp_reg);
void arm64_fpr_flush_regs(arm64_reg_cache_t *rc, u32 regs, enum arm64_flush_mode mode);
void arm64_fpr_flush_ignore_discarded(arm64_reg_cache_t *rc);
/* A guest FPR inside of a host register, converted to the type, or to one that has it */
ARM64Reg arm64_fpr_r(arm64_reg_cache_t *rc, u32 preg, enum arm64_fpr_type type);
/* The host register of a guest FPR that will be written as the type */
ARM64Reg arm64_fpr_rw(arm64_reg_cache_t *rc, u32 preg, enum arm64_fpr_type type, bool set_dirty);
bool arm64_fpr_is_single(const arm64_reg_cache_t *rc, u32 preg, bool lower_only);
/* Rounds a result that has just been written to single precision */
void arm64_fpr_fix_single_precision(arm64_reg_cache_t *rc, u32 preg);

RETRO_END_DECLS

#endif
