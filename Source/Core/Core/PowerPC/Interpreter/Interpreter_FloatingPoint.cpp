// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/Interpreter/Interpreter.h"

#include <cmath>
#include <utility>

#include "Common/CommonTypes.h"
#include "Common/FloatUtils.h"
#include "Core/PowerPC/Gekko.h"
#include "Core/PowerPC/Interpreter/Interpreter_FPUtils.h"
#include "Core/PowerPC/PowerPC.h"

namespace
{
// Apply current rounding mode
enum class RoundingMode
{
  Nearest = 0b00,
  TowardsZero = 0b01,
  TowardsPositiveInfinity = 0b10,
  TowardsNegativeInfinity = 0b11
};

void SetFI(ppc_state_t& ppc_state, u32 FI)
{
  if (FI != 0)
  {
    SetFPException(ppc_state, FPSCR_XX);
  }
  ppc_state.fpscr.FI = FI;
}

// Round a number to an integer in the same direction as the CPU rounding mode,
// without setting any CPU flags or being careful about NaNs
double RoundToIntegerMode(double number)
{
  // This value is 2^52 -- The first number in which double precision floating point
  // numbers can only store subsequent integers, and no longer any decimals
  // This keeps the sign of the unrounded value because it needs to scale it
  // upwards when added
  const double int_precision = std::copysign(4503599627370496.0, number);

  // By adding this value to the original number,
  // it will be forced to decide a integer to round to
  // This rounding will be the same as the CPU rounding mode
  return (number + int_precision) - int_precision;
}

// Note that the convert to integer operation is defined
// in Appendix C.4.2 in PowerPC Microprocessor Family:
// The Programming Environments Manual for 32 and 64-bit Microprocessors
void ConvertToInteger(ppc_state_t& ppc_state, UGeckoInstruction inst, RoundingMode rounding_mode)
{
  const double b = ppc_bits_double(ppc_state.ps[inst.FB].ps0);
  double rounded;
  u32 value;
  bool exception_occurred = false;

  // To reduce complexity, this takes in a rounding mode in a switch case,
  // rather than always judging based on the emulated CPU rounding mode
  switch (rounding_mode)
  {
  case RoundingMode::Nearest:
    // On generic platforms, the rounding should be assumed to be ties to even
    // For targeted platforms this would work for any rounding mode,
    // but it's mainly just kept in to replace roundeven,
    // due to its lack in the C++17 (and possible lack for future versions)
    rounded = RoundToIntegerMode(b);
    break;
  case RoundingMode::TowardsZero:
    rounded = std::trunc(b);
    break;
  case RoundingMode::TowardsPositiveInfinity:
    rounded = std::ceil(b);
    break;
  case RoundingMode::TowardsNegativeInfinity:
    rounded = std::floor(b);
    break;
  default:
    std::unreachable();
  }

  if (std::isnan(b))
  {
    if (common_is_snan(b))
      SetFPException(ppc_state, FPSCR_VXSNAN);

    value = 0x80000000;
    SetFPException(ppc_state, FPSCR_VXCVI);
    exception_occurred = true;
  }
  else if (rounded >= static_cast<double>(0x80000000))
  {
    // Positive large operand or +inf
    value = 0x7fffffff;
    SetFPException(ppc_state, FPSCR_VXCVI);
    exception_occurred = true;
  }
  else if (rounded < -static_cast<double>(0x80000000))
  {
    // Negative large operand or -inf
    value = 0x80000000;
    SetFPException(ppc_state, FPSCR_VXCVI);
    exception_occurred = true;
  }
  else
  {
    s32 signed_value = static_cast<s32>(rounded);
    value = static_cast<u32>(signed_value);
    const double di = static_cast<double>(signed_value);
    if (di == b)
    {
      ppc_state.fpscr.Hex &= ~(FPSCR_FI | FPSCR_FR);
    }
    else
    {
      // Also sets FPSCR[XX]
      SetFI(ppc_state, 1);
      ppc_state.fpscr.FR = fabs(di) > fabs(b);
    }
  }

  if (exception_occurred)
  {
    ppc_state.fpscr.Hex &= ~(FPSCR_FI | FPSCR_FR);
  }

  if (!exception_occurred || ppc_state.fpscr.VE == 0)
  {
    // Based on HW tests
    // FPRF is not affected
    u64 result = 0xfff8000000000000ull | value;
    if (value == 0 && std::signbit(b))
      result |= 0x100000000ull;

    ppc_state.ps[inst.FD].ps0 = result;
  }

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}
}  // Anonymous namespace

