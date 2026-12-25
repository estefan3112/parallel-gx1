/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/DSP/Jit/x64/DSPEmitter.h"

#include "Core/DSP/DSPTables.h"

static void dspjit_conditional(dsp_emitter_t *jit, u16 opc, dspjit_fn_t emit_op)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   u8 cond = opc & 0xf;
   dsp_reg_cache_t c1;
   CCFlags flag;
   x64_fixup_branch_t skip_code;

   if (cond == 0xf)
   {
      /* Always true. */
      emit_op(jit, opc);
      return;
   }

   dspjit_op_read_reg(jit, DSP_REG_SR, EAX, DSPRC_EXTEND_NONE);

   switch (cond)
   {
      case 0x0: /* GE - Greater Equal */
      case 0x1: /* L - Less */
         common_x64_lea(emit, 16, EDX, common_x64_mscaled(EAX, SCALE_4, 0));
         common_x64_xor(emit, 16, common_x64_r(EAX), common_x64_r(EDX));
         common_x64_test(emit, 16, common_x64_r(EAX), common_x64_imm16(8));
         break;
      case 0x2: /* G - Greater */
      case 0x3: /* LE - Less Equal */
         common_x64_lea(emit, 16, EDX, common_x64_mscaled(EAX, SCALE_4, 0));
         common_x64_xor(emit, 16, common_x64_r(EAX), common_x64_r(EDX));
         common_x64_add(emit, 16, common_x64_r(EAX), common_x64_r(EAX));
         common_x64_or(emit, 16, common_x64_r(EAX), common_x64_r(EDX));
         common_x64_test(emit, 16, common_x64_r(EAX), common_x64_imm16(0x10));
         break;
      case 0x4: /* NZ - Not Zero */
      case 0x5: /* Z - Zero */
         common_x64_test(emit, 16, common_x64_r(EAX), common_x64_imm16(SR_ARITH_ZERO));
         break;
      case 0x6: /* NC - Not carry */
      case 0x7: /* C - Carry */
         common_x64_test(emit, 16, common_x64_r(EAX), common_x64_imm16(SR_CARRY));
         break;
      case 0x8: /* ? - Not over s32 */
      case 0x9: /* ? - Over s32 */
         common_x64_test(emit, 16, common_x64_r(EAX), common_x64_imm16(SR_OVER_S32));
         break;
      case 0xa: /* ? */
      case 0xb: /* ? */
         /* We want to test this expression, which corresponds to xB:
          * (!(is_sr_flag_set(SR_OVER_S32) || is_sr_flag_set(SR_TOP2BITS))) ||
          * is_sr_flag_set(SR_ARITH_ZERO) The xB expression is used due to even instructions (i.e.
          * xA) looking for the expression to evaluate to false, while odd ones look for it to be
          * true. */

         /* Since SR_OVER_S32 is bit 4 (0x10) and SR_TOP2BITS is bit 5 (0x20),
          * set EDX to 2*EAX, so that SR_OVER_S32 is in bit 5 of EDX. */
         common_x64_lea(emit, 16, EDX, common_x64_mreg_sum(EAX, EAX));
         /* Now OR them together, so bit 5 of EDX is
          * (is_sr_flag_set(SR_OVER_S32) || is_sr_flag_set(SR_TOP2BITS)) */
         common_x64_or(emit, 16, common_x64_r(EDX), common_x64_r(EAX));
         /* EDX bit 5 is !(is_sr_flag_set(SR_OVER_S32) || is_sr_flag_set(SR_TOP2BITS)) */
         common_x64_not(emit, 16, common_x64_r(EDX));
         /* SR_ARITH_ZERO is bit 2 (0x04).  We want that in bit 5, so shift left by 3. */
         common_x64_shl(emit, 16, common_x64_r(EAX), common_x64_imm8(3));
         /* Bit 5 of EAX is is_sr_flag_set(SR_OVER_S32), so or-ing EDX with EAX gives our target
          * expression. */
         common_x64_or(emit, 16, common_x64_r(EDX), common_x64_r(EAX));
         /* Test bit 5 */
         common_x64_test(emit, 16, common_x64_r(EDX), common_x64_imm16(0x20));
         break;
      case 0xc: /* LNZ  - Logic Not Zero */
      case 0xd: /* LZ - Logic Zero */
         common_x64_test(emit, 16, common_x64_r(EAX), common_x64_imm16(SR_LOGIC_ZERO));
         break;
      case 0xe: /* O - Overflow */
         common_x64_test(emit, 16, common_x64_r(EAX), common_x64_imm16(SR_OVERFLOW));
         break;
   }
   c1 = *gpr;
   if (cond == 0xe)
   {
      /* Overflow, special case as there is no inverse case */
      flag = CC_Z;
   }
   else if ((cond & 1) == 0)
   {
      /* Even conditions run if the bit is zero, so jump if it IS NOT zero */
      flag = CC_NZ;
   }
   else
      /* Odd conditions run if the bit IS NOT zero, so jump if it IS zero */
      flag = CC_Z;
   skip_code = common_x64_j_cc(emit, flag, X64_JUMP_NEAR);
   emit_op(jit, opc);
   dsprc_merge(gpr, &c1, true);
   common_x64_set_jump_target(emit, skip_code);
}

