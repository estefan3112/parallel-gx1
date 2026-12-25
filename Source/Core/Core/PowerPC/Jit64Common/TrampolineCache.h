/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_JIT64COMMON_TRAMPOLINE_CACHE_H
#define CORE_POWERPC_JIT64COMMON_TRAMPOLINE_CACHE_H

#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Core/PowerPC/Jit64Common/EmuCodeBlock.h"

RETRO_BEGIN_DECLS

/* a bit of a hack; the MMU results in more code ending up in the trampoline cache,
 * because fastmem results in far more backpatches in MMU mode */
#define TRAMPOLINE_CODE_SIZE (1024 * 1024 * 8)
#define TRAMPOLINE_CODE_SIZE_MMU (1024 * 1024 * 32)

/* Writes the slow path of the access of info into e, which holds nothing but these */
const u8 *jit64_generate_trampoline(emu_code_block_t *e, const trampoline_info_t *info);

RETRO_END_DECLS

#endif
