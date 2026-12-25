/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/JitArm64/JitArm64_RegCache.h"

#include <string.h>

#include <compat/intrinsics.h>

#include "Core/PowerPC/JitArm64/Jit.h"

/* The host registers each cache hands out, a bit each. W18 is the platform's, W28 and W29 are
 * MEM_REG and PPC_REG. */
#define GPR_CALLEE_SAVED 0x0FF80000u
#define GPR_AVAILABLE (GPR_CALLEE_SAVED | 0x4003FFFFu)
#define FPR_FROM_THE_LOWEST 0xFFFFFF00u
#define FPR_AVAILABLE 0xFFFFFFFFu

#define ALL_GPRS 0xFFFFFFFFu
#define ALL_CRS 0xFFu
#define NUM_FPRS 32

/* Some checks to make sure we will be able to load everything */
#define REACH_CHECK(name, condition) typedef char reach_check_##name[(condition) ? 1 : -1]
REACH_CHECK(last_spr, PPCSTATE_OFF_SPR(1023) <= 16380);
REACH_CHECK(fprs_aligned, (PPCSTATE_OFF_PS0(0) % 8) == 0);
REACH_CHECK(xer_ca, PPCSTATE_OFF(xer_ca) < 4096);
REACH_CHECK(xer_so_ov, PPCSTATE_OFF(xer_so_ov) < 4096);

static void flush_register(
      arm64_reg_cache_t *rc, u32 index, enum arm64_flush_mode mode, ARM64Reg tmp_reg);

static u32 host_bit(ARM64Reg reg)
{
   return COMMON_BIT(common_arm64_decode_reg(reg));
}

static void lock_register(arm64_reg_cache_t *rc, ARM64Reg reg)
{
   JIT_ARM64_ASSERT(rc->available & host_bit(reg));
   rc->locked |= host_bit(reg);
}

static void unlock_register(arm64_reg_cache_t *rc, ARM64Reg reg)
{
   JIT_ARM64_ASSERT(rc->available & host_bit(reg));
   rc->locked &= ~host_bit(reg);
}

/* ---- One guest register */

static void guest_load(arm64_guest_reg_t *guest, ARM64Reg host_reg, enum arm64_fpr_type type)
{
   guest->host_reg = host_reg;
   guest->type = (u8)type;
   guest->in_host_reg = true;
}

static void guest_unload(arm64_guest_reg_t *guest, bool in_ppc_state)
{
   guest->host_reg = ARM64_REG_INVALID_REG;
   guest->type = ARM64_FPR_REGISTER;
   guest->in_ppc_state = in_ppc_state;
   guest->in_host_reg = false;
}

void arm64_rc_init(arm64_reg_cache_t *rc, struct jit_arm64 *jit, bool is_fpr)
{
   u32 i;
   memset(rc, 0, sizeof(*rc));
   rc->jit = jit;
   rc->emit = &jit->code.emit;
   rc->is_fpr = is_fpr;
   rc->available = is_fpr ? FPR_AVAILABLE : GPR_AVAILABLE;
   for (i = 0; i < ARM64_GUEST_REGS; i++)
      guest_unload(&rc->guest[i], true);
}

static void discard_register(arm64_reg_cache_t *rc, u32 index)
{
   const ARM64Reg host_reg = rc->guest[index].host_reg;
   guest_unload(&rc->guest[index], false);
   if (host_reg != ARM64_REG_INVALID_REG)
      unlock_register(rc, host_reg);
}

void arm64_rc_discard(arm64_reg_cache_t *rc, u32 regs)
{
   for (; regs != 0; regs &= regs - 1)
      discard_register(rc, compat_ctz(regs));
}

static void reset_register(arm64_reg_cache_t *rc, u32 index)
{
   /* did you mean to flush it? */
   JIT_ARM64_ASSERT(!rc->guest[index].in_host_reg);
   guest_unload(&rc->guest[index], true);
}

void arm64_rc_reset(arm64_reg_cache_t *rc, u32 regs)
{
   for (; regs != 0; regs &= regs - 1)
      reset_register(rc, compat_ctz(regs));
}

void arm64_rc_update_last_used(arm64_reg_cache_t *rc, u32 regs_used)
{
   rc->clock++;
   for (; regs_used != 0; regs_used &= regs_used - 1)
      rc->guest[compat_ctz(regs_used)].used_at = rc->clock;
}