void dspjit_write_branch_exit(dsp_emitter_t *jit)
{
   /* a block of the branch alone takes a cycle too, or the dispatcher runs it for ever */
   u16 cycles = jit->block_size[jit->start_address];
   if (dsp_analyzer_is_idle_skip(&jit->dsp->analyzer, jit->start_address))
      cycles = DSPJIT_IDLE_SKIP_CYCLES;
   dspjit_emit_exit(jit, cycles ? cycles : 1);
}

static void dspjit_write_block_link(dsp_emitter_t *jit, u16 dest)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   /* Jump directly to the called block if it has already been compiled. */
   if (!(dest >= jit->start_address && dest <= jit->compile_pc))
   {
      if (jit->block_links[dest] != NULL)
      {
         x64_fixup_branch_t notEnoughCycles;

         dsprc_flush(gpr);
         /* Check if we have enough cycles to execute the next block */
         common_x64_mov(emit, 64, common_x64_r(RAX), common_x64_imm_ptr(&jit->cycles_left));
         common_x64_mov(emit, 16, common_x64_r(ECX), common_x64_mat_r(RAX));
         common_x64_cmp(emit, 16, common_x64_r(ECX),
               common_x64_imm16(jit->block_size[jit->start_address] + jit->block_size[dest]));
         notEnoughCycles = common_x64_j_cc(emit, CC_BE, X64_JUMP_SHORT);

         common_x64_sub(
               emit, 16, common_x64_r(ECX), common_x64_imm16(jit->block_size[jit->start_address]));
         common_x64_mov(emit, 16, common_x64_mat_r(RAX), common_x64_r(ECX));
         common_x64_jmp(emit, jit->block_links[dest], false);
         common_x64_set_jump_target(emit, notEnoughCycles);
      }
      else
      {
         /* The destination has not been compiled yet.  Add it to the list
          * of blocks that this block is waiting on. */
         dspjit_add_unresolved_jump(jit, jit->start_address, dest);
      }
   }
}

static void dspjit_r_jcc(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   const u16 dest = sdsp_read_imem(jit->dsp, jit->compile_pc + 1);
   const dsp_opcode_t *opcode = dsp_opcode(opc);

   /* If the block is unconditional, attempt to link block */
   if ((opcode->flags & DSP_OP_UNCOND_BRANCH) != 0)
      dspjit_write_block_link(jit, dest);
   common_x64_mov(emit, 16, M_DSP_PC, common_x64_imm16(dest));
   dspjit_write_branch_exit(jit);
}
/* Generic jmp implementation
 * Jcc addressA
 * 0000 0010 1001 cccc
 * aaaa aaaa aaaa aaaa
 * Jump to addressA if condition cc has been met. Set program counter to
 * address represented by value that follows this "jmp" instruction.
 * NOTE: Cannot use FallBackToInterpreter(opc) here because of the need to write branch exit */
void dspjit_jcc(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;

   common_x64_mov(emit, 16, M_DSP_PC, common_x64_imm16(jit->compile_pc + 2));
   dspjit_conditional(jit, opc, dspjit_r_jcc);
}

