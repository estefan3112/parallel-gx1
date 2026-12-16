/* Copyright 2018 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/FloatUtils.h"

/* +infinity, the quiet NaN of std::numeric_limits, and FLT_MAX as a double, by their bits */
#define FLOAT_UTILS_INFINITY ((uint64_t)0x7FF0000000000000ULL)
#define FLOAT_UTILS_QUIET_NAN ((uint64_t)0x7FF8000000000000ULL)
#define FLOAT_UTILS_FLT_MAX ((uint64_t)0x47EFFFFFE0000000ULL)

uint32_t common_classify_double(double dvalue)
{
   const uint64_t ivalue = common_double_bits(dvalue);
   const uint64_t sign = ivalue & COMMON_DOUBLE_SIGN;
   const uint64_t exp = ivalue & COMMON_DOUBLE_EXP;
   const uint64_t mantissa = ivalue & COMMON_DOUBLE_FRAC;

   /* Nice normalized number */
   if (exp > COMMON_DOUBLE_ZERO && exp < COMMON_DOUBLE_EXP)
      return sign ? PPC_FPCLASS_NN : PPC_FPCLASS_PN;

   if (mantissa)
   {
      if (exp)
         return PPC_FPCLASS_QNAN;
      /* Denormalized number */
      return sign ? PPC_FPCLASS_ND : PPC_FPCLASS_PD;
   }

   /* Infinite */
   if (exp)
      return sign ? PPC_FPCLASS_NINF : PPC_FPCLASS_PINF;

   /* Zero */
   return sign ? PPC_FPCLASS_NZ : PPC_FPCLASS_PZ;
}

uint32_t common_classify_float(float fvalue)
{
   const uint32_t ivalue = common_float_bits(fvalue);
   const uint32_t sign = ivalue & COMMON_FLOAT_SIGN;
   const uint32_t exp = ivalue & COMMON_FLOAT_EXP;
   const uint32_t mantissa = ivalue & COMMON_FLOAT_FRAC;

   /* Nice normalized number */
   if (exp > COMMON_FLOAT_ZERO && exp < COMMON_FLOAT_EXP)
      return sign ? PPC_FPCLASS_NN : PPC_FPCLASS_PN;

   if (mantissa)
   {
      /* Quiet NAN */
      if (exp)
         return PPC_FPCLASS_QNAN;
      /* Denormalized number */
      return sign ? PPC_FPCLASS_ND : PPC_FPCLASS_PD;
   }

   /* Infinite */
   if (exp)
      return sign ? PPC_FPCLASS_NINF : PPC_FPCLASS_PINF;

   /* Zero */
   return sign ? PPC_FPCLASS_NZ : PPC_FPCLASS_PZ;
}

const common_base_and_dec_t common_frsqrte_expected[32] = {
    {0x1a7e800, -0x568}, {0x17cb800, -0x4f3}, {0x1552800, -0x48d}, {0x130c000, -0x435},
    {0x10f2000, -0x3e7}, {0x0eff000, -0x3a2}, {0x0d2e000, -0x365}, {0x0b7c000, -0x32e},
    {0x09e5000, -0x2fc}, {0x0867000, -0x2d0}, {0x06ff000, -0x2a8}, {0x05ab800, -0x283},
    {0x046a000, -0x261}, {0x0339800, -0x243}, {0x0218800, -0x226}, {0x0105800, -0x20b},
    {0x3ffa000, -0x7a4}, {0x3c29000, -0x700}, {0x38aa000, -0x670}, {0x3572000, -0x5f2},
    {0x3279000, -0x584}, {0x2fb7000, -0x524}, {0x2d26000, -0x4cc}, {0x2ac0000, -0x47e},
    {0x2881000, -0x43a}, {0x2665000, -0x3fa}, {0x2468000, -0x3c2}, {0x2287000, -0x38e},
    {0x20c1000, -0x35e}, {0x1f12000, -0x332}, {0x1d79000, -0x30a}, {0x1bf4000, -0x2e6},
};

