/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_X64_ABI_H
#define COMMON_X64_ABI_H

#include "Common/x64Reg.h"

/* x64 ABIs:
 *
 * Saved registers and the registers holding the first parameters differ between the two.
 * A set of registers is a mask of 32 bits: bit n for general register n, bit 16 + n for XMMn. */

#define ABI_ALL_FPRS 0xffff0000u
#define ABI_ALL_GPRS 0x0000ffffu

#define ABI_REG_BIT(reg) (1u << (reg))

#ifdef _WIN32 /* 64-bit Windows - the really exotic calling convention */

#define ABI_PARAM1 RCX
#define ABI_PARAM2 RDX
#define ABI_PARAM3 R8
#define ABI_PARAM4 R9

/* xmm0-xmm15 use the upper 16 bits in the functions that push/pop registers. */
#define ABI_ALL_CALLER_SAVED \
   (ABI_REG_BIT(RAX) | ABI_REG_BIT(RCX) | ABI_REG_BIT(RDX) | ABI_REG_BIT(R8) | ABI_REG_BIT(R9) | \
    ABI_REG_BIT(R10) | ABI_REG_BIT(R11) | ABI_REG_BIT(XMM0 + 16) | ABI_REG_BIT(XMM1 + 16) | \
    ABI_REG_BIT(XMM2 + 16) | ABI_REG_BIT(XMM3 + 16) | ABI_REG_BIT(XMM4 + 16) | \
    ABI_REG_BIT(XMM5 + 16))

#else /* 64-bit Unix / OS X */

#define ABI_PARAM1 RDI
#define ABI_PARAM2 RSI
#define ABI_PARAM3 RDX
#define ABI_PARAM4 RCX
#define ABI_PARAM5 R8
#define ABI_PARAM6 R9

/* FIXME: avoid pushing all 16 XMM registers when possible? most functions we call probably
 * don't actually clobber them. */
#define ABI_ALL_CALLER_SAVED \
   (ABI_REG_BIT(RAX) | ABI_REG_BIT(RCX) | ABI_REG_BIT(RDX) | ABI_REG_BIT(RDI) | ABI_REG_BIT(RSI) | \
    ABI_REG_BIT(R8) | ABI_REG_BIT(R9) | ABI_REG_BIT(R10) | ABI_REG_BIT(R11) | ABI_ALL_FPRS)

#endif /* _WIN32 */

#define ABI_ALL_CALLEE_SAVED (~ABI_ALL_CALLER_SAVED)

#define ABI_RETURN RAX

#endif
