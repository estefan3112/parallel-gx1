// Copyright 2015 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/Arm64Emitter.h"
#include "Common/BitSet.h"
#include "Common/Common.h"

#include "Core/HW/MMIO.h"

namespace Core
{
class System;
}

void SwapPairs(arm64_emitter_t* emit, ARM64Reg dst_reg, ARM64Reg src_reg, u32 flags);

void ByteswapAfterLoad(arm64_emitter_t* emit, ARM64Reg dst_reg, ARM64Reg src_reg, u32 flags,
                       bool is_reversed, bool is_extended);

ARM64Reg ByteswapBeforeStore(arm64_emitter_t* emit, ARM64Reg tmp_reg, ARM64Reg src_reg, u32 flags,
                             bool want_reversed);

void MMIOLoadToReg(Core::System& system, mmio_mapping_t* mmio, arm64_emitter_t* emit,
                   BitSet32 gprs_in_use, BitSet32 fprs_in_use, ARM64Reg dst_reg, u32 address,
                   u32 flags);

void MMIOWriteRegToAddr(Core::System& system, mmio_mapping_t* mmio, arm64_emitter_t* emit,
                        BitSet32 gprs_in_use, BitSet32 fprs_in_use, ARM64Reg src_reg, u32 address,
                        u32 flags);
