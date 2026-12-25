/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_JIT64COMMON_JIT64_CONSTANTS_H
#define CORE_POWERPC_JIT64COMMON_JIT64_CONSTANTS_H

#include "Common/x64Reg.h"

/* RSCRATCH and RSCRATCH2 are always scratch registers and can be used without
 * limitation. */
#define RSCRATCH RAX
#define RSCRATCH2 RDX
/* RSCRATCH_EXTRA may be in the allocation order, so it has to be flushed
 * before use. */
#define RSCRATCH_EXTRA RCX
/* RMEM points to the start of emulated memory. */
#define RMEM RBX
/* RPPCSTATE points to ppcState + 0x80.  It's offset because we want to be able
 * to address as much as possible in a one-byte offset form. */
#define RPPCSTATE RBP

/* Bytes of code for the blocks */
#define JIT64_CODE_SIZE (1024 * 1024 * 128)

#endif