static void dspjit_r_jmprcc(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 reg = (opc >> 5) & 0x7;

   /* reg can only be DSP_REG_ARx and DSP_REG_IXx now,
    * no need to handle DSP_REG_STx. */
   dspjit_op_read_reg(jit, reg, RAX, DSPRC_EXTEND_NONE);
   common_x64_mov(emit, 16, M_DSP_PC, common_x64_r(EAX));
   dspjit_write_branch_exit(jit);
}
/* Generic jmpr implementation
 * JRcc $R
 * 0001 0111 rrr0 cccc
 * Jump to address if condition cc has been met. Set program counter to
 * a value from register $R.
 * NOTE: Cannot use FallBackToInterpreter(opc) here because of the need to write branch exit */
void dspjit_jmprcc(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;

   common_x64_mov(emit, 16, M_DSP_PC, common_x64_imm16(jit->compile_pc + 1));
   dspjit_conditional(jit, opc, dspjit_r_jmprcc);
}

static void dspjit_r_call(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u16 dest;
   const dsp_opcode_t *opcode;

   common_x64_mov(emit, 16, common_x64_r(DX), common_x64_imm16(jit->compile_pc + 2));
   dspjit_reg_store_stack(jit, DSP_STACK_CALL, EDX);
   dest = sdsp_read_imem(jit->dsp, jit->compile_pc + 1);
   opcode = dsp_opcode(opc);

   /* If the block is unconditional, attempt to link block */
   if ((opcode->flags & DSP_OP_UNCOND_BRANCH) != 0)
      dspjit_write_block_link(jit, dest);
   common_x64_mov(emit, 16, M_DSP_PC, common_x64_imm16(dest));
   dspjit_write_branch_exit(jit);
}
/* Generic call implementation
 * CALLcc addressA
 * 0000 0010 1011 cccc
 * aaaa aaaa aaaa aaaa
 * Call function if condition cc has been met. Push program counter of
 * instruction following "call" to $st0. Set program counter to address
 * represented by value that follows this "call" instruction.
 * NOTE: Cannot use FallBackToInterpreter(opc) here because of the need to write branch exit */
void dspjit_call(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;

   common_x64_mov(emit, 16, M_DSP_PC, common_x64_imm16(jit->compile_pc + 2));
   dspjit_conditional(jit, opc, dspjit_r_call);
}

static void dspjit_r_callr(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u8 reg = (opc >> 5) & 0x7;

   common_x64_mov(emit, 16, common_x64_r(DX), common_x64_imm16(jit->compile_pc + 1));
   dspjit_reg_store_stack(jit, DSP_STACK_CALL, EDX);
   dspjit_op_read_reg(jit, reg, RAX, DSPRC_EXTEND_NONE);
   common_x64_mov(emit, 16, M_DSP_PC, common_x64_r(EAX));
   dspjit_write_branch_exit(jit);
}
/* Generic callr implementation
 * CALLRcc $R
 * 0001 0111 rrr1 cccc
 * Call function if condition cc has been met. Push program counter of
 * instruction following "call" to call stack $st0. Set program counter to
 * register $R.
 * NOTE: Cannot use FallBackToInterpreter(opc) here because of the need to write branch exit */
void dspjit_callr(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;

   common_x64_mov(emit, 16, M_DSP_PC, common_x64_imm16(jit->compile_pc + 1));
   dspjit_conditional(jit, opc, dspjit_r_callr);
}

static void dspjit_r_ifcc(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;

   (void)opc;
   common_x64_mov(emit, 16, M_DSP_PC, common_x64_imm16(jit->compile_pc + 1));
}
/* Generic if implementation
 * IFcc
 * 0000 0010 0111 cccc
 * Execute following opcode if the condition has been met.
 * NOTE: Cannot use FallBackToInterpreter(opc) here because of the need to write branch exit */
void dspjit_ifcc(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   const u16 address = jit->compile_pc + 1;
   const dsp_opcode_t *op_template = dsp_opcode(sdsp_read_imem(jit->dsp, address));

   common_x64_mov(emit, 16, M_DSP_PC, common_x64_imm16(address + op_template->size));
   dspjit_conditional(jit, opc, dspjit_r_ifcc);
   dspjit_write_branch_exit(jit);
}

static void dspjit_r_ret(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;

   (void)opc;
   dspjit_reg_load_stack(jit, DSP_STACK_CALL, EDX);
   common_x64_mov(emit, 16, M_DSP_PC, common_x64_r(DX));
   dspjit_write_branch_exit(jit);
}

