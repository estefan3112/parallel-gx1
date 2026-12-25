/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/Jit64/Jit.h"

/* What compiles each instruction, by its primary opcode, and by its secondary one for the five
 * that have a table of their own */
typedef void (*jit64_instruction_t)(jit64_t *jit, UGeckoInstruction inst);

typedef struct jit64_op
{
   u32 opcode;
   jit64_instruction_t fn;
} jit64_op_t;

static jit64_instruction_t s_op_table[64];
static jit64_instruction_t s_op_table4[1024];
static jit64_instruction_t s_op_table19[1024];
static jit64_instruction_t s_op_table31[1024];
static jit64_instruction_t s_op_table59[32];
static jit64_instruction_t s_op_table63[1024];

static void run_table4(jit64_t *jit, UGeckoInstruction inst)
{
   s_op_table4[inst.SUBOP10](jit, inst);
}

static void run_table19(jit64_t *jit, UGeckoInstruction inst)
{
   s_op_table19[inst.SUBOP10](jit, inst);
}

static void run_table31(jit64_t *jit, UGeckoInstruction inst)
{
   s_op_table31[inst.SUBOP10](jit, inst);
}

static void run_table59(jit64_t *jit, UGeckoInstruction inst)
{
   s_op_table59[inst.SUBOP5](jit, inst);
}

static void run_table63(jit64_t *jit, UGeckoInstruction inst)
{
   s_op_table63[inst.SUBOP10](jit, inst);
}

static const jit64_op_t s_primary_table[] = {
   {4, run_table4}, /* RunTable4 */
   {19, run_table19}, /* RunTable19 */
   {31, run_table31}, /* RunTable31 */
   {59, run_table59}, /* RunTable59 */
   {63, run_table63}, /* RunTable63 */
   {16, jit64_bcx}, /* bcx */
   {18, jit64_bx}, /* bx */
   {3, jit64_twx}, /* twi */
   {17, jit64_sc}, /* sc */
   {7, jit64_mulli}, /* mulli */
   {8, jit64_subfic}, /* subfic */
   {10, jit64_cmpxx}, /* cmpli */
   {11, jit64_cmpxx}, /* cmpi */
   {12, jit64_reg_imm}, /* addic */
   {13, jit64_reg_imm}, /* addic_rc */
   {14, jit64_reg_imm}, /* addi */
   {15, jit64_reg_imm}, /* addis */
   {20, jit64_rlwimix}, /* rlwimix */
   {21, jit64_rlwinmx}, /* rlwinmx */
   {23, jit64_rlwnmx}, /* rlwnmx */
   {24, jit64_reg_imm}, /* ori */
   {25, jit64_reg_imm}, /* oris */
   {26, jit64_reg_imm}, /* xori */
   {27, jit64_reg_imm}, /* xoris */
   {28, jit64_reg_imm}, /* andi_rc */
   {29, jit64_reg_imm}, /* andis_rc */
   {32, jit64_lxxx}, /* lwz */
   {33, jit64_lxxx}, /* lwzu */
   {34, jit64_lxxx}, /* lbz */
   {35, jit64_lxxx}, /* lbzu */
   {40, jit64_lxxx}, /* lhz */
   {41, jit64_lxxx}, /* lhzu */
   {42, jit64_lxxx}, /* lha */
   {43, jit64_lxxx}, /* lhau */
   {44, jit64_stx}, /* sth */
   {45, jit64_stx}, /* sthu */
   {36, jit64_stx}, /* stw */
   {37, jit64_stx}, /* stwu */
   {38, jit64_stx}, /* stb */
   {39, jit64_stx}, /* stbu */
   {46, jit64_lmw}, /* lmw */
   {47, jit64_stmw}, /* stmw */
   {48, jit64_lfxxx}, /* lfs */
   {49, jit64_lfxxx}, /* lfsu */
   {50, jit64_lfxxx}, /* lfd */
   {51, jit64_lfxxx}, /* lfdu */
   {52, jit64_stfxxx}, /* stfs */
   {53, jit64_stfxxx}, /* stfsu */
   {54, jit64_stfxxx}, /* stfd */
   {55, jit64_stfxxx}, /* stfdu */
   {56, jit64_psq_lxx}, /* psq_l */
   {57, jit64_psq_lxx}, /* psq_lu */
   {60, jit64_psq_stxx}, /* psq_st */
   {61, jit64_psq_stxx}, /* psq_stu */
   /* missing: 0, 1, 2, 5, 6, 9, 22, 30, 62, 58 */
};

