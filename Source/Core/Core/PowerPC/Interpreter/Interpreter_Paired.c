/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/Interpreter/Interpreter.h"

#include <math.h>

#include "Common/CommonTypes.h"
#include "Common/FloatUtils.h"
#include "Core/PowerPC/Gekko.h"
#include "Core/PowerPC/Interpreter/Interpreter_FPUtils.h"
#include "Core/PowerPC/PowerPC.h"

/* A register's pair, as values */
typedef struct pair
{
   double ps0;
   double ps1;
} pair_t;

static INLINE pair_t get_pair(const ppc_state_t *state, u32 reg)
{
   pair_t pair;
   pair.ps0 = ppc_bits_double(state->ps[reg].ps0);
   pair.ps1 = ppc_bits_double(state->ps[reg].ps1);
   return pair;
}

static INLINE void write_bits(ppc_state_t *state, UGeckoInstruction inst, u64 ps0, u64 ps1)
{
   ppc_set_ps_bits(&state->ps[inst.FD], ps0, ps1);
   if (inst.Rc)
      ppc_update_cr1(state);
}

/* The results rounded and put in FD, the class of the first in the FPSCR */
static INLINE void write_pair(ppc_state_t *state, UGeckoInstruction inst, double ps0, double ps1)
{
   const float single0 = force_single(state, ps0);
   const float single1 = force_single(state, ps1);
   ppc_set_ps(&state->ps[inst.FD], single0, single1);
   ppc_update_fprf_single(state, single0);
   if (inst.Rc)
      ppc_update_cr1(state);
}

/* ---- These "binary instructions" do not alter FPSCR. */

void interp_ps_sel(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const pair_t a     = get_pair(state, inst.FA);
   const ppc_ps_t *b  = &state->ps[inst.FB];
   const ppc_ps_t *c  = &state->ps[inst.FC];
   write_bits(state, inst, a.ps0 >= 0.0 ? c->ps0 : b->ps0, a.ps1 >= 0.0 ? c->ps1 : b->ps1);
}

void interp_ps_neg(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const ppc_ps_t *b = &interpreter->ppc_state->ps[inst.FB];
   write_bits(interpreter->ppc_state, inst, b->ps0 ^ COMMON_DOUBLE_SIGN,
         b->ps1 ^ COMMON_DOUBLE_SIGN);
}

void interp_ps_mr(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const ppc_ps_t *b = &interpreter->ppc_state->ps[inst.FB];
   write_bits(interpreter->ppc_state, inst, b->ps0, b->ps1);
}

void interp_ps_nabs(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const ppc_ps_t *b = &interpreter->ppc_state->ps[inst.FB];
   write_bits(interpreter->ppc_state, inst, b->ps0 | COMMON_DOUBLE_SIGN,
         b->ps1 | COMMON_DOUBLE_SIGN);
}

void interp_ps_abs(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const ppc_ps_t *b = &interpreter->ppc_state->ps[inst.FB];
   write_bits(interpreter->ppc_state, inst, b->ps0 & ~COMMON_DOUBLE_SIGN,
         b->ps1 & ~COMMON_DOUBLE_SIGN);
}

void interp_ps_merge00(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_bits(state, inst, state->ps[inst.FA].ps0, state->ps[inst.FB].ps0);
}

void interp_ps_merge01(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_bits(state, inst, state->ps[inst.FA].ps0, state->ps[inst.FB].ps1);
}

void interp_ps_merge10(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_bits(state, inst, state->ps[inst.FA].ps1, state->ps[inst.FB].ps0);
}

void interp_ps_merge11(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   write_bits(state, inst, state->ps[inst.FA].ps1, state->ps[inst.FB].ps1);
}

/* ---- From here on, the real deal. The first of a pair is worked out first, as both change the
 * FPSCR. */

