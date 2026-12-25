/* Copyright 2018 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/DSP/Interpreter/DSPInterpreter.h"

#include <stddef.h>

typedef struct dspint_op_info
{
   u16 opcode;
   u16 opcode_mask;
   dspint_fn_t function;
} dspint_op_info_t;

static const dspint_op_info_t s_opcodes[125] =
{
   {0x0000, 0xfffc, dspint_nop},

   {0x0004, 0xfffc, dspint_dar},
   {0x0008, 0xfffc, dspint_iar},
   {0x000c, 0xfffc, dspint_subarn},
   {0x0010, 0xfff0, dspint_addarn},

   {0x0021, 0xffff, dspint_halt},

   {0x02d0, 0xfff0, dspint_ret},

   {0x02f0, 0xfff0, dspint_rti},

   {0x02b0, 0xfff0, dspint_call},

   {0x0270, 0xfff0, dspint_ifcc},

   {0x0290, 0xfff0, dspint_jcc},

   {0x1700, 0xff10, dspint_jmprcc},

   {0x1710, 0xff10, dspint_callr},

   {0x1200, 0xff00, dspint_sbclr},
   {0x1300, 0xff00, dspint_sbset},

   {0x1400, 0xfec0, dspint_lsl},
   {0x1440, 0xfec0, dspint_lsr},
   {0x1480, 0xfec0, dspint_asl},
   {0x14c0, 0xfec0, dspint_asr},

   /* these two were discovered by ector */
   {0x02ca, 0xffff, dspint_lsrn},
   {0x02cb, 0xffff, dspint_asrn},

   {0x0080, 0xffe0, dspint_lri},
   {0x00c0, 0xffe0, dspint_lr},
   {0x00e0, 0xffe0, dspint_sr},

   {0x1c00, 0xfc00, dspint_mrr},

   {0x1600, 0xff00, dspint_si},

   {0x0400, 0xfe00, dspint_addis},
   {0x0600, 0xfe00, dspint_cmpis},
   {0x0800, 0xf800, dspint_lris},

   {0x0200, 0xfeff, dspint_addi},
   {0x0220, 0xfeff, dspint_xori},
   {0x0240, 0xfeff, dspint_andi},
   {0x0260, 0xfeff, dspint_ori},
   {0x0280, 0xfeff, dspint_cmpi},

   {0x02a0, 0xfeff, dspint_andf},
   {0x02c0, 0xfeff, dspint_andcf},

   {0x0210, 0xfefc, dspint_ilrr},
   {0x0214, 0xfefc, dspint_ilrrd},
   {0x0218, 0xfefc, dspint_ilrri},
   {0x021c, 0xfefc, dspint_ilrrn},

   /* LOOPS */
   {0x0040, 0xffe0, dspint_loop},
   {0x0060, 0xffe0, dspint_bloop},
   {0x1000, 0xff00, dspint_loopi},
   {0x1100, 0xff00, dspint_bloopi},

   /* load and store value pointed by indexing reg and increment; LRR/SRR variants */
   {0x1800, 0xff80, dspint_lrr},
   {0x1880, 0xff80, dspint_lrrd},
   {0x1900, 0xff80, dspint_lrri},
   {0x1980, 0xff80, dspint_lrrn},

   {0x1a00, 0xff80, dspint_srr},
   {0x1a80, 0xff80, dspint_srrd},
   {0x1b00, 0xff80, dspint_srri},
   {0x1b80, 0xff80, dspint_srrn},

   /* 2 */
   {0x2000, 0xf800, dspint_lrs},
   {0x2800, 0xfe00, dspint_srsh},
   {0x2c00, 0xfc00, dspint_srs},

   /* opcodes that can be extended */

   /* 3 - main opcode defined by 9 bits, extension defined by last 7 bits!! */
   {0x3000, 0xfc80, dspint_xorr},
   {0x3400, 0xfc80, dspint_andr},
   {0x3800, 0xfc80, dspint_orr},
   {0x3c00, 0xfe80, dspint_andc},
   {0x3e00, 0xfe80, dspint_orc},
   {0x3080, 0xfe80, dspint_xorc},
   {0x3280, 0xfe80, dspint_notc},
   {0x3480, 0xfc80, dspint_lsrnrx},
   {0x3880, 0xfc80, dspint_asrnrx},
   {0x3c80, 0xfe80, dspint_lsrnr},
   {0x3e80, 0xfe80, dspint_asrnr},

   /* 4 */
   {0x4000, 0xf800, dspint_addr},
   {0x4800, 0xfc00, dspint_addax},
   {0x4c00, 0xfe00, dspint_add},
   {0x4e00, 0xfe00, dspint_addp},

   /* 5 */
   {0x5000, 0xf800, dspint_subr},
   {0x5800, 0xfc00, dspint_subax},
   {0x5c00, 0xfe00, dspint_sub},
   {0x5e00, 0xfe00, dspint_subp},

   /* 6 */
   {0x6000, 0xf800, dspint_movr},
   {0x6800, 0xfc00, dspint_movax},
   {0x6c00, 0xfe00, dspint_mov},
   {0x6e00, 0xfe00, dspint_movp},

   /* 7 */
   {0x7000, 0xfc00, dspint_addaxl},
   {0x7400, 0xfe00, dspint_incm},
   {0x7600, 0xfe00, dspint_inc},
   {0x7800, 0xfe00, dspint_decm},
   {0x7a00, 0xfe00, dspint_dec},
   {0x7c00, 0xfe00, dspint_neg},
   {0x7e00, 0xfe00, dspint_movnp},

   /* 8 */
   {0x8000, 0xf700, dspint_nx},
   {0x8100, 0xf700, dspint_clr},
   {0x8200, 0xff00, dspint_cmp},
   {0x8300, 0xff00, dspint_mulaxh},
   {0x8400, 0xff00, dspint_clrp},
   {0x8500, 0xff00, dspint_tstprod},
   {0x8600, 0xfe00, dspint_tstaxh},
   {0x8a00, 0xff00, dspint_srbith},
   {0x8b00, 0xff00, dspint_srbith},
   {0x8c00, 0xff00, dspint_srbith},
   {0x8d00, 0xff00, dspint_srbith},
   {0x8e00, 0xff00, dspint_srbith},
   {0x8f00, 0xff00, dspint_srbith},

   /* 9 */
   {0x9000, 0xf700, dspint_mul},
   {0x9100, 0xf700, dspint_asr16},
   {0x9200, 0xf600, dspint_mulmvz},
   {0x9400, 0xf600, dspint_mulac},
   {0x9600, 0xf600, dspint_mulmv},

   /* A-B */
   {0xa000, 0xe700, dspint_mulx},
   {0xa100, 0xf700, dspint_abs},
   {0xa200, 0xe600, dspint_mulxmvz},
   {0xa400, 0xe600, dspint_mulxac},
   {0xa600, 0xe600, dspint_mulxmv},
   {0xb100, 0xf700, dspint_tst},

   /* C-D */
   {0xc000, 0xe700, dspint_mulc},
   {0xc100, 0xe700, dspint_cmpaxh},
   {0xc200, 0xe600, dspint_mulcmvz},
   {0xc400, 0xe600, dspint_mulcac},
   {0xc600, 0xe600, dspint_mulcmv},

   /* E */
   {0xe000, 0xfc00, dspint_maddx},
   {0xe400, 0xfc00, dspint_msubx},
   {0xe800, 0xfc00, dspint_maddc},
   {0xec00, 0xfc00, dspint_msubc},

   /* F */
   {0xf000, 0xfe00, dspint_lsl16},
   {0xf200, 0xfe00, dspint_madd},
   {0xf400, 0xfe00, dspint_lsr16},
   {0xf600, 0xfe00, dspint_msub},
   {0xf800, 0xfc00, dspint_addpaxz},
   {0xfc00, 0xfe00, dspint_clrl},
   {0xfe00, 0xfe00, dspint_movpz}
};