static const jit64_op_t s_table4[] = {
   /* SUBOP10 */
   {0, jit64_ps_cmpxx}, /* ps_cmpu0 */
   {32, jit64_ps_cmpxx}, /* ps_cmpo0 */
   {40, jit64_fsign}, /* ps_neg */
   {136, jit64_fsign}, /* ps_nabs */
   {264, jit64_fsign}, /* ps_abs */
   {64, jit64_ps_cmpxx}, /* ps_cmpu1 */
   {72, jit64_ps_mr}, /* ps_mr */
   {96, jit64_ps_cmpxx}, /* ps_cmpo1 */
   {528, jit64_ps_mergexx}, /* ps_merge00 */
   {560, jit64_ps_mergexx}, /* ps_merge01 */
   {592, jit64_ps_mergexx}, /* ps_merge10 */
   {624, jit64_ps_mergexx}, /* ps_merge11 */
   {1014, jit64_dcbz}, /* dcbz_l */
};

static const jit64_op_t s_table4_2[] = {
   {10, jit64_ps_sum}, /* ps_sum0 */
   {11, jit64_ps_sum}, /* ps_sum1 */
   {12, jit64_ps_muls}, /* ps_muls0 */
   {13, jit64_ps_muls}, /* ps_muls1 */
   {14, jit64_fmaddxx}, /* ps_madds0 */
   {15, jit64_fmaddxx}, /* ps_madds1 */
   {18, jit64_fp_arith}, /* ps_div */
   {20, jit64_fp_arith}, /* ps_sub */
   {21, jit64_fp_arith}, /* ps_add */
   {23, jit64_fselx}, /* ps_sel */
   {24, jit64_ps_res}, /* ps_res */
   {25, jit64_fp_arith}, /* ps_mul */
   {26, jit64_ps_rsqrte}, /* ps_rsqrte */
   {28, jit64_fmaddxx}, /* ps_msub */
   {29, jit64_fmaddxx}, /* ps_madd */
   {30, jit64_fmaddxx}, /* ps_nmsub */
   {31, jit64_fmaddxx}, /* ps_nmadd */
};

static const jit64_op_t s_table4_3[] = {
   {6, jit64_psq_lxx}, /* psq_lx */
   {7, jit64_psq_stxx}, /* psq_stx */
   {38, jit64_psq_lxx}, /* psq_lux */
   {39, jit64_psq_stxx}, /* psq_stux */
};

static const jit64_op_t s_table19[] = {
   {528, jit64_bcctrx}, /* bcctrx */
   {16, jit64_bclrx}, /* bclrx */
   {257, jit64_crxxx}, /* crand */
   {129, jit64_crxxx}, /* crandc */
   {289, jit64_crxxx}, /* creqv */
   {225, jit64_crxxx}, /* crnand */
   {33, jit64_crxxx}, /* crnor */
   {449, jit64_crxxx}, /* cror */
   {417, jit64_crxxx}, /* crorc */
   {193, jit64_crxxx}, /* crxor */
   {150, jit64_do_nothing}, /* isync */
   {0, jit64_mcrf}, /* mcrf */
   {50, jit64_rfi}, /* rfi */
};

