/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/PPCTables.h"

#include <retro_miscellaneous.h>

#include "Core/PowerPC/Interpreter/Interpreter.h"

/* What an instruction is found by */
enum table
{
   TABLE_NONE,
   TABLE_PRIMARY,
   TABLE_4,
   TABLE_4_SUBOP5,
   TABLE_4_SUBOP6,
   TABLE_19,
   TABLE_31,
   TABLE_59,
   TABLE_63,
   TABLE_63_SUBOP5
};

typedef struct op
{
   u8 table; /* enum table */
   u16 opcode;
   ppc_op_info_t info;
} op_t;

static const op_t s_ops[] = {
   /* What is not in a table */
   {TABLE_NONE, 0, {"unknown_instruction", interp_unknown_instruction, PPC_OP_UNKNOWN, 0,
      FL_ENDBLOCK}},

   /* The primary opcode: 0, 1, 2, 5, 6, 9, 22, 30, 58 and 62 are none, and 4, 19, 31, 59 and 63
    * have tables of their own */
   {TABLE_PRIMARY, 16, {"bcx", interp_bcx, PPC_OP_BRANCH, 1, FL_ENDBLOCK | FL_READ_CR_BI}},
   {TABLE_PRIMARY, 18, {"bx", interp_bx, PPC_OP_BRANCH, 1, FL_ENDBLOCK}},
   {TABLE_PRIMARY, 3, {"twi", interp_twi, PPC_OP_SYSTEM, 1, FL_IN_A | FL_ENDBLOCK}},
   {TABLE_PRIMARY, 17, {"sc", interp_sc, PPC_OP_SYSTEM, 2, FL_ENDBLOCK}},
   {TABLE_PRIMARY, 7, {"mulli", interp_mulli, PPC_OP_INTEGER, 3, FL_OUT_D | FL_IN_A}},
   {TABLE_PRIMARY, 8, {"subfic", interp_subfic, PPC_OP_INTEGER, 1, FL_OUT_D | FL_IN_A | FL_SET_CA}},
   {TABLE_PRIMARY, 10, {"cmpli", interp_cmpli, PPC_OP_INTEGER, 1, FL_IN_A | FL_SET_CRn}},
   {TABLE_PRIMARY, 11, {"cmpi", interp_cmpi, PPC_OP_INTEGER, 1, FL_IN_A | FL_SET_CRn}},
   {TABLE_PRIMARY, 12, {"addic", interp_addic, PPC_OP_INTEGER, 1, FL_OUT_D | FL_IN_A | FL_SET_CA}},
   {TABLE_PRIMARY, 13, {"addic_rc", interp_addic_rc, PPC_OP_INTEGER, 1,
      FL_OUT_D | FL_IN_A | FL_SET_CA | FL_SET_CR0}},
   {TABLE_PRIMARY, 14, {"addi", interp_addi, PPC_OP_INTEGER, 1, FL_OUT_D | FL_IN_A0}},
   {TABLE_PRIMARY, 15, {"addis", interp_addis, PPC_OP_INTEGER, 1, FL_OUT_D | FL_IN_A0}},
   {TABLE_PRIMARY, 20, {"rlwimix", interp_rlwimix, PPC_OP_INTEGER, 1,
      FL_OUT_A | FL_IN_A | FL_IN_S | FL_RC_BIT}},
   {TABLE_PRIMARY, 21, {"rlwinmx", interp_rlwinmx, PPC_OP_INTEGER, 1,
      FL_OUT_A | FL_IN_S | FL_RC_BIT}},
   {TABLE_PRIMARY, 23, {"rlwnmx", interp_rlwnmx, PPC_OP_INTEGER, 1,
      FL_OUT_A | FL_IN_SB | FL_RC_BIT}},
   {TABLE_PRIMARY, 24, {"ori", interp_ori, PPC_OP_INTEGER, 1, FL_OUT_A | FL_IN_S}},
   {TABLE_PRIMARY, 25, {"oris", interp_oris, PPC_OP_INTEGER, 1, FL_OUT_A | FL_IN_S}},
   {TABLE_PRIMARY, 26, {"xori", interp_xori, PPC_OP_INTEGER, 1, FL_OUT_A | FL_IN_S}},
   {TABLE_PRIMARY, 27, {"xoris", interp_xoris, PPC_OP_INTEGER, 1, FL_OUT_A | FL_IN_S}},
   {TABLE_PRIMARY, 28, {"andi_rc", interp_andi_rc, PPC_OP_INTEGER, 1,
      FL_OUT_A | FL_IN_S | FL_SET_CR0}},
   {TABLE_PRIMARY, 29, {"andis_rc", interp_andis_rc, PPC_OP_INTEGER, 1,
      FL_OUT_A | FL_IN_S | FL_SET_CR0}},
   {TABLE_PRIMARY, 32, {"lwz", interp_lwz, PPC_OP_LOAD, 1, FL_OUT_D | FL_IN_A0 | FL_LOADSTORE}},
   {TABLE_PRIMARY, 33, {"lwzu", interp_lwzu, PPC_OP_LOAD, 1,
      FL_OUT_D | FL_OUT_A | FL_IN_A | FL_LOADSTORE}},
   {TABLE_PRIMARY, 34, {"lbz", interp_lbz, PPC_OP_LOAD, 1, FL_OUT_D | FL_IN_A0 | FL_LOADSTORE}},
   {TABLE_PRIMARY, 35, {"lbzu", interp_lbzu, PPC_OP_LOAD, 1,
      FL_OUT_D | FL_OUT_A | FL_IN_A | FL_LOADSTORE}},
   {TABLE_PRIMARY, 40, {"lhz", interp_lhz, PPC_OP_LOAD, 1, FL_OUT_D | FL_IN_A0 | FL_LOADSTORE}},
   {TABLE_PRIMARY, 41, {"lhzu", interp_lhzu, PPC_OP_LOAD, 1,
      FL_OUT_D | FL_OUT_A | FL_IN_A | FL_LOADSTORE}},
   {TABLE_PRIMARY, 42, {"lha", interp_lha, PPC_OP_LOAD, 1, FL_OUT_D | FL_IN_A0 | FL_LOADSTORE}},
   {TABLE_PRIMARY, 43, {"lhau", interp_lhau, PPC_OP_LOAD, 1,
      FL_OUT_D | FL_OUT_A | FL_IN_A | FL_LOADSTORE}},
   {TABLE_PRIMARY, 44, {"sth", interp_sth, PPC_OP_STORE, 1, FL_IN_A0 | FL_IN_S | FL_LOADSTORE}},
   {TABLE_PRIMARY, 45, {"sthu", interp_sthu, PPC_OP_STORE, 1,
      FL_OUT_A | FL_IN_A | FL_IN_S | FL_LOADSTORE}},
   {TABLE_PRIMARY, 36, {"stw", interp_stw, PPC_OP_STORE, 1, FL_IN_A0 | FL_IN_S | FL_LOADSTORE}},
   {TABLE_PRIMARY, 37, {"stwu", interp_stwu, PPC_OP_STORE, 1,
      FL_OUT_A | FL_IN_A | FL_IN_S | FL_LOADSTORE}},
   {TABLE_PRIMARY, 38, {"stb", interp_stb, PPC_OP_STORE, 1, FL_IN_A0 | FL_IN_S | FL_LOADSTORE}},
   {TABLE_PRIMARY, 39, {"stbu", interp_stbu, PPC_OP_STORE, 1,
      FL_OUT_A | FL_IN_A | FL_IN_S | FL_LOADSTORE}},
   {TABLE_PRIMARY, 46, {"lmw", interp_lmw, PPC_OP_SYSTEM, 11, FL_IN_A0 | FL_LOADSTORE}},
   {TABLE_PRIMARY, 47, {"stmw", interp_stmw, PPC_OP_SYSTEM, 11, FL_IN_A0 | FL_LOADSTORE}},
   {TABLE_PRIMARY, 48, {"lfs", interp_lfs, PPC_OP_LOAD_FP, 1,
      FL_OUT_FLOAT_D | FL_IN_A | FL_USE_FPU | FL_LOADSTORE | FL_LOAD_SINGLE}},
   {TABLE_PRIMARY, 49, {"lfsu", interp_lfsu, PPC_OP_LOAD_FP, 1,
      FL_OUT_FLOAT_D | FL_OUT_A | FL_IN_A | FL_USE_FPU | FL_LOADSTORE | FL_LOAD_SINGLE}},
   {TABLE_PRIMARY, 50, {"lfd", interp_lfd, PPC_OP_LOAD_FP, 1,
      FL_INOUT_FLOAT_D | FL_IN_A | FL_USE_FPU | FL_LOADSTORE}},
   {TABLE_PRIMARY, 51, {"lfdu", interp_lfdu, PPC_OP_LOAD_FP, 1,
      FL_INOUT_FLOAT_D | FL_OUT_A | FL_IN_A | FL_USE_FPU | FL_LOADSTORE}},
   {TABLE_PRIMARY, 52, {"stfs", interp_stfs, PPC_OP_STORE_FP, 1,
      FL_IN_FLOAT_S | FL_IN_A0 | FL_USE_FPU | FL_LOADSTORE}},
   {TABLE_PRIMARY, 53, {"stfsu", interp_stfsu, PPC_OP_STORE_FP, 1,
      FL_IN_FLOAT_S | FL_OUT_A | FL_IN_A | FL_USE_FPU | FL_LOADSTORE}},
   {TABLE_PRIMARY, 54, {"stfd", interp_stfd, PPC_OP_STORE_FP, 1,
      FL_IN_FLOAT_S | FL_IN_A0 | FL_USE_FPU | FL_LOADSTORE | FL_STORE_DOUBLE}},
   {TABLE_PRIMARY, 55, {"stfdu", interp_stfdu, PPC_OP_STORE_FP, 1,
      FL_IN_FLOAT_S | FL_OUT_A | FL_IN_A | FL_USE_FPU | FL_LOADSTORE | FL_STORE_DOUBLE}},
   {TABLE_PRIMARY, 56, {"psq_l", interp_psq_l, PPC_OP_LOAD_PS, 1,
      FL_OUT_FLOAT_D | FL_IN_A0 | FL_USE_FPU | FL_LOADSTORE | FL_PROGRAMEXCEPTION}},
   {TABLE_PRIMARY, 57, {"psq_lu", interp_psq_lu, PPC_OP_LOAD_PS, 1,
      FL_OUT_FLOAT_D | FL_OUT_A | FL_IN_A | FL_USE_FPU | FL_LOADSTORE | FL_PROGRAMEXCEPTION}},
   {TABLE_PRIMARY, 60, {"psq_st", interp_psq_st, PPC_OP_STORE_PS, 1,
      FL_IN_FLOAT_S | FL_IN_A0 | FL_USE_FPU | FL_LOADSTORE | FL_PROGRAMEXCEPTION}},
   {TABLE_PRIMARY, 61, {"psq_stu", interp_psq_stu, PPC_OP_STORE_PS, 1,
      FL_IN_FLOAT_S | FL_OUT_A | FL_IN_A | FL_USE_FPU | FL_LOADSTORE | FL_PROGRAMEXCEPTION}},

   /* 4, by the lower 5 bits of the subopcode */
   {TABLE_4_SUBOP5, 10, {"ps_sum0", interp_ps_sum0, PPC_OP_PS, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_ABC | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_PROGRAMEXCEPTION | FL_FLOAT_EXCEPTION}},
   {TABLE_4_SUBOP5, 11, {"ps_sum1", interp_ps_sum1, PPC_OP_PS, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_ABC | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_PROGRAMEXCEPTION | FL_FLOAT_EXCEPTION}},
   {TABLE_4_SUBOP5, 12, {"ps_muls0", interp_ps_muls0, PPC_OP_PS, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_AC | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_PROGRAMEXCEPTION | FL_FLOAT_EXCEPTION}},
   {TABLE_4_SUBOP5, 13, {"ps_muls1", interp_ps_muls1, PPC_OP_PS, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_AC | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_PROGRAMEXCEPTION | FL_FLOAT_EXCEPTION}},
   {TABLE_4_SUBOP5, 14, {"ps_madds0", interp_ps_madds0, PPC_OP_PS, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_ABC | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_PROGRAMEXCEPTION | FL_FLOAT_EXCEPTION}},
   {TABLE_4_SUBOP5, 15, {"ps_madds1", interp_ps_madds1, PPC_OP_PS, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_ABC | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_PROGRAMEXCEPTION | FL_FLOAT_EXCEPTION}},
   {TABLE_4_SUBOP5, 18, {"ps_div", interp_ps_div, PPC_OP_PS, 17,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_AB | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_PROGRAMEXCEPTION | FL_FLOAT_EXCEPTION | FL_FLOAT_DIV}},
   {TABLE_4_SUBOP5, 20, {"ps_sub", interp_ps_sub, PPC_OP_PS, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_AB | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_PROGRAMEXCEPTION | FL_FLOAT_EXCEPTION}},
   {TABLE_4_SUBOP5, 21, {"ps_add", interp_ps_add, PPC_OP_PS, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_AB | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_PROGRAMEXCEPTION | FL_FLOAT_EXCEPTION}},
   {TABLE_4_SUBOP5, 23, {"ps_sel", interp_ps_sel, PPC_OP_PS, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_ABC | FL_IN_FLOAT_BC_BITEXACT | FL_RC_BIT_F | FL_USE_FPU
         | FL_PROGRAMEXCEPTION}},
   {TABLE_4_SUBOP5, 24, {"ps_res", interp_ps_res, PPC_OP_PS, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_B | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_PROGRAMEXCEPTION | FL_FLOAT_EXCEPTION | FL_FLOAT_DIV}},
   {TABLE_4_SUBOP5, 25, {"ps_mul", interp_ps_mul, PPC_OP_PS, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_AC | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_PROGRAMEXCEPTION | FL_FLOAT_EXCEPTION}},
   {TABLE_4_SUBOP5, 26, {"ps_rsqrte", interp_ps_rsqrte, PPC_OP_PS, 2,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_B | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_PROGRAMEXCEPTION | FL_FLOAT_EXCEPTION | FL_FLOAT_DIV}},
   {TABLE_4_SUBOP5, 28, {"ps_msub", interp_ps_msub, PPC_OP_PS, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_ABC | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_PROGRAMEXCEPTION | FL_FLOAT_EXCEPTION}},
   {TABLE_4_SUBOP5, 29, {"ps_madd", interp_ps_madd, PPC_OP_PS, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_ABC | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_PROGRAMEXCEPTION | FL_FLOAT_EXCEPTION}},
   {TABLE_4_SUBOP5, 30, {"ps_nmsub", interp_ps_nmsub, PPC_OP_PS, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_ABC | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_PROGRAMEXCEPTION | FL_FLOAT_EXCEPTION}},
   {TABLE_4_SUBOP5, 31, {"ps_nmadd", interp_ps_nmadd, PPC_OP_PS, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_ABC | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_PROGRAMEXCEPTION | FL_FLOAT_EXCEPTION}},

   /* 4, by the lower 6 bits of the subopcode */
   {TABLE_4_SUBOP6, 6, {"psq_lx", interp_psq_lx, PPC_OP_LOAD_PS, 1,
      FL_OUT_FLOAT_D | FL_IN_A0B | FL_USE_FPU | FL_LOADSTORE}},
   {TABLE_4_SUBOP6, 7, {"psq_stx", interp_psq_stx, PPC_OP_STORE_PS, 1,
      FL_IN_FLOAT_S | FL_IN_A0B | FL_USE_FPU | FL_LOADSTORE}},
   {TABLE_4_SUBOP6, 38, {"psq_lux", interp_psq_lux, PPC_OP_LOAD_PS, 1,
      FL_OUT_FLOAT_D | FL_OUT_A | FL_IN_AB | FL_USE_FPU | FL_LOADSTORE}},
   {TABLE_4_SUBOP6, 39, {"psq_stux", interp_psq_stux, PPC_OP_STORE_PS, 1,
      FL_IN_FLOAT_S | FL_OUT_A | FL_IN_AB | FL_USE_FPU | FL_LOADSTORE}},

   /* 4 */
   {TABLE_4, 0, {"ps_cmpu0", interp_ps_cmpu0, PPC_OP_PS, 1,
      FL_IN_FLOAT_AB | FL_SET_CRn | FL_USE_FPU | FL_READ_FPRF | FL_SET_FPRF | FL_PROGRAMEXCEPTION
         | FL_FLOAT_EXCEPTION}},
   {TABLE_4, 32, {"ps_cmpo0", interp_ps_cmpo0, PPC_OP_PS, 1,
      FL_IN_FLOAT_AB | FL_SET_CRn | FL_USE_FPU | FL_READ_FPRF | FL_SET_FPRF | FL_PROGRAMEXCEPTION
         | FL_FLOAT_EXCEPTION}},
   {TABLE_4, 40, {"ps_neg", interp_ps_neg, PPC_OP_PS, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_B | FL_IN_FLOAT_B_BITEXACT | FL_RC_BIT_F | FL_USE_FPU
         | FL_PROGRAMEXCEPTION}},
   {TABLE_4, 136, {"ps_nabs", interp_ps_nabs, PPC_OP_PS, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_B | FL_IN_FLOAT_B_BITEXACT | FL_RC_BIT_F | FL_USE_FPU
         | FL_PROGRAMEXCEPTION}},
   {TABLE_4, 264, {"ps_abs", interp_ps_abs, PPC_OP_PS, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_B | FL_IN_FLOAT_B_BITEXACT | FL_RC_BIT_F | FL_USE_FPU
         | FL_PROGRAMEXCEPTION}},
   {TABLE_4, 64, {"ps_cmpu1", interp_ps_cmpu1, PPC_OP_PS, 1,
      FL_IN_FLOAT_AB | FL_SET_CRn | FL_USE_FPU | FL_READ_FPRF | FL_SET_FPRF | FL_PROGRAMEXCEPTION
         | FL_FLOAT_EXCEPTION}},
   {TABLE_4, 72, {"ps_mr", interp_ps_mr, PPC_OP_PS, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_B | FL_IN_FLOAT_B_BITEXACT | FL_RC_BIT_F | FL_USE_FPU
         | FL_PROGRAMEXCEPTION}},
   {TABLE_4, 96, {"ps_cmpo1", interp_ps_cmpo1, PPC_OP_PS, 1,
      FL_IN_FLOAT_AB | FL_SET_CRn | FL_USE_FPU | FL_READ_FPRF | FL_SET_FPRF | FL_PROGRAMEXCEPTION
         | FL_FLOAT_EXCEPTION}},
   {TABLE_4, 528, {"ps_merge00", interp_ps_merge00, PPC_OP_PS, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_AB | FL_IN_FLOAT_AB_BITEXACT | FL_RC_BIT_F | FL_USE_FPU
         | FL_PROGRAMEXCEPTION}},
   {TABLE_4, 560, {"ps_merge01", interp_ps_merge01, PPC_OP_PS, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_AB | FL_IN_FLOAT_AB_BITEXACT | FL_RC_BIT_F | FL_USE_FPU
         | FL_PROGRAMEXCEPTION}},
   {TABLE_4, 592, {"ps_merge10", interp_ps_merge10, PPC_OP_PS, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_AB | FL_IN_FLOAT_AB_BITEXACT | FL_RC_BIT_F | FL_USE_FPU
         | FL_PROGRAMEXCEPTION}},
   {TABLE_4, 624, {"ps_merge11", interp_ps_merge11, PPC_OP_PS, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_AB | FL_IN_FLOAT_AB_BITEXACT | FL_RC_BIT_F | FL_USE_FPU
         | FL_PROGRAMEXCEPTION}},
   {TABLE_4, 1014, {"dcbz_l", interp_dcbz_l, PPC_OP_SYSTEM, 1,
      FL_IN_A0B | FL_LOADSTORE | FL_PROGRAMEXCEPTION}},

   /* 19 */
   {TABLE_19, 528, {"bcctrx", interp_bcctrx, PPC_OP_BRANCH, 1, FL_ENDBLOCK | FL_READ_CR_BI}},
   {TABLE_19, 16, {"bclrx", interp_bclrx, PPC_OP_BRANCH, 1, FL_ENDBLOCK | FL_READ_CR_BI}},
   {TABLE_19, 257, {"crand", interp_crand, PPC_OP_CR, 1, 0}},
   {TABLE_19, 129, {"crandc", interp_crandc, PPC_OP_CR, 1, 0}},
   {TABLE_19, 289, {"creqv", interp_creqv, PPC_OP_CR, 1, 0}},
   {TABLE_19, 225, {"crnand", interp_crnand, PPC_OP_CR, 1, 0}},
   {TABLE_19, 33, {"crnor", interp_crnor, PPC_OP_CR, 1, 0}},
   {TABLE_19, 449, {"cror", interp_cror, PPC_OP_CR, 1, 0}},
   {TABLE_19, 417, {"crorc", interp_crorc, PPC_OP_CR, 1, 0}},
   {TABLE_19, 193, {"crxor", interp_crxor, PPC_OP_CR, 1, 0}},
   {TABLE_19, 150, {"isync", interp_isync, PPC_OP_INSTRUCTION_CACHE, 1, FL_NO_REORDER}},
   {TABLE_19, 0, {"mcrf", interp_mcrf, PPC_OP_SYSTEM, 1, FL_SET_CRn | FL_READ_CRn}},
   {TABLE_19, 50, {"rfi", interp_rfi, PPC_OP_SYSTEM, 2,
      FL_ENDBLOCK | FL_CHECKEXCEPTIONS | FL_PROGRAMEXCEPTION | FL_SET_MSR}},

   /* 31 */
   {TABLE_31, 266, {"addx", interp_addx, PPC_OP_INTEGER, 1, FL_OUT_D | FL_IN_AB | FL_RC_BIT}},
   {TABLE_31, 778, {"addox", interp_addx, PPC_OP_INTEGER, 1,
      FL_OUT_D | FL_IN_AB | FL_RC_BIT | FL_SET_OE}},
   {TABLE_31, 10, {"addcx", interp_addcx, PPC_OP_INTEGER, 1,
      FL_OUT_D | FL_IN_AB | FL_SET_CA | FL_RC_BIT}},
   {TABLE_31, 522, {"addcox", interp_addcx, PPC_OP_INTEGER, 1,
      FL_OUT_D | FL_IN_AB | FL_SET_CA | FL_RC_BIT | FL_SET_OE}},
   {TABLE_31, 138, {"addex", interp_addex, PPC_OP_INTEGER, 1,
      FL_OUT_D | FL_IN_AB | FL_READ_CA | FL_SET_CA | FL_RC_BIT}},
   {TABLE_31, 650, {"addeox", interp_addex, PPC_OP_INTEGER, 1,
      FL_OUT_D | FL_IN_AB | FL_READ_CA | FL_SET_CA | FL_RC_BIT | FL_SET_OE}},
   {TABLE_31, 234, {"addmex", interp_addmex, PPC_OP_INTEGER, 1,
      FL_OUT_D | FL_IN_A | FL_READ_CA | FL_SET_CA | FL_RC_BIT}},
   {TABLE_31, 746, {"addmeox", interp_addmex, PPC_OP_INTEGER, 1,
      FL_OUT_D | FL_IN_A | FL_READ_CA | FL_SET_CA | FL_RC_BIT | FL_SET_OE}},
   {TABLE_31, 202, {"addzex", interp_addzex, PPC_OP_INTEGER, 1,
      FL_OUT_D | FL_IN_A | FL_READ_CA | FL_SET_CA | FL_RC_BIT}},
   {TABLE_31, 714, {"addzeox", interp_addzex, PPC_OP_INTEGER, 1,
      FL_OUT_D | FL_IN_A | FL_READ_CA | FL_SET_CA | FL_RC_BIT | FL_SET_OE}},
   {TABLE_31, 491, {"divwx", interp_divwx, PPC_OP_INTEGER, 40, FL_OUT_D | FL_IN_AB | FL_RC_BIT}},
   {TABLE_31, 1003, {"divwox", interp_divwx, PPC_OP_INTEGER, 40,
      FL_OUT_D | FL_IN_AB | FL_RC_BIT | FL_SET_OE}},
   {TABLE_31, 459, {"divwux", interp_divwux, PPC_OP_INTEGER, 40, FL_OUT_D | FL_IN_AB | FL_RC_BIT}},
   {TABLE_31, 971, {"divwuox", interp_divwux, PPC_OP_INTEGER, 40,
      FL_OUT_D | FL_IN_AB | FL_RC_BIT | FL_SET_OE}},
   {TABLE_31, 75, {"mulhwx", interp_mulhwx, PPC_OP_INTEGER, 5, FL_OUT_D | FL_IN_AB | FL_RC_BIT}},
   {TABLE_31, 11, {"mulhwux", interp_mulhwux, PPC_OP_INTEGER, 5, FL_OUT_D | FL_IN_AB | FL_RC_BIT}},
   {TABLE_31, 235, {"mullwx", interp_mullwx, PPC_OP_INTEGER, 5, FL_OUT_D | FL_IN_AB | FL_RC_BIT}},
   {TABLE_31, 747, {"mullwox", interp_mullwx, PPC_OP_INTEGER, 5,
      FL_OUT_D | FL_IN_AB | FL_RC_BIT | FL_SET_OE}},
   {TABLE_31, 104, {"negx", interp_negx, PPC_OP_INTEGER, 1, FL_OUT_D | FL_IN_A | FL_RC_BIT}},
   {TABLE_31, 616, {"negox", interp_negx, PPC_OP_INTEGER, 1,
      FL_OUT_D | FL_IN_A | FL_RC_BIT | FL_SET_OE}},
   {TABLE_31, 40, {"subfx", interp_subfx, PPC_OP_INTEGER, 1, FL_OUT_D | FL_IN_AB | FL_RC_BIT}},
   {TABLE_31, 552, {"subfox", interp_subfx, PPC_OP_INTEGER, 1,
      FL_OUT_D | FL_IN_AB | FL_RC_BIT | FL_SET_OE}},
   {TABLE_31, 8, {"subfcx", interp_subfcx, PPC_OP_INTEGER, 1,
      FL_OUT_D | FL_IN_AB | FL_SET_CA | FL_RC_BIT}},
   {TABLE_31, 520, {"subfcox", interp_subfcx, PPC_OP_INTEGER, 1,
      FL_OUT_D | FL_IN_AB | FL_SET_CA | FL_RC_BIT | FL_SET_OE}},
   {TABLE_31, 136, {"subfex", interp_subfex, PPC_OP_INTEGER, 1,
      FL_OUT_D | FL_IN_AB | FL_READ_CA | FL_SET_CA | FL_RC_BIT}},
   {TABLE_31, 648, {"subfeox", interp_subfex, PPC_OP_INTEGER, 1,
      FL_OUT_D | FL_IN_AB | FL_READ_CA | FL_SET_CA | FL_RC_BIT | FL_SET_OE}},
   {TABLE_31, 232, {"subfmex", interp_subfmex, PPC_OP_INTEGER, 1,
      FL_OUT_D | FL_IN_A | FL_READ_CA | FL_SET_CA | FL_RC_BIT}},
   {TABLE_31, 744, {"subfmeox", interp_subfmex, PPC_OP_INTEGER, 1,
      FL_OUT_D | FL_IN_A | FL_READ_CA | FL_SET_CA | FL_RC_BIT | FL_SET_OE}},
   {TABLE_31, 200, {"subfzex", interp_subfzex, PPC_OP_INTEGER, 1,
      FL_OUT_D | FL_IN_A | FL_READ_CA | FL_SET_CA | FL_RC_BIT}},
   {TABLE_31, 712, {"subfzeox", interp_subfzex, PPC_OP_INTEGER, 1,
      FL_OUT_D | FL_IN_A | FL_READ_CA | FL_SET_CA | FL_RC_BIT | FL_SET_OE}},
   {TABLE_31, 28, {"andx", interp_andx, PPC_OP_INTEGER, 1, FL_OUT_A | FL_IN_SB | FL_RC_BIT}},
   {TABLE_31, 60, {"andcx", interp_andcx, PPC_OP_INTEGER, 1, FL_OUT_A | FL_IN_SB | FL_RC_BIT}},
   {TABLE_31, 444, {"orx", interp_orx, PPC_OP_INTEGER, 1, FL_OUT_A | FL_IN_SB | FL_RC_BIT}},
   {TABLE_31, 124, {"norx", interp_norx, PPC_OP_INTEGER, 1, FL_OUT_A | FL_IN_SB | FL_RC_BIT}},
   {TABLE_31, 316, {"xorx", interp_xorx, PPC_OP_INTEGER, 1, FL_OUT_A | FL_IN_SB | FL_RC_BIT}},
   {TABLE_31, 412, {"orcx", interp_orcx, PPC_OP_INTEGER, 1, FL_OUT_A | FL_IN_SB | FL_RC_BIT}},
   {TABLE_31, 476, {"nandx", interp_nandx, PPC_OP_INTEGER, 1, FL_OUT_A | FL_IN_SB | FL_RC_BIT}},
   {TABLE_31, 284, {"eqvx", interp_eqvx, PPC_OP_INTEGER, 1, FL_OUT_A | FL_IN_SB | FL_RC_BIT}},
   {TABLE_31, 0, {"cmp", interp_cmp, PPC_OP_INTEGER, 1, FL_IN_AB | FL_SET_CRn}},
   {TABLE_31, 32, {"cmpl", interp_cmpl, PPC_OP_INTEGER, 1, FL_IN_AB | FL_SET_CRn}},
   {TABLE_31, 26, {"cntlzwx", interp_cntlzwx, PPC_OP_INTEGER, 1, FL_OUT_A | FL_IN_S | FL_RC_BIT}},
   {TABLE_31, 922, {"extshx", interp_extshx, PPC_OP_INTEGER, 1, FL_OUT_A | FL_IN_S | FL_RC_BIT}},
   {TABLE_31, 954, {"extsbx", interp_extsbx, PPC_OP_INTEGER, 1, FL_OUT_A | FL_IN_S | FL_RC_BIT}},
   {TABLE_31, 536, {"srwx", interp_srwx, PPC_OP_INTEGER, 1, FL_OUT_A | FL_IN_SB | FL_RC_BIT}},
   {TABLE_31, 792, {"srawx", interp_srawx, PPC_OP_INTEGER, 1,
      FL_OUT_A | FL_IN_SB | FL_SET_CA | FL_RC_BIT}},
   {TABLE_31, 824, {"srawix", interp_srawix, PPC_OP_INTEGER, 1,
      FL_OUT_A | FL_IN_S | FL_SET_CA | FL_RC_BIT}},
   {TABLE_31, 24, {"slwx", interp_slwx, PPC_OP_INTEGER, 1, FL_OUT_A | FL_IN_SB | FL_RC_BIT}},
   {TABLE_31, 54, {"dcbst", interp_dcbst, PPC_OP_DATA_CACHE, 5, FL_IN_A0B | FL_LOADSTORE}},
   {TABLE_31, 86, {"dcbf", interp_dcbf, PPC_OP_DATA_CACHE, 5, FL_IN_A0B | FL_LOADSTORE}},
   {TABLE_31, 246, {"dcbtst", interp_dcbtst, PPC_OP_DATA_CACHE, 2, 0}},
   {TABLE_31, 278, {"dcbt", interp_dcbt, PPC_OP_DATA_CACHE, 2, 0}},
   {TABLE_31, 470, {"dcbi", interp_dcbi, PPC_OP_DATA_CACHE, 5,
      FL_IN_A0B | FL_LOADSTORE | FL_PROGRAMEXCEPTION}},
   {TABLE_31, 758, {"dcba", interp_dcba, PPC_OP_DATA_CACHE, 5, 0}},
   {TABLE_31, 1014, {"dcbz", interp_dcbz, PPC_OP_DATA_CACHE, 5, FL_IN_A0B | FL_LOADSTORE}},
   /* load word */
   {TABLE_31, 23, {"lwzx", interp_lwzx, PPC_OP_LOAD, 1, FL_OUT_D | FL_IN_A0B | FL_LOADSTORE}},
   {TABLE_31, 55, {"lwzux", interp_lwzux, PPC_OP_LOAD, 1,
      FL_OUT_D | FL_OUT_A | FL_IN_AB | FL_LOADSTORE}},
   /* load halfword */
   {TABLE_31, 279, {"lhzx", interp_lhzx, PPC_OP_LOAD, 1, FL_OUT_D | FL_IN_A0B | FL_LOADSTORE}},
   {TABLE_31, 311, {"lhzux", interp_lhzux, PPC_OP_LOAD, 1,
      FL_OUT_D | FL_OUT_A | FL_IN_AB | FL_LOADSTORE}},
   /* load halfword signextend */
   {TABLE_31, 343, {"lhax", interp_lhax, PPC_OP_LOAD, 1, FL_OUT_D | FL_IN_A0B | FL_LOADSTORE}},
   {TABLE_31, 375, {"lhaux", interp_lhaux, PPC_OP_LOAD, 1,
      FL_OUT_D | FL_OUT_A | FL_IN_AB | FL_LOADSTORE}},
   /* load byte */
   {TABLE_31, 87, {"lbzx", interp_lbzx, PPC_OP_LOAD, 1, FL_OUT_D | FL_IN_A0B | FL_LOADSTORE}},
   {TABLE_31, 119, {"lbzux", interp_lbzux, PPC_OP_LOAD, 1,
      FL_OUT_D | FL_OUT_A | FL_IN_AB | FL_LOADSTORE}},
   /* load byte reverse */
   {TABLE_31, 534, {"lwbrx", interp_lwbrx, PPC_OP_LOAD, 1, FL_OUT_D | FL_IN_A0B | FL_LOADSTORE}},
   {TABLE_31, 790, {"lhbrx", interp_lhbrx, PPC_OP_LOAD, 1, FL_OUT_D | FL_IN_A0B | FL_LOADSTORE}},
   /* Conditional load/store (Wii SMP) */
   {TABLE_31, 150, {"stwcxd", interp_stwcxd, PPC_OP_STORE, 1,
      FL_IN_S | FL_IN_A0B | FL_SET_CR0 | FL_LOADSTORE}},
   {TABLE_31, 20, {"lwarx", interp_lwarx, PPC_OP_LOAD, 1,
      FL_OUT_D | FL_IN_A0B | FL_SET_CR0 | FL_LOADSTORE}},
   /* load string (Inst these) */
   {TABLE_31, 533, {"lswx", interp_lswx, PPC_OP_LOAD, 1, FL_IN_A0B | FL_OUT_D | FL_LOADSTORE}},
   {TABLE_31, 597, {"lswi", interp_lswi, PPC_OP_LOAD, 1, FL_IN_A0 | FL_OUT_D | FL_LOADSTORE}},
   /* store word */
   {TABLE_31, 151, {"stwx", interp_stwx, PPC_OP_STORE, 1, FL_IN_S | FL_IN_A0B | FL_LOADSTORE}},
   {TABLE_31, 183, {"stwux", interp_stwux, PPC_OP_STORE, 1,
      FL_IN_S | FL_OUT_A | FL_IN_AB | FL_LOADSTORE}},
   /* store halfword */
   {TABLE_31, 407, {"sthx", interp_sthx, PPC_OP_STORE, 1, FL_IN_S | FL_IN_A0B | FL_LOADSTORE}},
   {TABLE_31, 439, {"sthux", interp_sthux, PPC_OP_STORE, 1,
      FL_IN_S | FL_OUT_A | FL_IN_AB | FL_LOADSTORE}},
   /* store byte */
   {TABLE_31, 215, {"stbx", interp_stbx, PPC_OP_STORE, 1, FL_IN_S | FL_IN_A0B | FL_LOADSTORE}},
   {TABLE_31, 247, {"stbux", interp_stbux, PPC_OP_STORE, 1,
      FL_IN_S | FL_OUT_A | FL_IN_AB | FL_LOADSTORE}},
   /* store bytereverse */
   {TABLE_31, 662, {"stwbrx", interp_stwbrx, PPC_OP_STORE, 1, FL_IN_S | FL_IN_A0B | FL_LOADSTORE}},
   {TABLE_31, 918, {"sthbrx", interp_sthbrx, PPC_OP_STORE, 1, FL_IN_S | FL_IN_A0B | FL_LOADSTORE}},
   {TABLE_31, 661, {"stswx", interp_stswx, PPC_OP_STORE, 1, FL_IN_A0B | FL_LOADSTORE}},
   {TABLE_31, 725, {"stswi", interp_stswi, PPC_OP_STORE, 1, FL_IN_A0 | FL_LOADSTORE}},
   /* fp load/store */
   {TABLE_31, 535, {"lfsx", interp_lfsx, PPC_OP_LOAD_FP, 1,
      FL_OUT_FLOAT_D | FL_IN_A0B | FL_USE_FPU | FL_LOADSTORE | FL_LOAD_SINGLE}},
   {TABLE_31, 567, {"lfsux", interp_lfsux, PPC_OP_LOAD_FP, 1,
      FL_OUT_FLOAT_D | FL_IN_AB | FL_OUT_A | FL_USE_FPU | FL_LOADSTORE | FL_LOAD_SINGLE}},
   {TABLE_31, 599, {"lfdx", interp_lfdx, PPC_OP_LOAD_FP, 1,
      FL_INOUT_FLOAT_D | FL_IN_A0B | FL_USE_FPU | FL_LOADSTORE}},
   {TABLE_31, 631, {"lfdux", interp_lfdux, PPC_OP_LOAD_FP, 1,
      FL_INOUT_FLOAT_D | FL_IN_AB | FL_OUT_A | FL_USE_FPU | FL_LOADSTORE}},
   {TABLE_31, 663, {"stfsx", interp_stfsx, PPC_OP_STORE_FP, 1,
      FL_IN_FLOAT_S | FL_IN_A0B | FL_USE_FPU | FL_LOADSTORE}},
   {TABLE_31, 695, {"stfsux", interp_stfsux, PPC_OP_STORE_FP, 1,
      FL_IN_FLOAT_S | FL_IN_AB | FL_OUT_A | FL_USE_FPU | FL_LOADSTORE}},
   {TABLE_31, 727, {"stfdx", interp_stfdx, PPC_OP_STORE_FP, 1,
      FL_IN_FLOAT_S | FL_IN_A0B | FL_USE_FPU | FL_LOADSTORE | FL_STORE_DOUBLE}},
   {TABLE_31, 759, {"stfdux", interp_stfdux, PPC_OP_STORE_FP, 1,
      FL_IN_FLOAT_S | FL_IN_AB | FL_OUT_A | FL_USE_FPU | FL_LOADSTORE | FL_STORE_DOUBLE}},
   {TABLE_31, 983, {"stfiwx", interp_stfiwx, PPC_OP_STORE_FP, 1,
      FL_IN_FLOAT_S | FL_IN_A0B | FL_USE_FPU | FL_LOADSTORE}},
   {TABLE_31, 19, {"mfcr", interp_mfcr, PPC_OP_SYSTEM, 1, FL_OUT_D | FL_READ_ALL_CR}},
   {TABLE_31, 83, {"mfmsr", interp_mfmsr, PPC_OP_SYSTEM, 1, FL_OUT_D | FL_PROGRAMEXCEPTION}},
   {TABLE_31, 144, {"mtcrf", interp_mtcrf, PPC_OP_SYSTEM, 1,
      FL_IN_S | FL_SET_ALL_CR | FL_READ_ALL_CR}},
   {TABLE_31, 146, {"mtmsr", interp_mtmsr, PPC_OP_SYSTEM, 1,
      FL_IN_S | FL_ENDBLOCK | FL_PROGRAMEXCEPTION | FL_FLOAT_EXCEPTION | FL_SET_MSR}},
   {TABLE_31, 210, {"mtsr", interp_mtsr, PPC_OP_SYSTEM, 1, FL_IN_S | FL_PROGRAMEXCEPTION}},
   {TABLE_31, 242, {"mtsrin", interp_mtsrin, PPC_OP_SYSTEM, 1, FL_IN_SB | FL_PROGRAMEXCEPTION}},
   {TABLE_31, 339, {"mfspr", interp_mfspr, PPC_OP_SPR, 1, FL_OUT_D | FL_PROGRAMEXCEPTION}},
   {TABLE_31, 467, {"mtspr", interp_mtspr, PPC_OP_SPR, 2,
      FL_IN_S | FL_ENDBLOCK | FL_PROGRAMEXCEPTION}},
   {TABLE_31, 371, {"mftb", interp_mftb, PPC_OP_SYSTEM, 1,
      FL_OUT_D | FL_TIMER | FL_PROGRAMEXCEPTION}},
   {TABLE_31, 512, {"mcrxr", interp_mcrxr, PPC_OP_SYSTEM, 1, FL_SET_CRn | FL_READ_CA | FL_SET_CA}},
   {TABLE_31, 595, {"mfsr", interp_mfsr, PPC_OP_SYSTEM, 3, FL_OUT_D | FL_PROGRAMEXCEPTION}},
   {TABLE_31, 659, {"mfsrin", interp_mfsrin, PPC_OP_SYSTEM, 3,
      FL_OUT_D | FL_IN_B | FL_PROGRAMEXCEPTION}},
   {TABLE_31, 4, {"tw", interp_tw, PPC_OP_SYSTEM, 2, FL_IN_AB | FL_ENDBLOCK}},
   {TABLE_31, 598, {"sync", interp_sync, PPC_OP_SYSTEM, 3, 0}},
   {TABLE_31, 982, {"icbi", interp_icbi, PPC_OP_SYSTEM, 4, FL_IN_A0B | FL_ENDBLOCK | FL_LOADSTORE}},
   /* Unused instructions on GC */
   {TABLE_31, 310, {"eciwx", interp_eciwx, PPC_OP_SYSTEM, 1, FL_IN_A0B | FL_OUT_D | FL_LOADSTORE}},
   {TABLE_31, 438, {"ecowx", interp_ecowx, PPC_OP_SYSTEM, 1, FL_IN_A0B | FL_IN_S | FL_LOADSTORE}},
   {TABLE_31, 854, {"eieio", interp_eieio, PPC_OP_SYSTEM, 1, 0}},
   {TABLE_31, 306, {"tlbie", interp_tlbie, PPC_OP_SYSTEM, 1, FL_IN_B | FL_PROGRAMEXCEPTION}},
   {TABLE_31, 566, {"tlbsync", interp_tlbsync, PPC_OP_SYSTEM, 1, FL_PROGRAMEXCEPTION}},

   /* 59 */
   {TABLE_59, 18, {"fdivsx", interp_fdivsx, PPC_OP_SINGLE_FP, 17,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_AB | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_FLOAT_EXCEPTION | FL_FLOAT_DIV}},
   {TABLE_59, 20, {"fsubsx", interp_fsubsx, PPC_OP_SINGLE_FP, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_AB | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_FLOAT_EXCEPTION}},
   {TABLE_59, 21, {"faddsx", interp_faddsx, PPC_OP_SINGLE_FP, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_AB | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_FLOAT_EXCEPTION}},
   {TABLE_59, 24, {"fresx", interp_fresx, PPC_OP_SINGLE_FP, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_B | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_FLOAT_EXCEPTION | FL_FLOAT_DIV}},
   {TABLE_59, 25, {"fmulsx", interp_fmulsx, PPC_OP_SINGLE_FP, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_AC | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_FLOAT_EXCEPTION}},
   {TABLE_59, 28, {"fmsubsx", interp_fmsubsx, PPC_OP_SINGLE_FP, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_ABC | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_FLOAT_EXCEPTION}},
   {TABLE_59, 29, {"fmaddsx", interp_fmaddsx, PPC_OP_SINGLE_FP, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_ABC | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_FLOAT_EXCEPTION}},
   {TABLE_59, 30, {"fnmsubsx", interp_fnmsubsx, PPC_OP_SINGLE_FP, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_ABC | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_FLOAT_EXCEPTION}},
   {TABLE_59, 31, {"fnmaddsx", interp_fnmaddsx, PPC_OP_SINGLE_FP, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_ABC | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_FLOAT_EXCEPTION}},

   /* 63 */
   {TABLE_63, 264, {"fabsx", interp_fabsx, PPC_OP_DOUBLE_FP, 1,
      FL_INOUT_FLOAT_D | FL_IN_FLOAT_B | FL_IN_FLOAT_B_BITEXACT | FL_RC_BIT_F | FL_USE_FPU}},
   /* FIXME: fcmp modifies the FPRF flags, but if the flags are clobbered later, we don't actually
    * need to calculate or store them here. So FL_READ_FPRF and FL_SET_FPRF is not an ideal
    * representation of fcmp's effect on FPRF flags and might result in slightly sub-optimal
    * code. */
   {TABLE_63, 32, {"fcmpo", interp_fcmpo, PPC_OP_DOUBLE_FP, 1,
      FL_IN_FLOAT_AB | FL_SET_CRn | FL_USE_FPU | FL_READ_FPRF | FL_SET_FPRF | FL_FLOAT_EXCEPTION}},
   {TABLE_63, 0, {"fcmpu", interp_fcmpu, PPC_OP_DOUBLE_FP, 1,
      FL_IN_FLOAT_AB | FL_SET_CRn | FL_USE_FPU | FL_READ_FPRF | FL_SET_FPRF | FL_FLOAT_EXCEPTION}},
   {TABLE_63, 14, {"fctiwx", interp_fctiwx, PPC_OP_DOUBLE_FP, 1,
      FL_INOUT_FLOAT_D | FL_IN_FLOAT_B | FL_RC_BIT_F | FL_USE_FPU | FL_FLOAT_EXCEPTION}},
   {TABLE_63, 15, {"fctiwzx", interp_fctiwzx, PPC_OP_DOUBLE_FP, 1,
      FL_INOUT_FLOAT_D | FL_IN_FLOAT_B | FL_RC_BIT_F | FL_USE_FPU | FL_FLOAT_EXCEPTION}},
   {TABLE_63, 72, {"fmrx", interp_fmrx, PPC_OP_DOUBLE_FP, 1,
      FL_INOUT_FLOAT_D | FL_IN_FLOAT_B | FL_IN_FLOAT_B_BITEXACT | FL_RC_BIT_F | FL_USE_FPU}},
   {TABLE_63, 136, {"fnabsx", interp_fnabsx, PPC_OP_DOUBLE_FP, 1,
      FL_INOUT_FLOAT_D | FL_IN_FLOAT_B | FL_RC_BIT_F | FL_IN_FLOAT_B_BITEXACT | FL_USE_FPU}},
   {TABLE_63, 40, {"fnegx", interp_fnegx, PPC_OP_DOUBLE_FP, 1,
      FL_INOUT_FLOAT_D | FL_IN_FLOAT_B | FL_RC_BIT_F | FL_IN_FLOAT_B_BITEXACT | FL_USE_FPU}},
   {TABLE_63, 12, {"frspx", interp_frspx, PPC_OP_DOUBLE_FP, 1,
      FL_OUT_FLOAT_D | FL_IN_FLOAT_B | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_FLOAT_EXCEPTION | FL_ROUND_SINGLE}},
   {TABLE_63, 64, {"mcrfs", interp_mcrfs, PPC_OP_SYSTEM_FP, 1,
      FL_SET_CRn | FL_USE_FPU | FL_READ_FPRF}},
   {TABLE_63, 583, {"mffsx", interp_mffsx, PPC_OP_SYSTEM_FP, 1,
      FL_RC_BIT_F | FL_INOUT_FLOAT_D | FL_USE_FPU | FL_READ_FPRF}},
   {TABLE_63, 70, {"mtfsb0x", interp_mtfsb0x, PPC_OP_SYSTEM_FP, 3,
      FL_RC_BIT_F | FL_USE_FPU | FL_READ_FPRF | FL_SET_FPRF | FL_SET_FP_MODE}},
   {TABLE_63, 38, {"mtfsb1x", interp_mtfsb1x, PPC_OP_SYSTEM_FP, 3,
      FL_RC_BIT_F | FL_USE_FPU | FL_READ_FPRF | FL_SET_FPRF | FL_FLOAT_EXCEPTION | FL_SET_FP_MODE}},
   {TABLE_63, 134, {"mtfsfix", interp_mtfsfix, PPC_OP_SYSTEM_FP, 3,
      FL_RC_BIT_F | FL_USE_FPU | FL_READ_FPRF | FL_SET_FPRF | FL_FLOAT_EXCEPTION | FL_SET_FP_MODE}},
   {TABLE_63, 711, {"mtfsfx", interp_mtfsfx, PPC_OP_SYSTEM_FP, 3,
      FL_RC_BIT_F | FL_IN_FLOAT_B | FL_USE_FPU | FL_READ_FPRF | FL_SET_FPRF | FL_FLOAT_EXCEPTION
         | FL_SET_FP_MODE}},

   /* 63, by the lower 5 bits of the subopcode */
   {TABLE_63_SUBOP5, 18, {"fdivx", interp_fdivx, PPC_OP_DOUBLE_FP, 31,
      FL_INOUT_FLOAT_D | FL_IN_FLOAT_AB | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_FLOAT_EXCEPTION | FL_FLOAT_DIV}},
   {TABLE_63_SUBOP5, 20, {"fsubx", interp_fsubx, PPC_OP_DOUBLE_FP, 1,
      FL_INOUT_FLOAT_D | FL_IN_FLOAT_AB | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_FLOAT_EXCEPTION}},
   {TABLE_63_SUBOP5, 21, {"faddx", interp_faddx, PPC_OP_DOUBLE_FP, 1,
      FL_INOUT_FLOAT_D | FL_IN_FLOAT_AB | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_FLOAT_EXCEPTION}},
   {TABLE_63_SUBOP5, 23, {"fselx", interp_fselx, PPC_OP_DOUBLE_FP, 1,
      FL_INOUT_FLOAT_D | FL_IN_FLOAT_ABC | FL_IN_FLOAT_BC_BITEXACT | FL_RC_BIT_F | FL_USE_FPU}},
   {TABLE_63_SUBOP5, 25, {"fmulx", interp_fmulx, PPC_OP_DOUBLE_FP, 1,
      FL_INOUT_FLOAT_D | FL_IN_FLOAT_AC | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_FLOAT_EXCEPTION}},
   {TABLE_63_SUBOP5, 26, {"frsqrtex", interp_frsqrtex, PPC_OP_DOUBLE_FP, 1,
      FL_INOUT_FLOAT_D | FL_IN_FLOAT_B | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_FLOAT_EXCEPTION | FL_FLOAT_DIV}},
   {TABLE_63_SUBOP5, 28, {"fmsubx", interp_fmsubx, PPC_OP_DOUBLE_FP, 1,
      FL_INOUT_FLOAT_D | FL_IN_FLOAT_ABC | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_FLOAT_EXCEPTION}},
   {TABLE_63_SUBOP5, 29, {"fmaddx", interp_fmaddx, PPC_OP_DOUBLE_FP, 1,
      FL_INOUT_FLOAT_D | FL_IN_FLOAT_ABC | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_FLOAT_EXCEPTION}},
   {TABLE_63_SUBOP5, 30, {"fnmsubx", interp_fnmsubx, PPC_OP_DOUBLE_FP, 1,
      FL_INOUT_FLOAT_D | FL_IN_FLOAT_ABC | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_FLOAT_EXCEPTION}},
   {TABLE_63_SUBOP5, 31, {"fnmaddx", interp_fnmaddx, PPC_OP_DOUBLE_FP, 1,
      FL_INOUT_FLOAT_D | FL_IN_FLOAT_ABC | FL_RC_BIT_F | FL_USE_FPU | FL_SET_FPRF
         | FL_FLOAT_EXCEPTION}}
};