/* ---- Host registers */

u32 arm64_rc_num_unlocked(const arm64_reg_cache_t *rc)
{
   return common_popcount32(rc->available & ~rc->locked);
}

static void flush_most_stale_register(arm64_reg_cache_t *rc)
{
   u32 most_stale = 0;
   u32 most_stale_amount = 0;
   u32 i;

   for (i = 0; i < ARM64_GUEST_REGS; i++)
   {
      const u32 amount = rc->clock - rc->guest[i].used_at;
      if (amount > most_stale_amount && rc->guest[i].in_host_reg)
      {
         most_stale = i;
         most_stale_amount = amount;
      }
   }

   flush_register(rc, most_stale, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);
}

ARM64Reg arm64_rc_get_reg(arm64_reg_cache_t *rc)
{
   u32 unlocked;
   u32 number;

   /* If we have no registers left, dump the most stale register first */
   if (!(rc->available & ~rc->locked))
      flush_most_stale_register(rc);

   unlocked = rc->available & ~rc->locked;
   if (!unlocked)
   {
      /* Holy cow, how did you run out of registers?
       * We can't return anything reasonable in this case. Return INVALID_REG and watch the failure
       * happen */
      JIT_ARM64_REPORT("All available registers are locked!", 0);
      return ARM64_REG_INVALID_REG;
   }

   /* Callee saved registers first in hopes that we will keep everything stored there first: from
    * W27 down to W19, then the caller saved ones down to W0, W30 as the last; or from Q8 up to
    * Q31, the ones from Q16 caller saved, then from Q7 down to Q0 */
   if (rc->is_fpr && (unlocked & FPR_FROM_THE_LOWEST))
      number = compat_ctz(unlocked & FPR_FROM_THE_LOWEST);
   else if (!rc->is_fpr && unlocked != COMMON_BIT(30))
      number = 31 - compat_clz_u32(unlocked & ~COMMON_BIT(30));
   else
      number = 31 - compat_clz_u32(unlocked);

   rc->locked |= COMMON_BIT(number);
   return (ARM64Reg)((int)(rc->is_fpr ? ARM64_REG_Q0 : ARM64_REG_W0) + (int)number);
}

void arm64_rc_unlock_reg(arm64_reg_cache_t *rc, ARM64Reg reg)
{
   if (reg != ARM64_REG_INVALID_REG)
      unlock_register(rc, reg);
}

void arm64_rc_lock(arm64_reg_cache_t *rc, u32 host_regs)
{
   for (; host_regs != 0; host_regs &= host_regs - 1)
   {
      const u32 number = compat_ctz(host_regs);
      if (rc->locked & COMMON_BIT(number))
      {
         u32 i;
         for (i = 0; i < ARM64_GUEST_REGS; i++)
         {
            if (rc->guest[i].in_host_reg
                  && (u32)common_arm64_decode_reg(rc->guest[i].host_reg) == number)
            {
               flush_register(rc, i, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);
               break;
            }
         }
      }
      lock_register(rc, (ARM64Reg)number);
   }
}

void arm64_rc_unlock(arm64_reg_cache_t *rc, u32 host_regs)
{
   JIT_ARM64_ASSERT((rc->locked & host_regs) == host_regs);
   rc->locked &= ~host_regs;
}

u32 arm64_rc_caller_saved_used(const arm64_reg_cache_t *rc)
{
   u32 caller_saved = ARM64_CALLER_SAVED_GPRS;
   if (rc->is_fpr)
   {
      u32 i;
      /* the top halves of all of them are, too */
      caller_saved = ARM64_CALLER_SAVED_FPRS;
      for (i = 0; i < NUM_FPRS; i++)
      {
         if (rc->guest[i].in_host_reg && rc->guest[i].type == ARM64_FPR_REGISTER)
            caller_saved |= host_bit(rc->guest[i].host_reg);
      }
   }
   return rc->locked & caller_saved;
}

/* ---- GPRs, by number, and CR fields, from ARM64_GUEST_CR */

static u32 gpr_offset(u32 index)
{
   return (u32)(index < ARM64_GUEST_CR ? PPCSTATE_OFF_GPR(index)
                                       : PPCSTATE_OFF_CR(index - ARM64_GUEST_CR));
}

