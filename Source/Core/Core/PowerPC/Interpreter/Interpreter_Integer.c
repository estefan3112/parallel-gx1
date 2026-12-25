/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/Interpreter/Interpreter.h"

#include "Common/BitUtils.h"
#include "Common/CommonTypes.h"
#include "Core/PowerPC/Interpreter/ExceptionUtils.h"
#include "Core/PowerPC/PowerPC.h"

/* ---- What the instructions share */

void interp_helper_update_cr0(ppc_state_t *state, u32 value)
{
   u64 cr = (u64)(s64)(s32)value;

   /* GT is considered unset if cr is zero or if bit 63 of cr is set.
    * If we're about to turn cr from zero to non-zero by setting the SO bit,
    * we need to set bit 63 so we don't accidentally change GT. */
   if (value == 0)
      cr |= UINT64_C(1) << 63;

   state->cr[0] = (cr & ~(UINT64_C(1) << PPC_CR_EMU_SO_BIT))
      | (u64)(state->xer_so_ov >> 1) << PPC_CR_EMU_SO_BIT;
}

u32 interp_helper_carry(u32 value1, u32 value2)
{
   return value2 > ~value1;
}

static INLINE void update_rc(ppc_state_t *state, UGeckoInstruction inst, u32 value)
{
   if (inst.Rc)
      interp_helper_update_cr0(state, value);
}

/* The result of a logical instruction, in rA */
static INLINE void write_ra(ppc_state_t *state, UGeckoInstruction inst, u32 value)
{
   state->gpr[inst.RA] = value;
   update_rc(state, inst, value);
}

/* The compare's CR field: less, greater or equal, and summary overflow */
static INLINE void set_compare_field(ppc_state_t *state, UGeckoInstruction inst, bool less,
      bool greater)
{
   const u32 result = less ? PPC_CR_LT : greater ? PPC_CR_GT : PPC_CR_EQ;
   ppc_set_cr_field(state, inst.CRFD, result | (state->xer_so_ov >> 1 ? PPC_CR_SO : 0));
}

static INLINE u32 rotate_left(u32 value, u32 amount)
{
   return value << amount | value >> ((32 - amount) & 31);
}

/* amount is 0 to 31 */
static INLINE u32 shift_right_signed(ppc_state_t *state, u32 value, u32 amount)
{
   const s32 number = (s32)value;
   state->xer_ca    = number < 0 && (value & ((1u << amount) - 1)) != 0;
   return (u32)(number >> amount);
}

/* The sum a + b + carry in rD, and its overflow and CR0 where the instruction has them; the
 * subtractions add the inverse of rA */
static INLINE void write_sum(ppc_state_t *state, UGeckoInstruction inst, u32 a, u32 b, u32 carry)
{
   const u32 result    = a + b + carry;
   state->gpr[inst.RD] = result;

   /* If a and b have the same sign, but the result is different
    * then an overflow has occurred. */
   if (inst.OE)
      ppc_set_xer_ov(state, ((a ^ result) & (b ^ result)) >> 31);
   update_rc(state, inst, result);
}

/* The one with the carry out of it in the XER */
static INLINE void write_sum_carry(ppc_state_t *state, UGeckoInstruction inst, u32 a, u32 b,
      u32 carry)
{
   state->xer_ca = (u8)(((u64)a + b + carry) >> 32);
   write_sum(state, inst, a, b, carry);
}

/* The result of a multiplication or division in rD, with the overflow */
static INLINE void write_rd(ppc_state_t *state, UGeckoInstruction inst, u32 value, bool overflow)
{
   state->gpr[inst.RD] = value;
   if (inst.OE)
      ppc_set_xer_ov(state, overflow);
   update_rc(state, inst, value);
}

static INLINE void trap(interpreter_t *interpreter, UGeckoInstruction inst, u32 a, u32 b)
{
   const u32 to = inst.TO;
   if (     ((s32)a < (s32)b && (to & 0x10)) || ((s32)a > (s32)b && (to & 0x08))
         || (a == b && (to & 0x04)) || (a < b && (to & 0x02)) || (a > b && (to & 0x01)))
   {
      raise_program(interpreter->ppc_state, PROGRAM_EXCEPTION_TRAP);
      interp_check_exceptions(interpreter); /* Dunno about the end of the block */
   }
}

/* ---- With an immediate */

void interp_addi(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state  = interpreter->ppc_state;
   state->gpr[inst.RD] = (inst.RA ? state->gpr[inst.RA] : 0) + (u32)inst.SIMM_16;
}