double common_approximate_reciprocal_square_root(double val)
{
   const int64_t frac_mask = ((int64_t)1 << 52) - 1;
   const int64_t exp_mask = (int64_t)0x7FF << 52;
   int64_t integral = (int64_t)common_double_bits(val);
   int64_t mantissa = integral & frac_mask;
   /* the sign bit */
   const int negative = integral < 0;
   int64_t exponent = integral & exp_mask;
   int64_t exponent_lsb;
   const common_base_and_dec_t *entry;
   int i;

   /* Special case 0 */
   if (mantissa == 0 && exponent == 0)
      return negative ? -common_double_from_bits(FLOAT_UTILS_INFINITY)
                      : common_double_from_bits(FLOAT_UTILS_INFINITY);

   /* Special case NaN-ish numbers */
   if (exponent == exp_mask)
   {
      if (mantissa == 0)
      {
         if (negative)
            return common_double_from_bits(FLOAT_UTILS_QUIET_NAN);
         return 0.0;
      }
      return common_make_quiet(val);
   }

   /* Negative numbers return NaN */
   if (negative)
      return common_double_from_bits(FLOAT_UTILS_QUIET_NAN);

   if (!exponent)
   {
      /* "Normalize" denormal values */
      do
      {
         exponent -= (int64_t)1 << 52;
         mantissa <<= 1;
      } while (!(mantissa & ((int64_t)1 << 52)));
      mantissa &= frac_mask;
      exponent += (int64_t)1 << 52;
   }

   exponent_lsb = exponent & ((int64_t)1 << 52);
   exponent = (((int64_t)0x3FF << 52) - ((exponent - ((int64_t)0x3FE << 52)) / 2)) & exp_mask;
   /* the sign is clear here */
   integral = exponent;

   i = (int)((exponent_lsb | mantissa) >> 37);
   entry = &common_frsqrte_expected[i / 2048];
   integral |= (int64_t)(entry->base + entry->dec * (i % 2048)) << 26;

   return common_double_from_bits((uint64_t)integral);
}

const common_base_and_dec_t common_fres_expected[32] = {
    {0x7ff800, 0x3e1}, {0x783800, 0x3a7}, {0x70ea00, 0x371}, {0x6a0800, 0x340}, {0x638800, 0x313},
    {0x5d6200, 0x2ea}, {0x579000, 0x2c4}, {0x520800, 0x2a0}, {0x4cc800, 0x27f}, {0x47ca00, 0x261},
    {0x430800, 0x245}, {0x3e8000, 0x22a}, {0x3a2c00, 0x212}, {0x360800, 0x1fb}, {0x321400, 0x1e5},
    {0x2e4a00, 0x1d1}, {0x2aa800, 0x1be}, {0x272c00, 0x1ac}, {0x23d600, 0x19b}, {0x209e00, 0x18b},
    {0x1d8800, 0x17c}, {0x1a9000, 0x16e}, {0x17ae00, 0x15b}, {0x14f800, 0x15b}, {0x124400, 0x143},
    {0x0fbe00, 0x143}, {0x0d3800, 0x12d}, {0x0ade00, 0x12d}, {0x088400, 0x11a}, {0x065000, 0x11a},
    {0x041c00, 0x108}, {0x020c00, 0x106},
};

double common_approximate_reciprocal(double val)
{
   const int64_t exp_mask = (int64_t)0x7FF << 52;
   const uint64_t bits = common_double_bits(val);
   /* the sign of val, for the results std::copysign gave */
   const uint64_t val_sign = bits & COMMON_DOUBLE_SIGN;
   int64_t integral = (int64_t)bits;
   const int64_t mantissa = integral & (((int64_t)1 << 52) - 1);
   const int64_t sign = (int64_t)val_sign;
   int64_t exponent = integral & exp_mask;
   const common_base_and_dec_t *entry;
   int i;

   /* Special case 0 */
   if (mantissa == 0 && exponent == 0)
      return common_double_from_bits(val_sign | FLOAT_UTILS_INFINITY);

   /* Special case NaN-ish numbers */
   if (exponent == exp_mask)
   {
      if (mantissa == 0)
         return common_double_from_bits(val_sign);
      return common_make_quiet(val);
   }

   /* Special case small inputs */
   if (exponent < ((int64_t)895 << 52))
      return common_double_from_bits(val_sign | FLOAT_UTILS_FLT_MAX);

   /* Special case large inputs */
   if (exponent >= ((int64_t)1149 << 52))
      return common_double_from_bits(val_sign);

   exponent = ((int64_t)0x7FD << 52) - exponent;

   i = (int)(mantissa >> 37);
   entry = &common_fres_expected[i / 1024];
   integral = sign | exponent;
   integral |= (int64_t)(entry->base - (entry->dec * (i % 1024) + 1) / 2) << 29;

   return common_double_from_bits((uint64_t)integral);
}