void interp_helper_float_compare_ordered(ppc_state_t* ppc_state, UGeckoInstruction inst, double fa,
                                         double fb)
{
  FPCC compare_result;

  if (std::isnan(fa) || std::isnan(fb))
  {
    compare_result = FPCC::FU;
    if (common_is_snan(fa) || common_is_snan(fb))
    {
      SetFPException(*ppc_state, FPSCR_VXSNAN);
      if (ppc_state->fpscr.VE == 0)
      {
        SetFPException(*ppc_state, FPSCR_VXVC);
      }
    }
    else  // QNaN
    {
      SetFPException(*ppc_state, FPSCR_VXVC);
    }
  }
  else if (fa < fb)
  {
    compare_result = FPCC::FL;
  }
  else if (fa > fb)
  {
    compare_result = FPCC::FG;
  }
  else  // Equals
  {
    compare_result = FPCC::FE;
  }

  const u32 compare_value = static_cast<u32>(compare_result);

  // Clear and set the FPCC bits accordingly.
  ppc_state->fpscr.FPRF = (ppc_state->fpscr.FPRF & ~(FPCC_MASK >> FPRF_SHIFT)) | compare_value;

  ppc_set_cr_field(ppc_state, inst.CRFD, compare_value);
}

void interp_helper_float_compare_unordered(ppc_state_t* ppc_state, UGeckoInstruction inst,
                                           double fa, double fb)
{
  FPCC compare_result;

  if (std::isnan(fa) || std::isnan(fb))
  {
    compare_result = FPCC::FU;

    if (common_is_snan(fa) || common_is_snan(fb))
    {
      SetFPException(*ppc_state, FPSCR_VXSNAN);
    }
  }
  else if (fa < fb)
  {
    compare_result = FPCC::FL;
  }
  else if (fa > fb)
  {
    compare_result = FPCC::FG;
  }
  else  // Equals
  {
    compare_result = FPCC::FE;
  }

  const u32 compare_value = static_cast<u32>(compare_result);

  // Clear and set the FPCC bits accordingly.
  ppc_state->fpscr.FPRF = (ppc_state->fpscr.FPRF & ~(FPCC_MASK >> FPRF_SHIFT)) | compare_value;

  ppc_set_cr_field(ppc_state, inst.CRFD, compare_value);
}

void interp_fcmpo(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];

  interp_helper_float_compare_ordered(&ppc_state, inst, ppc_bits_double(a.ps0),
                                      ppc_bits_double(b.ps0));
}

void interp_fcmpu(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];

  interp_helper_float_compare_unordered(&ppc_state, inst, ppc_bits_double(a.ps0),
                                        ppc_bits_double(b.ps0));
}

void interp_fctiwx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  ConvertToInteger(ppc_state, inst, static_cast<RoundingMode>(ppc_state.fpscr.RN));
}

void interp_fctiwzx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  ConvertToInteger(ppc_state, inst, RoundingMode::TowardsZero);
}

void interp_fmrx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  ppc_state.ps[inst.FD].ps0 = ppc_state.ps[inst.FB].ps0;

  // This is a binary instruction. Does not alter FPSCR
  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_fabsx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  ppc_state.ps[inst.FD].ps0 = ppc_double_bits(fabs(ppc_bits_double(ppc_state.ps[inst.FB].ps0)));

  // This is a binary instruction. Does not alter FPSCR
  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_fnabsx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  ppc_state.ps[inst.FD].ps0 = ppc_state.ps[inst.FB].ps0 | (UINT64_C(1) << 63);

  // This is a binary instruction. Does not alter FPSCR
  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_fnegx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  ppc_state.ps[inst.FD].ps0 = ppc_state.ps[inst.FB].ps0 ^ (UINT64_C(1) << 63);

  // This is a binary instruction. Does not alter FPSCR
  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_fselx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];
  const auto& c = ppc_state.ps[inst.FC];

  ppc_state.ps[inst.FD].ps0 = ppc_double_bits(
      (ppc_bits_double(a.ps0) >= -0.0) ? ppc_bits_double(c.ps0) : ppc_bits_double(b.ps0));

  // This is a binary instruction. Does not alter FPSCR
  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