/* Generic ret implementation
 * RETcc
 * 0000 0010 1101 cccc
 * Return from subroutine if condition cc has been met. Pops stored PC
 * from call stack $st0 and sets $pc to this location.
 * NOTE: Cannot use FallBackToInterpreter(opc) here because of the need to write branch exit */
void dspjit_ret(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;

   common_x64_mov(emit, 16, M_DSP_PC, common_x64_imm16(jit->compile_pc + 1));
   dspjit_conditional(jit, opc, dspjit_r_ret);
}

static void dspjit_r_rti(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;

   (void)opc;
   /* r[DSP_REG_SR] = reg_load_stack(data); */
   dspjit_reg_load_stack(jit, DSP_STACK_DATA, EDX);
   dspjit_op_write_reg(jit, DSP_REG_SR, RDX);
   /* pc = reg_load_stack(call); */
   dspjit_reg_load_stack(jit, DSP_STACK_CALL, EDX);
   common_x64_mov(emit, 16, M_DSP_PC, common_x64_r(DX));
   /* one that was masked until now */
   dsprc_push(&jit->gpr);
   common_x64_abi_call_function_p(emit, (const void*)sdsp_take_exception, jit->dsp);
   dsprc_pop(&jit->gpr);
   dspjit_write_branch_exit(jit);
}

/* RTIcc
 * 0000 0010 1111 1111
 * Return from exception. Pops stored status register $sr from data stack
 * $st1 and program counter PC from call stack $st0 and sets $pc to this
 * location.
 * This instruction has a conditional form, but it is not used by any official ucode.
 * NOTE: Cannot use FallBackToInterpreter(opc) here because of the need to write branch exit */
void dspjit_rti(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;

   common_x64_mov(emit, 16, M_DSP_PC, common_x64_imm16(jit->compile_pc + 1));
   dspjit_conditional(jit, opc, dspjit_r_rti);
}

/* HALT
 * 0000 0000 0010 0001
 * Stops execution of DSP code. Sets bit DSP_CR_HALT in register DREG_CR. */
void dspjit_halt(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;

   (void)opc;
   common_x64_or(emit, 16, M_DSP_CONTROL_REG, common_x64_imm16(CR_HALT));
   /* it stays there, as the interpreter's does */
   common_x64_mov(emit, 16, M_DSP_PC, common_x64_imm16(jit->compile_pc));
}

/* LOOP handling: Loop stack is used to control execution of repeated blocks of
 * instructions. Whenever there is value on stack $st2 and current PC is equal
 * value at $st2, then value at stack $st3 is decremented. If value is not zero
 * then PC is modified with value from call stack $st0. Otherwise values from
 * call stack $st0 and both loop stacks $st2 and $st3 are popped and execution
 * continues at next opcode. */
void dspjit_handle_loop(dsp_emitter_t *jit)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   x64_fixup_branch_t rLoopCntG, rLoopAddrG, loadStack, loopUpdated;
   dsp_reg_cache_t c;

   common_x64_movzx(emit, 32, 16, EAX, M_DSP_STACK_TOP(2));
   common_x64_movzx(emit, 32, 16, ECX, M_DSP_STACK_TOP(3));

   common_x64_test(emit, 32, common_x64_r(RCX), common_x64_r(RCX));
   rLoopCntG = common_x64_j_cc(emit, CC_E, X64_JUMP_NEAR);
   common_x64_cmp(emit, 16, common_x64_r(RAX), common_x64_imm16(jit->compile_pc - 1));
   rLoopAddrG = common_x64_j_cc(emit, CC_NE, X64_JUMP_NEAR);

   common_x64_sub(emit, 16, M_DSP_STACK_TOP(3), common_x64_imm16(1));
   common_x64_cmp(emit, 16, M_DSP_STACK_TOP(3), common_x64_imm16(0));

   loadStack = common_x64_j_cc(emit, CC_E, X64_JUMP_NEAR);
   common_x64_movzx(emit, 32, 16, ECX, M_DSP_STACK_TOP(0));
   common_x64_mov(emit, 16, M_DSP_PC, common_x64_r(RCX));
   loopUpdated = common_x64_j(emit, X64_JUMP_NEAR);

   common_x64_set_jump_target(emit, loadStack);
   c = *gpr;
   dspjit_reg_load_stack(jit, DSP_STACK_CALL, EDX);
   dspjit_reg_load_stack(jit, DSP_STACK_LOOP_ADDRESS, EDX);
   dspjit_reg_load_stack(jit, DSP_STACK_LOOP_COUNTER, EDX);
   dsprc_merge(gpr, &c, true);

   common_x64_set_jump_target(emit, loopUpdated);
   common_x64_set_jump_target(emit, rLoopAddrG);
   common_x64_set_jump_target(emit, rLoopCntG);
}