static const jit64_op_t s_table31[] = {
   {266, jit64_addx}, /* addx */
   {778, jit64_addx}, /* addox */
   {10, jit64_addx}, /* addcx */
   {522, jit64_addx}, /* addcox */
   {138, jit64_arithxex}, /* addex */
   {650, jit64_arithxex}, /* addeox */
   {234, jit64_arithxex}, /* addmex */
   {746, jit64_arithxex}, /* addmeox */
   {202, jit64_arithxex}, /* addzex */
   {714, jit64_arithxex}, /* addzeox */
   {491, jit64_divwx}, /* divwx */
   {1003, jit64_divwx}, /* divwox */
   {459, jit64_divwux}, /* divwux */
   {971, jit64_divwux}, /* divwuox */
   {75, jit64_mulhwxx}, /* mulhwx */
   {11, jit64_mulhwxx}, /* mulhwux */
   {235, jit64_mullwx}, /* mullwx */
   {747, jit64_mullwx}, /* mullwox */
   {104, jit64_negx}, /* negx */
   {616, jit64_negx}, /* negox */
   {40, jit64_subfx}, /* subfx */
   {552, jit64_subfx}, /* subfox */
   {8, jit64_subfx}, /* subfcx */
   {520, jit64_subfx}, /* subfcox */
   {136, jit64_arithxex}, /* subfex */
   {648, jit64_arithxex}, /* subfeox */
   {232, jit64_arithxex}, /* subfmex */
   {744, jit64_arithxex}, /* subfmeox */
   {200, jit64_arithxex}, /* subfzex */
   {712, jit64_arithxex}, /* subfzeox */
   {28, jit64_boolx}, /* andx */
   {60, jit64_boolx}, /* andcx */
   {444, jit64_boolx}, /* orx */
   {124, jit64_boolx}, /* norx */
   {316, jit64_boolx}, /* xorx */
   {412, jit64_boolx}, /* orcx */
   {476, jit64_boolx}, /* nandx */
   {284, jit64_boolx}, /* eqvx */
   {0, jit64_cmpxx}, /* cmp */
   {32, jit64_cmpxx}, /* cmpl */
   {26, jit64_cntlzwx}, /* cntlzwx */
   {922, jit64_extsxx}, /* extshx */
   {954, jit64_extsxx}, /* extsbx */
   {536, jit64_srwx}, /* srwx */
   {792, jit64_srawx}, /* srawx */
   {824, jit64_srawix}, /* srawix */
   {24, jit64_slwx}, /* slwx */
   {54, jit64_dcbx}, /* dcbst */
   {86, jit64_dcbx}, /* dcbf */
   {246, jit64_dcbt}, /* dcbtst */
   {278, jit64_dcbt}, /* dcbt */
   {470, jit64_dcbx}, /* dcbi */
   {758, jit64_do_nothing}, /* dcba */
   {1014, jit64_dcbz}, /* dcbz */
   /* load word */
   {23, jit64_lxxx}, /* lwzx */
   {55, jit64_lxxx}, /* lwzux */
   /* load halfword */
   {279, jit64_lxxx}, /* lhzx */
   {311, jit64_lxxx}, /* lhzux */
   /* load halfword signextend */
   {343, jit64_lxxx}, /* lhax */
   {375, jit64_lxxx}, /* lhaux */
   /* load byte */
   {87, jit64_lxxx}, /* lbzx */
   {119, jit64_lxxx}, /* lbzux */
   /* load byte reverse */
   {534, jit64_lxxx}, /* lwbrx */
   {790, jit64_lxxx}, /* lhbrx */
   /* Conditional load/store (Wii SMP) */
   {150, jit64_fallback_to_interpreter}, /* stwcxd */
   {20, jit64_fallback_to_interpreter}, /* lwarx */
   /* load string (interpret these) */
   {533, jit64_fallback_to_interpreter}, /* lswx */
   {597, jit64_fallback_to_interpreter}, /* lswi */
   /* store word */
   {151, jit64_stxx}, /* stwx */
   {183, jit64_stxx}, /* stwux */
   /* store halfword */
   {407, jit64_stxx}, /* sthx */
   {439, jit64_stxx}, /* sthux */
   /* store byte */
   {215, jit64_stxx}, /* stbx */
   {247, jit64_stxx}, /* stbux */
   /* store bytereverse */
   {662, jit64_stxx}, /* stwbrx */
   {918, jit64_stxx}, /* sthbrx */
   {661, jit64_fallback_to_interpreter}, /* stswx */
   {725, jit64_fallback_to_interpreter}, /* stswi */
   /* fp load/store */
   {535, jit64_lfxxx}, /* lfsx */
   {567, jit64_lfxxx}, /* lfsux */
   {599, jit64_lfxxx}, /* lfdx */
   {631, jit64_lfxxx}, /* lfdux */
   {663, jit64_stfxxx}, /* stfsx */
   {695, jit64_stfxxx}, /* stfsux */
   {727, jit64_stfxxx}, /* stfdx */
   {759, jit64_stfxxx}, /* stfdux */
   {983, jit64_stfiwx}, /* stfiwx */
   {19, jit64_mfcr}, /* mfcr */
   {83, jit64_mfmsr}, /* mfmsr */
   {144, jit64_mtcrf}, /* mtcrf */
   {146, jit64_mtmsr}, /* mtmsr */
   {210, jit64_fallback_to_interpreter}, /* mtsr */
   {242, jit64_fallback_to_interpreter}, /* mtsrin */
   {339, jit64_mfspr}, /* mfspr */
   {467, jit64_mtspr}, /* mtspr */
   {371, jit64_mftb}, /* mftb */
   {512, jit64_mcrxr}, /* mcrxr */
   {595, jit64_fallback_to_interpreter}, /* mfsr */
   {659, jit64_fallback_to_interpreter}, /* mfsrin */
   {4, jit64_twx}, /* tw */
   {598, jit64_do_nothing}, /* sync */
   {982, jit64_fallback_to_interpreter}, /* icbi */
   /* Unused instructions on GC */
   {310, jit64_fallback_to_interpreter}, /* eciwx */
   {438, jit64_fallback_to_interpreter}, /* ecowx */
   {854, jit64_eieio}, /* eieio */
   {306, jit64_fallback_to_interpreter}, /* tlbie */
   {566, jit64_do_nothing}, /* tlbsync */
};

