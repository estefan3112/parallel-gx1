/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_JITARM64_JIT_UTIL_H
#define CORE_POWERPC_JITARM64_JIT_UTIL_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/Arm64Emitter.h"
#include "Common/CommonTypes.h"
#include "Core/HW/MMIO.h"
#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

/* flags: those of BackPatch.h */

/* Undoes that a pair was byteswapped as a whole, instead of each half */
void jit_arm64_swap_pairs(arm64_emitter_t *emit, ARM64Reg dst_reg, ARM64Reg src_reg, u32 flags);

/* What was loaded into src_reg goes to dst_reg as the instruction wants it. is_reversed: it is as
 * it was in the guest's memory. is_extended: a load that sign extends has done so. */
void jit_arm64_byteswap_after_load(arm64_emitter_t *emit, ARM64Reg dst_reg, ARM64Reg src_reg,
      u32 flags, bool is_reversed, bool is_extended);

/* Returns the register to store: src_reg, or tmp_reg with the bytes the other way around */
ARM64Reg jit_arm64_byteswap_before_store(
      arm64_emitter_t *emit, ARM64Reg tmp_reg, ARM64Reg src_reg, u32 flags, bool want_reversed);

/* The load from a MMIO register into dst_reg, extended to 32 bits: a constant, a load from the
 * register's backing memory, or a call to its read function. W30 is the caller's to give. */
void jit_arm64_mmio_load_to_reg(core_system_t *system, mmio_mapping_t *mmio, arm64_emitter_t *emit,
      u32 gprs_in_use, u32 fprs_in_use, ARM64Reg dst_reg, u32 address, u32 flags);

/* The store of src_reg to a MMIO register: nothing, a store to the register's backing memory,
 * or a call to its write function. W1 and W30 are the caller's to give. */
void jit_arm64_mmio_write_reg(core_system_t *system, mmio_mapping_t *mmio, arm64_emitter_t *emit,
      u32 gprs_in_use, u32 fprs_in_use, ARM64Reg src_reg, u32 address, u32 flags);

RETRO_END_DECLS

#endif