/* The instructions fit in the indices below */
typedef char op_index_fits[ARRAY_SIZE(s_ops) <= 256 ? 1 : -1];

/* Where in s_ops each opcode is */
static u8 s_primary[64];
static u8 s_table4[1024];
static u8 s_table19[1024];
static u8 s_table31[1024];
static u8 s_table59[32];
static u8 s_table63[1024];

/* An instruction in all the places its opcode is found at: every one of the size places that the
 * opcode is the lower bits of */
static void add_op(u8 *table, u32 size, u32 opcode, u32 bits, u32 index)
{
   for (; opcode < size; opcode += 1u << bits)
      table[opcode] = (u8)index;
}

void ppc_tables_init(void)
{
   u32 i;
   for (i = 1; i < ARRAY_SIZE(s_ops); i++)
   {
      const u32 opcode = s_ops[i].opcode;
      switch (s_ops[i].table)
      {
         case TABLE_PRIMARY:
            add_op(s_primary, 64, opcode, 6, i);
            break;
         case TABLE_4:
            add_op(s_table4, 1024, opcode, 10, i);
            break;
         case TABLE_4_SUBOP5:
            add_op(s_table4, 1024, opcode, 5, i);
            break;
         case TABLE_4_SUBOP6:
            add_op(s_table4, 1024, opcode, 6, i);
            break;
         case TABLE_19:
            add_op(s_table19, 1024, opcode, 10, i);
            break;
         case TABLE_31:
            add_op(s_table31, 1024, opcode, 10, i);
            break;
         case TABLE_59:
            add_op(s_table59, 32, opcode, 5, i);
            break;
         case TABLE_63:
            add_op(s_table63, 1024, opcode, 10, i);
            break;
         case TABLE_63_SUBOP5:
            add_op(s_table63, 1024, opcode, 5, i);
            break;
      }
   }
}

const ppc_op_info_t *ppc_get_op_info(UGeckoInstruction inst)
{
   u32 i;
   switch (inst.OPCD)
   {
      case 4:
         i = s_table4[inst.SUBOP10];
         break;
      case 19:
         i = s_table19[inst.SUBOP10];
         break;
      case 31:
         i = s_table31[inst.SUBOP10];
         break;
      case 59:
         i = s_table59[inst.SUBOP5];
         break;
      case 63:
         i = s_table63[inst.SUBOP10];
         break;
      default:
         i = s_primary[inst.OPCD];
         break;
   }
   return &s_ops[i].info;
}

bool ppc_is_valid_instruction(UGeckoInstruction inst)
{
   return ppc_get_op_info(inst)->type != PPC_OP_UNKNOWN;
}
