/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Additional copyrights go to Duddie (c) 2005 (duddie@walla.com) */

#ifndef CORE_DSP_DSP_TABLES_H
#define CORE_DSP_DSP_TABLES_H

#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "Core/DSP/DSPCore.h"

RETRO_BEGIN_DECLS

/* The non-ADDR ones that end with _D are the opposite one - if the bit specify
 * ACC0, then ACC_D will be ACC1. */

/* The values of these are very important.
 * For the reg ones, the value >> 8 is the base register.
 * & 0x80  means it's a "D". */

enum
{
   P_NONE = 0x0000,
   P_VAL = 0x0001,
   P_IMM = 0x0002,
   P_MEM = 0x0003,
   P_STR = 0x0004,
   P_ADDR_I = 0x0005,
   P_ADDR_D = 0x0006,
   P_REG = 0x8000,
   P_REG04 = P_REG | (DSP_REG_IX0 << 8),
   P_REG08 = P_REG | (DSP_REG_WR0 << 8),
   P_REG18 = P_REG | (DSP_REG_AXL0 << 8),
   P_REGM18 = P_REG | (DSP_REG_AXL0 << 8) | 0x10, /* used in multiply instructions */
   P_REG19 = P_REG | (DSP_REG_AXL1 << 8),
   P_REGM19 = P_REG | (DSP_REG_AXL1 << 8) | 0x10, /* used in multiply instructions */
   P_REG1A = P_REG | (DSP_REG_AXH0 << 8) | 0x80,
   /* P_ACC       = P_REG | 0x1c10, // used for global accum (gcdsptool's value) */
   P_ACCL = P_REG | (DSP_REG_ACL0 << 8),         /* used for low part of accum */
   P_REG1C = P_REG | (DSP_REG_ACL0 << 8) | 0x10, /* gcdsptool calls this P_ACCLM */
   P_ACCM = P_REG | (DSP_REG_ACM0 << 8),         /* used for mid part of accum */
   /* The following are not in gcdsptool */
   P_ACCM_D = P_REG | (DSP_REG_ACM0 << 8) | 0x80,
   P_ACC = P_REG | (DSP_REG_ACC0_FULL << 8), /* used for full accum. */
   P_ACCH = P_REG | (DSP_REG_ACH0 << 8),     /* used for high part of accum */
   P_ACC_D = P_REG | (DSP_REG_ACC0_FULL << 8) | 0x80,
   P_AX = P_REG | (DSP_REG_AX0_FULL << 8),
   P_REGS_MASK = 0x03f80, /* gcdsptool's value = 0x01f80 */
   P_REF = P_REG | 0x4000,
   P_PRG = P_REF | P_REG
};

typedef struct dsp_opcode_param
{
   u16 type;
   u8 size;
   u8 loc;
   s8 lshift;
   u16 mask;
} dsp_opcode_param_t;

/* What an opcode is */
enum
{
   DSP_OP_EXTENDED = 0x01, /* it may have an extended opcode */
   DSP_OP_BRANCH = 0x02,
   DSP_OP_UNCOND_BRANCH = 0x04,
   DSP_OP_READS_PC = 0x08,
   DSP_OP_UPDATES_SR = 0x10
};

typedef struct dsp_opcode
{
   const char *name;
   u16 opcode;
   u16 opcode_mask;

   u8 size;
   u8 param_count;
   dsp_opcode_param_t params[3];
   u8 flags; /* DSP_OP_* */
} dsp_opcode_t;

/* The predefined labels of the hardware registers, from 0xffa0 on, and of the registers;
 * description NULL for one with no name */
typedef struct dsp_label
{
   u16 addr;
   const char *name;
   const char *description;
} dsp_label_t;

extern const dsp_label_t pdlabels[96];
extern const dsp_label_t regnames[36];

/* Every opcode, the last one for those that are none, and where each instruction's is */
#define DSP_OPCODE_COUNT 230
extern const dsp_opcode_t dsp_opcodes[DSP_OPCODE_COUNT + 1];
extern u8 dsp_opcode_index[65536];

/* Fills the latter, once; before anything runs */
void dsp_init_opcodes(void);

static INLINE const dsp_opcode_t *dsp_opcode(u16 inst)
{
   return &dsp_opcodes[dsp_opcode_index[inst]];
}

/* The extended opcode of the low byte of an instruction (seven bits for 0x3000 to 0x3fff) */
const dsp_opcode_t *dsp_extended_opcode(u16 inst);

RETRO_END_DECLS

#endif
