/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_DSP_JIT_X64_DSPEMITTER_H
#define CORE_DSP_JIT_X64_DSPEMITTER_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Common/x64ABI.h"
#include "Common/x64Emitter.h"

#include "Core/DSP/DSPCore.h"
#include "Core/DSP/Jit/x64/DSPJitRegCache.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;

/* The DSP recompiler for x86-64. R15 holds the sdsp_t as its code runs. */

#define DSPJIT_IDLE_SKIP_CYCLES 0x1000
#define DSPJIT_MAX_BLOCKS 0x10000
#define DSPJIT_MAX_UNRESOLVED_JUMPS 0x10000

typedef struct dspjit_jump
{
   u16 dest;
   u32 next;
} dspjit_jump_t;

typedef struct dsp_emitter
{
   x64_code_block_t code;
   dsp_reg_cache_t gpr;
   sdsp_t *dsp;
   dsp_interpreter_t *interpreter;

   /* As a block is compiled: the address it is at and its start */
   u16 compile_pc;
   u16 last_pc; /* the instruction's before that */
   u16 start_address;
   /* The index of the last stored ext value, -1 when there is none */
   int store_index;
   int store_index2;

   u16 cycles_left; /* the running code's */
   u16 cycles_owed; /* those that wait until the code is made anew */
   bool running;

   /* What runs from each address: a block, or the stub that compiles it */
   const u8 *blocks[DSPJIT_MAX_BLOCKS];
   u16 block_size[DSPJIT_MAX_BLOCKS];
   /* Where another block jumps to each, NULL when it can't */
   const u8 *block_links[DSPJIT_MAX_BLOCKS];

   /* The not-yet-compiled blocks each block jumps to, as one singly linked list per block
    * (in the order the jumps were found) over a shared pool of entries. */
   dspjit_jump_t jump_pool[DSPJIT_MAX_UNRESOLVED_JUMPS];
   u32 unresolved_jumps[DSPJIT_MAX_BLOCKS];
   u32 free_jump;
   u32 waiting_jumps; /* of the pool, in a list */

   /* Code to start the dispatcher, to get back to it with the cycles run in EAX, and to compile
    * the block at the PC */
   const u8 *enter_dispatcher;
   const u8 *return_dispatcher;
   const u8 *stub_entry_point;
} dsp_emitter_t;

typedef void (*dspjit_fn_t)(dsp_emitter_t *jit, u16 opc);

/* NULL when out of memory */
dsp_emitter_t *dspjit_new(dsp_core_t *core);
void dspjit_delete(dsp_emitter_t *jit);

/* The cycles left of so many */
u16 dspjit_run_cycles(dsp_emitter_t *jit, u16 cycles);
void dspjit_do_state(dsp_emitter_t *jit, struct pointer_wrap *p);
/* The instruction RAM changed */
void dspjit_clear_iram(dsp_emitter_t *jit);

/* The functions of an opcode and an extended opcode, NULL for one the interpreter runs
 * (DSPJitTables.c) */
void dspjit_init_instruction_tables(void);
dspjit_fn_t dspjit_get_op(u16 inst);
dspjit_fn_t dspjit_get_ext_op(u16 inst);

/* ---- The rest is for the recompiler's own files ---- */

/* The state's fields, by R15 */
#define M_DSP(field) common_x64_mdisp(R15, (int)offsetof(sdsp_t, field))
#define M_DSP_PC M_DSP(pc)
#define M_DSP_EXCEPTIONS M_DSP(exceptions)
#define M_DSP_CONTROL_REG M_DSP(control_reg)
#define M_DSP_EXTERNAL_INTERRUPT M_DSP(external_interrupt_waiting)
#define M_DSP_STACK_TOP(stack) \
   common_x64_mdisp(R15, (int)(offsetof(sdsp_t, r.st) + sizeof(u16) * (stack)))
#define M_DSP_STACK_PTR(stack) \
   common_x64_mdisp(R15, (int)(offsetof(sdsp_t, reg_stack_ptrs) + (stack)))

/* Whether an instruction's flags are ever read */
bool dspjit_flags_needed(const dsp_emitter_t *jit);

/* Leaves the block with so many cycles run; what is compiled after is only reached around this */
void dspjit_emit_exit(dsp_emitter_t *jit, u16 cycles);

/* Has the block at dest jumped to once it is compiled */
void dspjit_add_unresolved_jump(dsp_emitter_t *jit, u16 block, u16 dest);

