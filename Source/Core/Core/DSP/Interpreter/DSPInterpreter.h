/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_DSP_INTERPRETER_DSPINTERPRETER_H
#define CORE_DSP_INTERPRETER_DSPINTERPRETER_H

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"

RETRO_BEGIN_DECLS

struct sdsp;

#define DSPINT_WRITEBACK_LOG_SIZE 5

/* The DSP interpreter: the state it works on, and the writes of an extended opcode, made after
 * its main opcode's (see DSPInterpreter.c). */
typedef struct dsp_interpreter
{
   struct sdsp *state;
   u16 write_back_log[DSPINT_WRITEBACK_LOG_SIZE];
   int write_back_log_idx[DSPINT_WRITEBACK_LOG_SIZE];
} dsp_interpreter_t;

typedef void (*dspint_fn_t)(dsp_interpreter_t *in, u16 opc);

void dspint_init(dsp_interpreter_t *in, struct sdsp *state);

/* One instruction */
void dspint_step(dsp_interpreter_t *in);

/* If these simply return the same number of cycles as was passed into them, chances are that the
 * DSP is halted. */
int dspint_run_cycles_thread(dsp_interpreter_t *in, int cycles);
int dspint_run_cycles(dsp_interpreter_t *in, int cycles);

void dspint_write_control_register(dsp_interpreter_t *in, u16 val);
u16 dspint_read_control_register(dsp_interpreter_t *in);

/* For the recompiler: the writes of the last extended opcode */
void dspint_apply_write_back_log(dsp_interpreter_t *in);

/* The functions of every opcode and extended opcode, made once */
extern dspint_fn_t dspint_op_table[65536];
extern dspint_fn_t dspint_ext_op_table[256];
void dspint_init_instruction_tables(void);

static INLINE dspint_fn_t dspint_get_op(u16 inst)
{
   return dspint_op_table[inst];
}

static INLINE dspint_fn_t dspint_get_ext_op(u16 inst)
{
   /* a seven-bit extension */
   if ((inst >> 12) == 0x3)
      return dspint_ext_op_table[inst & 0x7F];
   return dspint_ext_op_table[inst & 0xFF];
}

