/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/Jit64/RegCache/JitRegCache.h"

#include <string.h>

#include <compat/intrinsics.h>

#include "Common/BitUtils.h"
#include "Common/CommonFuncs.h"
#include "Common/MsgHandler.h"
#include "Core/PowerPC/Jit64Common/Jit64PowerPCState.h"

/* What a handle is on */
enum
{
   RC_KIND_NONE = 0,
   RC_KIND_XREG,
   RC_KIND_IMM,
   RC_KIND_PREG
};

enum
{
   RC_REALIZED_BOUND = 1,
   RC_REALIZED_IMM,
   RC_REALIZED_MEM
};

/* The registers in the order they are handed out */
static const u8 s_gpr_order[] = {
#ifdef _WIN32
      RSI, RDI, R13, R14, R15, R8, R9, R10, R11, R12, RCX
#else
      R12, R13, R14, R15, RSI, RDI, R8, R9, R10, R11, RCX
#endif
};
static const u8 s_fpr_order[] = {
      XMM6, XMM7, XMM8, XMM9, XMM10, XMM11, XMM12, XMM13, XMM14, XMM15, XMM2, XMM3, XMM4, XMM5};

/* 1 + 2 * (5 - log2(1 + n)), for n other registers read before one is again: a totally ad-hoc
 * heuristic */
static const float s_reuse_score[33] = {
      11.0f, 9.0f, 7.83007526f, 7.0f, 6.35614395f, 5.83007479f, 5.38529015f, 5.0f, 4.66015005f,
      4.35614395f, 4.0811367f, 3.83007479f, 3.59912062f, 3.38529015f, 3.18621874f, 3.0f,
      2.8250742f, 2.66014957f, 2.50414467f, 2.35614395f, 2.21536541f, 2.0811367f, 1.95287609f,
      1.83007526f, 1.7122879f, 1.59912014f, 1.49022484f, 1.38529015f, 1.28403759f, 1.18621922f,
      1.09160709f, 1.0f, 0.911211967f};

/* The register allocation of a block went wrong: what follows is wrong code */
static void report(const char *what, u32 reg, int line)
{
   if (!common_msg_alert(true, COMMON_MSG_WARNING, COMMON_LOG_DYNA_REC, __FILE__, line,
             "Register cache: %s (%u)\n\nIgnore and continue?", what, (unsigned)reg))
      Crash();
}

