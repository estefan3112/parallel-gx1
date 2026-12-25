/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/BPMemory.h"

typedef char bp_memory_is_its_registers[sizeof(BPMemory) == sizeof(u32) * 0x100 ? 1 : -1];
typedef char tex_unit_is_its_registers
      [sizeof(TexUnit) == sizeof(u32) * 4 * 7 + sizeof(u32) ? 1 : -1];

union float_bits
{
   u32 u;
   float f;
};

/* BP state
 * STATE_TO_SAVE */
BPMemory bpmem;

/* A fog parameter's float: its 11 bits of mantissa are the upper of 23 */
static float fog_param_value(u32 sign, u32 exponent, u32 mantissa)
{
   union float_bits bits;
   bits.u = (sign << 31) | (exponent << 23) | (mantissa << 12);
   return bits.f;
}

/* Whether both a and c are infinity or NaN. On hardware, this results in the following colors:
 *
 * -------------------------------------------------------
 * |   A   |   C   |  Result  |   A   |   C   |  Result  |
 * -------------------------------------------------------
 * |  inf  |  inf  |  Fogged  |  inf  |  nan  |  Fogged  |
 * |  inf  | -inf  | Unfogged |  inf  | -nan  | Unfogged |
 * | -inf  |  inf  | Unfogged | -inf  |  nan  | Unfogged |
 * | -inf  | -inf  | Unfogged | -inf  | -nan  | Unfogged |
 * -------------------------------------------------------
 * |  nan  |  inf  |  Fogged  |  nan  |  nan  |  Fogged  |
 * |  nan  | -inf  | Unfogged |  nan  | -nan  | Unfogged |
 * | -nan  |  inf  | Unfogged | -nan  |  nan  | Unfogged |
 * | -nan  | -inf  | Unfogged | -nan  | -nan  | Unfogged |
 * -------------------------------------------------------
 *
 * This is replicated by A=0, and C=-inf for the inf/inf case, otherwise inf: no NaN is passed to
 * the GPU, and -inf/inf clamp to 0/1 respectively. */
static bool fog_params_are_nan(const FogParams *fog)
{
   return fog->a.exp == 255 && fog->c_proj_fsel.c_exp == 255;
}

float fog_params_a(const FogParams *fog)
{
   if (fog_params_are_nan(fog))
      return 0.0f;
   return fog_param_value(fog->a.sign, fog->a.exp, fog->a.mant);
}

float fog_params_c(const FogParams *fog)
{
   if (fog_params_are_nan(fog))
      return fog_param_value(!fog->a.sign && !fog->c_proj_fsel.c_sign, 255, 0);
   return fog_param_value(
         fog->c_proj_fsel.c_sign, fog->c_proj_fsel.c_exp, fog->c_proj_fsel.c_mant);
}
