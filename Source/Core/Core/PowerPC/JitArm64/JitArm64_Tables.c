/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/JitArm64/Jit.h"

typedef void (*jit_arm64_instruction_t)(jit_arm64_t *jit, UGeckoInstruction inst);

/* Each filled by jit_arm64_tables_init */
static jit_arm64_instruction_t s_op_table[64];
static jit_arm64_instruction_t s_op_table4[1024];
static jit_arm64_instruction_t s_op_table19[1024];
static jit_arm64_instruction_t s_op_table31[1024];
static jit_arm64_instruction_t s_op_table59[32];
static jit_arm64_instruction_t s_op_table63[1024];

static void jit_arm64_dyna_run_table4(jit_arm64_t *jit, UGeckoInstruction inst)
{
   s_op_table4[inst.SUBOP10](jit, inst);
}

static void jit_arm64_dyna_run_table19(jit_arm64_t *jit, UGeckoInstruction inst)
{
   s_op_table19[inst.SUBOP10](jit, inst);
}

static void jit_arm64_dyna_run_table31(jit_arm64_t *jit, UGeckoInstruction inst)
{
   s_op_table31[inst.SUBOP10](jit, inst);
}

static void jit_arm64_dyna_run_table59(jit_arm64_t *jit, UGeckoInstruction inst)
{
   s_op_table59[inst.SUBOP5](jit, inst);
}

static void jit_arm64_dyna_run_table63(jit_arm64_t *jit, UGeckoInstruction inst)
{
   s_op_table63[inst.SUBOP10](jit, inst);
}

typedef struct jit_arm64_op
{
   u16 opcode;
   jit_arm64_instruction_t fn;
} jit_arm64_op_t;

static const jit_arm64_op_t s_primary_table[] = {
      {4, jit_arm64_dyna_run_table4},   /* RunTable4 */
      {19, jit_arm64_dyna_run_table19}, /* RunTable19 */
      {31, jit_arm64_dyna_run_table31}, /* RunTable31 */
      {59, jit_arm64_dyna_run_table59}, /* RunTable59 */
      {63, jit_arm64_dyna_run_table63}, /* RunTable63 */

      {16, jit_arm64_bcx}, /* bcx */
      {18, jit_arm64_bx},  /* bx */

      {3, jit_arm64_twx}, /* twi */
      {17, jit_arm64_sc}, /* sc */

      {7, jit_arm64_mulli},  /* mulli */
      {8, jit_arm64_subfic}, /* subfic */
      {10, jit_arm64_cmpli}, /* cmpli */
      {11, jit_arm64_cmpi},  /* cmpi */
      {12, jit_arm64_addic}, /* addic */
      {13, jit_arm64_addic}, /* addic_rc */
      {14, jit_arm64_addix}, /* addi */
      {15, jit_arm64_addix}, /* addis */

      {20, jit_arm64_rlwimix}, /* rlwimix */
      {21, jit_arm64_rlwinmx}, /* rlwinmx */
      {23, jit_arm64_rlwnmx},  /* rlwnmx */

      {24, jit_arm64_arith_imm}, /* ori */
      {25, jit_arm64_arith_imm}, /* oris */
      {26, jit_arm64_arith_imm}, /* xori */
      {27, jit_arm64_arith_imm}, /* xoris */
      {28, jit_arm64_arith_imm}, /* andi_rc */
      {29, jit_arm64_arith_imm}, /* andis_rc */

      {32, jit_arm64_lxx}, /* lwz */
      {33, jit_arm64_lxx}, /* lwzu */
      {34, jit_arm64_lxx}, /* lbz */
      {35, jit_arm64_lxx}, /* lbzu */
      {40, jit_arm64_lxx}, /* lhz */
      {41, jit_arm64_lxx}, /* lhzu */
      {42, jit_arm64_lxx}, /* lha */
      {43, jit_arm64_lxx}, /* lhau */

      {44, jit_arm64_stx}, /* sth */
      {45, jit_arm64_stx}, /* sthu */
      {36, jit_arm64_stx}, /* stw */
      {37, jit_arm64_stx}, /* stwu */
      {38, jit_arm64_stx}, /* stb */
      {39, jit_arm64_stx}, /* stbu */

      {46, jit_arm64_lmw},  /* lmw */
      {47, jit_arm64_stmw}, /* stmw */

      {48, jit_arm64_lfxx}, /* lfs */
      {49, jit_arm64_lfxx}, /* lfsu */
      {50, jit_arm64_lfxx}, /* lfd */
      {51, jit_arm64_lfxx}, /* lfdu */

      {52, jit_arm64_stfxx}, /* stfs */
      {53, jit_arm64_stfxx}, /* stfsu */
      {54, jit_arm64_stfxx}, /* stfd */
      {55, jit_arm64_stfxx}, /* stfdu */

      {56, jit_arm64_psq_lxx},  /* psq_l */
      {57, jit_arm64_psq_lxx},  /* psq_lu */
      {60, jit_arm64_psq_stxx}, /* psq_st */
      {61, jit_arm64_psq_stxx}, /* psq_stu */

      /* missing: 0, 1, 2, 5, 6, 9, 22, 30, 58, 62 */
};

