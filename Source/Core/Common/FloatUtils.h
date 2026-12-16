/* Copyright 2018 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_FLOAT_UTILS_H
#define COMMON_FLOAT_UTILS_H

#include <stdint.h>
#include <string.h>

#include <retro_inline.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The bits of an IEEE double and float. The most significant bit of the fraction is an is-quiet
 * bit on all architectures we care about. */
#define COMMON_DOUBLE_QBIT ((uint64_t)0x0008000000000000ULL)
#define COMMON_DOUBLE_SIGN ((uint64_t)0x8000000000000000ULL)
#define COMMON_DOUBLE_EXP ((uint64_t)0x7FF0000000000000ULL)
#define COMMON_DOUBLE_FRAC ((uint64_t)0x000FFFFFFFFFFFFFULL)
#define COMMON_DOUBLE_ZERO ((uint64_t)0x0000000000000000ULL)
#define COMMON_DOUBLE_EXP_WIDTH 11
#define COMMON_DOUBLE_FRAC_WIDTH 52

#define COMMON_FLOAT_SIGN ((uint32_t)0x80000000u)
#define COMMON_FLOAT_EXP ((uint32_t)0x7F800000u)
#define COMMON_FLOAT_FRAC ((uint32_t)0x007FFFFFu)
#define COMMON_FLOAT_ZERO ((uint32_t)0x00000000u)
#define COMMON_FLOAT_EXP_WIDTH 8
#define COMMON_FLOAT_FRAC_WIDTH 23

/* A value's bits and back, as std::bit_cast has them: memcpy, which compilers make a move */
static INLINE uint64_t common_double_bits(double d)
{
   uint64_t i;
   memcpy(&i, &d, sizeof(i));
   return i;
}

static INLINE double common_double_from_bits(uint64_t i)
{
   double d;
   memcpy(&d, &i, sizeof(d));
   return d;
}

static INLINE uint32_t common_float_bits(float f)
{
   uint32_t i;
   memcpy(&i, &f, sizeof(i));
   return i;
}

static INLINE float common_float_from_bits(uint32_t i)
{
   float f;
   memcpy(&f, &i, sizeof(f));
   return f;
}

static INLINE int common_is_snan(double d)
{
   const uint64_t i = common_double_bits(d);
   return ((i & COMMON_DOUBLE_EXP) == COMMON_DOUBLE_EXP) &&
          ((i & COMMON_DOUBLE_FRAC) != COMMON_DOUBLE_ZERO) &&
          ((i & COMMON_DOUBLE_QBIT) == COMMON_DOUBLE_ZERO);
}

/* A denormal made a zero of its sign */
static INLINE float common_flush_to_zero_float(float f)
{
   uint32_t i = common_float_bits(f);
   if ((i & COMMON_FLOAT_EXP) == 0)
      i &= COMMON_FLOAT_SIGN;
   return common_float_from_bits(i);
}

static INLINE double common_flush_to_zero_double(double d)
{
   uint64_t i = common_double_bits(d);
   if ((i & COMMON_DOUBLE_EXP) == 0)
      i &= COMMON_DOUBLE_SIGN;
   return common_double_from_bits(i);
}

static INLINE double common_make_quiet(double d)
{
   return common_double_from_bits(common_double_bits(d) | COMMON_DOUBLE_QBIT);
}

/* The PowerPC's classes of a value, as FPSCR[FPRF] has them */
enum ppc_fp_class
{
   PPC_FPCLASS_QNAN = 0x11,
   PPC_FPCLASS_NINF = 0x9,
   PPC_FPCLASS_NN   = 0x8,
   PPC_FPCLASS_ND   = 0x18,
   PPC_FPCLASS_NZ   = 0x12,
   PPC_FPCLASS_PZ   = 0x2,
   PPC_FPCLASS_PD   = 0x14,
   PPC_FPCLASS_PN   = 0x4,
   PPC_FPCLASS_PINF = 0x5
};

/* Uses PowerPC conventions for the return value, so it can be used directly in CPU
 * emulation. */
uint32_t common_classify_double(double dvalue);
uint32_t common_classify_float(float fvalue);

/* A step of the PowerPC's estimate tables: the JITs index them 8 bytes an entry */
typedef struct common_base_and_dec
{
   int base;
   int dec;
} common_base_and_dec_t;

extern const common_base_and_dec_t common_frsqrte_expected[32];
extern const common_base_and_dec_t common_fres_expected[32];

/* PowerPC approximation algorithms: frsqrte, and fres and ps_res */
double common_approximate_reciprocal_square_root(double val);
double common_approximate_reciprocal(double val);

#ifdef __cplusplus
}
#endif

#endif
