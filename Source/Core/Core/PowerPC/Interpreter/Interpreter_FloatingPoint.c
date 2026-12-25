/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/Interpreter/Interpreter.h"

#include <math.h>

#include "Common/CommonTypes.h"
#include "Common/FloatUtils.h"
#include "Core/PowerPC/Gekko.h"
#include "Core/PowerPC/Interpreter/Interpreter_FPUtils.h"
#include "Core/PowerPC/PowerPC.h"

fp_result_t fp_nan_result(ppc_state_t *state, double a, double b, double c, u32 invalid)
{
   fp_result_t result;
   result.exception = 0;

   if (common_is_snan(a) || common_is_snan(b) || common_is_snan(c))
   {
      result.exception = FPSCR_VXSNAN;
      fp_set_exception(state, FPSCR_VXSNAN);
   }
   fp_clear_fi_fr(state);

   if (isnan(a))
      result.value = common_make_quiet(a);
   else if (isnan(b))
      result.value = common_make_quiet(b);
   else if (isnan(c))
      result.value = common_make_quiet(c);
   else
   {
      result.value     = PPC_NAN;
      result.exception = invalid;
      fp_set_exception(state, invalid);
   }
   return result;
}

/* ---- What the instructions end with */

static INLINE double fp_ps0(const ppc_state_t *state, u32 reg)
{
   return ppc_bits_double(state->ps[reg].ps0);
}

static INLINE void fp_update_rc(ppc_state_t *state, UGeckoInstruction inst)
{
   if (inst.Rc)
      ppc_update_cr1(state);
}

/* The result rounded and put in FD, unless an enabled exception prevents it. Its sign is changed
 * after the rounding, and never a NaN's. */
static INLINE void fp_write_double(ppc_state_t *state, UGeckoInstruction inst,
      const fp_result_t *result, bool negate)
{
   if (fp_is_written(state, result))
   {
      double value = force_double(state, result->value);
      if (negate && !isnan(value))
         value = -value;
      state->ps[inst.FD].ps0 = ppc_double_bits(value);
      ppc_update_fprf_double(state, value);
   }
   fp_update_rc(state, inst);
}

static INLINE void fp_write_single(ppc_state_t *state, UGeckoInstruction inst,
      const fp_result_t *result, bool negate)
{
   if (fp_is_written(state, result))
   {
      float value = force_single(state, result->value);
      if (negate && !isnan(value))
         value = -value;
      ppc_set_ps(&state->ps[inst.FD], value, value);
      ppc_update_fprf_single(state, value);
   }
   fp_update_rc(state, inst);
}

/* ---- Conversions */

static INLINE void fp_set_fi(ppc_state_t *state, bool inexact)
{
   if (inexact)
      fp_set_exception(state, FPSCR_XX);
   state->fpscr.FI = inexact;
}

/* Round a number to an integer in the same direction as the CPU rounding mode,
 * without setting any CPU flags or being careful about NaNs */
static double round_to_integer_mode(double number)
{
   /* This value is 2^52 -- The first number in which double precision floating point
    * numbers can only store subsequent integers, and no longer any decimals
    * This keeps the sign of the unrounded value because it needs to scale it
    * upwards when added */
   const double int_precision = number < 0.0 ? -4503599627370496.0 : 4503599627370496.0;

   /* By adding this value to the original number,
    * it will be forced to decide a integer to round to
    * This rounding will be the same as the CPU rounding mode */
   return (number + int_precision) - int_precision;
}

/* Note that the convert to integer operation is defined
 * in Appendix C.4.2 in PowerPC Microprocessor Family:
 * The Programming Environments Manual for 32 and 64-bit Microprocessors */
static void convert_to_integer(ppc_state_t *state, UGeckoInstruction inst, u32 rounding_mode)
{
   const double b = fp_ps0(state, inst.FB);
   bool invalid   = true;
   double rounded;
   u32 value;

   /* To reduce complexity, this takes in a rounding mode in a switch case,
    * rather than always judging based on the emulated CPU rounding mode */
   switch (rounding_mode)
   {
      case 0:
         rounded = round_to_integer_mode(b);
         break;
      case 1:
         rounded = trunc(b);
         break;
      case 2:
         rounded = ceil(b);
         break;
      default:
         rounded = floor(b);
         break;
   }

   if (isnan(b))
   {
      if (common_is_snan(b))
         fp_set_exception(state, FPSCR_VXSNAN);
      value = 0x80000000;
   }
   else if (rounded >= 2147483648.0) /* Positive large operand or +inf */
      value = 0x7fffffff;
   else if (rounded < -2147483648.0) /* Negative large operand or -inf */
      value = 0x80000000;
   else
   {
      const s32 integer = (s32)rounded;
      const double di   = (double)integer;
      value             = (u32)integer;
      invalid           = false;
      if (di == b)
         fp_clear_fi_fr(state);
      else
      {
         /* Also sets FPSCR[XX] */
         fp_set_fi(state, true);
         state->fpscr.FR = fabs(di) > fabs(b);
      }
   }

   if (invalid)
   {
      fp_set_exception(state, FPSCR_VXCVI);
      fp_clear_fi_fr(state);
   }

   if (!invalid || !state->fpscr.VE)
   {
      /* Based on HW tests
       * FPRF is not affected */
      u64 result = UINT64_C(0xfff8000000000000) | value;
      if (value == 0 && (state->ps[inst.FB].ps0 & COMMON_DOUBLE_SIGN))
         result |= UINT64_C(0x100000000);

      state->ps[inst.FD].ps0 = result;
   }

   fp_update_rc(state, inst);
}