/* A new host register, as wide as the guest register is */
static ARM64Reg gpr_get_reg(arm64_reg_cache_t *rc, u32 index)
{
   const ARM64Reg reg = arm64_rc_get_reg(rc);
   return index < ARM64_GUEST_CR ? reg : common_arm64_encode_reg_to_64(reg);
}

static bool index_is_imm(const arm64_reg_cache_t *rc, u32 index)
{
   return index < ARM64_GUEST_CR && const_prop_has(&rc->jit->constants, index);
}

bool arm64_gpr_is_imm(const arm64_reg_cache_t *rc, u32 preg)
{
   return const_prop_has(&rc->jit->constants, preg);
}

u32 arm64_gpr_imm(const arm64_reg_cache_t *rc, u32 preg)
{
   JIT_ARM64_ASSERT(arm64_gpr_is_imm(rc, preg));
   return const_prop_get(&rc->jit->constants, preg);
}

bool arm64_gpr_is_imm_value(const arm64_reg_cache_t *rc, u32 preg, u32 imm)
{
   return arm64_gpr_is_imm(rc, preg) && arm64_gpr_imm(rc, preg) == imm;
}

static void store_imm(arm64_reg_cache_t *rc, u32 preg, ARM64Reg tmp_reg)
{
   const u32 imm = arm64_gpr_imm(rc, preg);
   ARM64Reg allocated = ARM64_REG_INVALID_REG;
   ARM64Reg reg = ARM64_REG_WZR;

   if (imm != 0)
   {
      reg = tmp_reg;
      if (reg == ARM64_REG_INVALID_REG)
      {
         allocated = arm64_rc_get_reg(rc);
         reg = allocated;
      }
      JIT_ARM64_ASSERT(common_arm64_is_gpr(reg));
      common_arm64_movi2r(rc->emit, reg, imm);
   }
   common_arm64_str(rc->emit, ARM64_INDEX_UNSIGNED, reg, PPC_REG, gpr_offset(preg));
   arm64_rc_unlock_reg(rc, allocated);
}

static void gpr_flush_register(
      arm64_reg_cache_t *rc, u32 index, enum arm64_flush_mode mode, ARM64Reg tmp_reg)
{
   arm64_guest_reg_t *guest = &rc->guest[index];

   if (guest->in_host_reg)
   {
      if (!guest->in_ppc_state)
         common_arm64_str(
               rc->emit, ARM64_INDEX_UNSIGNED, guest->host_reg, PPC_REG, gpr_offset(index));
      if (mode == ARM64_FLUSH_FULL)
         unlock_register(rc, guest->host_reg);
   }
   else if (index_is_imm(rc, index))
   {
      if (!guest->in_ppc_state)
      {
         /* An immediate flushed with the state maintained needs the caller's register */
         JIT_ARM64_ASSERT(mode != ARM64_FLUSH_MAINTAIN_STATE || tmp_reg != ARM64_REG_INVALID_REG
               || arm64_gpr_imm(rc, index) == 0);
         store_imm(rc, index, tmp_reg);
      }
   }
   else
      return;

   if (mode == ARM64_FLUSH_FULL)
      guest_unload(guest, true);
   else if (mode == ARM64_FLUSH_UNDIRTY)
      guest->in_ppc_state = true;
}

static ARM64Reg gpr_bind_for_read(arm64_reg_cache_t *rc, u32 index)
{
   arm64_guest_reg_t *guest = &rc->guest[index];
   ARM64Reg host_reg;

   guest->used_at = ++rc->clock;

   if (guest->in_host_reg)
      return guest->host_reg;

   host_reg = gpr_get_reg(rc, index);
   if (index_is_imm(rc, index))
   {
      common_arm64_movi2r(rc->emit, host_reg, arm64_gpr_imm(rc, index));
      guest_load(guest, host_reg, ARM64_FPR_REGISTER);
   }
   else
   {
      /* Register isn't loaded at all. It must not have been discarded. */
      JIT_ARM64_ASSERT(guest->in_ppc_state);
      guest_load(guest, host_reg, ARM64_FPR_REGISTER);
      guest->in_ppc_state = true;
      common_arm64_ldr(rc->emit, ARM64_INDEX_UNSIGNED, host_reg, PPC_REG, gpr_offset(index));
   }
   return host_reg;
}