static const jit_arm64_op_t s_table4[] = {
      /* SUBOP10 */
      {0, jit_arm64_ps_cmpxx},     /* ps_cmpu0 */
      {32, jit_arm64_ps_cmpxx},    /* ps_cmpo0 */
      {40, jit_arm64_fp_logic},    /* ps_neg */
      {136, jit_arm64_fp_logic},   /* ps_nabs */
      {264, jit_arm64_fp_logic},   /* ps_abs */
      {64, jit_arm64_ps_cmpxx},    /* ps_cmpu1 */
      {72, jit_arm64_fp_logic},    /* ps_mr */
      {96, jit_arm64_ps_cmpxx},    /* ps_cmpo1 */
      {528, jit_arm64_ps_mergexx}, /* ps_merge00 */
      {560, jit_arm64_ps_mergexx}, /* ps_merge01 */
      {592, jit_arm64_ps_mergexx}, /* ps_merge10 */
      {624, jit_arm64_ps_mergexx}, /* ps_merge11 */

      {1014, jit_arm64_dcbz}, /* dcbz_l */
};

static const jit_arm64_op_t s_table4_2[] = {
      {10, jit_arm64_ps_sumx},   /* ps_sum0 */
      {11, jit_arm64_ps_sumx},   /* ps_sum1 */
      {12, jit_arm64_ps_arith},  /* ps_muls0 */
      {13, jit_arm64_ps_arith},  /* ps_muls1 */
      {14, jit_arm64_ps_arith},  /* ps_madds0 */
      {15, jit_arm64_ps_arith},  /* ps_madds1 */
      {18, jit_arm64_ps_arith},  /* ps_div */
      {20, jit_arm64_ps_arith},  /* ps_sub */
      {21, jit_arm64_ps_arith},  /* ps_add */
      {23, jit_arm64_ps_sel},    /* ps_sel */
      {24, jit_arm64_ps_res},    /* ps_res */
      {25, jit_arm64_ps_arith},  /* ps_mul */
      {26, jit_arm64_ps_rsqrte}, /* ps_rsqrte */
      {28, jit_arm64_ps_arith},  /* ps_msub */
      {29, jit_arm64_ps_arith},  /* ps_madd */
      {30, jit_arm64_ps_arith},  /* ps_nmsub */
      {31, jit_arm64_ps_arith},  /* ps_nmadd */
};

static const jit_arm64_op_t s_table4_3[] = {
      {6, jit_arm64_psq_lxx},   /* psq_lx */
      {7, jit_arm64_psq_stxx},  /* psq_stx */
      {38, jit_arm64_psq_lxx},  /* psq_lux */
      {39, jit_arm64_psq_stxx}, /* psq_stux */
};

static const jit_arm64_op_t s_table19[] = {
      {528, jit_arm64_bcctrx}, /* bcctrx */
      {16, jit_arm64_bclrx},   /* bclrx */
      {257, jit_arm64_crxxx},  /* crand */
      {129, jit_arm64_crxxx},  /* crandc */
      {289, jit_arm64_crxxx},  /* creqv */
      {225, jit_arm64_crxxx},  /* crnand */
      {33, jit_arm64_crxxx},   /* crnor */
      {449, jit_arm64_crxxx},  /* cror */
      {417, jit_arm64_crxxx},  /* crorc */
      {193, jit_arm64_crxxx},  /* crxor */

      {150, jit_arm64_do_nothing}, /* isync */
      {0, jit_arm64_mcrf},         /* mcrf */

      {50, jit_arm64_rfi}, /* rfi */
};