/* LOOP $R
 * 0000 0000 010r rrrr
 * Repeatedly execute following opcode until counter specified by value
 * from register $R reaches zero. Each execution decrement counter. Register
 * $R remains unchanged. If register $R is set to zero at the beginning of loop
 * then looped instruction will not get executed.
 * Actually, this instruction simply prepares the loop stacks for the above.
 * The looping hardware takes care of the rest. */
void dspjit_loop(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   u16 reg = opc & 0x1f;
   u16 loop_pc;
   dsp_reg_cache_t c;
   x64_fixup_branch_t cnt, exit;

   /* u16 cnt = r[reg]; */
   dspjit_op_read_reg(jit, reg, RDX, DSPRC_EXTEND_ZERO);
   loop_pc = jit->compile_pc + 1;

   common_x64_test(emit, 16, common_x64_r(EDX), common_x64_r(EDX));
   c = *gpr;
   cnt = common_x64_j_cc(emit, CC_Z, X64_JUMP_NEAR);
   dspjit_reg_store_stack(jit, DSP_STACK_LOOP_COUNTER, EDX);
   common_x64_mov(emit, 16, common_x64_r(RDX), common_x64_imm16(jit->compile_pc + 1));
   dspjit_reg_store_stack(jit, DSP_STACK_CALL, EDX);
   common_x64_mov(emit, 16, common_x64_r(RDX), common_x64_imm16(loop_pc));
   dspjit_reg_store_stack(jit, DSP_STACK_LOOP_ADDRESS, EDX);
   dsprc_merge(gpr, &c, true);
   common_x64_mov(emit, 16, M_DSP_PC, common_x64_imm16(jit->compile_pc + 1));
   exit = common_x64_j(emit, X64_JUMP_NEAR);

   common_x64_set_jump_target(emit, cnt);
   /* dsp_skip_inst(); */
   common_x64_mov(emit, 16, M_DSP_PC,
         common_x64_imm16(loop_pc + dsp_opcode(sdsp_read_imem(jit->dsp, loop_pc))->size));
   dspjit_write_branch_exit(jit);
   dsprc_merge(gpr, &c, false);
   common_x64_set_jump_target(emit, exit);
}

/* LOOPI #I
 * 0001 0000 iiii iiii
 * Repeatedly execute following opcode until counter specified by
 * immediate value I reaches zero. Each execution decrement counter. If
 * immediate value I is set to zero at the beginning of loop then looped
 * instruction will not get executed.
 * Actually, this instruction simply prepares the loop stacks for the above.
 * The looping hardware takes care of the rest. */
void dspjit_loopi(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   u16 cnt = opc & 0xff;
   u16 loop_pc = jit->compile_pc + 1;

   if (cnt)
   {
      common_x64_mov(emit, 16, common_x64_r(RDX), common_x64_imm16(jit->compile_pc + 1));
      dspjit_reg_store_stack(jit, DSP_STACK_CALL, EDX);
      common_x64_mov(emit, 16, common_x64_r(RDX), common_x64_imm16(loop_pc));
      dspjit_reg_store_stack(jit, DSP_STACK_LOOP_ADDRESS, EDX);
      common_x64_mov(emit, 16, common_x64_r(RDX), common_x64_imm16(cnt));
      dspjit_reg_store_stack(jit, DSP_STACK_LOOP_COUNTER, EDX);

      common_x64_mov(emit, 16, M_DSP_PC, common_x64_imm16(jit->compile_pc + 1));
   }
   else
   {
      /* dsp_skip_inst(); */
      common_x64_mov(emit, 16, M_DSP_PC,
            common_x64_imm16(loop_pc + dsp_opcode(sdsp_read_imem(jit->dsp, loop_pc))->size));
      dspjit_write_branch_exit(jit);
   }
}

