/* Copyright 2008 Dolphin Emulator Project
 * Copyright 2005 Duddie
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_DSP_DSP_DISASSEMBLER_H
#define CORE_DSP_DSP_DISASSEMBLER_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"

RETRO_BEGIN_DECLS

/* The longest line there is, with its end */
#define DSP_DISASSEMBLER_LINE_SIZE 256

/* Disassembles the instruction at *pc of size words of big endian code into line, and moves *pc
 * past it. The PC is wrapped such that 0x0000 and 0x8000 both point to the start of the code.
 * false when the code ends in the middle of it. */
bool dsp_disassemble(char *line, const u8 *code, size_t size, u16 *pc);

/* Writes a microcode of size_in_bytes, and its disassembly, to the DSP's dump directory, named
 * after its crc; false when a file could not be written or the code ends in the middle of an
 * instruction. */
bool dsp_dump_code(const u8 *code, size_t size_in_bytes, u32 crc);

RETRO_END_DECLS

#endif
