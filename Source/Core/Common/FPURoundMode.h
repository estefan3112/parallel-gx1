/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_FPUROUNDMODE_H
#define COMMON_FPUROUNDMODE_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The host's SIMD control state (MXCSR, FPCR) as the guest's FPSCR asks for it. The state
 * belongs to the calling thread; the saved state is one for the whole process. */

/* Takes the calling thread's state as the default the others start from: called before any of
 * them, on the thread whose state that is */
void common_fpu_init(void);

/* rounding_mode is FPSCR.RN: 0 nearest, 1 towards zero, 2 towards +inf, 3 towards -inf.
 * non_ieee_mode is FPSCR.NI: denormal results are flushed to zero. */
void common_fpu_set_simd_mode(uint32_t rounding_mode, bool non_ieee_mode);

/*
 * There are two different flavors of float to int conversion:
 * _mm_cvtps_epi32() and _mm_cvttps_epi32().
 *
 * The first rounds according to the MXCSR rounding bits.
 * The second one always uses round towards zero.
 */
void common_fpu_save_simd_state(void);
void common_fpu_load_simd_state(void);
void common_fpu_load_default_simd_state(void);

#if defined(_M_ARM_64)
/* CPUDetect's answer, for the rounding mode: FEAT_AFP */
int common_cpu_has_afp(void);
#endif

RETRO_END_DECLS

#endif