/* All the opcode functions. */
void dspint_abs(dsp_interpreter_t *in, u16 opc);
void dspint_add(dsp_interpreter_t *in, u16 opc);
void dspint_addarn(dsp_interpreter_t *in, u16 opc);
void dspint_addax(dsp_interpreter_t *in, u16 opc);
void dspint_addaxl(dsp_interpreter_t *in, u16 opc);
void dspint_addi(dsp_interpreter_t *in, u16 opc);
void dspint_addis(dsp_interpreter_t *in, u16 opc);
void dspint_addp(dsp_interpreter_t *in, u16 opc);
void dspint_addpaxz(dsp_interpreter_t *in, u16 opc);
void dspint_addr(dsp_interpreter_t *in, u16 opc);
void dspint_andc(dsp_interpreter_t *in, u16 opc);
void dspint_andcf(dsp_interpreter_t *in, u16 opc);
void dspint_andf(dsp_interpreter_t *in, u16 opc);
void dspint_andi(dsp_interpreter_t *in, u16 opc);
void dspint_andr(dsp_interpreter_t *in, u16 opc);
void dspint_asl(dsp_interpreter_t *in, u16 opc);
void dspint_asr(dsp_interpreter_t *in, u16 opc);
void dspint_asr16(dsp_interpreter_t *in, u16 opc);
void dspint_asrn(dsp_interpreter_t *in, u16 opc);
void dspint_asrnr(dsp_interpreter_t *in, u16 opc);
void dspint_asrnrx(dsp_interpreter_t *in, u16 opc);
void dspint_bloop(dsp_interpreter_t *in, u16 opc);
void dspint_bloopi(dsp_interpreter_t *in, u16 opc);
void dspint_call(dsp_interpreter_t *in, u16 opc);
void dspint_callr(dsp_interpreter_t *in, u16 opc);
void dspint_clr(dsp_interpreter_t *in, u16 opc);
void dspint_clrl(dsp_interpreter_t *in, u16 opc);
void dspint_clrp(dsp_interpreter_t *in, u16 opc);
void dspint_cmp(dsp_interpreter_t *in, u16 opc);
void dspint_cmpaxh(dsp_interpreter_t *in, u16 opc);
void dspint_cmpi(dsp_interpreter_t *in, u16 opc);
void dspint_cmpis(dsp_interpreter_t *in, u16 opc);
void dspint_dar(dsp_interpreter_t *in, u16 opc);
void dspint_dec(dsp_interpreter_t *in, u16 opc);
void dspint_decm(dsp_interpreter_t *in, u16 opc);
void dspint_halt(dsp_interpreter_t *in, u16 opc);
void dspint_iar(dsp_interpreter_t *in, u16 opc);
void dspint_ifcc(dsp_interpreter_t *in, u16 opc);
void dspint_ilrr(dsp_interpreter_t *in, u16 opc);
void dspint_ilrrd(dsp_interpreter_t *in, u16 opc);
void dspint_ilrri(dsp_interpreter_t *in, u16 opc);
void dspint_ilrrn(dsp_interpreter_t *in, u16 opc);
void dspint_inc(dsp_interpreter_t *in, u16 opc);
void dspint_incm(dsp_interpreter_t *in, u16 opc);
void dspint_jcc(dsp_interpreter_t *in, u16 opc);
void dspint_jmprcc(dsp_interpreter_t *in, u16 opc);
void dspint_loop(dsp_interpreter_t *in, u16 opc);
void dspint_loopi(dsp_interpreter_t *in, u16 opc);
void dspint_lr(dsp_interpreter_t *in, u16 opc);
void dspint_lri(dsp_interpreter_t *in, u16 opc);
void dspint_lris(dsp_interpreter_t *in, u16 opc);
void dspint_lrr(dsp_interpreter_t *in, u16 opc);
void dspint_lrrd(dsp_interpreter_t *in, u16 opc);
void dspint_lrri(dsp_interpreter_t *in, u16 opc);
void dspint_lrrn(dsp_interpreter_t *in, u16 opc);
void dspint_lrs(dsp_interpreter_t *in, u16 opc);
void dspint_lsl(dsp_interpreter_t *in, u16 opc);
void dspint_lsl16(dsp_interpreter_t *in, u16 opc);
void dspint_lsr(dsp_interpreter_t *in, u16 opc);
void dspint_lsr16(dsp_interpreter_t *in, u16 opc);
void dspint_lsrn(dsp_interpreter_t *in, u16 opc);
void dspint_lsrnr(dsp_interpreter_t *in, u16 opc);
void dspint_lsrnrx(dsp_interpreter_t *in, u16 opc);
void dspint_madd(dsp_interpreter_t *in, u16 opc);
void dspint_maddc(dsp_interpreter_t *in, u16 opc);
void dspint_maddx(dsp_interpreter_t *in, u16 opc);
void dspint_mov(dsp_interpreter_t *in, u16 opc);
void dspint_movax(dsp_interpreter_t *in, u16 opc);
void dspint_movnp(dsp_interpreter_t *in, u16 opc);
void dspint_movp(dsp_interpreter_t *in, u16 opc);
void dspint_movpz(dsp_interpreter_t *in, u16 opc);
void dspint_movr(dsp_interpreter_t *in, u16 opc);
void dspint_mrr(dsp_interpreter_t *in, u16 opc);
void dspint_msub(dsp_interpreter_t *in, u16 opc);
void dspint_msubc(dsp_interpreter_t *in, u16 opc);
void dspint_msubx(dsp_interpreter_t *in, u16 opc);
void dspint_mul(dsp_interpreter_t *in, u16 opc);
void dspint_mulac(dsp_interpreter_t *in, u16 opc);
void dspint_mulaxh(dsp_interpreter_t *in, u16 opc);
void dspint_mulc(dsp_interpreter_t *in, u16 opc);
void dspint_mulcac(dsp_interpreter_t *in, u16 opc);
void dspint_mulcmv(dsp_interpreter_t *in, u16 opc);
void dspint_mulcmvz(dsp_interpreter_t *in, u16 opc);
void dspint_mulmv(dsp_interpreter_t *in, u16 opc);
void dspint_mulmvz(dsp_interpreter_t *in, u16 opc);
void dspint_mulx(dsp_interpreter_t *in, u16 opc);
void dspint_mulxac(dsp_interpreter_t *in, u16 opc);
void dspint_mulxmv(dsp_interpreter_t *in, u16 opc);
void dspint_mulxmvz(dsp_interpreter_t *in, u16 opc);
void dspint_neg(dsp_interpreter_t *in, u16 opc);
void dspint_nop(dsp_interpreter_t *in, u16 opc);
void dspint_notc(dsp_interpreter_t *in, u16 opc);
void dspint_nx(dsp_interpreter_t *in, u16 opc);
void dspint_orc(dsp_interpreter_t *in, u16 opc);
void dspint_ori(dsp_interpreter_t *in, u16 opc);
void dspint_orr(dsp_interpreter_t *in, u16 opc);
void dspint_ret(dsp_interpreter_t *in, u16 opc);
void dspint_rti(dsp_interpreter_t *in, u16 opc);
void dspint_sbclr(dsp_interpreter_t *in, u16 opc);
void dspint_sbset(dsp_interpreter_t *in, u16 opc);
void dspint_si(dsp_interpreter_t *in, u16 opc);
void dspint_sr(dsp_interpreter_t *in, u16 opc);
void dspint_srbith(dsp_interpreter_t *in, u16 opc);
void dspint_srr(dsp_interpreter_t *in, u16 opc);
void dspint_srrd(dsp_interpreter_t *in, u16 opc);
void dspint_srri(dsp_interpreter_t *in, u16 opc);
void dspint_srrn(dsp_interpreter_t *in, u16 opc);
void dspint_srs(dsp_interpreter_t *in, u16 opc);
void dspint_srsh(dsp_interpreter_t *in, u16 opc);
void dspint_sub(dsp_interpreter_t *in, u16 opc);
void dspint_subarn(dsp_interpreter_t *in, u16 opc);
void dspint_subax(dsp_interpreter_t *in, u16 opc);
void dspint_subp(dsp_interpreter_t *in, u16 opc);
void dspint_subr(dsp_interpreter_t *in, u16 opc);
void dspint_tst(dsp_interpreter_t *in, u16 opc);
void dspint_tstaxh(dsp_interpreter_t *in, u16 opc);
void dspint_tstprod(dsp_interpreter_t *in, u16 opc);
void dspint_xorc(dsp_interpreter_t *in, u16 opc);
void dspint_xori(dsp_interpreter_t *in, u16 opc);
void dspint_xorr(dsp_interpreter_t *in, u16 opc);

