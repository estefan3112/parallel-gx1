/* Copyright 2018 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/DSP/Jit/x64/DSPEmitter.h"

#include <string.h>

typedef struct dspjit_op_info
{
   u16 opcode;
   u16 opcode_mask;
   dspjit_fn_t function;
} dspjit_op_info_t;

static const dspjit_op_info_t s_opcodes[125] =
{
   {0x0000, 0xfffc, dspjit_nop},

   {0x0004, 0xfffc, dspjit_dar},
   {0x0008, 0xfffc, dspjit_iar},
   {0x000c, 0xfffc, dspjit_subarn},
   {0x0010, 0xfff0, dspjit_addarn},

   {0x0021, 0xffff, dspjit_halt},

   {0x02d0, 0xfff0, dspjit_ret},

   {0x02f0, 0xfff0, dspjit_rti},

   {0x02b0, 0xfff0, dspjit_call},

   {0x0270, 0xfff0, dspjit_ifcc},

   {0x0290, 0xfff0, dspjit_jcc},

   {0x1700, 0xff10, dspjit_jmprcc},

   {0x1710, 0xff10, dspjit_callr},

   {0x1200, 0xff00, dspjit_sbclr},
   {0x1300, 0xff00, dspjit_sbset},

   {0x1400, 0xfec0, dspjit_lsl},
   {0x1440, 0xfec0, dspjit_lsr},
   {0x1480, 0xfec0, dspjit_asl},
   {0x14c0, 0xfec0, dspjit_asr},

   /* These two were discovered by ector */
   {0x02ca, 0xffff, dspjit_lsrn},
   {0x02cb, 0xffff, dspjit_asrn},

   {0x0080, 0xffe0, dspjit_lri},
   {0x00c0, 0xffe0, dspjit_lr},
   {0x00e0, 0xffe0, dspjit_sr},

   {0x1c00, 0xfc00, dspjit_mrr},

   {0x1600, 0xff00, dspjit_si},

   {0x0400, 0xfe00, dspjit_addis},
   {0x0600, 0xfe00, dspjit_cmpis},
   {0x0800, 0xf800, dspjit_lris},

   {0x0200, 0xfeff, dspjit_addi},
   {0x0220, 0xfeff, dspjit_xori},
   {0x0240, 0xfeff, dspjit_andi},
   {0x0260, 0xfeff, dspjit_ori},
   {0x0280, 0xfeff, dspjit_cmpi},

   {0x02a0, 0xfeff, dspjit_andf},
   {0x02c0, 0xfeff, dspjit_andcf},

   {0x0210, 0xfefc, dspjit_ilrr},
   {0x0214, 0xfefc, dspjit_ilrr},
   {0x0218, 0xfefc, dspjit_ilrr},
   {0x021c, 0xfefc, dspjit_ilrr},

   /* LOOPS */
   {0x0040, 0xffe0, dspjit_loop},
   {0x0060, 0xffe0, dspjit_bloop},
   {0x1000, 0xff00, dspjit_loopi},
   {0x1100, 0xff00, dspjit_bloopi},

   /* Load and store value pointed by indexing reg and increment; LRR/SRR variants */
   {0x1800, 0xff80, dspjit_lrr},
   {0x1880, 0xff80, dspjit_lrr},
   {0x1900, 0xff80, dspjit_lrr},
   {0x1980, 0xff80, dspjit_lrr},

   {0x1a00, 0xff80, dspjit_srr},
   {0x1a80, 0xff80, dspjit_srr},
   {0x1b00, 0xff80, dspjit_srr},
   {0x1b80, 0xff80, dspjit_srr},

   /* 2 */
   {0x2000, 0xf800, dspjit_lrs},
   {0x2800, 0xfe00, dspjit_srsh},
   {0x2c00, 0xfc00, dspjit_srs},

   /* opcodes that can be extended */

   /* 3 - main opcode defined by 9 bits, extension defined by last 7 bits!! */
   {0x3000, 0xfc80, dspjit_xorr},
   {0x3400, 0xfc80, dspjit_andr},
   {0x3800, 0xfc80, dspjit_orr},
   {0x3c00, 0xfe80, dspjit_andc},
   {0x3e00, 0xfe80, dspjit_orc},
   {0x3080, 0xfe80, dspjit_xorc},
   {0x3280, 0xfe80, dspjit_notc},
   {0x3480, 0xfc80, dspjit_lsrnrx},
   {0x3880, 0xfc80, dspjit_asrnrx},
   {0x3c80, 0xfe80, dspjit_lsrnr},
   {0x3e80, 0xfe80, dspjit_asrnr},

   /* 4 */
   {0x4000, 0xf800, dspjit_addr},
   {0x4800, 0xfc00, dspjit_addax},
   {0x4c00, 0xfe00, dspjit_add},
   {0x4e00, 0xfe00, dspjit_addp},

   /* 5 */
   {0x5000, 0xf800, dspjit_subr},
   {0x5800, 0xfc00, dspjit_subax},
   {0x5c00, 0xfe00, dspjit_sub},
   {0x5e00, 0xfe00, dspjit_subp},

   /* 6 */
   {0x6000, 0xf800, dspjit_movr},
   {0x6800, 0xfc00, dspjit_movax},
   {0x6c00, 0xfe00, dspjit_mov},
   {0x6e00, 0xfe00, dspjit_movp},

   /* 7 */
   {0x7000, 0xfc00, dspjit_addaxl},
   {0x7400, 0xfe00, dspjit_incm},
   {0x7600, 0xfe00, dspjit_inc},
   {0x7800, 0xfe00, dspjit_decm},
   {0x7a00, 0xfe00, dspjit_dec},
   {0x7c00, 0xfe00, dspjit_neg},
   {0x7e00, 0xfe00, dspjit_movnp},

   /* 8 */
   {0x8000, 0xf700, dspjit_nx},
   {0x8100, 0xf700, dspjit_clr},
   {0x8200, 0xff00, dspjit_cmp},
   {0x8300, 0xff00, dspjit_mulaxh},
   {0x8400, 0xff00, dspjit_clrp},
   {0x8500, 0xff00, dspjit_tstprod},
   {0x8600, 0xfe00, dspjit_tstaxh},
   {0x8a00, 0xff00, dspjit_srbith},
   {0x8b00, 0xff00, dspjit_srbith},
   {0x8c00, 0xff00, dspjit_srbith},
   {0x8d00, 0xff00, dspjit_srbith},
   {0x8e00, 0xff00, dspjit_srbith},
   {0x8f00, 0xff00, dspjit_srbith},

   /* 9 */
   {0x9000, 0xf700, dspjit_mul},
   {0x9100, 0xf700, dspjit_asr16},
   {0x9200, 0xf600, dspjit_mulmvz},
   {0x9400, 0xf600, dspjit_mulac},
   {0x9600, 0xf600, dspjit_mulmv},

   /* A-B */
   {0xa000, 0xe700, dspjit_mulx},
   {0xa100, 0xf700, dspjit_abs},
   {0xa200, 0xe600, dspjit_mulxmvz},
   {0xa400, 0xe600, dspjit_mulxac},
   {0xa600, 0xe600, dspjit_mulxmv},
   {0xb100, 0xf700, dspjit_tst},

   /* C-D */
   {0xc000, 0xe700, dspjit_mulc},
   {0xc100, 0xe700, dspjit_cmpaxh},
   {0xc200, 0xe600, dspjit_mulcmvz},
   {0xc400, 0xe600, dspjit_mulcac},
   {0xc600, 0xe600, dspjit_mulcmv},

   /* E */
   {0xe000, 0xfc00, dspjit_maddx},
   {0xe400, 0xfc00, dspjit_msubx},
   {0xe800, 0xfc00, dspjit_maddc},
   {0xec00, 0xfc00, dspjit_msubc},

   /* F */
   {0xf000, 0xfe00, dspjit_lsl16},
   {0xf200, 0xfe00, dspjit_madd},
   {0xf400, 0xfe00, dspjit_lsr16},
   {0xf600, 0xfe00, dspjit_msub},
   {0xf800, 0xfc00, dspjit_addpaxz},
   {0xfc00, 0xfe00, dspjit_clrl},
   {0xfe00, 0xfe00, dspjit_movpz}
};

