/* Copyright 2018 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_INLINE_H
#define COMMON_INLINE_H

#include <retro_inline.h>

#if defined(_MSC_VER)
#define DOLPHIN_FORCE_INLINE __forceinline
#else
#define DOLPHIN_FORCE_INLINE INLINE __attribute__((always_inline))
#endif

#endif