static void gpr_bind_for_write(arm64_reg_cache_t *rc, u32 index, bool will_read, bool will_write)
{
   arm64_guest_reg_t *guest = &rc->guest[index];

   guest->used_at = rc->clock;

   if (!guest->in_host_reg)
   {
      const ARM64Reg host_reg = gpr_get_reg(rc, index);
      if (index_is_imm(rc, index))
      {
         /* TODO: Emitting this instruction when (!will_read && !will_write) would be unnecessary if
          * we had some way to indicate to Flush that the immediate value should be written to
          * ppcState even though there is a host register allocated */
         if (will_read || !will_write)
            common_arm64_movi2r(rc->emit, host_reg, arm64_gpr_imm(rc, index));
         guest_load(guest, host_reg, ARM64_FPR_REGISTER);
      }
      else
      {
         /* It must not have been discarded */
         JIT_ARM64_ASSERT(!will_read || guest->in_ppc_state);
         guest_load(guest, host_reg, ARM64_FPR_REGISTER);
         guest->in_ppc_state = !will_write;
         if (will_read)
            common_arm64_ldr(rc->emit, ARM64_INDEX_UNSIGNED, host_reg, PPC_REG, gpr_offset(index));
         return;
      }
   }

   if (will_write)
   {
      guest->in_ppc_state = false;
      if (index < ARM64_GUEST_CR)
         const_prop_forget(&rc->jit->constants, COMMON_BIT(index));
   }
}

ARM64Reg arm64_gpr_r(arm64_reg_cache_t *rc, u32 preg)
{
   return gpr_bind_for_read(rc, preg);
}

ARM64Reg arm64_gpr_cr(arm64_reg_cache_t *rc, u32 field)
{
   return gpr_bind_for_read(rc, ARM64_GUEST_CR + field);
}

void arm64_gpr_bind(arm64_reg_cache_t *rc, u32 preg, bool will_read, bool will_write)
{
   gpr_bind_for_write(rc, preg, will_read, will_write);
}

void arm64_gpr_bind_cr(arm64_reg_cache_t *rc, u32 field, bool will_read, bool will_write)
{
   gpr_bind_for_write(rc, ARM64_GUEST_CR + field, will_read, will_write);
}

void arm64_gpr_set_imm(arm64_reg_cache_t *rc, u32 preg, u32 imm)
{
   discard_register(rc, preg);
   const_prop_set(&rc->jit->constants, preg, imm);
}

/* Whether a register to be flushed with the one next to it can be */
static bool can_store_as_pair(
      const arm64_reg_cache_t *rc, u32 preg, enum arm64_flush_mode mode, bool *zero)
{
   const arm64_guest_reg_t *guest = &rc->guest[preg];
   const bool imm = index_is_imm(rc, preg);
   *zero = imm && arm64_gpr_imm(rc, preg) == 0;
   return !guest->in_ppc_state
         && (guest->in_host_reg || (imm && (*zero || mode != ARM64_FLUSH_MAINTAIN_STATE)));
}

static bool flush_pair(arm64_reg_cache_t *rc, u32 preg, enum arm64_flush_mode mode)
{
   ARM64Reg host_regs[2];
   bool zero[2];
   u32 i;

   if (gpr_offset(preg) > 252 || !can_store_as_pair(rc, preg, mode, &zero[0])
         || !can_store_as_pair(rc, preg + 1, mode, &zero[1]))
      return false;

   for (i = 0; i < 2; i++)
      host_regs[i] = zero[i] ? ARM64_REG_WZR : gpr_bind_for_read(rc, preg + i);
   common_arm64_stp(
         rc->emit, ARM64_INDEX_SIGNED, host_regs[0], host_regs[1], PPC_REG, (s32)gpr_offset(preg));
   for (i = 0; i < 2; i++)
   {
      arm64_guest_reg_t *guest = &rc->guest[preg + i];
      if (mode == ARM64_FLUSH_FULL)
      {
         arm64_rc_unlock_reg(rc, guest->host_reg);
         guest_unload(guest, true);
      }
      else if (mode == ARM64_FLUSH_UNDIRTY)
         guest->in_ppc_state = true;
   }
   return true;
}