static const dspjit_op_info_t s_opcodes_ext[11] =
{
   {0x0000, 0x00fc, dspjit_nop},

   {0x0004, 0x00fc, dspjit_dr},
   {0x0008, 0x00fc, dspjit_ir},
   {0x000c, 0x00fc, dspjit_nr},
   {0x0010, 0x00f0, dspjit_mv},

   /* with the ones that add an indexing register */
   {0x0020, 0x00e0, dspjit_s},
   {0x0040, 0x00c0, dspjit_l},
   {0x0080, 0x00c2, dspjit_ls},
   {0x0082, 0x00c2, dspjit_sl},
   {0x00c3, 0x00c3, dspjit_ldax},
   {0x00c0, 0x00c0, dspjit_ld}
};

/* Every opcode's and extended opcode's place in the tables above, NO_FUNCTION for one that the
 * interpreter runs */
#define NO_FUNCTION 0xff
static u8 s_op_index[65536];
static u8 s_ext_op_index[256];
static bool s_tables_initialized = false;

dspjit_fn_t dspjit_get_op(u16 inst)
{
   const unsigned i = s_op_index[inst];
   return i == NO_FUNCTION ? NULL : s_opcodes[i].function;
}

dspjit_fn_t dspjit_get_ext_op(u16 inst)
{
   /* a seven-bit extension */
   const unsigned i = s_ext_op_index[(inst >> 12) == 0x3 ? inst & 0x7F : inst & 0xFF];
   return i == NO_FUNCTION ? NULL : s_opcodes_ext[i].function;
}

/* The place of the first entry whose masked opcode matches */
static u8 dspjit_find_function(unsigned opcode, const dspjit_op_info_t *table, unsigned count)
{
   unsigned i;
   for (i = 0; i < count; i++)
   {
      if ((opcode & table[i].opcode_mask) == table[i].opcode)
         return (u8)i;
   }
   return NO_FUNCTION;
}

void dspjit_init_instruction_tables(void)
{
   unsigned i;
   if (s_tables_initialized)
      return;

   for (i = 0; i < 256; i++)
      s_ext_op_index[i] = dspjit_find_function(
            i, s_opcodes_ext, sizeof(s_opcodes_ext) / sizeof(s_opcodes_ext[0]));
   for (i = 0; i < 65536; i++)
      s_op_index[i] =
            dspjit_find_function(i, s_opcodes, sizeof(s_opcodes) / sizeof(s_opcodes[0]));

   s_tables_initialized = true;
}