void interp_fctiwx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   convert_to_integer(interpreter->ppc_state, inst, interpreter->ppc_state->fpscr.RN);
}

void interp_fctiwzx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   convert_to_integer(interpreter->ppc_state, inst, 1);
}

/* !!! warning !!!
 * PS1 must be set to the value of PS0 or DragonballZ will be f**ked up
 * PS1 is said to be undefined */
void interp_frspx(interpreter_t *interpreter, UGeckoInstruction inst) /* round to single */
{
   ppc_state_t *state  = interpreter->ppc_state;
   const double b      = fp_ps0(state, inst.FB);
   const float rounded = force_single(state, b);
   bool write          = true;

   if (isnan(b))
   {
      if (common_is_snan(b))
      {
         fp_set_exception(state, FPSCR_VXSNAN);
         write = !state->fpscr.VE;
      }
      fp_clear_fi_fr(state);
   }
   else
   {
      fp_set_fi(state, b != rounded);
      state->fpscr.FR = fabs(rounded) > fabs(b);
   }

   if (write)
   {
      ppc_set_ps(&state->ps[inst.FD], rounded, rounded);
      ppc_update_fprf_single(state, rounded);
   }
   fp_update_rc(state, inst);
}

/* ---- Compares */

/* Sets the FPCC and the CR field to how a and b compare, as FL, FG, FE and FU have it */
static INLINE void fp_set_compare(ppc_state_t *state, UGeckoInstruction inst, double a, double b)
{
   const u32 result = a < b ? 8 : a > b ? 4 : a == b ? 2 : 1;
   state->fpscr.Hex = (state->fpscr.Hex & ~(u32)FPCC_MASK) | result << FPRF_SHIFT;
   ppc_set_cr_field(state, inst.CRFD, result);
}

void interp_helper_float_compare_ordered(ppc_state_t *state, UGeckoInstruction inst, double a,
      double b)
{
   if (isnan(a) || isnan(b))
   {
      const bool snan = common_is_snan(a) || common_is_snan(b);
      if (snan)
         fp_set_exception(state, FPSCR_VXSNAN);
      if (!snan || !state->fpscr.VE)
         fp_set_exception(state, FPSCR_VXVC);
   }
   fp_set_compare(state, inst, a, b);
}

void interp_helper_float_compare_unordered(ppc_state_t *state, UGeckoInstruction inst, double a,
      double b)
{
   if (common_is_snan(a) || common_is_snan(b))
      fp_set_exception(state, FPSCR_VXSNAN);
   fp_set_compare(state, inst, a, b);
}

void interp_fcmpo(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   interp_helper_float_compare_ordered(state, inst, fp_ps0(state, inst.FA),
         fp_ps0(state, inst.FB));
}

void interp_fcmpu(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   interp_helper_float_compare_unordered(state, inst, fp_ps0(state, inst.FA),
         fp_ps0(state, inst.FB));
}

/* ---- Moves of the bits, which do not alter the FPSCR */

void interp_fmrx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state     = interpreter->ppc_state;
   state->ps[inst.FD].ps0 = state->ps[inst.FB].ps0;
   fp_update_rc(state, inst);
}

void interp_fabsx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state     = interpreter->ppc_state;
   state->ps[inst.FD].ps0 = state->ps[inst.FB].ps0 & ~COMMON_DOUBLE_SIGN;
   fp_update_rc(state, inst);
}

void interp_fnabsx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state     = interpreter->ppc_state;
   state->ps[inst.FD].ps0 = state->ps[inst.FB].ps0 | COMMON_DOUBLE_SIGN;
   fp_update_rc(state, inst);
}

void interp_fnegx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state     = interpreter->ppc_state;
   state->ps[inst.FD].ps0 = state->ps[inst.FB].ps0 ^ COMMON_DOUBLE_SIGN;
   fp_update_rc(state, inst);
}

void interp_fselx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state     = interpreter->ppc_state;
   state->ps[inst.FD].ps0 = state->ps[fp_ps0(state, inst.FA) >= 0.0 ? inst.FC : inst.FB].ps0;
   fp_update_rc(state, inst);
}

/* ---- Arithmetic */

void interp_fmulx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state       = interpreter->ppc_state;
   const fp_result_t result = fp_mul(state, fp_ps0(state, inst.FA), fp_ps0(state, inst.FC));
   if (fp_is_written(state, &result))
      fp_clear_fi_fr(state); /* are these flags important? */
   fp_write_double(state, inst, &result, false);
}

void interp_fmulsx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state       = interpreter->ppc_state;
   const fp_result_t result = fp_mul(state, fp_ps0(state, inst.FA),
         force_25_bit(fp_ps0(state, inst.FC)));
   if (fp_is_written(state, &result))
      fp_clear_fi_fr(state);
   fp_write_single(state, inst, &result, false);
}