/* ---- Extended opcodes (DSPJitExtOps.c) ---- */
void dspjit_pop_ext_value(dsp_emitter_t *jit);
void dspjit_dr(dsp_emitter_t *jit, u16 opc);
void dspjit_ir(dsp_emitter_t *jit, u16 opc);
void dspjit_nr(dsp_emitter_t *jit, u16 opc);
void dspjit_mv(dsp_emitter_t *jit, u16 opc);
void dspjit_s(dsp_emitter_t *jit, u16 opc);
void dspjit_l(dsp_emitter_t *jit, u16 opc);
void dspjit_ls(dsp_emitter_t *jit, u16 opc);
void dspjit_sl(dsp_emitter_t *jit, u16 opc);
void dspjit_ld(dsp_emitter_t *jit, u16 opc);
void dspjit_ldax(dsp_emitter_t *jit, u16 opc);

/* ---- Moves and modes (DSPJitMisc.c) ---- */
void dspjit_mrr(dsp_emitter_t *jit, u16 opc);
void dspjit_lri(dsp_emitter_t *jit, u16 opc);
void dspjit_lris(dsp_emitter_t *jit, u16 opc);
void dspjit_nop(dsp_emitter_t *jit, u16 opc);
void dspjit_nx(dsp_emitter_t *jit, u16 opc);
void dspjit_dar(dsp_emitter_t *jit, u16 opc);
void dspjit_iar(dsp_emitter_t *jit, u16 opc);
void dspjit_subarn(dsp_emitter_t *jit, u16 opc);
void dspjit_addarn(dsp_emitter_t *jit, u16 opc);
void dspjit_sbclr(dsp_emitter_t *jit, u16 opc);
void dspjit_sbset(dsp_emitter_t *jit, u16 opc);
void dspjit_srbith(dsp_emitter_t *jit, u16 opc);

/* ---- Branches (DSPJitBranch.c) ---- */
void dspjit_write_branch_exit(dsp_emitter_t *jit);
void dspjit_jcc(dsp_emitter_t *jit, u16 opc);
void dspjit_jmprcc(dsp_emitter_t *jit, u16 opc);
void dspjit_call(dsp_emitter_t *jit, u16 opc);
void dspjit_callr(dsp_emitter_t *jit, u16 opc);
void dspjit_ifcc(dsp_emitter_t *jit, u16 opc);
void dspjit_ret(dsp_emitter_t *jit, u16 opc);
void dspjit_rti(dsp_emitter_t *jit, u16 opc);
void dspjit_halt(dsp_emitter_t *jit, u16 opc);
void dspjit_handle_loop(dsp_emitter_t *jit);
void dspjit_loop(dsp_emitter_t *jit, u16 opc);
void dspjit_loopi(dsp_emitter_t *jit, u16 opc);
void dspjit_bloop(dsp_emitter_t *jit, u16 opc);
void dspjit_bloopi(dsp_emitter_t *jit, u16 opc);

/* ---- Loads and stores (DSPJitLoadStore.c) ---- */
void dspjit_srsh(dsp_emitter_t *jit, u16 opc);
void dspjit_srs(dsp_emitter_t *jit, u16 opc);
void dspjit_lrs(dsp_emitter_t *jit, u16 opc);
void dspjit_lr(dsp_emitter_t *jit, u16 opc);
void dspjit_sr(dsp_emitter_t *jit, u16 opc);
void dspjit_si(dsp_emitter_t *jit, u16 opc);
void dspjit_lrr(dsp_emitter_t *jit, u16 opc);
void dspjit_srr(dsp_emitter_t *jit, u16 opc);
void dspjit_ilrr(dsp_emitter_t *jit, u16 opc);