void interp_addis(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state  = interpreter->ppc_state;
   state->gpr[inst.RD] = (inst.RA ? state->gpr[inst.RA] : 0) + ((u32)inst.SIMM_16 << 16);
}

void interp_addic(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 a        = state->gpr[inst.RA];
   const u32 imm      = (u32)inst.SIMM_16;

   state->gpr[inst.RD] = a + imm;
   state->xer_ca       = (u8)interp_helper_carry(a, imm);
}

void interp_addic_rc(interpreter_t *interpreter, UGeckoInstruction inst)
{
   interp_addic(interpreter, inst);
   interp_helper_update_cr0(interpreter->ppc_state, interpreter->ppc_state->gpr[inst.RD]);
}

void interp_subfic(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 a        = ~state->gpr[inst.RA];
   const u32 imm      = (u32)inst.SIMM_16;

   state->gpr[inst.RD] = a + imm + 1;
   state->xer_ca       = (u8)(((u64)a + imm + 1) >> 32);
}

void interp_mulli(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state  = interpreter->ppc_state;
   state->gpr[inst.RD] = state->gpr[inst.RA] * (u32)inst.SIMM_16;
}

void interp_andi_rc(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 result   = state->gpr[inst.RS] & inst.UIMM;

   state->gpr[inst.RA] = result;
   interp_helper_update_cr0(state, result);
}

void interp_andis_rc(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 result   = state->gpr[inst.RS] & ((u32)inst.UIMM << 16);

   state->gpr[inst.RA] = result;
   interp_helper_update_cr0(state, result);
}

void interp_ori(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state  = interpreter->ppc_state;
   state->gpr[inst.RA] = state->gpr[inst.RS] | inst.UIMM;
}

void interp_oris(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state  = interpreter->ppc_state;
   state->gpr[inst.RA] = state->gpr[inst.RS] | (u32)inst.UIMM << 16;
}

void interp_xori(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state  = interpreter->ppc_state;
   state->gpr[inst.RA] = state->gpr[inst.RS] ^ inst.UIMM;
}

void interp_xoris(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state  = interpreter->ppc_state;
   state->gpr[inst.RA] = state->gpr[inst.RS] ^ (u32)inst.UIMM << 16;
}

void interp_cmpi(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const s32 a        = (s32)state->gpr[inst.RA];
   const s32 b        = inst.SIMM_16;
   set_compare_field(state, inst, a < b, a > b);
}

void interp_cmpli(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 a        = state->gpr[inst.RA];
   const u32 b        = inst.UIMM;
   set_compare_field(state, inst, a < b, a > b);
}

void interp_twi(interpreter_t *interpreter, UGeckoInstruction inst)
{
   trap(interpreter, inst, interpreter->ppc_state->gpr[inst.RA], (u32)inst.SIMM_16);
}

/* ---- Rotates and shifts */

void interp_rlwimix(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 mask     = MakeRotationMask(inst.MB, inst.ME);
   write_ra(state, inst, (state->gpr[inst.RA] & ~mask)
         | (rotate_left(state->gpr[inst.RS], inst.SH) & mask));
}

void interp_rlwinmx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_ra(state, inst, rotate_left(state->gpr[inst.RS], inst.SH)
         & MakeRotationMask(inst.MB, inst.ME));
}

void interp_rlwnmx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_ra(state, inst, rotate_left(state->gpr[inst.RS], state->gpr[inst.RB] & 0x1f)
         & MakeRotationMask(inst.MB, inst.ME));
}

void interp_slwx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 amount   = state->gpr[inst.RB];
   write_ra(state, inst, amount & 0x20 ? 0 : state->gpr[inst.RS] << (amount & 0x1f));
}

void interp_srwx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 amount   = state->gpr[inst.RB];
   write_ra(state, inst, amount & 0x20 ? 0 : state->gpr[inst.RS] >> (amount & 0x1f));
}

void interp_srawx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 amount   = state->gpr[inst.RB];
   const u32 value    = state->gpr[inst.RS];

   if (amount & 0x20) /* only the sign is left, and is the carry as well */
   {
      state->xer_ca = (u8)(value >> 31);
      write_ra(state, inst, 0u - (value >> 31));
   }
   else
      write_ra(state, inst, shift_right_signed(state, value, amount & 0x1f));
}

void interp_srawix(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_ra(state, inst, shift_right_signed(state, state->gpr[inst.RS], inst.SH));
}

/* ---- Logic */

void interp_andx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_ra(state, inst, state->gpr[inst.RS] & state->gpr[inst.RB]);
}

