/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_JIT64_JIT_ASM_H
#define CORE_POWERPC_JIT64_JIT_ASM_H

#include <retro_common_api.h>

#include "Core/PowerPC/Jit64Common/EmuCodeBlock.h"
#include "Core/PowerPC/JitCommon/JitAsmCommon.h"

RETRO_BEGIN_DECLS

/* In Dolphin, we don't use inline assembly. Instead, we generate all machine-near
 * code at runtime. In the case of fixed code like this, after writing it, we write
 * protect the memory, essentially making it work just like precompiled code.
 *
 * There are some advantages to this approach:
 *   1) No need to setup an external assembler in the build.
 *   2) Cross platform, as long as it's x86/x64.
 *   3) Can optimize code at runtime for the specific CPU model.
 * There aren't really any disadvantages other than having to maintain a x86 emitter,
 * which we have to do anyway :)
 *
 * To add a new asm routine, just add it to CommonAsmRoutinesBase, and add the code to
 * jit64_gen_common_routines. Also, possibly increase the size of the code buffer. */

/* NOTE: When making large additions to the AsmCommon code, you might
 * want to ensure this number is big enough. */
#define JIT64_ASM_CODE_SIZE 16384

/* The dispatcher and the common routines, into e, which has JIT64_ASM_CODE_SIZE bytes: the first
 * time, and again over them after the blocks went */
void jit64_asm_init(emu_code_block_t *e, CommonAsmRoutinesBase *routines);
void jit64_asm_regenerate(emu_code_block_t *e, CommonAsmRoutinesBase *routines);

/* Code that drops what the BLR optimization left on the stack */
void jit64_reset_stack(x64_emitter_t *emit);

RETRO_END_DECLS

#endif