static const jit_arm64_op_t s_table31[] = {
      {266, jit_arm64_addx},    /* addx */
      {778, jit_arm64_addx},    /* addox */
      {10, jit_arm64_addcx},    /* addcx */
      {522, jit_arm64_addcx},   /* addcox */
      {138, jit_arm64_addex},   /* addex */
      {650, jit_arm64_addex},   /* addeox */
      {234, jit_arm64_addex},   /* addmex */
      {746, jit_arm64_addex},   /* addmeox */
      {202, jit_arm64_addzex},  /* addzex */
      {714, jit_arm64_addzex},  /* addzeox */
      {491, jit_arm64_divwx},   /* divwx */
      {1003, jit_arm64_divwx},  /* divwox */
      {459, jit_arm64_divwux},  /* divwux */
      {971, jit_arm64_divwux},  /* divwuox */
      {75, jit_arm64_mulhwx},   /* mulhwx */
      {11, jit_arm64_mulhwux},  /* mulhwux */
      {235, jit_arm64_mullwx},  /* mullwx */
      {747, jit_arm64_mullwx},  /* mullwox */
      {104, jit_arm64_negx},    /* negx */
      {616, jit_arm64_negx},    /* negox */
      {40, jit_arm64_subfx},    /* subfx */
      {552, jit_arm64_subfx},   /* subfox */
      {8, jit_arm64_subfx},     /* subfcx */
      {520, jit_arm64_subfx},   /* subfcox */
      {136, jit_arm64_subfex},  /* subfex */
      {648, jit_arm64_subfex},  /* subfeox */
      {232, jit_arm64_subfex},  /* subfmex */
      {744, jit_arm64_subfex},  /* subfmeox */
      {200, jit_arm64_subfzex}, /* subfzex */
      {712, jit_arm64_subfzex}, /* subfzeox */

      {28, jit_arm64_boolx},   /* andx */
      {60, jit_arm64_boolx},   /* andcx */
      {444, jit_arm64_boolx},  /* orx */
      {124, jit_arm64_boolx},  /* norx */
      {316, jit_arm64_boolx},  /* xorx */
      {412, jit_arm64_boolx},  /* orcx */
      {476, jit_arm64_boolx},  /* nandx */
      {284, jit_arm64_boolx},  /* eqvx */
      {0, jit_arm64_cmp},      /* cmp */
      {32, jit_arm64_cmpl},    /* cmpl */
      {26, jit_arm64_cntlzwx}, /* cntlzwx */
      {922, jit_arm64_extsxx}, /* extshx */
      {954, jit_arm64_extsxx}, /* extsbx */
      {536, jit_arm64_srwx},   /* srwx */
      {792, jit_arm64_srawx},  /* srawx */
      {824, jit_arm64_srawix}, /* srawix */
      {24, jit_arm64_slwx},    /* slwx */

      {54, jit_arm64_dcbx},        /* dcbst */
      {86, jit_arm64_dcbx},        /* dcbf */
      {246, jit_arm64_dcbt},       /* dcbtst */
      {278, jit_arm64_dcbt},       /* dcbt */
      {470, jit_arm64_dcbx},       /* dcbi */
      {758, jit_arm64_do_nothing}, /* dcba */
      {1014, jit_arm64_dcbz},      /* dcbz */

      /* load word */
      {23, jit_arm64_lxx}, /* lwzx */
      {55, jit_arm64_lxx}, /* lwzux */

      /* load halfword */
      {279, jit_arm64_lxx}, /* lhzx */
      {311, jit_arm64_lxx}, /* lhzux */

      /* load halfword signextend */
      {343, jit_arm64_lxx}, /* lhax */
      {375, jit_arm64_lxx}, /* lhaux */

      /* load byte */
      {87, jit_arm64_lxx},  /* lbzx */
      {119, jit_arm64_lxx}, /* lbzux */

      /* load byte reverse */
      {534, jit_arm64_lxx}, /* lwbrx */
      {790, jit_arm64_lxx}, /* lhbrx */

      /* Conditional load/store (Wii SMP) */
      {150, jit_arm64_fallback_to_interpreter}, /* stwcxd */
      {20, jit_arm64_fallback_to_interpreter},  /* lwarx */

      /* load string (interpret these) */
      {533, jit_arm64_fallback_to_interpreter}, /* lswx */
      {597, jit_arm64_fallback_to_interpreter}, /* lswi */

      /* store word */
      {151, jit_arm64_stx}, /* stwx */
      {183, jit_arm64_stx}, /* stwux */

      /* store halfword */
      {407, jit_arm64_stx}, /* sthx */
      {439, jit_arm64_stx}, /* sthux */

      /* store byte */
      {215, jit_arm64_stx}, /* stbx */
      {247, jit_arm64_stx}, /* stbux */

      /* store bytereverse */
      {662, jit_arm64_stx}, /* stwbrx */
      {918, jit_arm64_stx}, /* sthbrx */

      {661, jit_arm64_fallback_to_interpreter}, /* stswx */
      {725, jit_arm64_fallback_to_interpreter}, /* stswi */

      /* fp load/store */
      {535, jit_arm64_lfxx}, /* lfsx */
      {567, jit_arm64_lfxx}, /* lfsux */
      {599, jit_arm64_lfxx}, /* lfdx */
      {631, jit_arm64_lfxx}, /* lfdux */

      {663, jit_arm64_stfxx}, /* stfsx */
      {695, jit_arm64_stfxx}, /* stfsux */
      {727, jit_arm64_stfxx}, /* stfdx */
      {759, jit_arm64_stfxx}, /* stfdux */
      {983, jit_arm64_stfxx}, /* stfiwx */

      {19, jit_arm64_mfcr},                     /* mfcr */
      {83, jit_arm64_mfmsr},                    /* mfmsr */
      {144, jit_arm64_mtcrf},                   /* mtcrf */
      {146, jit_arm64_mtmsr},                   /* mtmsr */
      {210, jit_arm64_fallback_to_interpreter}, /* mtsr */
      {242, jit_arm64_fallback_to_interpreter}, /* mtsrin */
      {339, jit_arm64_mfspr},                   /* mfspr */
      {467, jit_arm64_mtspr},                   /* mtspr */
      {371, jit_arm64_mftb},                    /* mftb */
      {512, jit_arm64_mcrxr},                   /* mcrxr */
      {595, jit_arm64_mfsr},                    /* mfsr */
      {659, jit_arm64_mfsrin},                  /* mfsrin */

      {4, jit_arm64_twx},                       /* tw */
      {598, jit_arm64_do_nothing},              /* sync */
      {982, jit_arm64_fallback_to_interpreter}, /* icbi */

      /* Unused instructions on GC */
      {310, jit_arm64_fallback_to_interpreter}, /* eciwx */
      {438, jit_arm64_fallback_to_interpreter}, /* ecowx */
      {854, jit_arm64_eieio},                   /* eieio */
      {306, jit_arm64_fallback_to_interpreter}, /* tlbie */
      {566, jit_arm64_do_nothing},              /* tlbsync */
};

