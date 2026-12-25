/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_JIT64COMMON_JIT64_ASM_COMMON_H
#define CORE_POWERPC_JIT64COMMON_JIT64_ASM_COMMON_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Core/PowerPC/Gekko.h"
#include "Core/PowerPC/Jit64Common/EmuCodeBlock.h"
#include "Core/PowerPC/JitCommon/JitAsmCommon.h"

RETRO_BEGIN_DECLS

/* The code of a quantized load or store, in line in a block for one of the 64 scales, or with
 * quantize -1 for the one the GQR in RSCRATCH2 has when it runs. See paired_load_quantized and
 * its like for what they read and leave. */
void jit64_gen_quantized_load(emu_code_block_t *e, bool single, EQuantizeType type, int quantize);
void jit64_gen_quantized_store(emu_code_block_t *e, bool single, EQuantizeType type, int quantize);

/* Writes the routines that are not the dispatcher into e and notes where each is */
void jit64_gen_common_routines(emu_code_block_t *e, CommonAsmRoutinesBase *routines);

RETRO_END_DECLS

#endif