// !!! warning !!!
// PS1 must be set to the value of PS0 or DragonballZ will be f**ked up
// PS1 is said to be undefined
void interp_frspx(interpreter_t* interpreter, UGeckoInstruction inst)  // round to single
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const double b = ppc_bits_double(ppc_state.ps[inst.FB].ps0);
  const float rounded = ForceSingle(ppc_state.fpscr, b);

  if (std::isnan(b))
  {
    const bool is_snan = common_is_snan(b);

    if (is_snan)
      SetFPException(ppc_state, FPSCR_VXSNAN);

    if (!is_snan || ppc_state.fpscr.VE == 0)
    {
      ppc_set_ps(&ppc_state.ps[inst.FD], rounded, rounded);
      ppc_update_fprf_single(&ppc_state, rounded);
    }

    ppc_state.fpscr.Hex &= ~(FPSCR_FI | FPSCR_FR);
  }
  else
  {
    SetFI(ppc_state, b != rounded);
    ppc_state.fpscr.FR = fabs(rounded) > fabs(b);
    ppc_update_fprf_single(&ppc_state, rounded);
    ppc_set_ps(&ppc_state.ps[inst.FD], rounded, rounded);
  }

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_fmulx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& c = ppc_state.ps[inst.FC];

  const FPResult product = NI_mul(ppc_state, ppc_bits_double(a.ps0), ppc_bits_double(c.ps0));

  if (ppc_state.fpscr.VE == 0 || product.HasNoInvalidExceptions())
  {
    const double result = ForceDouble(ppc_state.fpscr, product.value);

    ppc_state.ps[inst.FD].ps0 = ppc_double_bits(result);
    ppc_state.fpscr.FI = 0;  // are these flags important?
    ppc_state.fpscr.FR = 0;
    ppc_update_fprf_double(&ppc_state, result);
  }

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}
void interp_fmulsx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& c = ppc_state.ps[inst.FC];

  const double c_value = Force25Bit(ppc_bits_double(c.ps0));
  const FPResult product = NI_mul(ppc_state, ppc_bits_double(a.ps0), c_value);

  if (ppc_state.fpscr.VE == 0 || product.HasNoInvalidExceptions())
  {
    const float result = ForceSingle(ppc_state.fpscr, product.value);

    ppc_set_ps(&ppc_state.ps[inst.FD], result, result);
    ppc_state.fpscr.FI = 0;
    ppc_state.fpscr.FR = 0;
    ppc_update_fprf_single(&ppc_state, result);
  }

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_fmaddx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];
  const auto& c = ppc_state.ps[inst.FC];

  const FPResult product = NI_madd<false>(ppc_state, ppc_bits_double(a.ps0), ppc_bits_double(c.ps0),
                                          ppc_bits_double(b.ps0));

  if (ppc_state.fpscr.VE == 0 || product.HasNoInvalidExceptions())
  {
    const double result = ForceDouble(ppc_state.fpscr, product.value);
    ppc_state.ps[inst.FD].ps0 = ppc_double_bits(result);
    ppc_update_fprf_double(&ppc_state, result);
  }

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_fmaddsx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];
  const auto& c = ppc_state.ps[inst.FC];

  const FPResult product = NI_madd<true>(ppc_state, ppc_bits_double(a.ps0), ppc_bits_double(c.ps0),
                                         ppc_bits_double(b.ps0));

  if (ppc_state.fpscr.VE == 0 || product.HasNoInvalidExceptions())
  {
    const float result = ForceSingle(ppc_state.fpscr, product.value);

    ppc_set_ps(&ppc_state.ps[inst.FD], result, result);
    ppc_state.fpscr.FI = product.value != result;
    ppc_state.fpscr.FR = 0;
    ppc_update_fprf_single(&ppc_state, result);
  }

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_faddx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];

  const FPResult sum = NI_add(ppc_state, ppc_bits_double(a.ps0), ppc_bits_double(b.ps0));

  if (ppc_state.fpscr.VE == 0 || sum.HasNoInvalidExceptions())
  {
    const double result = ForceDouble(ppc_state.fpscr, sum.value);
    ppc_state.ps[inst.FD].ps0 = ppc_double_bits(result);
    ppc_update_fprf_double(&ppc_state, result);
  }

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}
void interp_faddsx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];

  const FPResult sum = NI_add(ppc_state, ppc_bits_double(a.ps0), ppc_bits_double(b.ps0));

  if (ppc_state.fpscr.VE == 0 || sum.HasNoInvalidExceptions())
  {
    const float result = ForceSingle(ppc_state.fpscr, sum.value);
    ppc_set_ps(&ppc_state.ps[inst.FD], result, result);
    ppc_update_fprf_single(&ppc_state, result);
  }

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_fdivx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];

  const FPResult quotient = NI_div(ppc_state, ppc_bits_double(a.ps0), ppc_bits_double(b.ps0));
  const bool not_divide_by_zero = ppc_state.fpscr.ZE == 0 || quotient.exception != FPSCR_ZX;
  const bool not_invalid = ppc_state.fpscr.VE == 0 || quotient.HasNoInvalidExceptions();

  if (not_divide_by_zero && not_invalid)
  {
    const double result = ForceDouble(ppc_state.fpscr, quotient.value);
    ppc_state.ps[inst.FD].ps0 = ppc_double_bits(result);
    ppc_update_fprf_double(&ppc_state, result);
  }

  // FR,FI,OX,UX???
  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}
