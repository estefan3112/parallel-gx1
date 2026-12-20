// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>

#include "Common/x64Reg.h"

// RSCRATCH and RSCRATCH2 are always scratch registers and can be used without
// limitation.
constexpr X64Reg RSCRATCH = RAX;
constexpr X64Reg RSCRATCH2 = RDX;
// RSCRATCH_EXTRA may be in the allocation order, so it has to be flushed
// before use.
constexpr X64Reg RSCRATCH_EXTRA = RCX;
// RMEM points to the start of emulated memory.
constexpr X64Reg RMEM = RBX;
// RPPCSTATE points to ppcState + 0x80.  It's offset because we want to be able
// to address as much as possible in a one-byte offset form.
constexpr X64Reg RPPCSTATE = RBP;

constexpr size_t CODE_SIZE = 1024 * 1024 * 128;
