/* Copyright 2008 Dolphin Emulator Project
 * Copyright 2005 Duddie
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_DSP_INTERPRETER_DSPINTUTIL_H
#define CORE_DSP_INTERPRETER_DSPINTUTIL_H

#include "Core/DSP/DSPCore.h"
#include "Core/DSP/Interpreter/DSPInterpreter.h"

RETRO_BEGIN_DECLS

/* The helpers of the interpreter's opcodes */

/* Correctly handle instructions such as `INC'L $ac0 : $ac0.l, @$ar0` (encoded as 0x7660) where both
 * the main opcode and the extension opcode modify the same register. See the "Extended opcodes"
 * section in the manual for more details.  No official uCode writes to the same register twice like
 * this, so we don't emulate it by default (and also don't support it in the recompiler).
 *
 * This behavior is only supported in the interpreter when DSPINT_PRECISE_BACKLOG is defined.
 * In dspint_step, if an extended opcode is in use, the extended opcode's behavior is
 * executed first, followed by the main opcode's behavior. The extended opcode does not directly
 * write to registers, but instead records the writes into a backlog (dspint_write_to_back_log). The
 * main opcode calls dspint_zero_write_back_log after it is done reading the register values; this
 * directly writes zero to all registers that have pending writes in the backlog. The main opcode
 * then is free to write directly to registers it changes. Afterwards, dspint_apply_write_back_log
 * bitwise-ors the value of the register and the value in the backlog; if the main opcode didn't
 * write to the register then dspint_zero_write_back_log means that the pending value is being or'd
 * with zero, so it's used without changes. When DSPINT_PRECISE_BACKLOG is not defined,
 * dspint_zero_write_back_log does nothing and dspint_apply_write_back_log overwrites the register
 * value with the value from the backlog (so writes from extended opcodes "win" over the main
 * opcode). */
/* #define DSPINT_PRECISE_BACKLOG */
#ifdef DSPINT_PRECISE_BACKLOG
void dspint_zero_write_back_log(dsp_interpreter_t *in);
/* but for the registers of an accumulator */
void dspint_zero_write_back_log_preserve_acc(dsp_interpreter_t *in, u8 acc);
#else
#define dspint_zero_write_back_log(in) ((void)(in))
#define dspint_zero_write_back_log_preserve_acc(in, acc) ((void)(in), (void)(acc))
#endif

/* The ext ops are calculated in parallel with the actual op. That means that
 * both the main op and the ext op see the same register state as input. The
 * output is simple as long as the main and ext ops don't change the same
 * register. If they do the output is the bitwise OR of the result of both the
 * main and ext ops. */
static INLINE void dspint_write_to_back_log(dsp_interpreter_t *in, int i, int idx, u16 value)
{
   in->write_back_log[i]     = value;
   in->write_back_log_idx[i] = idx;
}

bool dspint_check_condition(const dsp_interpreter_t *in, u8 condition);
/* See: DSPIntBranch.c */
void dspint_handle_loop(dsp_interpreter_t *in);

u16 dspint_op_read_register(dsp_interpreter_t *in, int reg_);
void dspint_op_write_register(dsp_interpreter_t *in, int reg_, u16 val);

/* In 40-bit mode, a write to an accumulator's middle word sets the whole accumulator */
void dspint_conditional_extend_accum(dsp_interpreter_t *in, int reg);

u16 dspint_increment_address_register(const dsp_interpreter_t *in, u16 reg);
u16 dspint_decrement_address_register(const dsp_interpreter_t *in, u16 reg);
u16 dspint_increase_address_register(const dsp_interpreter_t *in, u16 reg, s16 ix_);
u16 dspint_decrease_address_register(const dsp_interpreter_t *in, u16 reg, s16 ix_);

void dspint_update_sr16(
      dsp_interpreter_t *in, s16 value, bool carry, bool overflow, bool over_s32);
void dspint_update_sr64(dsp_interpreter_t *in, s64 value, bool carry, bool overflow);

static INLINE bool dspint_is_sr_flag_set(const dsp_interpreter_t *in, u16 flag)
{
   return (in->state->r.sr & flag) != 0;
}

static INLINE void dspint_update_sr_logic_zero(dsp_interpreter_t *in, bool value)
{
   if (value)
      in->state->r.sr |= SR_LOGIC_ZERO;
   else
      in->state->r.sr &= ~SR_LOGIC_ZERO;
}

static INLINE bool dspint_is_carry_add(u64 val, u64 result)
{
   return val > result;
}

static INLINE bool dspint_is_carry_subtract(u64 val, u64 result)
{
   return val >= result;
}

static INLINE bool dspint_is_overflow(s64 val1, s64 val2, s64 res)
{
   /* val1 > 0 and val2 > 0 yet res < 0, or val1 < 0 and val2 < 0 yet res > 0. */
   return ((val1 ^ res) & (val2 ^ res)) < 0;
}

static INLINE bool dspint_is_over_s32(s64 acc)
{
   return acc != (s32)acc;
}

/* Updates SR based on a 64-bit value computed by result = val1 + val2.
 * Result is a separate parameter that is properly sign-extended, and as such may not equal the
 * result of adding a and b in a 64-bit context. */
static INLINE void dspint_update_sr64_add(
      dsp_interpreter_t *in, s64 val1, s64 val2, s64 result)
{
   dspint_update_sr64(
         in, result, dspint_is_carry_add(val1, result), dspint_is_overflow(val1, val2, result));
}