void interp_andcx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_ra(state, inst, state->gpr[inst.RS] & ~state->gpr[inst.RB]);
}

void interp_nandx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_ra(state, inst, ~(state->gpr[inst.RS] & state->gpr[inst.RB]));
}

void interp_orx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_ra(state, inst, state->gpr[inst.RS] | state->gpr[inst.RB]);
}

void interp_orcx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_ra(state, inst, state->gpr[inst.RS] | ~state->gpr[inst.RB]);
}

void interp_norx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_ra(state, inst, ~(state->gpr[inst.RS] | state->gpr[inst.RB]));
}

void interp_xorx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_ra(state, inst, state->gpr[inst.RS] ^ state->gpr[inst.RB]);
}

void interp_eqvx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_ra(state, inst, ~(state->gpr[inst.RS] ^ state->gpr[inst.RB]));
}

void interp_extsbx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_ra(state, inst, (u32)(s32)(s8)state->gpr[inst.RS]);
}

void interp_extshx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_ra(state, inst, (u32)(s32)(s16)state->gpr[inst.RS]);
}

void interp_cntlzwx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_ra(state, inst, common_clz32(state->gpr[inst.RS]));
}

/* ---- Compares */

void interp_cmp(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const s32 a        = (s32)state->gpr[inst.RA];
   const s32 b        = (s32)state->gpr[inst.RB];
   set_compare_field(state, inst, a < b, a > b);
}

void interp_cmpl(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 a        = state->gpr[inst.RA];
   const u32 b        = state->gpr[inst.RB];
   set_compare_field(state, inst, a < b, a > b);
}

void interp_tw(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   trap(interpreter, inst, state->gpr[inst.RA], state->gpr[inst.RB]);
}

/* ---- Arithmetic */

void interp_addx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_sum(state, inst, state->gpr[inst.RA], state->gpr[inst.RB], 0);
}

void interp_addcx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_sum_carry(state, inst, state->gpr[inst.RA], state->gpr[inst.RB], 0);
}

void interp_addex(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_sum_carry(state, inst, state->gpr[inst.RA], state->gpr[inst.RB], state->xer_ca);
}

void interp_addmex(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_sum_carry(state, inst, state->gpr[inst.RA], 0xffffffff, state->xer_ca);
}

void interp_addzex(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_sum_carry(state, inst, state->gpr[inst.RA], 0, state->xer_ca);
}

void interp_negx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_sum(state, inst, ~state->gpr[inst.RA], 0, 1);
}

void interp_subfx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_sum(state, inst, ~state->gpr[inst.RA], state->gpr[inst.RB], 1);
}

void interp_subfcx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_sum_carry(state, inst, ~state->gpr[inst.RA], state->gpr[inst.RB], 1);
}

void interp_subfex(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_sum_carry(state, inst, ~state->gpr[inst.RA], state->gpr[inst.RB], state->xer_ca);
}

/* sub from minus one */
void interp_subfmex(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_sum_carry(state, inst, ~state->gpr[inst.RA], 0xffffffff, state->xer_ca);
}

/* sub from zero */
void interp_subfzex(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_sum_carry(state, inst, ~state->gpr[inst.RA], 0, state->xer_ca);
}

void interp_mulhwx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const s64 a        = (s32)state->gpr[inst.RA];
   const s64 b        = (s32)state->gpr[inst.RB];
   const u32 result   = (u32)((u64)(a * b) >> 32);

   state->gpr[inst.RD] = result;
   update_rc(state, inst, result);
}

void interp_mulhwux(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 result   = (u32)((u64)state->gpr[inst.RA] * state->gpr[inst.RB] >> 32);

   state->gpr[inst.RD] = result;
   update_rc(state, inst, result);
}

void interp_mullwx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const s64 result   = (s64)(s32)state->gpr[inst.RA] * (s32)state->gpr[inst.RB];
   write_rd(state, inst, (u32)result, result != (s32)result);
}

void interp_divwx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const s32 a        = (s32)state->gpr[inst.RA];
   const s32 b        = (s32)state->gpr[inst.RB];

   if (b == 0 || (state->gpr[inst.RA] == 0x80000000 && b == -1))
      write_rd(state, inst, a < 0 ? 0xffffffff : 0, true);
   else
      write_rd(state, inst, (u32)(a / b), false);
}

void interp_divwux(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const u32 a        = state->gpr[inst.RA];
   const u32 b        = state->gpr[inst.RB];
   write_rd(state, inst, b ? a / b : 0, b == 0);
}