/* A register that was discarded has no value to write back */
static void check_not_discarded(const arm64_reg_cache_t *rc, u32 index)
{
   JIT_ARM64_ASSERT(rc->guest[index].in_ppc_state || rc->guest[index].in_host_reg
         || (!rc->is_fpr && index_is_imm(rc, index)));
}

static void gpr_flush_regs(arm64_reg_cache_t *rc, u32 regs, enum arm64_flush_mode mode,
      ARM64Reg tmp_reg, bool ignore_discarded)
{
   for (; regs != 0; regs &= regs - 1)
   {
      const u32 i = compat_ctz(regs);
      if (!ignore_discarded)
         check_not_discarded(rc, i);
      if (i < 31 && (regs & COMMON_BIT(i + 1)) && flush_pair(rc, i, mode))
         regs &= ~COMMON_BIT(i + 1);
      else
         gpr_flush_register(rc, i, mode, tmp_reg);
   }
}

static void gpr_flush_crs(arm64_reg_cache_t *rc, u32 regs, enum arm64_flush_mode mode,
      ARM64Reg tmp_reg, bool ignore_discarded)
{
   for (; regs != 0; regs &= regs - 1)
   {
      const u32 index = ARM64_GUEST_CR + compat_ctz(regs);
      if (!ignore_discarded)
         check_not_discarded(rc, index);
      gpr_flush_register(rc, index, mode, tmp_reg);
   }
}

void arm64_gpr_flush_regs(
      arm64_reg_cache_t *rc, u32 regs, enum arm64_flush_mode mode, ARM64Reg tmp_reg)
{
   gpr_flush_regs(rc, regs, mode, tmp_reg, false);
}

void arm64_gpr_flush_crs(
      arm64_reg_cache_t *rc, u32 regs, enum arm64_flush_mode mode, ARM64Reg tmp_reg)
{
   gpr_flush_crs(rc, regs & ALL_CRS, mode, tmp_reg, false);
}

void arm64_gpr_flush(arm64_reg_cache_t *rc, enum arm64_flush_mode mode, ARM64Reg tmp_reg)
{
   gpr_flush_regs(rc, ALL_GPRS, mode, tmp_reg, false);
   gpr_flush_crs(rc, ALL_CRS, mode, tmp_reg, false);
}

void arm64_gpr_flush_ignore_discarded(arm64_reg_cache_t *rc)
{
   gpr_flush_regs(rc, ALL_GPRS, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG, true);
   gpr_flush_crs(rc, ALL_CRS, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG, true);
}

void arm64_gpr_discard_crs(arm64_reg_cache_t *rc, u32 regs)
{
   for (regs &= ALL_CRS; regs != 0; regs &= regs - 1)
      discard_register(rc, ARM64_GUEST_CR + compat_ctz(regs));
}

void arm64_gpr_reset_crs(arm64_reg_cache_t *rc, u32 regs)
{
   for (regs &= ALL_CRS; regs != 0; regs &= regs - 1)
      reset_register(rc, ARM64_GUEST_CR + compat_ctz(regs));
}

/* ---- FPRs */

static void store_fpr(arm64_reg_cache_t *rc, u32 size, ARM64Reg host_reg, size_t offset)
{
   common_arm64_fp_str(rc->emit, size, ARM64_INDEX_UNSIGNED, host_reg, PPC_REG, (s32)offset);
}

static void load_fpr(arm64_reg_cache_t *rc, u32 size, ARM64Reg host_reg, size_t offset)
{
   common_arm64_fp_ldr(rc->emit, size, ARM64_INDEX_UNSIGNED, host_reg, PPC_REG, (s32)offset);
}

/* The value a register has in place as single precision goes to double in place */
static void to_double(arm64_reg_cache_t *rc, u32 preg)
{
   arm64_guest_reg_t *guest = &rc->guest[preg];
   const ARM64Reg tmp_reg = arm64_rc_get_reg(rc);

   if (guest->type == ARM64_FPR_SINGLE)
   {
      jit_arm64_convert_single_to_double_pair(
            rc->jit, preg, guest->host_reg, guest->host_reg, tmp_reg);
      guest->type = ARM64_FPR_REGISTER;
   }
   else
   {
      jit_arm64_convert_single_to_double_lower(
            rc->jit, preg, guest->host_reg, guest->host_reg, tmp_reg);
      guest->type = guest->type == ARM64_FPR_DUPLICATED_SINGLE ? ARM64_FPR_DUPLICATED
                                                               : ARM64_FPR_LOWER_PAIR;
   }
   arm64_rc_unlock_reg(rc, tmp_reg);
}

