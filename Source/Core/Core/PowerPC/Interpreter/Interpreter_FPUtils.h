/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_INTERPRETER_INTERPRETER_FPUTILS_H
#define CORE_POWERPC_INTERPRETER_INTERPRETER_FPUTILS_H

#include <math.h>

#include <boolean.h>
#include <retro_inline.h>

#include "Common/BitUtils.h"
#include "Common/CPUDetect.h"
#include "Common/CommonTypes.h"
#include "Common/FloatUtils.h"
#include "Common/Inline.h"
#include "Common/MathUtil.h"
#include "Core/PowerPC/Gekko.h"
#include "Core/PowerPC/Interpreter/ExceptionUtils.h"
#include "Core/PowerPC/PowerPC.h"

/* The NaN that an invalid operation gives */
#define PPC_NAN common_double_from_bits(UINT64_C(0x7ff8000000000000))

/* ---- The FPSCR */

static INLINE void fp_check_exceptions(ppc_state_t *state)
{
   if (state->fpscr.FEX && (state->msr.FE0 || state->msr.FE1))
      raise_program(state, PROGRAM_EXCEPTION_FLOATING_POINT);
}

/* The bits made from the others */
static INLINE void fp_update_summary(ppc_state_t *state)
{
   state->fpscr.VX  = (state->fpscr.Hex & FPSCR_VX_ANY) != 0;
   state->fpscr.FEX = ((state->fpscr.Hex >> 22) & (state->fpscr.Hex & FPSCR_ANY_E)) != 0;
   fp_check_exceptions(state);
}

static INLINE void fp_set_exception(ppc_state_t *state, u32 mask)
{
   if ((state->fpscr.Hex & mask) != mask)
      state->fpscr.FX = 1;
   state->fpscr.Hex |= mask;
   fp_update_summary(state);
}

static INLINE void fp_clear_fi_fr(ppc_state_t *state)
{
   state->fpscr.Hex &= ~(FPSCR_FI | FPSCR_FR);
}

/* ---- Rounding */

static INLINE float force_single(const ppc_state_t *state, double value)
{
   float x;
   if (state->fpscr.NI)
   {
      /* Emulate a rounding quirk. If the conversion result before rounding is a subnormal single,
       * it's always flushed to zero, even if rounding would have caused it to become normal. */
      const u64 smallest_normal_single = UINT64_C(0x3810000000000000);
      const u64 bits                   = common_double_bits(value);
      if ((bits & ~COMMON_DOUBLE_SIGN) < smallest_normal_single)
         return common_float_from_bits((u32)(bits >> 32) & COMMON_FLOAT_SIGN);
   }

   /* Emulate standard conversion to single precision. */
   x = (float)value;
   if (!cpu_info.bFlushToZero && state->fpscr.NI)
      x = common_flush_to_zero_float(x);
   return x;
}

static INLINE double force_double(const ppc_state_t *state, double value)
{
   if (!cpu_info.bFlushToZero && state->fpscr.NI)
      return common_flush_to_zero_double(value);
   return value;
}

/* The second factor of a single precision instruction */
static INLINE double force_25_bit(double value)
{
   const u64 bits = common_double_bits(value);
   u64 keep_mask  = UINT64_C(0xfffffffff8000000);
   u64 round      = 0x8000000;

   if (!(bits & COMMON_DOUBLE_EXP) && (bits & COMMON_DOUBLE_FRAC))
   {
      /* Subnormals get "normalized" before they're rounded
       * In the end, this practically just means that the rounding is
       * at a different bit
       *
       * Shift the mask and rounding bit to the right until
       * the fraction is "normal"
       * That is to say shifting it until the MSB of the fraction
       * would escape into the exponent */
      const int shift = COMMON_DOUBLE_FRAC_WIDTH - common_int_log2(bits & COMMON_DOUBLE_FRAC);
      keep_mask = (u64)((s64)keep_mask >> shift);
      round   >>= shift;
   }
   return common_double_from_bits((bits & keep_mask) + (bits & round));
}