#define RC_CHECK(condition, reg) \
   do \
   { \
      if (!(condition)) \
         report(#condition, (reg), __LINE__); \
   } while (0)

void rc_init(reg_cache_t *rc, const jit_base_t *jit, const_prop_t *constants, x64_emitter_t *emit)
{
   memset(rc, 0, sizeof(*rc));
   rc->jit       = jit;
   rc->constants = constants;
   rc->emit      = emit;
}

void rc_start(reg_cache_t *rc)
{
   u32 i;
   memset(rc->xregs, 0, sizeof(rc->xregs));
   memset(rc->pregs, 0, sizeof(rc->pregs));
   for (i = 0; i < 32; i++)
      rc->pregs[i].in_ppc_state = 1;
}

bool rc_sanity_check(const reg_cache_t *rc)
{
   u32 i;
   for (i = 0; i < 32; i++)
   {
      const rc_preg_t *preg = &rc->pregs[i];
      const rc_xreg_t *xreg = &rc->xregs[preg->host_reg];
      if (!preg->in_host_reg)
         continue;
      if (preg->locked || preg->revertable)
         return false;
      if (xreg->locked || !xreg->bound || xreg->preg != i)
         return false;
   }
   return true;
}

/* ---- Where registers are */

static x64_oparg_t ppc_state_arg(const reg_cache_t *rc, u32 preg)
{
   return rc->constants ? PPCSTATE_GPR(preg) : PPCSTATE_PS0(preg);
}

static bool is_free(const rc_xreg_t *xreg)
{
   return !xreg->bound && !xreg->locked;
}

/* The guest register's value goes to its place in ppc_state_t. One that was discarded has none. */
static void store_register(const reg_cache_t *rc, u32 preg, bool ignore_discarded)
{
   const x64_oparg_t place = ppc_state_arg(rc, preg);

   if (rc->pregs[preg].in_host_reg)
   {
      const X64Reg xreg = (X64Reg)rc->pregs[preg].host_reg;
      if (rc->constants)
         common_x64_mov(rc->emit, 32, place, common_x64_r(xreg));
      else
         common_x64_movapd_mr(rc->emit, place, xreg);
   }
   else if (rc_preg_is_imm(rc, preg))
      common_x64_mov(rc->emit, 32, place, common_x64_imm32(rc_preg_imm32(rc, preg)));
   else
      RC_CHECK(ignore_discarded, preg);
}

static void load_register(const reg_cache_t *rc, u32 preg, X64Reg xreg)
{
   if (rc_preg_is_imm(rc, preg))
   {
      common_x64_mov(rc->emit, 32, common_x64_r(xreg), common_x64_imm32(rc_preg_imm32(rc, preg)));
      return;
   }

   RC_CHECK(rc->pregs[preg].in_ppc_state, preg);
   if (rc->constants)
      common_x64_mov(rc->emit, 32, common_x64_r(xreg), PPCSTATE_GPR(preg));
   else
      common_x64_movapd_rm(rc->emit, xreg, PPCSTATE_PS0(preg));
}

static void store_from_register(reg_cache_t *rc, u32 i, enum rc_flush_mode mode,
      bool ignore_discarded)
{
   rc_preg_t *preg = &rc->pregs[i];

   /* When a transaction is in progress, allowing the store would overwrite the old value. */
   RC_CHECK(!preg->revertable, i);

   if (!preg->in_ppc_state)
      store_register(rc, i, ignore_discarded);
   preg->in_ppc_state = 1;

   if (mode == RC_FLUSH_FULL && preg->in_host_reg)
   {
      rc->xregs[preg->host_reg].bound = 0;
      preg->in_host_reg               = 0;
   }
}

/* ---- The allocator */

static const u8 *allocation_order(const reg_cache_t *rc, u32 *count)
{
   *count = rc->constants ? sizeof(s_gpr_order) : sizeof(s_fpr_order);
   return rc->constants ? s_gpr_order : s_fpr_order;
}

/* Estimate roughly how bad it would be to de-allocate this register. Higher score
 * means more bad. */
static float score_register(const reg_cache_t *rc, u32 preg)
{
   const ppc_code_op_t *op = rc->jit->js.op;
   const bool is_gpr       = rc->constants != NULL;
   const u32 needed        = is_gpr ? op->gprWillBeRead | op->gprWillBeWritten : op->fprInXmm;
   float score             = 0;

   /* If it's not dirty, we don't need a store to write it back to the register file, so
    * bias a bit against dirty registers. Testing shows that a bias of 2 seems roughly
    * right: 3 causes too many extra clobbers, while 1 saves very few clobbers relative
    * to the number of extra stores it causes. */
   if (!rc->pregs[preg].in_ppc_state)
      score += 2;

   /* If the register isn't actually needed in a physical register for a later instruction,
    * writing it back to the register file isn't quite as bad. */
   if (needed & COMMON_BIT(preg))
   {
      /* Count how many other registers are going to be used before we need this one again.
       * Don't look too far ahead; we don't want to have quadratic compilation times for
       * enormous block sizes!
       * This actually improves register allocation a tiny bit; I'm not sure why. */
      const int left      = rc->jit->js.instructionsLeft;
      const int lookahead = left < 64 ? left : 64;
      u32 regs_used       = 0;
      int i;
      for (i = 1; i < lookahead; i++)
      {
         const u32 regs_in = is_gpr ? op[i].regsIn : op[i].fregsIn;
         regs_used |= regs_in;
         if (regs_in & COMMON_BIT(preg))
            break;
      }
      score += s_reuse_score[common_popcount32(regs_used)];
   }

   return score;
}

static X64Reg get_free_xreg(reg_cache_t *rc)
{
   u32 count;
   const u8 *order  = allocation_order(rc, &count);
   float min_score  = 0;
   X64Reg best_xreg = INVALID_REG;
   u32 i;

   for (i = 0; i < count; i++)
   {
      if (is_free(&rc->xregs[order[i]]))
         return (X64Reg)order[i];
   }

   /* Okay, not found; run the register allocator heuristic and
    * figure out which register we should clobber. */
   for (i = 0; i < count; i++)
   {
      const rc_xreg_t *xreg = &rc->xregs[order[i]];
      float score;
      if (xreg->locked || rc->pregs[xreg->preg].locked)
         continue;

      score = score_register(rc, xreg->preg);
      if (best_xreg == INVALID_REG || score < min_score)
      {
         min_score = score;
         best_xreg = (X64Reg)order[i];
      }
   }

   /* Still no dice? Die! */
   RC_CHECK(best_xreg != INVALID_REG, 0);
   if (best_xreg != INVALID_REG)
      store_from_register(rc, rc->xregs[best_xreg].preg, RC_FLUSH_FULL, false);
   return best_xreg;
}

static int num_free_registers(const reg_cache_t *rc)
{
   u32 order_count, i;
   const u8 *order = allocation_order(rc, &order_count);
   int count       = 0;
   for (i = 0; i < order_count; i++)
      count += is_free(&rc->xregs[order[i]]);
   return count;
}

static void bind_to_register(reg_cache_t *rc, u32 i, bool load, bool dirty)
{
   rc_preg_t *preg = &rc->pregs[i];

   if (!preg->in_host_reg)
   {
      const X64Reg xreg = get_free_xreg(rc);
      RC_CHECK(!preg->revertable, i);

      rc->xregs[xreg].bound = 1;
      rc->xregs[xreg].preg  = (u8)i;

      if (load)
         load_register(rc, i, xreg);

      preg->in_host_reg = 1;
      preg->host_reg    = (u8)xreg;
   }

   if (dirty)
   {
      preg->in_ppc_state = 0;
      if (rc->constants)
         const_prop_forget(rc->constants, COMMON_BIT(i));
   }

   RC_CHECK(!rc->xregs[preg->host_reg].locked, i);
}

static void discard_register(reg_cache_t *rc, u32 i)
{
   rc_preg_t *preg = &rc->pregs[i];
   RC_CHECK(!preg->revertable, i);
   if (preg->in_host_reg)
      rc->xregs[preg->host_reg].bound = 0;
   preg->in_host_reg  = 0;
   preg->in_ppc_state = 0;
}

/* ---- Handles */

static rc_reg_t make_handle(reg_cache_t *rc, u32 value, u8 kind)
{
   rc_reg_t handle;
   handle.rc    = rc;
   handle.value = value;
   handle.kind  = kind;
   return handle;
}

static rc_reg_t constrain(reg_cache_t *rc, u32 preg, enum rc_mode mode, bool kill_imm,
      bool kill_mem, bool revertable)
{
   rc_constraint_t *constraint = &rc->constraints[preg];

   if (constraint->realized)
   {
      /* where it is has to do for this handle too */
      RC_CHECK((constraint->mode & mode) == (u32)mode, preg);
      RC_CHECK(!revertable || constraint->revertable, preg);
      RC_CHECK(!kill_imm || constraint->realized != RC_REALIZED_IMM, preg);
      RC_CHECK(!kill_mem || constraint->realized != RC_REALIZED_MEM, preg);
   }
   else
   {
      constraint->mode |= (u8)mode;
      constraint->kill_imm |= (u8)kill_imm;
      constraint->kill_mem |= (u8)kill_mem;
      constraint->revertable |= (u8)revertable;
   }

   rc->pregs[preg].locked++;
   return make_handle(rc, preg, RC_KIND_PREG);
}

rc_reg_t rc_use(reg_cache_t *rc, u32 preg, enum rc_mode mode)
{
   return constrain(rc, preg, mode, false, false, false);
}

rc_reg_t rc_use_no_imm(reg_cache_t *rc, u32 preg, enum rc_mode mode)
{
   return constrain(rc, preg, mode, true, false, false);
}

rc_reg_t rc_bind_or_imm(reg_cache_t *rc, u32 preg, enum rc_mode mode)
{
   return constrain(rc, preg, mode, false, true, false);
}

rc_reg_t rc_bind(reg_cache_t *rc, u32 preg, enum rc_mode mode)
{
   return constrain(rc, preg, mode, true, true, false);
}

rc_reg_t rc_revertable_bind(reg_cache_t *rc, u32 preg, enum rc_mode mode)
{
   return constrain(rc, preg, mode, true, true, true);
}

rc_reg_t rc_scratch(reg_cache_t *rc)
{
   return rc_scratch_xreg(rc, get_free_xreg(rc));
}

rc_reg_t rc_scratch_xreg(reg_cache_t *rc, X64Reg xreg)
{
   RC_CHECK(!rc->xregs[xreg].locked, xreg);
   if (rc->xregs[xreg].bound)
      store_from_register(rc, rc->xregs[xreg].preg, RC_FLUSH_FULL, false);
   rc->xregs[xreg].locked++;
   return make_handle(rc, xreg, RC_KIND_XREG);
}

rc_reg_t rc_none(void)
{
   return make_handle(NULL, 0, RC_KIND_NONE);
}

rc_reg_t rc_imm(u32 imm)
{
   return make_handle(NULL, imm, RC_KIND_IMM);
}

rc_reg_t rc_xreg(X64Reg xreg)
{
   return make_handle(NULL, xreg, RC_KIND_XREG);
}

void rc_realize(rc_reg_t *a)
{
   reg_cache_t *rc = a->rc;
   const u32 preg  = a->value;
   rc_constraint_t *constraint;
   bool dirty;

   if (a->kind != RC_KIND_PREG)
      return;
   constraint = &rc->constraints[preg];
   if (constraint->realized)
      return;

   dirty = (constraint->mode & RC_WRITE) != 0;

   if (constraint->revertable)
      store_from_register(rc, preg, RC_FLUSH_UNDIRTY, false);
   else if (rc_preg_is_imm(rc, preg))
   {
      if (!dirty && !constraint->kill_imm)
      {
         constraint->realized = RC_REALIZED_IMM;
         return;
      }
   }
   else if (!rc->pregs[preg].in_host_reg && !constraint->kill_mem)
   {
      constraint->realized = RC_REALIZED_MEM;
      return;
   }

   bind_to_register(rc, preg, (constraint->mode & RC_READ) != 0, dirty);
   constraint->realized = RC_REALIZED_BOUND;
   if (constraint->revertable)
      rc->pregs[preg].revertable = 1;
}

void rc_realize2(rc_reg_t *a, rc_reg_t *b)
{
   rc_realize(a);
   rc_realize(b);
}

void rc_realize3(rc_reg_t *a, rc_reg_t *b, rc_reg_t *c)
{
   rc_realize2(a, b);
   rc_realize(c);
}

void rc_realize4(rc_reg_t *a, rc_reg_t *b, rc_reg_t *c, rc_reg_t *d)
{
   rc_realize2(a, b);
   rc_realize2(c, d);
}

void rc_realize5(rc_reg_t *a, rc_reg_t *b, rc_reg_t *c, rc_reg_t *d, rc_reg_t *f)
{
   rc_realize4(a, b, c, d);
   rc_realize(f);
}

void rc_unlock(rc_reg_t *a)
{
   reg_cache_t *rc = a->rc;

   if (rc && a->kind == RC_KIND_XREG)
   {
      RC_CHECK(rc->xregs[a->value].locked, a->value);
      rc->xregs[a->value].locked--;
   }
   else if (rc && a->kind == RC_KIND_PREG)
   {
      RC_CHECK(rc->pregs[a->value].locked, a->value);
      /* Fully unlocked, reset realization state. */
      if (!--rc->pregs[a->value].locked)
         memset(&rc->constraints[a->value], 0, sizeof(rc->constraints[0]));
   }

   *a = rc_none();
}

void rc_unlock2(rc_reg_t *a, rc_reg_t *b)
{
   rc_unlock(a);
   rc_unlock(b);
}

void rc_unlock3(rc_reg_t *a, rc_reg_t *b, rc_reg_t *c)
{
   rc_unlock2(a, b);
   rc_unlock(c);
}

void rc_unlock4(rc_reg_t *a, rc_reg_t *b, rc_reg_t *c, rc_reg_t *d)
{
   rc_unlock2(a, b);
   rc_unlock2(c, d);
}

void rc_unlock5(rc_reg_t *a, rc_reg_t *b, rc_reg_t *c, rc_reg_t *d, rc_reg_t *f)
{
   rc_unlock4(a, b, c, d);
   rc_unlock(f);
}

x64_oparg_t rc_arg(const rc_reg_t *a)
{
   const reg_cache_t *rc = a->rc;

   if (a->kind == RC_KIND_IMM)
      return common_x64_imm32(a->value);
   if (a->kind == RC_KIND_PREG)
   {
      RC_CHECK(rc->constraints[a->value].realized, a->value);
      if (rc->pregs[a->value].in_host_reg)
         return common_x64_r((X64Reg)rc->pregs[a->value].host_reg);
      if (rc_preg_is_imm(rc, a->value))
         return common_x64_imm32(rc_preg_imm32(rc, a->value));
      RC_CHECK(rc->pregs[a->value].in_ppc_state, a->value);
      return ppc_state_arg(rc, a->value);
   }
   RC_CHECK(a->kind == RC_KIND_XREG, a->value);
   return common_x64_r((X64Reg)a->value);
}

X64Reg rc_reg(const rc_reg_t *a)
{
   const reg_cache_t *rc = a->rc;

   if (a->kind == RC_KIND_PREG)
   {
      RC_CHECK(rc->constraints[a->value].realized, a->value);
      RC_CHECK(rc->pregs[a->value].in_host_reg, a->value);
      return (X64Reg)rc->pregs[a->value].host_reg;
   }
   RC_CHECK(a->kind == RC_KIND_XREG, a->value);
   return (X64Reg)a->value;
}

/* ---- The whole cache */

void rc_set_imm32(reg_cache_t *rc, u32 preg, u32 imm, bool dirty)
{
   if (dirty)
      discard_register(rc, preg);
   const_prop_set(rc->constants, preg, imm);
}

void rc_fork(reg_cache_t *rc, rc_fork_t *fork)
{
   fork->rc = rc;
   memcpy(fork->pregs, rc->pregs, sizeof(fork->pregs));
   memcpy(fork->xregs, rc->xregs, sizeof(fork->xregs));
}

void rc_end_fork(rc_fork_t *fork)
{
   if (!fork->rc)
      return;
   memcpy(fork->rc->pregs, fork->pregs, sizeof(fork->pregs));
   memcpy(fork->rc->xregs, fork->xregs, sizeof(fork->xregs));
   fork->rc = NULL;
}

void rc_discard(reg_cache_t *rc, u32 pregs)
{
   for (; pregs; pregs &= pregs - 1)
   {
      const u32 i = (u32)compat_ctz(pregs);
      RC_CHECK(!rc->pregs[i].locked, i);
      discard_register(rc, i);
   }
}

static void flush(reg_cache_t *rc, u32 pregs, enum rc_flush_mode mode, bool ignore_discarded)
{
   for (; pregs; pregs &= pregs - 1)
   {
      const u32 i = (u32)compat_ctz(pregs);
      RC_CHECK(mode != RC_FLUSH_FULL || !rc->pregs[i].locked, i);
      store_from_register(rc, i, mode, ignore_discarded);
   }
}

void rc_flush(reg_cache_t *rc, u32 pregs, enum rc_flush_mode mode)
{
   flush(rc, pregs, mode, false);
}

void rc_flush_ignore_discarded(reg_cache_t *rc, u32 pregs)
{
   flush(rc, pregs, RC_FLUSH_FULL, true);
}

void rc_reset(reg_cache_t *rc, u32 pregs)
{
   for (; pregs; pregs &= pregs - 1)
   {
      const u32 i = (u32)compat_ctz(pregs);
      /* a loaded one is flushed, not reset */
      RC_CHECK(!rc->pregs[i].in_host_reg, i);
      rc->pregs[i].in_ppc_state = 1;
   }
}

void rc_revert(reg_cache_t *rc)
{
   u32 i;
   for (i = 0; i < 32; i++)
   {
      rc_preg_t *preg = &rc->pregs[i];
      if (!preg->revertable)
         continue;
      preg->revertable   = 0;
      preg->in_host_reg  = 0;
      preg->in_ppc_state = 1;
   }
}

void rc_commit(reg_cache_t *rc)
{
   u32 i;
   for (i = 0; i < 32; i++)
      rc->pregs[i].revertable = 0;
}

bool rc_is_all_unlocked(const reg_cache_t *rc)
{
   u32 i;
   for (i = 0; i < 32; i++)
   {
      const rc_constraint_t *constraint = &rc->constraints[i];
      if (rc->pregs[i].locked || constraint->realized || constraint->mode)
         return false;
   }
   for (i = 0; i < RC_NUM_XREGS; i++)
   {
      if (rc->xregs[i].locked)
         return false;
   }
   return true;
}

void rc_preload(reg_cache_t *rc, u32 pregs)
{
   for (; pregs; pregs &= pregs - 1)
   {
      const u32 i = (u32)compat_ctz(pregs);
      if (num_free_registers(rc) < 2)
         return;
      if (!rc_preg_is_imm(rc, i))
         bind_to_register(rc, i, true, false);
   }
}

u32 rc_xregs_in_use(const reg_cache_t *rc)
{
   u32 result = 0;
   u32 i;
   for (i = 0; i < RC_NUM_XREGS; i++)
   {
      if (!is_free(&rc->xregs[i]))
         result |= COMMON_BIT(i);
   }
   return result;
}