void interp_faddx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state       = interpreter->ppc_state;
   const fp_result_t result = fp_add(state, fp_ps0(state, inst.FA), fp_ps0(state, inst.FB));
   fp_write_double(state, inst, &result, false);
}

void interp_faddsx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state       = interpreter->ppc_state;
   const fp_result_t result = fp_add(state, fp_ps0(state, inst.FA), fp_ps0(state, inst.FB));
   fp_write_single(state, inst, &result, false);
}

void interp_fsubx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state       = interpreter->ppc_state;
   const fp_result_t result = fp_sub(state, fp_ps0(state, inst.FA), fp_ps0(state, inst.FB));
   fp_write_double(state, inst, &result, false);
}

void interp_fsubsx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state       = interpreter->ppc_state;
   const fp_result_t result = fp_sub(state, fp_ps0(state, inst.FA), fp_ps0(state, inst.FB));
   fp_write_single(state, inst, &result, false);
}

/* FR,FI,OX,UX??? */
void interp_fdivx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state       = interpreter->ppc_state;
   const fp_result_t result = fp_div(state, fp_ps0(state, inst.FA), fp_ps0(state, inst.FB));
   fp_write_double(state, inst, &result, false);
}

void interp_fdivsx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state       = interpreter->ppc_state;
   const fp_result_t result = fp_div(state, fp_ps0(state, inst.FA), fp_ps0(state, inst.FB));
   fp_write_single(state, inst, &result, false);
}

static DOLPHIN_FORCE_INLINE void fp_madd_double(ppc_state_t *state, UGeckoInstruction inst,
      bool subtract, bool negate)
{
   const fp_result_t result = fp_madd(state, fp_ps0(state, inst.FA), fp_ps0(state, inst.FC),
         fp_ps0(state, inst.FB), subtract, false);
   fp_write_double(state, inst, &result, negate);
}

static DOLPHIN_FORCE_INLINE void fp_madd_single(ppc_state_t *state, UGeckoInstruction inst,
      bool subtract, bool negate)
{
   const fp_result_t result = fp_madd(state, fp_ps0(state, inst.FA), fp_ps0(state, inst.FC),
         fp_ps0(state, inst.FB), subtract, true);
   fp_write_single(state, inst, &result, negate);
}

void interp_fmaddx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   fp_madd_double(interpreter->ppc_state, inst, false, false);
}

void interp_fmaddsx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state       = interpreter->ppc_state;
   const fp_result_t result = fp_madd(state, fp_ps0(state, inst.FA), fp_ps0(state, inst.FC),
         fp_ps0(state, inst.FB), false, true);
   if (fp_is_written(state, &result))
   {
      state->fpscr.FI = result.value != force_single(state, result.value);
      state->fpscr.FR = 0;
   }
   fp_write_single(state, inst, &result, false);
}

void interp_fmsubx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   fp_madd_double(interpreter->ppc_state, inst, true, false);
}

void interp_fmsubsx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   fp_madd_single(interpreter->ppc_state, inst, true, false);
}

void interp_fnmaddx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   fp_madd_double(interpreter->ppc_state, inst, false, true);
}

void interp_fnmaddsx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   fp_madd_single(interpreter->ppc_state, inst, false, true);
}

void interp_fnmsubx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   fp_madd_double(interpreter->ppc_state, inst, true, true);
}

void interp_fnmsubsx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   fp_madd_single(interpreter->ppc_state, inst, true, true);
}

/* ---- Estimates */

/* The exceptions of the estimate of a number's reciprocal, or its root's where negative is
 * FPSCR_VXSQRT; whether there is a result */
static INLINE bool fp_check_estimate(ppc_state_t *state, double b, u32 negative)
{
   u32 exception = 0;
   if (negative && b < 0.0)
      exception = negative;
   else if (b == 0.0)
      exception = FPSCR_ZX;
   else if (common_is_snan(b))
      exception = FPSCR_VXSNAN;

   if (exception)
      fp_set_exception(state, exception);
   if (exception || isnan(b) || isinf(b))
      fp_clear_fi_fr(state);
   return !exception || !(exception == FPSCR_ZX ? state->fpscr.ZE : state->fpscr.VE);
}

/* Single precision only. */
void interp_fresx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const double b     = fp_ps0(state, inst.FB);
   if (fp_check_estimate(state, b, 0))
   {
      const double result = common_approximate_reciprocal(b);
      ppc_set_ps(&state->ps[inst.FD], result, result);
      ppc_update_fprf_single(state, (float)result);
   }
   fp_update_rc(state, inst);
}

void interp_frsqrtex(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;
   const double b     = fp_ps0(state, inst.FB);
   if (fp_check_estimate(state, b, FPSCR_VXSQRT))
   {
      const double result    = common_approximate_reciprocal_square_root(b);
      state->ps[inst.FD].ps0 = ppc_double_bits(result);
      ppc_update_fprf_double(state, result);
   }
   fp_update_rc(state, inst);
}