/* ---- Arithmetic. These set the exceptions and flags like FR and FI; the result is before its
 * rounding. */

typedef struct fp_result
{
   double value;
   u32 exception; /* FPSCR_*, the last one it raised */
} fp_result_t;

/* Whether the result goes into the register: not where its exception is enabled */
static INLINE bool fp_is_written(const ppc_state_t *state, const fp_result_t *result)
{
   const u32 enabled = (state->fpscr.VE ? FPSCR_VX_ANY : 0) | (state->fpscr.ZE ? FPSCR_ZX : 0);
   return !(result->exception & enabled);
}

/* What a NaN comes from: the first operand that is one, or else the operation, which is invalid
 * for the reason given */
fp_result_t fp_nan_result(ppc_state_t *state, double a, double b, double c, u32 invalid);

static INLINE fp_result_t fp_mul(ppc_state_t *state, double a, double b)
{
   fp_result_t result;
   result.value     = a * b;
   result.exception = 0;
   if (isnan(result.value))
      return fp_nan_result(state, a, b, 0.0, FPSCR_VXIMZ);
   return result;
}

static INLINE fp_result_t fp_div(ppc_state_t *state, double a, double b)
{
   fp_result_t result;
   result.value     = a / b;
   result.exception = 0;
   if (isnan(result.value))
      return fp_nan_result(state, a, b, 0.0, b == 0.0 ? FPSCR_VXZDZ : FPSCR_VXIDI);
   if (b == 0.0 && isinf(result.value))
   {
      result.exception = FPSCR_ZX;
      fp_set_exception(state, FPSCR_ZX);
   }
   return result;
}

static INLINE fp_result_t fp_add(ppc_state_t *state, double a, double b)
{
   fp_result_t result;
   result.value     = a + b;
   result.exception = 0;
   if (isnan(result.value))
      return fp_nan_result(state, a, b, 0.0, FPSCR_VXISI);
   if (isinf(a) || isinf(b))
      fp_clear_fi_fr(state);
   return result;
}

static INLINE fp_result_t fp_sub(ppc_state_t *state, double a, double b)
{
   fp_result_t result;
   result.value     = a - b;
   result.exception = 0;
   if (isnan(result.value))
      return fp_nan_result(state, a, b, 0.0, FPSCR_VXISI);
   if (isinf(a) || isinf(b))
      fp_clear_fi_fr(state);
   return result;
}