ARM64Reg arm64_fpr_r(arm64_reg_cache_t *rc, u32 preg, enum arm64_fpr_type type)
{
   arm64_guest_reg_t *guest = &rc->guest[preg];
   const bool want_single = type == ARM64_FPR_SINGLE || type == ARM64_FPR_LOWER_PAIR_SINGLE;
   ARM64Reg host_reg;

   guest->used_at = ++rc->clock;

   if (!guest->in_host_reg)
   {
      const bool whole = type == ARM64_FPR_REGISTER;
      /* It must not have been discarded */
      JIT_ARM64_ASSERT(guest->in_ppc_state);
      host_reg = arm64_rc_get_reg(rc);
      guest_load(guest, host_reg, whole ? ARM64_FPR_REGISTER : ARM64_FPR_LOWER_PAIR);
      guest->in_ppc_state = true;
      load_fpr(rc, whole ? 128 : 64, host_reg, PPCSTATE_OFF_PS0(preg));
      return host_reg;
   }

   host_reg = guest->host_reg;

   /* As singles where that is asked for */
   if (type == ARM64_FPR_LOWER_PAIR_SINGLE && arm64_fpr_is_single(rc, preg, true))
      return host_reg;
   if (want_single && guest->type == ARM64_FPR_SINGLE)
      return host_reg;
   if (want_single && guest->type == ARM64_FPR_DUPLICATED_SINGLE)
   {
      /* Duplicate to the top and change over */
      common_arm64_fp_ins_elem(rc->emit, 32, host_reg, 1, host_reg, 0);
      guest->type = ARM64_FPR_SINGLE;
      return host_reg;
   }

   /* Else convert this register back to doubles. */
   if (arm64_fpr_is_single(rc, preg, true))
      to_double(rc, preg);

   if (type == ARM64_FPR_REGISTER && guest->type == ARM64_FPR_LOWER_PAIR)
   {
      /* Load the high 64bits from the file and insert them in to the high 64bits of the host
       * register */
      const ARM64Reg tmp_reg = arm64_rc_get_reg(rc);
      load_fpr(rc, 64, tmp_reg, PPCSTATE_OFF_PS1(preg));
      common_arm64_fp_ins_elem(rc->emit, 64, host_reg, 1, tmp_reg, 0);
      arm64_rc_unlock_reg(rc, tmp_reg);
      guest->type = ARM64_FPR_REGISTER;
   }
   else if (type == ARM64_FPR_REGISTER && guest->type == ARM64_FPR_DUPLICATED)
   {
      /* We are requesting a full 128bit register
       * but we are only available in the lower 64bits
       * Duplicate to the top and change over */
      common_arm64_fp_ins_elem(rc->emit, 64, host_reg, 1, host_reg, 0);
      guest->type = ARM64_FPR_REGISTER;
   }
   return host_reg;
}

/* PS1 is written back, as a register about to be written is to have PS0 only.
 *
 * We must *not* modify its host register, as the current guest instruction might want to read its
 * old value before overwriting it. So it's fine to store this register, but it's *not* fine to
 * convert it to double in place. For double conversion, a temporary register needs to be used. */