static const dspint_op_info_t s_opcodes_ext[25] =
{
   {0x0000, 0x00fc, dspint_nop_ext},

   {0x0004, 0x00fc, dspint_dr},
   {0x0008, 0x00fc, dspint_ir},
   {0x000c, 0x00fc, dspint_nr},
   {0x0010, 0x00f0, dspint_mv},

   {0x0020, 0x00e4, dspint_s},
   {0x0024, 0x00e4, dspint_sn},

   {0x0040, 0x00c4, dspint_l},
   {0x0044, 0x00c4, dspint_ln},

   {0x0080, 0x00ce, dspint_ls},
   {0x0082, 0x00ce, dspint_sl},
   {0x0084, 0x00ce, dspint_lsn},
   {0x0086, 0x00ce, dspint_sln},
   {0x0088, 0x00ce, dspint_lsm},
   {0x008a, 0x00ce, dspint_slm},
   {0x008c, 0x00ce, dspint_lsnm},
   {0x008e, 0x00ce, dspint_slnm},

   {0x00c3, 0x00cf, dspint_ldax},
   {0x00c7, 0x00cf, dspint_ldaxn},
   {0x00cb, 0x00cf, dspint_ldaxm},
   {0x00cf, 0x00cf, dspint_ldaxnm},

   {0x00c0, 0x00cc, dspint_ld},
   {0x00c4, 0x00cc, dspint_ldn},
   {0x00c8, 0x00cc, dspint_ldm},
   {0x00cc, 0x00cc, dspint_ldnm}
};

dspint_fn_t dspint_op_table[65536];
dspint_fn_t dspint_ext_op_table[256];

/* The function of the first entry whose masked opcode matches, or the default. */
static dspint_fn_t dspint_find_function(
      unsigned opcode, const dspint_op_info_t *table, size_t count)
{
   size_t i;
   for (i = 0; i < count; i++)
   {
      if ((opcode & table[i].opcode_mask) == table[i].opcode)
         return table[i].function;
   }
   return dspint_nop;
}

void dspint_init_instruction_tables(void)
{
   unsigned i;
   if (dspint_op_table[0])
      return;

   /* ext op table */
   for (i = 0; i < 256; i++)
      dspint_ext_op_table[i] = dspint_find_function(
            i, s_opcodes_ext, sizeof(s_opcodes_ext) / sizeof(s_opcodes_ext[0]));

   /* op table */
   for (i = 0; i < 65536; i++)
      dspint_op_table[i] =
            dspint_find_function(i, s_opcodes, sizeof(s_opcodes) / sizeof(s_opcodes[0]));
}