/* The FMA instructions on PowerPC are incredibly weird, and the single precision variations are
 * the only ones with the unfortunate side effect of completely accurately emulating them
 * requiring either software floats or the manual checking of the individual float
 * operations performed, down to a precision greater than that of subnormals.
 * The first oddity to be found is that they calculate (a * c) + b, but in the case of NaNs,
 * they're still checked in the order a, b, c.
 * The rest generally come from the single precision variation.
 * 1. The arguments are *not* forced to 32-bit precision in all ways, meaning you can end
 *    up with results that rely on a 64-bit precision mantissa.
 * 2. The only argument which *is* forced to 32-bit precision in a way is frC, and even that
 *    is only forced to have a 32-bit mantissa.
 * 3. fC is forced to have a 32-bit mantissa (rounding in the same way no matter what the
 *    rounding mode is set to), while keeping the exponent at any 64-bit value.
 *    But rather than the highest values rounding to infinity, because PowerPC internally uses
 *    a higher precision exponent, it rounds up to a value normally unreachable with even
 *    double precision floats.
 * 4. CPUs, unsurprisingly, don't tend to support 64-bit float inputs to an operation with a
 *    32-bit result.
 *    One quirk of PowerPC is that instead of just not caring about handling the precision
 *    in the registers of the operands of single precision instructions, it instead
 *    takes into account that extra precision and *only rounds once* to 32-bit.
 *    This means that you can have double precision inputs such that the result rounds
 *    differently than if you did a double precision FMA and rounded the result to 32-bit.
 *    - What makes FMA so special here is that it's the only basic operation which, upon being
 *      converted to a 64-bit operation then rounded back to a 32-bit result, does *not* give
 *      the same result when rounding to nearest!
 *      Addition, subtraction, multiplication, and division do not have this issue and will give
 *      the correct result for all inputs!
 *    - In fact, rounding to nearest is the *only* rounding mode where it ends up having issues!
 *      The reason being, if the result was to round in one direction, it would
 *      always direct the double precision output in a way such that rounding to single precision
 *      would end up having that same transformation (or it would already be exactly
 *      representable as a single precision value).
 *
 * It is relatively easy to find 32-bit values which do not round properly if one performs
 * f32(fma(f64(a), f64(c), f64(b))), despite the rarity.
 * The requirements can be shown fairly easily as well:
 * - Final Result = sign * (1.fffffffffffffffffffffffddddddddddddddddddddddddddddd * 2^exponent
 *                          + c * 2^(exponent - 52))
 * What we need is some form of discrepancy which occurs from rounding twice,
 * such that rounding from the perspective `d` just being in front of `c` (like in the actual
 * operation which only rounds once) will give a different result than rounding `d` then
 * rounding again to single precision.
 * There are a few ways which this discrepancy from rounding twice can be caused, with all
 * of them relating to rounding to nearest ties even:
 * 1. Tying down to even because `c` is too small
 *    a. The highest bit of `d` is 1, the rest of the bits of `d` are 0 (this means it ties)
 *    b. The lowest bit of `f` is 0 (this means it ties to even downwards)
 *    c. `c` is positive (nonzero) and does not round `d` upwards
 *    -  This means while a single round would round up,
 *       instead this rounds down because of tying to even.
 * 2. Tying up because `d` rounded up
 *    a. The highest bit of `d` is 0, the rest of the bits of `d` are 1
 *    b. The lowest bit of `f` is 1 (this means it ties to even upwards)
 *    c. `c` is positive, and the highest bit of c is 1
 *    - This will cause `d` to round to 100...00, meaning it will tie then round upwards.
 * 3. Tying up to even because `c` is too small
 *    a. The highest bit of `d` is 1, the rest of the bits of `d` are 0 (this means it ties)
 *    b. The lowest bit of `f` is 1 (this means it ties to even upwards)
 *    c. `c` is negative and does not round `d` downwards
 *    -  This is similar to the first one but in reverse, rounding up instead of down.
 * 4. Tying down because `d` rounded down
 *    a. The highest and lowest bits of `d` are 1, the rest of the bits of `d` are 0
 *    b. The lowest bit of `f` is 0 (this means it ties to even downwards)
 *    c. `c` is negative, and the highest bit of c is 1,
 *       and at least one other bit of c is nonzero
 *    - The backwards counterpart to case 2, this will cause `d` to round back down to 100..00,
 *      where the tie down will cause it to round down instead of up.
 *
 * The first values found which were shown to definitively cause issues appeared
 * in Mario Strikers Charged, where:
 * a = 0x42480000 (50.0)
 * c = 0xbc88cc38 (-0.01669894158840179443359375)
 * b = 0x1b1c72a0
 *     (1.294105489087172032066277841712287344222431784146465361118316650390625 * 10^-22)
 *
 * Performing the FMADDS we get:
 *            1.fffffffffffffffffffffffddddddddddddddddddddddddddddd * 2^exp
 *              +/- c
 * Result = -(1.1010101101111110001011110000000000000000000000000000 * 2^-1
 *               -  1.001110001110010101 * 2^-73)
 * This exactly matches case 3 as shown above, so while the result should be 0xbf55bf17,
 * Dolphin was returning 0xbf55bf18!
 * Due to being able to choose any value of `c` easily to counter the value of `d`,
 * it's not particularly difficult to make your own examples as well,
 * but of course these happening in practice is going to be absurdly uncommon most of the time.
 *
 * Currently Dolphin supports:
 * - Correct ordering of NaN checking (for both double and single precision)
 * - Rounding frC up
 * - Rounding only once for single precision inputs (this will be the large majority of cases!)
 * - Rounding only once for double precision inputs
 *   - This is a side effect of how we handle single-precision inputs: By doing
 *     error calculations rather than checking if every input is a float, we ensure that we know
 *     at the very least the rounding direction that was taken and that would need to be taken.
 *
 * Currently it does not support:
 * - Handling frC overflowing to an unreachable value
 *   - This is simple enough to check for and handle properly, but the likelihood of it occurring
 *     is so low that it's not worth it to check for it for the rare accuracy improvement.
 * - Dealing with every 64-bit subnormal possibility correctly
 *   - Double precision subnormals are what cause requiring more precision than double precision
 *     to be a thing if you want a correct implementation for every possible inputs.
 *     If a case where this was necessary came up it'd just be more worth it to fall back to
 *     a software floating point implementation instead.
 *
 * All of these can be resolved in a software float emulation method, or by using things such as
 * error-free float algorithms, but the nature of both of these lead to incredible speed costs,
 * and with the extreme rarity of anything beyond what's currently handled mattering, the other
 * cases don't seem to have any reason to be implemented as of now. */
