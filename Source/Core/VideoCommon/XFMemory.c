/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/XFMemory.h"

typedef char xf_memory_is_its_registers
      [sizeof(XFMemory) == sizeof(u32) * XFMEM_REGISTERS_END ? 1 : -1];

/* STATE_TO_SAVE */
#if defined(__GNUC__)
XFMemory xfmem __attribute__((aligned(16)));
#elif defined(_MSC_VER)
__declspec(align(16)) XFMemory xfmem;
#else
XFMemory xfmem;
#endif