/* ---- Arithmetic (DSPJitArithmetic.c) ---- */
void dspjit_clr(dsp_emitter_t *jit, u16 opc);
void dspjit_clrl(dsp_emitter_t *jit, u16 opc);
void dspjit_andcf(dsp_emitter_t *jit, u16 opc);
void dspjit_andf(dsp_emitter_t *jit, u16 opc);
void dspjit_tst(dsp_emitter_t *jit, u16 opc);
void dspjit_tstaxh(dsp_emitter_t *jit, u16 opc);
void dspjit_cmp(dsp_emitter_t *jit, u16 opc);
void dspjit_cmpaxh(dsp_emitter_t *jit, u16 opc);
void dspjit_cmpi(dsp_emitter_t *jit, u16 opc);
void dspjit_cmpis(dsp_emitter_t *jit, u16 opc);
void dspjit_xorr(dsp_emitter_t *jit, u16 opc);
void dspjit_andr(dsp_emitter_t *jit, u16 opc);
void dspjit_orr(dsp_emitter_t *jit, u16 opc);
void dspjit_andc(dsp_emitter_t *jit, u16 opc);
void dspjit_orc(dsp_emitter_t *jit, u16 opc);
void dspjit_xorc(dsp_emitter_t *jit, u16 opc);
void dspjit_notc(dsp_emitter_t *jit, u16 opc);
void dspjit_xori(dsp_emitter_t *jit, u16 opc);
void dspjit_andi(dsp_emitter_t *jit, u16 opc);
void dspjit_ori(dsp_emitter_t *jit, u16 opc);
void dspjit_addr(dsp_emitter_t *jit, u16 opc);
void dspjit_addax(dsp_emitter_t *jit, u16 opc);
void dspjit_add(dsp_emitter_t *jit, u16 opc);
void dspjit_addp(dsp_emitter_t *jit, u16 opc);
void dspjit_addaxl(dsp_emitter_t *jit, u16 opc);
void dspjit_addi(dsp_emitter_t *jit, u16 opc);
void dspjit_addis(dsp_emitter_t *jit, u16 opc);
void dspjit_incm(dsp_emitter_t *jit, u16 opc);
void dspjit_inc(dsp_emitter_t *jit, u16 opc);
void dspjit_subr(dsp_emitter_t *jit, u16 opc);
void dspjit_subax(dsp_emitter_t *jit, u16 opc);
void dspjit_sub(dsp_emitter_t *jit, u16 opc);
void dspjit_subp(dsp_emitter_t *jit, u16 opc);
void dspjit_decm(dsp_emitter_t *jit, u16 opc);
void dspjit_dec(dsp_emitter_t *jit, u16 opc);
void dspjit_neg(dsp_emitter_t *jit, u16 opc);
void dspjit_abs(dsp_emitter_t *jit, u16 opc);
void dspjit_movr(dsp_emitter_t *jit, u16 opc);
void dspjit_movax(dsp_emitter_t *jit, u16 opc);
void dspjit_mov(dsp_emitter_t *jit, u16 opc);
void dspjit_lsl16(dsp_emitter_t *jit, u16 opc);
void dspjit_lsr16(dsp_emitter_t *jit, u16 opc);
void dspjit_asr16(dsp_emitter_t *jit, u16 opc);
void dspjit_lsl(dsp_emitter_t *jit, u16 opc);
void dspjit_lsr(dsp_emitter_t *jit, u16 opc);
void dspjit_asl(dsp_emitter_t *jit, u16 opc);
void dspjit_asr(dsp_emitter_t *jit, u16 opc);
void dspjit_lsrn(dsp_emitter_t *jit, u16 opc);
void dspjit_asrn(dsp_emitter_t *jit, u16 opc);
void dspjit_lsrnrx(dsp_emitter_t *jit, u16 opc);
void dspjit_asrnrx(dsp_emitter_t *jit, u16 opc);
void dspjit_lsrnr(dsp_emitter_t *jit, u16 opc);
void dspjit_asrnr(dsp_emitter_t *jit, u16 opc);

/* ---- The multiplier (DSPJitMultiplier.c) ---- */
void dspjit_multiply(dsp_emitter_t *jit);
void dspjit_multiply_add(dsp_emitter_t *jit);
void dspjit_multiply_sub(dsp_emitter_t *jit);
void dspjit_multiply_mulx(dsp_emitter_t *jit, u8 axh0, u8 axh1);
void dspjit_clrp(dsp_emitter_t *jit, u16 opc);
void dspjit_tstprod(dsp_emitter_t *jit, u16 opc);
void dspjit_movp(dsp_emitter_t *jit, u16 opc);
void dspjit_movnp(dsp_emitter_t *jit, u16 opc);
void dspjit_movpz(dsp_emitter_t *jit, u16 opc);
void dspjit_addpaxz(dsp_emitter_t *jit, u16 opc);
void dspjit_mulaxh(dsp_emitter_t *jit, u16 opc);
void dspjit_mul(dsp_emitter_t *jit, u16 opc);
void dspjit_mulac(dsp_emitter_t *jit, u16 opc);
void dspjit_mulmv(dsp_emitter_t *jit, u16 opc);
void dspjit_mulmvz(dsp_emitter_t *jit, u16 opc);
void dspjit_mulx(dsp_emitter_t *jit, u16 opc);
void dspjit_mulxac(dsp_emitter_t *jit, u16 opc);
void dspjit_mulxmv(dsp_emitter_t *jit, u16 opc);
void dspjit_mulxmvz(dsp_emitter_t *jit, u16 opc);
void dspjit_mulc(dsp_emitter_t *jit, u16 opc);
void dspjit_mulcac(dsp_emitter_t *jit, u16 opc);
void dspjit_mulcmv(dsp_emitter_t *jit, u16 opc);
void dspjit_mulcmvz(dsp_emitter_t *jit, u16 opc);
void dspjit_maddx(dsp_emitter_t *jit, u16 opc);
void dspjit_msubx(dsp_emitter_t *jit, u16 opc);
void dspjit_maddc(dsp_emitter_t *jit, u16 opc);
void dspjit_msubc(dsp_emitter_t *jit, u16 opc);
void dspjit_madd(dsp_emitter_t *jit, u16 opc);
void dspjit_msub(dsp_emitter_t *jit, u16 opc);