static DOLPHIN_FORCE_INLINE fp_result_t fp_madd(ppc_state_t *state, double a, double c, double b,
      bool subtract, bool single)
{
   const double addend = subtract ? -b : b;
   fp_result_t result;
   result.exception = 0;

   /* In double precision, just doing the normal operation will be exact with no issues. */
   if (!single)
      result.value = fma(a, c, addend);
   else
   {
      /* The mask of the `d` bits as shown in the above comments, and the value of them which would
       * force a tie to even, which is the only case where there can be potentially be differences
       * compared to just casting to an f32 directly. */
      const u64 d_mask   = 0x1fffffff;
      const u64 even_tie = 0x10000000;
      /* For single precision inputs, we never actually cast to a float -- we instead compute the
       * result using a 64-bit FMA, and if the bits end up being an even tie when converting to
       * a float, we approximate (for single-precision-only inputs this will be exact) the
       * amount rounded by the FMA, and use that to manually fix which direction we round!
       * We of course still properly round `c` first, though. */
      const double c_round = force_25_bit(c);
      u64 bits;

      result.value = fma(a, c_round, addend);
      bits         = common_double_bits(result.value);

      /* Because we check this entire mask which includes a 1 bit, we can be sure that
       * if this result passes, the input is not an infinity that would become a NaN.
       * If we had only checked for a subset of these bits (e.g. only checking if the last
       * one was 0), we would have needed to also check if the exponent was all ones. */
      if ((bits & d_mask) == even_tie)
      {
         /* Because we have a tie, we now compute any error in the FMA calculation
          * via an error-free transformation (Ole Moller's 2Sum algorithm)
          * s  := a  + b
          * a' := s  - b
          * b' := s  - a'
          * da := a  - a'
          * db := b  - b'
          * t  := da + db
          * But for these calculations, we assume "a" := a * c_round, allowing the usage of FMA,
          * both being shorter and allowing for likely necessary increased precision!
          * We also switch up the signs a bit so we don't introduce an instruction simply to
          * negate one of the operands of an FMA */
         const double a_prime = addend - result.value;
         const double b_prime = result.value + a_prime;
         const double delta_a = fma(a, c_round, a_prime);
         const double delta_b = addend - b_prime;
         const double error   = delta_a + delta_b;

         /* `error` will properly match the direction for rounding *even for 64-bit inputs*.
          * Thoroughly proving that this works for even all normal values isn't entirely trivial,
          * nor are the exact details really important, but the basic logic is:
          * result.value = roundf64(a * c_round + addend) = a * c_round + addend - e0
          * a_prime = roundf64(addend - a * c_round - addend + e0)
          *         = -a * c_round + e0 - e1
          * b_prime = roundf64(a * c_round + addend - e0 - a * c_round + e0 - e1)
          *         = addend - e1 - e2
          * delta_a = roundf64(a * c_round - a * c_round + e0 - e1)
          *         = e0 - e1 - e3
          * delta_b = roundf64(addend - addend + e1 + e2)
          *         = e1 + e2 - e4
          * error   = roundf64(delta_a + delta_b)
          *         = roundf64(e0 + e2 - e3 - e4)
          * Then showing that e2 - e3 - e4 is tiny enough to not change the sign of
          * e0 (the true error value, as `error` can't capture all of the possible precision),
          * including that if the true e0 = 0 then e1 = e2 = e3 = e4 = error = 0.
          *
          * This "error" value represents the number such that
          * `result.value - error == exact_result`. */
         if (error != 0.0)
         {
            /* Because the error is nonzero here, we actually do need to round a specific direction
             * and don't want to just tie to even!
             *
             * Note that it should never be possible for the error to be NaN if the result isn't
             * either infinite or NaN itself. It would require:
             * da == inf, db == -inf
             * Which expanded out is:
             * a - ((a + b) - b) == inf, b - ((a + b) - ((a + b) - b)) == -inf, where
             * a + b isn't infinite. This means (a + b) - b must be infinite on the left,
             * but this will end up giving the right hand side the same sign of infinity.
             * All this to say we don't check for `if (!isnan(error))` for the `else` statement.
             * Also note that we do not cast to a float here,
             * as individual instructions using this function will on their own afterwards.
             *
             * The tie is too small, and is rounded up, or too large, and is rounded down. */
            result.value = common_double_from_bits(
                  (error > 0.0) == (result.value > 0.0) ? bits + 1 : bits - 1);
         }
      }
   }

   if (isnan(result.value))
      return fp_nan_result(state, a, b, c, isnan(a * c) ? FPSCR_VXIMZ : FPSCR_VXISI);
   if (isinf(a) || isinf(b) || isinf(c))
      fp_clear_fi_fr(state);
   return result;
}