static void write_back_ps1(arm64_reg_cache_t *rc, u32 preg)
{
   arm64_guest_reg_t *guest = &rc->guest[preg];
   const ARM64Reg host_reg = guest->host_reg;
   ARM64Reg flush_reg = ARM64_REG_INVALID_REG;

   switch (guest->type)
   {
      case ARM64_FPR_SINGLE:
         /* For a store-safe register, conversion is just one instruction regardless of whether
          * we're converting a pair, so converting both followed by a 128-bit store is faster than
          * INS followed by converting the lower one and a 64-bit store. But for registers which are
          * not store-safe, the latter is better. */
         flush_reg = arm64_rc_get_reg(rc);
         if (rc->jit->base.js.fpr_is_store_safe & COMMON_BIT(preg))
         {
            jit_arm64_convert_single_to_double_pair(rc->jit, preg, flush_reg, host_reg, flush_reg);
            store_fpr(rc, 128, flush_reg, PPCSTATE_OFF_PS0(preg));
            guest->in_ppc_state = true;
         }
         else
         {
            const ARM64Reg scratch_reg = arm64_rc_get_reg(rc);
            common_arm64_fp_ins_elem(rc->emit, 32, flush_reg, 0, host_reg, 1);
            jit_arm64_convert_single_to_double_lower(
                  rc->jit, preg, flush_reg, flush_reg, scratch_reg);
            store_fpr(rc, 64, flush_reg, PPCSTATE_OFF_PS1(preg));
            arm64_rc_unlock_reg(rc, scratch_reg);
            guest->type = ARM64_FPR_LOWER_PAIR_SINGLE;
         }
         break;
      case ARM64_FPR_REGISTER:
         /* We are doing a full 128bit store because it takes 2 cycles on a Cortex-A57 to do a
          * 128bit store.
          * It would take longer to do an insert to a temporary and a 64bit store than to just do
          * this. */
         store_fpr(rc, 128, host_reg, PPCSTATE_OFF_PS0(preg));
         guest->in_ppc_state = true;
         break;
      case ARM64_FPR_DUPLICATED_SINGLE:
         flush_reg = arm64_rc_get_reg(rc);
         jit_arm64_convert_single_to_double_lower(rc->jit, preg, flush_reg, host_reg, flush_reg);
         /* Store PSR1 (which is equal to PSR0) in memory. */
         store_fpr(rc, 64, flush_reg, PPCSTATE_OFF_PS1(preg));
         guest->type = ARM64_FPR_LOWER_PAIR_SINGLE;
         break;
      case ARM64_FPR_DUPLICATED:
         store_fpr(rc, 64, host_reg, PPCSTATE_OFF_PS1(preg));
         guest->type = ARM64_FPR_LOWER_PAIR;
         break;
      default:
         /* All other types doesn't store anything in PSR1. */
         break;
   }

   arm64_rc_unlock_reg(rc, flush_reg);
}

ARM64Reg arm64_fpr_rw(arm64_reg_cache_t *rc, u32 preg, enum arm64_fpr_type type, bool set_dirty)
{
   arm64_guest_reg_t *guest = &rc->guest[preg];

   guest->used_at = ++rc->clock;

   if (!guest->in_ppc_state
         && (type == ARM64_FPR_LOWER_PAIR || type == ARM64_FPR_LOWER_PAIR_SINGLE))
      write_back_ps1(rc, preg);

   if (!guest->in_host_reg)
   {
      /* If not loaded at all, just alloc a new one. */
      guest_load(guest, arm64_rc_get_reg(rc), type);
      guest->in_ppc_state = !set_dirty;
   }
   else if (set_dirty)
   {
      guest->type = (u8)type;
      guest->in_ppc_state = false;
   }

   return guest->host_reg;
}