static const jit64_op_t s_table59[] = {
   {18, jit64_fp_arith}, /* fdivsx */
   {20, jit64_fp_arith}, /* fsubsx */
   {21, jit64_fp_arith}, /* faddsx */
   {24, jit64_fresx}, /* fresx */
   {25, jit64_fp_arith}, /* fmulsx */
   {28, jit64_fmaddxx}, /* fmsubsx */
   {29, jit64_fmaddxx}, /* fmaddsx */
   {30, jit64_fmaddxx}, /* fnmsubsx */
   {31, jit64_fmaddxx}, /* fnmaddsx */
};

static const jit64_op_t s_table63[] = {
   {264, jit64_fsign}, /* fabsx */
   {32, jit64_fcmpx}, /* fcmpo */
   {0, jit64_fcmpx}, /* fcmpu */
   {14, jit64_fctiwx}, /* fctiwx */
   {15, jit64_fctiwx}, /* fctiwzx */
   {72, jit64_fmrx}, /* fmrx */
   {136, jit64_fsign}, /* fnabsx */
   {40, jit64_fsign}, /* fnegx */
   {12, jit64_frspx}, /* frspx */
   {64, jit64_mcrfs}, /* mcrfs */
   {583, jit64_mffsx}, /* mffsx */
   {70, jit64_mtfsb0x}, /* mtfsb0x */
   {38, jit64_mtfsb1x}, /* mtfsb1x */
   {134, jit64_mtfsfix}, /* mtfsfix */
   {711, jit64_mtfsfx}, /* mtfsfx */
};

static const jit64_op_t s_table63_2[] = {
   {18, jit64_fp_arith}, /* fdivx */
   {20, jit64_fp_arith}, /* fsubx */
   {21, jit64_fp_arith}, /* faddx */
   {23, jit64_fselx}, /* fselx */
   {25, jit64_fp_arith}, /* fmulx */
   {26, jit64_frsqrtex}, /* frsqrtex */
   {28, jit64_fmaddxx}, /* fmsubx */
   {29, jit64_fmaddxx}, /* fmaddx */
   {30, jit64_fmaddxx}, /* fnmsubx */
   {31, jit64_fmaddxx}, /* fnmaddx */
};

/* The entries of a list, each at its opcode and again every step from there on, where the bits
 * above the opcode say something else */
static void fill_table(jit64_instruction_t *table, u32 size, const jit64_op_t *ops, size_t count,
      u32 step)
{
   size_t i;
   for (i = 0; i < count; i++)
   {
      u32 op;
      for (op = ops[i].opcode; op < size; op += step)
         table[op] = ops[i].fn;
   }
}

#define ENTRIES(array) (sizeof(array) / sizeof((array)[0]))
#define FILL(table, ops, step) fill_table((table), ENTRIES(table), (ops), ENTRIES(ops), (step))

void jit64_tables_init(void)
{
   static const jit64_op_t fallback[] = {{0, jit64_fallback_to_interpreter}};

   FILL(s_op_table, fallback, 1);
   FILL(s_op_table4, fallback, 1);
   FILL(s_op_table19, fallback, 1);
   FILL(s_op_table31, fallback, 1);
   FILL(s_op_table59, fallback, 1);
   FILL(s_op_table63, fallback, 1);

   FILL(s_op_table, s_primary_table, 64);
   FILL(s_op_table4, s_table4_2, 32);
   FILL(s_op_table4, s_table4_3, 64);
   FILL(s_op_table4, s_table4, 1024);
   FILL(s_op_table19, s_table19, 1024);
   FILL(s_op_table31, s_table31, 1024);
   FILL(s_op_table59, s_table59, 32);
   FILL(s_op_table63, s_table63, 1024);
   FILL(s_op_table63, s_table63_2, 32);
}

void jit64_compile_instruction(jit64_t *jit, UGeckoInstruction inst)
{
   s_op_table[inst.OPCD](jit, inst);
}