/* Extended ops */
void dspint_l(dsp_interpreter_t *in, u16 opc);
void dspint_ln(dsp_interpreter_t *in, u16 opc);
void dspint_ls(dsp_interpreter_t *in, u16 opc);
void dspint_lsn(dsp_interpreter_t *in, u16 opc);
void dspint_lsm(dsp_interpreter_t *in, u16 opc);
void dspint_lsnm(dsp_interpreter_t *in, u16 opc);
void dspint_sl(dsp_interpreter_t *in, u16 opc);
void dspint_sln(dsp_interpreter_t *in, u16 opc);
void dspint_slm(dsp_interpreter_t *in, u16 opc);
void dspint_slnm(dsp_interpreter_t *in, u16 opc);
void dspint_s(dsp_interpreter_t *in, u16 opc);
void dspint_sn(dsp_interpreter_t *in, u16 opc);
void dspint_ld(dsp_interpreter_t *in, u16 opc);
void dspint_ldax(dsp_interpreter_t *in, u16 opc);
void dspint_ldn(dsp_interpreter_t *in, u16 opc);
void dspint_ldaxn(dsp_interpreter_t *in, u16 opc);
void dspint_ldm(dsp_interpreter_t *in, u16 opc);
void dspint_ldaxm(dsp_interpreter_t *in, u16 opc);
void dspint_ldnm(dsp_interpreter_t *in, u16 opc);
void dspint_ldaxnm(dsp_interpreter_t *in, u16 opc);
void dspint_mv(dsp_interpreter_t *in, u16 opc);
void dspint_dr(dsp_interpreter_t *in, u16 opc);
void dspint_ir(dsp_interpreter_t *in, u16 opc);
void dspint_nr(dsp_interpreter_t *in, u16 opc);
void dspint_nop_ext(dsp_interpreter_t *in, u16 opc);

RETRO_END_DECLS

#endif