/* BLOOP $R, addrA
 * 0000 0000 011r rrrr
 * aaaa aaaa aaaa aaaa
 * Repeatedly execute block of code starting at following opcode until
 * counter specified by value from register $R reaches zero. Block ends at
 * specified address addrA inclusive, ie. opcode at addrA is the last opcode
 * included in loop. Counter is pushed on loop stack $st3, end of block address
 * is pushed on loop stack $st2 and repeat address is pushed on call stack $st0.
 * Up to 4 nested loops are allowed. */
void dspjit_bloop(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   dsp_reg_cache_t *gpr = &jit->gpr;
   const u16 reg = opc & 0x1f;
   u16 loop_pc;
   dsp_reg_cache_t c;
   x64_fixup_branch_t cnt, exit;

   /* u16 cnt = r[reg]; */
   dspjit_op_read_reg(jit, reg, RDX, DSPRC_EXTEND_ZERO);
   loop_pc = sdsp_read_imem(jit->dsp, jit->compile_pc + 1);

   common_x64_test(emit, 16, common_x64_r(EDX), common_x64_r(EDX));
   c = *gpr;
   cnt = common_x64_j_cc(emit, CC_Z, X64_JUMP_NEAR);
   dspjit_reg_store_stack(jit, DSP_STACK_LOOP_COUNTER, EDX);
   common_x64_mov(emit, 16, common_x64_r(RDX), common_x64_imm16(jit->compile_pc + 2));
   dspjit_reg_store_stack(jit, DSP_STACK_CALL, EDX);
   common_x64_mov(emit, 16, common_x64_r(RDX), common_x64_imm16(loop_pc));
   dspjit_reg_store_stack(jit, DSP_STACK_LOOP_ADDRESS, EDX);
   common_x64_mov(emit, 16, M_DSP_PC, common_x64_imm16(jit->compile_pc + 2));
   dsprc_merge(gpr, &c, true);
   exit = common_x64_j(emit, X64_JUMP_NEAR);

   common_x64_set_jump_target(emit, cnt);
   /* pc = loop_pc;
    * dsp_skip_inst(); */
   common_x64_mov(emit, 16, M_DSP_PC,
         common_x64_imm16(loop_pc + dsp_opcode(sdsp_read_imem(jit->dsp, loop_pc))->size));
   dspjit_write_branch_exit(jit);
   dsprc_merge(gpr, &c, false);
   common_x64_set_jump_target(emit, exit);
}

/* BLOOPI #I, addrA
 * 0001 0001 iiii iiii
 * aaaa aaaa aaaa aaaa
 * Repeatedly execute block of code starting at following opcode until
 * counter specified by immediate value I reaches zero. Block ends at specified
 * address addrA inclusive, ie. opcode at addrA is the last opcode included in
 * loop. Counter is pushed on loop stack $st3, end of block address is pushed
 * on loop stack $st2 and repeat address is pushed on call stack $st0. Up to 4
 * nested loops are allowed. */
void dspjit_bloopi(dsp_emitter_t *jit, u16 opc)
{
   x64_emitter_t *emit = &jit->code.emit;
   const u16 cnt = opc & 0xff;
   /* u16 loop_pc = dsp_fetch_code(); */
   const u16 loop_pc = sdsp_read_imem(jit->dsp, jit->compile_pc + 1);

   if (cnt != 0)
   {
      common_x64_mov(emit, 16, common_x64_r(RDX), common_x64_imm16(jit->compile_pc + 2));
      dspjit_reg_store_stack(jit, DSP_STACK_CALL, EDX);
      common_x64_mov(emit, 16, common_x64_r(RDX), common_x64_imm16(loop_pc));
      dspjit_reg_store_stack(jit, DSP_STACK_LOOP_ADDRESS, EDX);
      common_x64_mov(emit, 16, common_x64_r(RDX), common_x64_imm16(cnt));
      dspjit_reg_store_stack(jit, DSP_STACK_LOOP_COUNTER, EDX);

      common_x64_mov(emit, 16, M_DSP_PC, common_x64_imm16(jit->compile_pc + 2));
   }
   else
   {
      /* pc = loop_pc;
       * dsp_skip_inst(); */
      common_x64_mov(emit, 16, M_DSP_PC,
            common_x64_imm16(loop_pc + dsp_opcode(sdsp_read_imem(jit->dsp, loop_pc))->size));
      dspjit_write_branch_exit(jit);
   }
}