/* The same of result = val1 - val2 */
static INLINE void dspint_update_sr64_sub(
      dsp_interpreter_t *in, s64 val1, s64 val2, s64 result)
{
   dspint_update_sr64(in, result, dspint_is_carry_subtract(val1, result),
         dspint_is_overflow(val1, -val2, result));
}

/* A shift left that may lose the sign, count below 64 */
static INLINE s64 dspint_shl(s64 val, int count)
{
   return (s64)((u64)val << count);
}

/* A shift count of a register's low seven bits, signed; those that shift by none count for none */
static INLINE s16 dspint_shift_count(u16 val)
{
   if ((val & 0x3f) == 0)
      return 0;
   return (s16)((val & 0x3f) - (val & 0x40));
}

/* ---------------------------------------------------------------------------------------
 * --- AX - extra accumulators (32-bit)
 * --------------------------------------------------------------------------------------- */

static INLINE s32 dspint_get_long_acx(const dsp_interpreter_t *in, s32 reg)
{
   return (s32)(((u32)in->state->r.ax[reg].part.h << 16) | in->state->r.ax[reg].part.l);
}

static INLINE s16 dspint_get_ax_low(const dsp_interpreter_t *in, s32 reg)
{
   return (s16)in->state->r.ax[reg].part.l;
}

static INLINE s16 dspint_get_ax_high(const dsp_interpreter_t *in, s32 reg)
{
   return (s16)in->state->r.ax[reg].part.h;
}

/* ---------------------------------------------------------------------------------------
 * --- ACC - main accumulators (40-bit)
 * --------------------------------------------------------------------------------------- */

/* s64 -> s40 */
static INLINE s64 dspint_convert_long_acc(s64 val)
{
   return dspint_shl(val, 64 - 40) >> (64 - 40);
}

static INLINE s64 dspint_round_long_acc(s64 val)
{
   if ((val & 0x10000) != 0)
      return (val + 0x8000) & ~(s64)0xffff;
   return (val + 0x7fff) & ~(s64)0xffff;
}

static INLINE s64 dspint_get_long_acc(const dsp_interpreter_t *in, s32 reg)
{
   return (s64)in->state->r.ac[reg].val;
}

static INLINE void dspint_set_long_acc(dsp_interpreter_t *in, s32 reg, s64 value)
{
   in->state->r.ac[reg].val = (u64)dspint_convert_long_acc(value);
}

static INLINE s16 dspint_get_acc_mid(const dsp_interpreter_t *in, s32 reg)
{
   return (s16)in->state->r.ac[reg].part.m;
}

/* ---------------------------------------------------------------------------------------
 * --- PROD - the product (40-bit), and the multiplier
 * --------------------------------------------------------------------------------------- */

static INLINE s64 dspint_get_long_product(const dsp_interpreter_t *in)
{
   const dsp_regs_t *r = &in->state->r;
   const s64 low_prod  = ((s64)r->prod.part.m + r->prod.part.m2) << 16 | r->prod.part.l;

   return dspint_shl((s8)(u8)r->prod.part.h, 32) + low_prod;
}

static INLINE s64 dspint_get_long_product_rounded(const dsp_interpreter_t *in)
{
   return dspint_round_long_acc(dspint_get_long_product(in));
}

static INLINE void dspint_set_long_product(dsp_interpreter_t *in, s64 value)
{
   /* For accurate emulation, this is wrong - but the real prod registers behave
    * in completely bizarre ways. Not needed to emulate them correctly for game ucodes. */
   in->state->r.prod.val = (u64)value & UINT64_C(0x000000FFFFFFFFFF);
}

/* sign 0: signed; 1: unsigned, 2: a unsigned and b signed, where the mode is set */
static INLINE s64 dspint_multiply(const dsp_interpreter_t *in, u16 a, u16 b, u8 sign)
{
   s64 prod;

   if (sign == 1 && dspint_is_sr_flag_set(in, SR_MUL_UNSIGNED))
      prod = (u32)a * b;
   else if (sign == 2 && dspint_is_sr_flag_set(in, SR_MUL_UNSIGNED)) /* mixed */
      prod = a * (s16)b;
   else
      prod = (s16)a * (s16)b;

   /* Conditionally multiply by 2. */
   if (!dspint_is_sr_flag_set(in, SR_MUL_MODIFY))
      prod *= 2;

   return prod;
}

static INLINE s64 dspint_multiply_add(const dsp_interpreter_t *in, u16 a, u16 b, u8 sign)
{
   return dspint_get_long_product(in) + dspint_multiply(in, a, b, sign);
}

static INLINE s64 dspint_multiply_sub(const dsp_interpreter_t *in, u16 a, u16 b, u8 sign)
{
   return dspint_get_long_product(in) - dspint_multiply(in, a, b, sign);
}

/* Unsigned if both ax?.l regs are used, mixed if one is: axl.0 * axh.1 or axl.1 * axh.0 */
static INLINE s64 dspint_multiply_mul_x(
      const dsp_interpreter_t *in, u8 axh0, u8 axh1, u16 val1, u16 val2)
{
   if (axh0 == 0)
      return dspint_multiply(in, val1, val2, axh1 == 0 ? 1 : 2);
   if (axh1 == 0)
      return dspint_multiply(in, val2, val1, 2);
   return dspint_multiply(in, val1, val2, 0);
}

RETRO_END_DECLS

#endif
