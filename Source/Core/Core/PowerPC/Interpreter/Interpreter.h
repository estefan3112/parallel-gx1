/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_INTERPRETER_INTERPRETER_H
#define CORE_POWERPC_INTERPRETER_INTERPRETER_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Core/PowerPC/CPUCoreBase.h"
#include "Core/PowerPC/Gekko.h"
#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

struct mmu;
struct ppc_state;
struct symbol_db;

/* The PowerPC interpreter: a CPU core that runs one instruction at a time. */
typedef struct interpreter
{
   cpu_core_t base; /* first: the core it is */
   core_system_t *system;
   struct ppc_state *ppc_state;
   struct mmu *mmu;
   struct symbol_db *ppc_symbol_db;
   UGeckoInstruction prev_inst;
   u32 last_pc;
   bool end_block;
} interpreter_t;

void interp_construct(interpreter_t *interpreter, core_system_t *system,
      struct ppc_state *ppc_state, struct mmu *mmu, struct symbol_db *ppc_symbol_db);

void interp_init(interpreter_t *interpreter);
void interp_shutdown(interpreter_t *interpreter);
void interp_single_step(interpreter_t *interpreter);
/* One instruction; its cycles */
int interp_single_step_inner(interpreter_t *interpreter);
/* From the PC to the end of a block: the cycles it took */
int interp_run_block(interpreter_t *interpreter);
void interp_run(interpreter_t *interpreter);
void interp_clear_cache(interpreter_t *interpreter);
const char *interp_name(const interpreter_t *interpreter);

void interp_unknown_instruction(interpreter_t *interpreter, UGeckoInstruction inst);

/* Branch Instructions */
void interp_bx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_bcx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_bcctrx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_bclrx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_hle_function(interpreter_t *interpreter, UGeckoInstruction inst);

/* Syscall Instruction */
void interp_sc(interpreter_t *interpreter, UGeckoInstruction inst);

/* Floating Point Instructions */
void interp_faddsx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_fdivsx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_fmaddsx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_fmsubsx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_fmulsx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_fnmaddsx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_fnmsubsx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_fresx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_fsubsx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_fabsx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_fcmpo(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_fcmpu(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_fctiwx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_fctiwzx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_fmrx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_fnabsx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_fnegx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_frspx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_faddx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_fdivx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_fmaddx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_fmsubx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_fmulx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_fnmaddx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_fnmsubx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_frsqrtex(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_fselx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_fsubx(interpreter_t *interpreter, UGeckoInstruction inst);

/* Integer Instructions */
void interp_addi(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_addic(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_addic_rc(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_addis(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_andi_rc(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_andis_rc(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_cmpi(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_cmpli(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_mulli(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ori(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_oris(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_subfic(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_twi(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_xori(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_xoris(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_rlwimix(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_rlwinmx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_rlwnmx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_andx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_andcx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_cmp(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_cmpl(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_cntlzwx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_eqvx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_extsbx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_extshx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_nandx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_norx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_orx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_orcx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_slwx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_srawx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_srawix(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_srwx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_tw(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_xorx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_addx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_addcx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_addex(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_addmex(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_addzex(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_divwx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_divwux(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_mulhwx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_mulhwux(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_mullwx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_negx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_subfx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_subfcx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_subfex(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_subfmex(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_subfzex(interpreter_t *interpreter, UGeckoInstruction inst);

/* Load/Store Instructions */
void interp_lbz(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lbzu(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lfd(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lfdu(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lfs(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lfsu(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lha(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lhau(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lhz(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lhzu(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lmw(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lwz(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lwzu(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_stb(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_stbu(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_stfd(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_stfdu(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_stfs(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_stfsu(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_sth(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_sthu(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_stmw(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_stw(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_stwu(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_dcba(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_dcbf(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_dcbi(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_dcbst(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_dcbt(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_dcbtst(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_dcbz(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_eciwx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ecowx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_eieio(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_icbi(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lbzux(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lbzx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lfdux(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lfdx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lfsux(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lfsx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lhaux(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lhax(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lhbrx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lhzux(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lhzx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lswi(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lswx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lwarx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lwbrx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lwzux(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_lwzx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_stbux(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_stbx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_stfdux(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_stfdx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_stfiwx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_stfsux(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_stfsx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_sthbrx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_sthux(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_sthx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_stswi(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_stswx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_stwbrx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_stwcxd(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_stwux(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_stwx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_tlbie(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_tlbsync(interpreter_t *interpreter, UGeckoInstruction inst);

/* Paired Instructions */
void interp_psq_l(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_psq_lu(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_psq_st(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_psq_stu(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_psq_lx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_psq_stx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_psq_lux(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_psq_stux(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_div(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_sub(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_add(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_sel(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_res(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_mul(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_rsqrte(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_msub(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_madd(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_nmsub(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_nmadd(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_neg(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_mr(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_nabs(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_abs(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_sum0(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_sum1(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_muls0(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_muls1(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_madds0(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_madds1(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_cmpu0(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_cmpo0(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_cmpu1(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_cmpo1(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_merge00(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_merge01(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_merge10(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_ps_merge11(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_dcbz_l(interpreter_t *interpreter, UGeckoInstruction inst);

/* System Registers Instructions */
void interp_mcrfs(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_mffsx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_mtfsb0x(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_mtfsb1x(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_mtfsfix(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_mtfsfx(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_mcrxr(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_mfcr(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_mfmsr(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_mfsr(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_mfsrin(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_mtmsr(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_mtsr(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_mtsrin(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_mfspr(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_mftb(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_mtcrf(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_mtspr(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_crand(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_crandc(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_creqv(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_crnand(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_crnor(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_cror(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_crorc(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_crxor(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_mcrf(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_rfi(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_sync(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_isync(interpreter_t *interpreter, UGeckoInstruction inst);

typedef void (*interp_instruction_t)(interpreter_t *interpreter, UGeckoInstruction inst);

interp_instruction_t interp_get_op(UGeckoInstruction inst);
void interp_run_op(interpreter_t *interpreter, UGeckoInstruction inst);

void interp_run_table4(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_run_table19(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_run_table31(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_run_table59(interpreter_t *interpreter, UGeckoInstruction inst);
void interp_run_table63(interpreter_t *interpreter, UGeckoInstruction inst);

u32 interp_helper_carry(u32 value1, u32 value2);

/* For the instructions' own files */
void interp_check_exceptions(interpreter_t *interpreter);
void interp_helper_update_cr0(struct ppc_state *ppc_state, u32 value);
void interp_helper_float_compare_ordered(struct ppc_state *ppc_state, UGeckoInstruction inst,
      double a, double b);
void interp_helper_float_compare_unordered(struct ppc_state *ppc_state, UGeckoInstruction inst,
      double a, double b);
void interp_helper_store_string(interpreter_t *interpreter, u32 ea, u32 n, u32 r);

RETRO_END_DECLS

#endif
