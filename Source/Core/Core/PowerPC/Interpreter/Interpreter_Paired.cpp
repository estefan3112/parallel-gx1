// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/Interpreter/Interpreter.h"

#include <cmath>

#include "Common/FloatUtils.h"
#include "Core/PowerPC/Interpreter/Interpreter_FPUtils.h"
#include "Core/PowerPC/PowerPC.h"

// These "binary instructions" do not alter FPSCR.
void interp_ps_sel(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];
  const auto& c = ppc_state.ps[inst.FC];

  ppc_set_ps(&ppc_state.ps[inst.FD],
             ppc_bits_double(a.ps0) >= -0.0 ? ppc_bits_double(c.ps0) : ppc_bits_double(b.ps0),
             ppc_bits_double(a.ps1) >= -0.0 ? ppc_bits_double(c.ps1) : ppc_bits_double(b.ps1));

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_ps_neg(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& b = ppc_state.ps[inst.FB];

  ppc_set_ps_bits(&ppc_state.ps[inst.FD], b.ps0 ^ (UINT64_C(1) << 63), b.ps1 ^ (UINT64_C(1) << 63));

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_ps_mr(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  ppc_state.ps[inst.FD] = ppc_state.ps[inst.FB];

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_ps_nabs(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& b = ppc_state.ps[inst.FB];

  ppc_set_ps_bits(&ppc_state.ps[inst.FD], b.ps0 | (UINT64_C(1) << 63), b.ps1 | (UINT64_C(1) << 63));

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_ps_abs(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& b = ppc_state.ps[inst.FB];

  ppc_set_ps_bits(&ppc_state.ps[inst.FD], b.ps0 & ~(UINT64_C(1) << 63),
                  b.ps1 & ~(UINT64_C(1) << 63));

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

// These are just moves, double is OK.
void interp_ps_merge00(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];

  ppc_set_ps(&ppc_state.ps[inst.FD], ppc_bits_double(a.ps0), ppc_bits_double(b.ps0));

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_ps_merge01(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];

  ppc_set_ps(&ppc_state.ps[inst.FD], ppc_bits_double(a.ps0), ppc_bits_double(b.ps1));

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_ps_merge10(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];

  ppc_set_ps(&ppc_state.ps[inst.FD], ppc_bits_double(a.ps1), ppc_bits_double(b.ps0));

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_ps_merge11(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];

  ppc_set_ps(&ppc_state.ps[inst.FD], ppc_bits_double(a.ps1), ppc_bits_double(b.ps1));

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

// From here on, the real deal.
void interp_ps_div(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];

  const float ps0 = ForceSingle(
      ppc_state.fpscr, NI_div(ppc_state, ppc_bits_double(a.ps0), ppc_bits_double(b.ps0)).value);
  const float ps1 = ForceSingle(
      ppc_state.fpscr, NI_div(ppc_state, ppc_bits_double(a.ps1), ppc_bits_double(b.ps1)).value);

  ppc_set_ps(&ppc_state.ps[inst.FD], ps0, ps1);
  ppc_update_fprf_single(&ppc_state, ps0);

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_ps_res(interpreter_t* interpreter, UGeckoInstruction inst)
{
  // this code is based on the real hardware tests
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const double a = ppc_bits_double(ppc_state.ps[inst.FB].ps0);
  const double b = ppc_bits_double(ppc_state.ps[inst.FB].ps1);

  if (a == 0.0 || b == 0.0)
  {
    SetFPException(ppc_state, FPSCR_ZX);
    ppc_state.fpscr.Hex &= ~(FPSCR_FI | FPSCR_FR);
  }

  if (std::isnan(a) || std::isinf(a) || std::isnan(b) || std::isinf(b))
    ppc_state.fpscr.Hex &= ~(FPSCR_FI | FPSCR_FR);

  if (common_is_snan(a) || common_is_snan(b))
    SetFPException(ppc_state, FPSCR_VXSNAN);

  const double ps0 = common_approximate_reciprocal(a);
  const double ps1 = common_approximate_reciprocal(b);

  ppc_set_ps(&ppc_state.ps[inst.FD], ps0, ps1);
  ppc_update_fprf_single(&ppc_state, float(ps0));

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_ps_rsqrte(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const double ps0 = ppc_bits_double(ppc_state.ps[inst.FB].ps0);
  const double ps1 = ppc_bits_double(ppc_state.ps[inst.FB].ps1);

  if (ps0 == 0.0 || ps1 == 0.0)
  {
    SetFPException(ppc_state, FPSCR_ZX);
    ppc_state.fpscr.Hex &= ~(FPSCR_FI | FPSCR_FR);
  }

  if (ps0 < 0.0 || ps1 < 0.0)
  {
    SetFPException(ppc_state, FPSCR_VXSQRT);
    ppc_state.fpscr.Hex &= ~(FPSCR_FI | FPSCR_FR);
  }

  if (std::isnan(ps0) || std::isinf(ps0) || std::isnan(ps1) || std::isinf(ps1))
    ppc_state.fpscr.Hex &= ~(FPSCR_FI | FPSCR_FR);

  if (common_is_snan(ps0) || common_is_snan(ps1))
    SetFPException(ppc_state, FPSCR_VXSNAN);

  const float dst_ps0 =
      ForceSingle(ppc_state.fpscr, common_approximate_reciprocal_square_root(ps0));
  const float dst_ps1 =
      ForceSingle(ppc_state.fpscr, common_approximate_reciprocal_square_root(ps1));

  ppc_set_ps(&ppc_state.ps[inst.FD], dst_ps0, dst_ps1);
  ppc_update_fprf_single(&ppc_state, dst_ps0);

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_ps_sub(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];

  const float ps0 = ForceSingle(
      ppc_state.fpscr, NI_sub(ppc_state, ppc_bits_double(a.ps0), ppc_bits_double(b.ps0)).value);
  const float ps1 = ForceSingle(
      ppc_state.fpscr, NI_sub(ppc_state, ppc_bits_double(a.ps1), ppc_bits_double(b.ps1)).value);

  ppc_set_ps(&ppc_state.ps[inst.FD], ps0, ps1);
  ppc_update_fprf_single(&ppc_state, ps0);

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_ps_add(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];

  const float ps0 = ForceSingle(
      ppc_state.fpscr, NI_add(ppc_state, ppc_bits_double(a.ps0), ppc_bits_double(b.ps0)).value);
  const float ps1 = ForceSingle(
      ppc_state.fpscr, NI_add(ppc_state, ppc_bits_double(a.ps1), ppc_bits_double(b.ps1)).value);

  ppc_set_ps(&ppc_state.ps[inst.FD], ps0, ps1);
  ppc_update_fprf_single(&ppc_state, ps0);

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_ps_mul(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& c = ppc_state.ps[inst.FC];

  const double c0 = Force25Bit(ppc_bits_double(c.ps0));
  const double c1 = Force25Bit(ppc_bits_double(c.ps1));

  const float ps0 =
      ForceSingle(ppc_state.fpscr, NI_mul(ppc_state, ppc_bits_double(a.ps0), c0).value);
  const float ps1 =
      ForceSingle(ppc_state.fpscr, NI_mul(ppc_state, ppc_bits_double(a.ps1), c1).value);

  ppc_set_ps(&ppc_state.ps[inst.FD], ps0, ps1);
  ppc_update_fprf_single(&ppc_state, ps0);

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_ps_msub(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];
  const auto& c = ppc_state.ps[inst.FC];

  const float ps0 =
      ForceSingle(ppc_state.fpscr, NI_msub<true>(ppc_state, ppc_bits_double(a.ps0),
                                                 ppc_bits_double(c.ps0), ppc_bits_double(b.ps0))
                                       .value);
  const float ps1 =
      ForceSingle(ppc_state.fpscr, NI_msub<true>(ppc_state, ppc_bits_double(a.ps1),
                                                 ppc_bits_double(c.ps1), ppc_bits_double(b.ps1))
                                       .value);

  ppc_set_ps(&ppc_state.ps[inst.FD], ps0, ps1);
  ppc_update_fprf_single(&ppc_state, ps0);

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_ps_madd(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];
  const auto& c = ppc_state.ps[inst.FC];

  const float ps0 =
      ForceSingle(ppc_state.fpscr, NI_madd<true>(ppc_state, ppc_bits_double(a.ps0),
                                                 ppc_bits_double(c.ps0), ppc_bits_double(b.ps0))
                                       .value);
  const float ps1 =
      ForceSingle(ppc_state.fpscr, NI_madd<true>(ppc_state, ppc_bits_double(a.ps1),
                                                 ppc_bits_double(c.ps1), ppc_bits_double(b.ps1))
                                       .value);

  ppc_set_ps(&ppc_state.ps[inst.FD], ps0, ps1);
  ppc_update_fprf_single(&ppc_state, ps0);

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_ps_nmsub(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];
  const auto& c = ppc_state.ps[inst.FC];

  const float tmp0 =
      ForceSingle(ppc_state.fpscr, NI_msub<true>(ppc_state, ppc_bits_double(a.ps0),
                                                 ppc_bits_double(c.ps0), ppc_bits_double(b.ps0))
                                       .value);
  const float tmp1 =
      ForceSingle(ppc_state.fpscr, NI_msub<true>(ppc_state, ppc_bits_double(a.ps1),
                                                 ppc_bits_double(c.ps1), ppc_bits_double(b.ps1))
                                       .value);

  const float ps0 = std::isnan(tmp0) ? tmp0 : -tmp0;
  const float ps1 = std::isnan(tmp1) ? tmp1 : -tmp1;

  ppc_set_ps(&ppc_state.ps[inst.FD], ps0, ps1);
  ppc_update_fprf_single(&ppc_state, ps0);

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_ps_nmadd(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];
  const auto& c = ppc_state.ps[inst.FC];

  const float tmp0 =
      ForceSingle(ppc_state.fpscr, NI_madd<true>(ppc_state, ppc_bits_double(a.ps0),
                                                 ppc_bits_double(c.ps0), ppc_bits_double(b.ps0))
                                       .value);
  const float tmp1 =
      ForceSingle(ppc_state.fpscr, NI_madd<true>(ppc_state, ppc_bits_double(a.ps1),
                                                 ppc_bits_double(c.ps1), ppc_bits_double(b.ps1))
                                       .value);

  const float ps0 = std::isnan(tmp0) ? tmp0 : -tmp0;
  const float ps1 = std::isnan(tmp1) ? tmp1 : -tmp1;

  ppc_set_ps(&ppc_state.ps[inst.FD], ps0, ps1);
  ppc_update_fprf_single(&ppc_state, ps0);

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_ps_sum0(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];
  const auto& c = ppc_state.ps[inst.FC];

  const float ps0 = ForceSingle(
      ppc_state.fpscr, NI_add(ppc_state, ppc_bits_double(a.ps0), ppc_bits_double(b.ps1)).value);
  const float ps1 = ForceSingle(ppc_state.fpscr, ppc_bits_double(c.ps1));

  ppc_set_ps(&ppc_state.ps[inst.FD], ps0, ps1);
  ppc_update_fprf_single(&ppc_state, ps0);

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_ps_sum1(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];
  const auto& c = ppc_state.ps[inst.FC];

  const float ps0 = ForceSingle(ppc_state.fpscr, ppc_bits_double(c.ps0));
  const float ps1 = ForceSingle(
      ppc_state.fpscr, NI_add(ppc_state, ppc_bits_double(a.ps0), ppc_bits_double(b.ps1)).value);

  ppc_set_ps(&ppc_state.ps[inst.FD], ps0, ps1);
  ppc_update_fprf_single(&ppc_state, ps1);

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_ps_muls0(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& c = ppc_state.ps[inst.FC];

  const double c0 = Force25Bit(ppc_bits_double(c.ps0));
  const float ps0 =
      ForceSingle(ppc_state.fpscr, NI_mul(ppc_state, ppc_bits_double(a.ps0), c0).value);
  const float ps1 =
      ForceSingle(ppc_state.fpscr, NI_mul(ppc_state, ppc_bits_double(a.ps1), c0).value);

  ppc_set_ps(&ppc_state.ps[inst.FD], ps0, ps1);
  ppc_update_fprf_single(&ppc_state, ps0);

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_ps_muls1(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& c = ppc_state.ps[inst.FC];

  const double c1 = Force25Bit(ppc_bits_double(c.ps1));
  const float ps0 =
      ForceSingle(ppc_state.fpscr, NI_mul(ppc_state, ppc_bits_double(a.ps0), c1).value);
  const float ps1 =
      ForceSingle(ppc_state.fpscr, NI_mul(ppc_state, ppc_bits_double(a.ps1), c1).value);

  ppc_set_ps(&ppc_state.ps[inst.FD], ps0, ps1);
  ppc_update_fprf_single(&ppc_state, ps0);

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_ps_madds0(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];
  const auto& c = ppc_state.ps[inst.FC];

  const float ps0 =
      ForceSingle(ppc_state.fpscr, NI_madd<true>(ppc_state, ppc_bits_double(a.ps0),
                                                 ppc_bits_double(c.ps0), ppc_bits_double(b.ps0))
                                       .value);
  const float ps1 =
      ForceSingle(ppc_state.fpscr, NI_madd<true>(ppc_state, ppc_bits_double(a.ps1),
                                                 ppc_bits_double(c.ps0), ppc_bits_double(b.ps1))
                                       .value);

  ppc_set_ps(&ppc_state.ps[inst.FD], ps0, ps1);
  ppc_update_fprf_single(&ppc_state, ps0);

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_ps_madds1(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];
  const auto& c = ppc_state.ps[inst.FC];

  const float ps0 =
      ForceSingle(ppc_state.fpscr, NI_madd<true>(ppc_state, ppc_bits_double(a.ps0),
                                                 ppc_bits_double(c.ps1), ppc_bits_double(b.ps0))
                                       .value);
  const float ps1 =
      ForceSingle(ppc_state.fpscr, NI_madd<true>(ppc_state, ppc_bits_double(a.ps1),
                                                 ppc_bits_double(c.ps1), ppc_bits_double(b.ps1))
                                       .value);

  ppc_set_ps(&ppc_state.ps[inst.FD], ps0, ps1);
  ppc_update_fprf_single(&ppc_state, ps0);

  if (inst.Rc)
    ppc_update_cr1(&ppc_state);
}

void interp_ps_cmpu0(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];

  interp_helper_float_compare_unordered(&ppc_state, inst, ppc_bits_double(a.ps0),
                                        ppc_bits_double(b.ps0));
}

void interp_ps_cmpo0(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];

  interp_helper_float_compare_ordered(&ppc_state, inst, ppc_bits_double(a.ps0),
                                      ppc_bits_double(b.ps0));
}

void interp_ps_cmpu1(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];

  interp_helper_float_compare_unordered(&ppc_state, inst, ppc_bits_double(a.ps1),
                                        ppc_bits_double(b.ps1));
}

void interp_ps_cmpo1(interpreter_t* interpreter, UGeckoInstruction inst)
{
  ppc_state_t& ppc_state = *interpreter->ppc_state;
  const auto& a = ppc_state.ps[inst.FA];
  const auto& b = ppc_state.ps[inst.FB];

  interp_helper_float_compare_ordered(&ppc_state, inst, ppc_bits_double(a.ps1),
                                      ppc_bits_double(b.ps1));
}