static const jit_arm64_op_t s_table59[] = {
      {18, jit_arm64_fp_arith}, /* fdivsx */
      {20, jit_arm64_fp_arith}, /* fsubsx */
      {21, jit_arm64_fp_arith}, /* faddsx */
      {24, jit_arm64_fresx},    /* fresx */
      {25, jit_arm64_fp_arith}, /* fmulsx */
      {28, jit_arm64_fp_arith}, /* fmsubsx */
      {29, jit_arm64_fp_arith}, /* fmaddsx */
      {30, jit_arm64_fp_arith}, /* fnmsubsx */
      {31, jit_arm64_fp_arith}, /* fnmaddsx */
};

static const jit_arm64_op_t s_table63[] = {
      {264, jit_arm64_fp_logic}, /* fabsx */
      {32, jit_arm64_fcmpx},     /* fcmpo */
      {0, jit_arm64_fcmpx},      /* fcmpu */
      {14, jit_arm64_fctiwx},    /* fctiwx */
      {15, jit_arm64_fctiwx},    /* fctiwzx */
      {72, jit_arm64_fp_logic},  /* fmrx */
      {136, jit_arm64_fp_logic}, /* fnabsx */
      {40, jit_arm64_fp_logic},  /* fnegx */
      {12, jit_arm64_frspx},     /* frspx */

      {64, jit_arm64_mcrfs},    /* mcrfs */
      {583, jit_arm64_mffsx},   /* mffsx */
      {70, jit_arm64_mtfsb0x},  /* mtfsb0x */
      {38, jit_arm64_mtfsb1x},  /* mtfsb1x */
      {134, jit_arm64_mtfsfix}, /* mtfsfix */
      {711, jit_arm64_mtfsfx},  /* mtfsfx */
};

static const jit_arm64_op_t s_table63_2[] = {
      {18, jit_arm64_fp_arith}, /* fdivx */
      {20, jit_arm64_fp_arith}, /* fsubx */
      {21, jit_arm64_fp_arith}, /* faddx */
      {23, jit_arm64_fselx},    /* fselx */
      {25, jit_arm64_fp_arith}, /* fmulx */
      {26, jit_arm64_frsqrtex}, /* frsqrtex */
      {28, jit_arm64_fp_arith}, /* fmsubx */
      {29, jit_arm64_fp_arith}, /* fmaddx */
      {30, jit_arm64_fp_arith}, /* fnmsubx */
      {31, jit_arm64_fp_arith}, /* fnmaddx */
};

/* The entries of a list, each at its opcode and again every step from there on, where the bits
 * above the opcode say something else */
static void fill_table(
      jit_arm64_instruction_t *table, u32 size, const jit_arm64_op_t *ops, size_t count, u32 step)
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

void jit_arm64_tables_init(void)
{
   static const jit_arm64_op_t fallback[] = {{0, jit_arm64_fallback_to_interpreter}};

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

void jit_arm64_compile_instruction(jit_arm64_t *jit, UGeckoInstruction inst)
{
   s_op_table[inst.OPCD](jit, inst);
}