/* ---- The status register (DSPJitCCUtil.c) ---- */
#define dspjit_update_sr64_add(jit, val1, val2, result, scratch) \
   dspjit_update_sr64_add_sub(jit, val1, val2, result, scratch, false)
#define dspjit_update_sr64_sub(jit, val1, val2, result, scratch) \
   dspjit_update_sr64_add_sub(jit, val1, val2, result, scratch, true)
void dspjit_update_sr64(dsp_emitter_t *jit, X64Reg val, X64Reg scratch);
void dspjit_update_sr64_add_sub(
      dsp_emitter_t *jit, X64Reg val1, X64Reg val2, X64Reg result, X64Reg scratch, bool subtract);
void dspjit_update_sr64_carry(
      dsp_emitter_t *jit, X64Reg val, X64Reg carry_from, bool or_equal, X64Reg scratch);
void dspjit_update_sr16(dsp_emitter_t *jit, X64Reg val, X64Reg scratch);
void dspjit_update_sr16_over_s32(dsp_emitter_t *jit, X64Reg val, X64Reg full_val, X64Reg scratch);

/* ---- What the opcodes are made of (DSPJitUtil.c) ---- */
void dspjit_reg_stack_push(dsp_emitter_t *jit, int stack_reg);
void dspjit_reg_stack_pop(dsp_emitter_t *jit, int stack_reg);
void dspjit_reg_store_stack(dsp_emitter_t *jit, int stack_reg, X64Reg host_sreg);
void dspjit_reg_load_stack(dsp_emitter_t *jit, int stack_reg, X64Reg host_dreg);
void dspjit_reg_store_stack_imm(dsp_emitter_t *jit, int stack_reg, u16 val);
void dspjit_op_write_reg(dsp_emitter_t *jit, int reg, X64Reg host_sreg);
void dspjit_op_write_reg_imm(dsp_emitter_t *jit, int reg, u16 val);
void dspjit_conditional_extend_accum(dsp_emitter_t *jit, int reg);
void dspjit_conditional_extend_accum_imm(dsp_emitter_t *jit, int reg, u16 val);
void dspjit_op_read_reg(dsp_emitter_t *jit, int reg, X64Reg host_dreg, int extend);
void dspjit_increment_addr_reg(dsp_emitter_t *jit, int reg);
void dspjit_decrement_addr_reg(dsp_emitter_t *jit, int reg);
void dspjit_increase_addr_reg(dsp_emitter_t *jit, int reg, int ix);
void dspjit_decrease_addr_reg(dsp_emitter_t *jit, int reg);
void dspjit_dmem_write(dsp_emitter_t *jit, X64Reg value);
void dspjit_dmem_write_imm(dsp_emitter_t *jit, u16 address, X64Reg value);
void dspjit_imem_read(dsp_emitter_t *jit, X64Reg address);
void dspjit_dmem_read(dsp_emitter_t *jit, X64Reg address);
void dspjit_dmem_read_imm(dsp_emitter_t *jit, u16 address);
void dspjit_get_long_prod(dsp_emitter_t *jit, X64Reg long_prod);
void dspjit_get_long_prod_round_prodl(dsp_emitter_t *jit, X64Reg long_prod);
void dspjit_set_long_prod(dsp_emitter_t *jit);
void dspjit_convert_long_acc(dsp_emitter_t *jit, X64Reg long_acc);
void dspjit_round_long_acc(dsp_emitter_t *jit, X64Reg long_acc);
void dspjit_get_long_acc(dsp_emitter_t *jit, int _reg, X64Reg acc);
void dspjit_set_long_acc(dsp_emitter_t *jit, int _reg, X64Reg acc);
void dspjit_set_acc_l(dsp_emitter_t *jit, int _reg, x64_oparg_t arg);
void dspjit_get_acc_m(dsp_emitter_t *jit, int _reg, X64Reg acm, bool sign);
void dspjit_set_acc_m(dsp_emitter_t *jit, int _reg, x64_oparg_t arg);
void dspjit_set_acc_h(dsp_emitter_t *jit, int _reg, x64_oparg_t arg);
void dspjit_get_long_acx(dsp_emitter_t *jit, int _reg, X64Reg acx);
void dspjit_get_ax_l(dsp_emitter_t *jit, int _reg, X64Reg axl);
void dspjit_get_ax_h(dsp_emitter_t *jit, int _reg, X64Reg axh);

RETRO_END_DECLS

#endif