static void fpr_flush_register(
      arm64_reg_cache_t *rc, u32 preg, enum arm64_flush_mode mode, ARM64Reg tmp_reg)
{
   arm64_guest_reg_t *guest = &rc->guest[preg];
   const ARM64Reg host_reg = guest->host_reg;
   const bool dirty = !guest->in_ppc_state;
   u32 type = guest->type;
   ARM64Reg allocated = ARM64_REG_INVALID_REG;

   /* Nothing to write back or unlock: its value is in PPCState already, or it was discarded */
   if (!guest->in_host_reg)
      return;

   /* In this situation, skip flushing. It's usually better to wait until later instead to avoid
    * extra conversions. We can revisit this decision in the future if the register cache gets
    * the ability to store both the single and double versions of a value simultaneously. */
   if (mode == ARM64_FLUSH_UNDIRTY && arm64_fpr_is_single(rc, preg, true))
      return;

   /* Calling arm64_rc_get_reg here with 0 registers free could cause problems for two reasons:
    *
    * 1. When it needs to flush, it calls this function, which can lead to infinite recursion
    * 2. When it needs to flush, it does not respect mode == ARM64_FLUSH_MAINTAIN_STATE
    *
    * So if we have 0 registers free, just don't allocate a temporary register.
    * The emitted code will still work but might be a little less efficient. */
   if (tmp_reg == ARM64_REG_INVALID_REG && arm64_rc_num_unlocked(rc) > 0)
   {
      allocated = arm64_rc_get_reg(rc);
      tmp_reg = allocated;
   }
   JIT_ARM64_ASSERT(common_arm64_is_vector(tmp_reg));

   /* If we're in single mode, just convert it back to a double. */
   if (type == ARM64_FPR_SINGLE)
   {
      if (dirty)
         jit_arm64_convert_single_to_double_pair(rc->jit, preg, host_reg, host_reg, tmp_reg);
      type = ARM64_FPR_REGISTER;
   }
   else if (type == ARM64_FPR_DUPLICATED_SINGLE || type == ARM64_FPR_LOWER_PAIR_SINGLE)
   {
      if (dirty)
         jit_arm64_convert_single_to_double_lower(rc->jit, preg, host_reg, host_reg, tmp_reg);
      type = type == ARM64_FPR_DUPLICATED_SINGLE ? ARM64_FPR_DUPLICATED : ARM64_FPR_LOWER_PAIR;
   }

   if (dirty)
   {
      if (type != ARM64_FPR_DUPLICATED)
         store_fpr(rc, type == ARM64_FPR_REGISTER ? 128 : 64, host_reg, PPCSTATE_OFF_PS0(preg));
      else if (PPCSTATE_OFF_PS0(preg) <= 504)
         common_arm64_fp_stp(rc->emit, 64, ARM64_INDEX_SIGNED, host_reg, host_reg, PPC_REG,
               (s32)PPCSTATE_OFF_PS0(preg));
      else
      {
         store_fpr(rc, 64, host_reg, PPCSTATE_OFF_PS0(preg));
         store_fpr(rc, 64, host_reg, PPCSTATE_OFF_PS1(preg));
      }
   }

   if (mode == ARM64_FLUSH_FULL)
   {
      unlock_register(rc, host_reg);
      guest_unload(guest, true);
   }
   else if (mode == ARM64_FLUSH_UNDIRTY)
      guest->in_ppc_state = true;

   arm64_rc_unlock_reg(rc, allocated);
}

static void flush_register(
      arm64_reg_cache_t *rc, u32 index, enum arm64_flush_mode mode, ARM64Reg tmp_reg)
{
   if (rc->is_fpr)
      fpr_flush_register(rc, index, mode, tmp_reg);
   else
      gpr_flush_register(rc, index, mode, tmp_reg);
}

void arm64_fpr_flush(arm64_reg_cache_t *rc, enum arm64_flush_mode mode, ARM64Reg tmp_reg)
{
   u32 i;
   for (i = 0; i < NUM_FPRS; i++)
   {
      check_not_discarded(rc, i);
      fpr_flush_register(rc, i, mode, tmp_reg);
   }
}

void arm64_fpr_flush_ignore_discarded(arm64_reg_cache_t *rc)
{
   u32 i;
   for (i = 0; i < NUM_FPRS; i++)
      fpr_flush_register(rc, i, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);
}

void arm64_fpr_flush_regs(arm64_reg_cache_t *rc, u32 regs, enum arm64_flush_mode mode)
{
   for (; regs != 0; regs &= regs - 1)
      fpr_flush_register(rc, compat_ctz(regs), mode, ARM64_REG_INVALID_REG);
}

bool arm64_fpr_is_single(const arm64_reg_cache_t *rc, u32 preg, bool lower_only)
{
   const u32 type = rc->guest[preg].type;
   return type == ARM64_FPR_SINGLE || type == ARM64_FPR_DUPLICATED_SINGLE
         || (lower_only && type == ARM64_FPR_LOWER_PAIR_SINGLE);
}

void arm64_fpr_fix_single_precision(arm64_reg_cache_t *rc, u32 preg)
{
   arm64_guest_reg_t *guest = &rc->guest[preg];
   const ARM64Reg reg = common_arm64_encode_reg_to_double(guest->host_reg);

   if (!guest->in_host_reg)
      return;

   if (guest->type == ARM64_FPR_DUPLICATED)
   {
      /* only PS0 needs to be converted */
      common_arm64_fp_fcvt(rc->emit, 32, 64, reg, reg);
      guest->type = ARM64_FPR_DUPLICATED_SINGLE;
   }
   else if (guest->type == ARM64_FPR_REGISTER)
   {
      /* PS0 and PS1 need to be converted */
      common_arm64_fp_fcvtn(rc->emit, 32, reg, reg);
      guest->type = ARM64_FPR_SINGLE;
   }
}