void interp_ps_div(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state    = interpreter->ppc_state;
   const pair_t a        = get_pair(state, inst.FA);
   const pair_t b        = get_pair(state, inst.FB);
   const fp_result_t ps0 = fp_div(state, a.ps0, b.ps0);
   const fp_result_t ps1 = fp_div(state, a.ps1, b.ps1);
   write_pair(state, inst, ps0.value, ps1.value);
}

void interp_ps_sub(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state    = interpreter->ppc_state;
   const pair_t a        = get_pair(state, inst.FA);
   const pair_t b        = get_pair(state, inst.FB);
   const fp_result_t ps0 = fp_sub(state, a.ps0, b.ps0);
   const fp_result_t ps1 = fp_sub(state, a.ps1, b.ps1);
   write_pair(state, inst, ps0.value, ps1.value);
}

void interp_ps_add(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state    = interpreter->ppc_state;
   const pair_t a        = get_pair(state, inst.FA);
   const pair_t b        = get_pair(state, inst.FB);
   const fp_result_t ps0 = fp_add(state, a.ps0, b.ps0);
   const fp_result_t ps1 = fp_add(state, a.ps1, b.ps1);
   write_pair(state, inst, ps0.value, ps1.value);
}

/* this code is based on the real hardware tests */
void interp_ps_res(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const pair_t b     = get_pair(state, inst.FB);
   double ps0;

   if (b.ps0 == 0.0 || b.ps1 == 0.0)
   {
      fp_set_exception(state, FPSCR_ZX);
      fp_clear_fi_fr(state);
   }
   if (isnan(b.ps0) || isinf(b.ps0) || isnan(b.ps1) || isinf(b.ps1))
      fp_clear_fi_fr(state);
   if (common_is_snan(b.ps0) || common_is_snan(b.ps1))
      fp_set_exception(state, FPSCR_VXSNAN);

   ps0 = common_approximate_reciprocal(b.ps0);
   ppc_set_ps(&state->ps[inst.FD], ps0, common_approximate_reciprocal(b.ps1));
   ppc_update_fprf_single(state, (float)ps0);

   if (inst.Rc)
      ppc_update_cr1(state);
}

void interp_ps_rsqrte(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const pair_t b     = get_pair(state, inst.FB);

   if (b.ps0 == 0.0 || b.ps1 == 0.0)
   {
      fp_set_exception(state, FPSCR_ZX);
      fp_clear_fi_fr(state);
   }
   if (b.ps0 < 0.0 || b.ps1 < 0.0)
   {
      fp_set_exception(state, FPSCR_VXSQRT);
      fp_clear_fi_fr(state);
   }
   if (isnan(b.ps0) || isinf(b.ps0) || isnan(b.ps1) || isinf(b.ps1))
      fp_clear_fi_fr(state);
   if (common_is_snan(b.ps0) || common_is_snan(b.ps1))
      fp_set_exception(state, FPSCR_VXSNAN);

   write_pair(state, inst, common_approximate_reciprocal_square_root(b.ps0),
         common_approximate_reciprocal_square_root(b.ps1));
}

/* a times c0 and c1 */
static INLINE void multiply(ppc_state_t *state, UGeckoInstruction inst, double c0, double c1)
{
   const pair_t a        = get_pair(state, inst.FA);
   const fp_result_t ps0 = fp_mul(state, a.ps0, force_25_bit(c0));
   const fp_result_t ps1 = fp_mul(state, a.ps1, force_25_bit(c1));
   write_pair(state, inst, ps0.value, ps1.value);
}

void interp_ps_mul(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const pair_t c = get_pair(interpreter->ppc_state, inst.FC);
   multiply(interpreter->ppc_state, inst, c.ps0, c.ps1);
}

void interp_ps_muls0(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const pair_t c = get_pair(interpreter->ppc_state, inst.FC);
   multiply(interpreter->ppc_state, inst, c.ps0, c.ps0);
}

void interp_ps_muls1(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const pair_t c = get_pair(interpreter->ppc_state, inst.FC);
   multiply(interpreter->ppc_state, inst, c.ps1, c.ps1);
}