void interp_fdivsx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];

  const FPResult quotient = NI_div(ppc_state, ppc_bits_double(a.ps0), ppc_bits_double(b.ps0));
  const bool not_divide_by_zero = ppc_state.fpscr.ZE == 0 || quotient.exception != FPSCR_ZX;
  const bool not_invalid = ppc_state.fpscr.VE == 0 || quotient.HasNoInvalidExceptions();

  if (not_divide_by_zero && not_invalid)
  {
    const float result = ForceSingle(ppc_state.fpscr, quotient.value);
    ppc_set_ps(&ppc_state.ps[inst.FD], result, result);
    ppc_update_fprf_single(&ppc_state, result);
  }

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

// Single precision only.
void interp_fresx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const double b = ppc_bits_double(ppc_state.ps[inst.FB].ps0);

  const auto compute_result = [&ppc_state, inst](double value) {
    const double result = common_approximate_reciprocal(value);
    ppc_set_ps(&ppc_state.ps[inst.FD], result, result);
    ppc_update_fprf_single(&ppc_state, float(result));
  };

  if (b == 0.0)
  {
    SetFPException(ppc_state, FPSCR_ZX);
    ppc_state.fpscr.Hex &= ~(FPSCR_FI | FPSCR_FR);

    if (ppc_state.fpscr.ZE == 0)
      compute_result(b);
  }
  else if (common_is_snan(b))
  {
    SetFPException(ppc_state, FPSCR_VXSNAN);
    ppc_state.fpscr.Hex &= ~(FPSCR_FI | FPSCR_FR);

    if (ppc_state.fpscr.VE == 0)
      compute_result(b);
  }
  else
  {
    if (std::isnan(b) || std::isinf(b))
      ppc_state.fpscr.Hex &= ~(FPSCR_FI | FPSCR_FR);

    compute_result(b);
  }

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_frsqrtex(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const double b = ppc_bits_double(ppc_state.ps[inst.FB].ps0);

  const auto compute_result = [&ppc_state, inst](double value) {
    const double result = common_approximate_reciprocal_square_root(value);
    ppc_state.ps[inst.FD].ps0 = ppc_double_bits(result);
    ppc_update_fprf_double(&ppc_state, result);
  };

  if (b < 0.0)
  {
    SetFPException(ppc_state, FPSCR_VXSQRT);
    ppc_state.fpscr.Hex &= ~(FPSCR_FI | FPSCR_FR);

    if (ppc_state.fpscr.VE == 0)
      compute_result(b);
  }
  else if (b == 0.0)
  {
    SetFPException(ppc_state, FPSCR_ZX);
    ppc_state.fpscr.Hex &= ~(FPSCR_FI | FPSCR_FR);

    if (ppc_state.fpscr.ZE == 0)
      compute_result(b);
  }
  else if (common_is_snan(b))
  {
    SetFPException(ppc_state, FPSCR_VXSNAN);
    ppc_state.fpscr.Hex &= ~(FPSCR_FI | FPSCR_FR);

    if (ppc_state.fpscr.VE == 0)
      compute_result(b);
  }
  else
  {
    if (std::isnan(b) || std::isinf(b))
      ppc_state.fpscr.Hex &= ~(FPSCR_FI | FPSCR_FR);

    compute_result(b);
  }

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_fmsubx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];
  const auto& c = ppc_state.ps[inst.FC];

  const FPResult product = NI_msub<false>(ppc_state, ppc_bits_double(a.ps0), ppc_bits_double(c.ps0),
                                          ppc_bits_double(b.ps0));

  if (ppc_state.fpscr.VE == 0 || product.HasNoInvalidExceptions())
  {
    const double result = ForceDouble(ppc_state.fpscr, product.value);
    ppc_state.ps[inst.FD].ps0 = ppc_double_bits(result);
    ppc_update_fprf_double(&ppc_state, result);
  }

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_fmsubsx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];
  const auto& c = ppc_state.ps[inst.FC];

  const FPResult product = NI_msub<true>(ppc_state, ppc_bits_double(a.ps0), ppc_bits_double(c.ps0),
                                         ppc_bits_double(b.ps0));

  if (ppc_state.fpscr.VE == 0 || product.HasNoInvalidExceptions())
  {
    const float result = ForceSingle(ppc_state.fpscr, product.value);
    ppc_set_ps(&ppc_state.ps[inst.FD], result, result);
    ppc_update_fprf_single(&ppc_state, result);
  }

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_fnmaddx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];
  const auto& c = ppc_state.ps[inst.FC];

  const FPResult product = NI_madd<false>(ppc_state, ppc_bits_double(a.ps0), ppc_bits_double(c.ps0),
                                          ppc_bits_double(b.ps0));

  if (ppc_state.fpscr.VE == 0 || product.HasNoInvalidExceptions())
  {
    const double tmp = ForceDouble(ppc_state.fpscr, product.value);
    const double result = std::isnan(tmp) ? tmp : -tmp;

    ppc_state.ps[inst.FD].ps0 = ppc_double_bits(result);
    ppc_update_fprf_double(&ppc_state, result);
  }

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_fnmaddsx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];
  const auto& c = ppc_state.ps[inst.FC];

  const FPResult product = NI_madd<true>(ppc_state, ppc_bits_double(a.ps0), ppc_bits_double(c.ps0),
                                         ppc_bits_double(b.ps0));

  if (ppc_state.fpscr.VE == 0 || product.HasNoInvalidExceptions())
  {
    const float tmp = ForceSingle(ppc_state.fpscr, product.value);
    const float result = std::isnan(tmp) ? tmp : -tmp;

    ppc_set_ps(&ppc_state.ps[inst.FD], result, result);
    ppc_update_fprf_single(&ppc_state, result);
  }

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_fnmsubx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];
  const auto& c = ppc_state.ps[inst.FC];

  const FPResult product = NI_msub<false>(ppc_state, ppc_bits_double(a.ps0), ppc_bits_double(c.ps0),
                                          ppc_bits_double(b.ps0));

  if (ppc_state.fpscr.VE == 0 || product.HasNoInvalidExceptions())
  {
    const double tmp = ForceDouble(ppc_state.fpscr, product.value);
    const double result = std::isnan(tmp) ? tmp : -tmp;

    ppc_state.ps[inst.FD].ps0 = ppc_double_bits(result);
    ppc_update_fprf_double(&ppc_state, result);
  }

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_fnmsubsx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];
  const auto& c = ppc_state.ps[inst.FC];

  const FPResult product = NI_msub<true>(ppc_state, ppc_bits_double(a.ps0), ppc_bits_double(c.ps0),
                                         ppc_bits_double(b.ps0));

  if (ppc_state.fpscr.VE == 0 || product.HasNoInvalidExceptions())
  {
    const float tmp = ForceSingle(ppc_state.fpscr, product.value);
    const float result = std::isnan(tmp) ? tmp : -tmp;

    ppc_set_ps(&ppc_state.ps[inst.FD], result, result);
    ppc_update_fprf_single(&ppc_state, result);
  }

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_fsubx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];

  const FPResult difference = NI_sub(ppc_state, ppc_bits_double(a.ps0), ppc_bits_double(b.ps0));

  if (ppc_state.fpscr.VE == 0 || difference.HasNoInvalidExceptions())
  {
    const double result = ForceDouble(ppc_state.fpscr, difference.value);
    ppc_state.ps[inst.FD].ps0 = ppc_double_bits(result);
    ppc_update_fprf_double(&ppc_state, result);
  }

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_fsubsx(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];

  const FPResult difference = NI_sub(ppc_state, ppc_bits_double(a.ps0), ppc_bits_double(b.ps0));

  if (ppc_state.fpscr.VE == 0 || difference.HasNoInvalidExceptions())
  {
    const float result = ForceSingle(ppc_state.fpscr, difference.value);
    ppc_set_ps(&ppc_state.ps[inst.FD], result, result);
    ppc_update_fprf_single(&ppc_state, result);
  }

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}