/* ---- Conversions, on the bits */

/* used by stfsXX instructions and ps_rsqrte */
static INLINE u32 convert_to_single(u64 x)
{
   const u32 exp = (u32)(x >> 52) & 0x7ff;
   if (exp >= 874 && exp <= 896 && (x & ~COMMON_DOUBLE_SIGN))
      return (0x80000000u | (u32)((x & COMMON_DOUBLE_FRAC) >> 21)) >> (905 - exp)
         | ((u32)(x >> 32) & 0x80000000u);
   /* For the smaller ones, this is said to be undefined.
    * The code is based on hardware tests. */
   return ((u32)(x >> 32) & 0xc0000000u) | ((u32)(x >> 29) & 0x3fffffff);
}

/* used by psq_stXX operations. */
static INLINE u32 convert_to_single_ftz(u64 x)
{
   if ((u32)(x >> 52 & 0x7ff) > 896 || !(x & ~COMMON_DOUBLE_SIGN))
      return ((u32)(x >> 32) & 0xc0000000u) | ((u32)(x >> 29) & 0x3fffffff);
   return (u32)(x >> 32) & 0x80000000u;
}

/* This is a little-endian re-implementation of the algorithm described in
 * the PowerPC Programming Environments Manual for loading single
 * precision floating point numbers.
 * See page 566 of http://www.freescale.com/files/product/doc/MPCFPE32B.pdf */
static INLINE u64 convert_to_double(u32 value)
{
   const u64 x = value;
   u64 exp     = x >> 23 & 0xff;
   u64 frac    = x & 0x007fffff;
   u64 high;

   if (!exp && frac) /* Subnormal number */
   {
      const u32 shift = common_clz32((u32)frac) - 8;
      exp             = 1023 - 126 - shift;
      frac          <<= shift;
      return (x & 0x80000000u) << 32 | exp << 52 | (frac & 0x007fffff) << 29;
   }
   /* the exponent's new bits are the inverse of its top one in a normal number, and that bit in a
    * NaN, an infinity or a zero */
   high = exp >> 7;
   if (exp && exp < 255)
      high ^= 1;
   return (x & 0xc0000000u) << 32 | high << 61 | high << 60 | high << 59
      | (x & 0x3fffffff) << 29;
}

#endif