/* a times c0 and c1, and b added or subtracted; the sign is changed after the rounding, and never
 * a NaN's */
static DOLPHIN_FORCE_INLINE void multiply_add(ppc_state_t *state, UGeckoInstruction inst,
      double c0, double c1, bool subtract, bool negate)
{
   const pair_t a        = get_pair(state, inst.FA);
   const pair_t b        = get_pair(state, inst.FB);
   const fp_result_t ps0 = fp_madd(state, a.ps0, c0, b.ps0, subtract, true);
   const fp_result_t ps1 = fp_madd(state, a.ps1, c1, b.ps1, subtract, true);
   float single0         = force_single(state, ps0.value);
   float single1         = force_single(state, ps1.value);

   if (negate && !isnan(single0))
      single0 = -single0;
   if (negate && !isnan(single1))
      single1 = -single1;

   ppc_set_ps(&state->ps[inst.FD], single0, single1);
   ppc_update_fprf_single(state, single0);
   if (inst.Rc)
      ppc_update_cr1(state);
}

void interp_ps_msub(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const pair_t c = get_pair(interpreter->ppc_state, inst.FC);
   multiply_add(interpreter->ppc_state, inst, c.ps0, c.ps1, true, false);
}

void interp_ps_madd(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const pair_t c = get_pair(interpreter->ppc_state, inst.FC);
   multiply_add(interpreter->ppc_state, inst, c.ps0, c.ps1, false, false);
}

void interp_ps_nmsub(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const pair_t c = get_pair(interpreter->ppc_state, inst.FC);
   multiply_add(interpreter->ppc_state, inst, c.ps0, c.ps1, true, true);
}

void interp_ps_nmadd(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const pair_t c = get_pair(interpreter->ppc_state, inst.FC);
   multiply_add(interpreter->ppc_state, inst, c.ps0, c.ps1, false, true);
}

void interp_ps_madds0(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const pair_t c = get_pair(interpreter->ppc_state, inst.FC);
   multiply_add(interpreter->ppc_state, inst, c.ps0, c.ps0, false, false);
}

void interp_ps_madds1(interpreter_t *interpreter, UGeckoInstruction inst)
{
   const pair_t c = get_pair(interpreter->ppc_state, inst.FC);
   multiply_add(interpreter->ppc_state, inst, c.ps1, c.ps1, false, false);
}

void interp_ps_sum0(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state    = interpreter->ppc_state;
   const pair_t c        = get_pair(state, inst.FC);
   const fp_result_t sum = fp_add(state, get_pair(state, inst.FA).ps0,
         get_pair(state, inst.FB).ps1);
   write_pair(state, inst, sum.value, c.ps1);
}

/* The one whose class is the second's: the sum's */
void interp_ps_sum1(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state    = interpreter->ppc_state;
   const pair_t c        = get_pair(state, inst.FC);
   const fp_result_t sum = fp_add(state, get_pair(state, inst.FA).ps0,
         get_pair(state, inst.FB).ps1);
   const float ps1       = force_single(state, sum.value);

   ppc_set_ps(&state->ps[inst.FD], force_single(state, c.ps0), ps1);
   ppc_update_fprf_single(state, ps1);
   if (inst.Rc)
      ppc_update_cr1(state);
}

/* ---- Compares */

void interp_ps_cmpu0(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   interp_helper_float_compare_unordered(state, inst, get_pair(state, inst.FA).ps0,
         get_pair(state, inst.FB).ps0);
}

void interp_ps_cmpo0(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   interp_helper_float_compare_ordered(state, inst, get_pair(state, inst.FA).ps0,
         get_pair(state, inst.FB).ps0);
}

void interp_ps_cmpu1(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   interp_helper_float_compare_unordered(state, inst, get_pair(state, inst.FA).ps1,
         get_pair(state, inst.FB).ps1);
}

void interp_ps_cmpo1(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   interp_helper_float_compare_ordered(state, inst, get_pair(state, inst.FA).ps1,
         get_pair(state, inst.FB).ps1);
}
