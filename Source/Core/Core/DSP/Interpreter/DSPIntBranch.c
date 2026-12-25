/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Additional copyrights go to Duddie and Tratax (c) 2004 */

#include "Core/DSP/Interpreter/DSPIntUtil.h"

/* Generic call implementation
 * CALLcc addressA
 * 0000 0010 1011 cccc
 * aaaa aaaa aaaa aaaa
 * Call function if condition cc has been met. Push program counter of
 * instruction following "call" to $st0. Set program counter to address
 * represented by value that follows this "call" instruction. */
void dspint_call(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state = in->state;

   /* must be outside the if. */
   const u16 dest = sdsp_fetch(state);

   if (dspint_check_condition(in, opc & 0xf))
   {
      sdsp_push_stack(state, DSP_STACK_CALL, state->pc);
      state->pc = dest;
   }
}

/* Generic callr implementation
 * CALLRcc $R
 * 0001 0111 rrr1 cccc
 * Call function if condition cc has been met. Push program counter of
 * instruction following "call" to call stack $st0. Set program counter to
 * register $R. */
void dspint_callr(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state;
   const u8 reg = (opc >> 5) & 0x7;
   u16 addr;

   if (!dspint_check_condition(in, opc & 0xf))
      return;

   state = in->state;
   addr = dspint_op_read_register(in, reg);
   sdsp_push_stack(state, DSP_STACK_CALL, state->pc);
   state->pc = addr;
}

/* Generic if implementation
 * IFcc
 * 0000 0010 0111 cccc
 * Execute following opcode if the condition has been met. */
void dspint_ifcc(dsp_interpreter_t *in, u16 opc)
{
   if (dspint_check_condition(in, opc & 0xf))
      return;

   /* skip the next opcode - we have to lookup its size. */
   sdsp_skip(in->state);
}

/* Generic jmp implementation
 * Jcc addressA
 * 0000 0010 1001 cccc
 * aaaa aaaa aaaa aaaa
 * Jump to addressA if condition cc has been met. Set program counter to
 * address represented by value that follows this "jmp" instruction. */
void dspint_jcc(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state = in->state;
   const u16 dest = sdsp_fetch(state);

   if (dspint_check_condition(in, opc & 0xf))
      state->pc = dest;
}

/* Generic jmpr implementation
 * JRcc $R
 * 0001 0111 rrr0 cccc
 * Jump to address if condition cc has been met. Set program counter to
 * a value from register $R. */
void dspint_jmprcc(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state;
   const u8 reg = (opc >> 5) & 0x7;

   if (!dspint_check_condition(in, opc & 0xf))
      return;

   state = in->state;
   state->pc = dspint_op_read_register(in, reg);
}

/* Generic ret implementation
 * RETcc
 * 0000 0010 1101 cccc
 * Return from subroutine if condition cc has been met. Pops stored PC
 * from call stack $st0 and sets $pc to this location. */
void dspint_ret(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state;

   if (!dspint_check_condition(in, opc & 0xf))
      return;

   state = in->state;
   state->pc = sdsp_pop_stack(state, DSP_STACK_CALL);
}

/* RTIcc
 * 0000 0010 1111 1111
 * Return from exception. Pops stored status register $sr from data stack
 * $st1 and program counter PC from call stack $st0 and sets $pc to this
 * location.
 * This instruction has a conditional form, but it is not used by any official ucode. */
void dspint_rti(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state;

   if (!dspint_check_condition(in, opc & 0xf))
      return;

   state = in->state;
   state->r.sr = sdsp_pop_stack(state, DSP_STACK_DATA) & ~SR_100;
   state->pc = sdsp_pop_stack(state, DSP_STACK_CALL);
}

/* HALT
 * 0000 0000 0010 0001
 * Stops execution of DSP code. Sets bit DSP_CR_HALT in register DREG_CR. */
void dspint_halt(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state = in->state;

   (void)opc;
   state->control_reg |= CR_HALT;
   state->pc--;
}

/* LOOP handling: Loop stack is used to control execution of repeated blocks of
 * instructions. Whenever there is value on stack $st2 and current PC is equal
 * value at $st2, then value at stack $st3 is decremented. If value is not zero
 * then PC is modified with value from call stack $st0. Otherwise values from
 * call stack $st0 and both loop stacks $st2 and $st3 are popped and execution
 * continues at next opcode. */
void dspint_handle_loop(dsp_interpreter_t *in)
{
   sdsp_t *state = in->state;

   /* Handle looping hardware. */
   const u16 rCallAddress = state->r.st[0];
   const u16 rLoopAddress = state->r.st[2];

   if (rLoopAddress > 0 && state->r.st[3] > 0)
   {
      /* FIXME: why -1? because we just read past it. */
      if (state->pc - 1 == rLoopAddress)
      {
         state->r.st[3]--;
         if (state->r.st[3] > 0)
         {
            state->pc = rCallAddress;
         }
         else
         {
            /* end of loop */
            sdsp_pop_stack(state, DSP_STACK_CALL);
            sdsp_pop_stack(state, DSP_STACK_LOOP_ADDRESS);
            sdsp_pop_stack(state, DSP_STACK_LOOP_COUNTER);
         }
      }
   }
}

/* LOOP $R
 * 0000 0000 010r rrrr
 * Repeatedly execute following opcode until counter specified by value
 * from register $R reaches zero. Each execution decrement counter. Register
 * $R remains unchanged. If register $R is set to zero at the beginning of loop
 * then looped instruction will not get executed.
 * Actually, this instruction simply prepares the loop stacks for the above.
 * The looping hardware takes care of the rest. */
void dspint_loop(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state = in->state;
   const u16 reg = opc & 0x1f;
   const u16 cnt = dspint_op_read_register(in, reg);
   const u16 loop_pc = state->pc;

   if (cnt != 0)
   {
      sdsp_push_stack(state, DSP_STACK_CALL, state->pc);
      sdsp_push_stack(state, DSP_STACK_LOOP_ADDRESS, loop_pc);
      sdsp_push_stack(state, DSP_STACK_LOOP_COUNTER, cnt);
   }
   else
      sdsp_skip(state);
}

/* LOOPI #I
 * 0001 0000 iiii iiii
 * Repeatedly execute following opcode until counter specified by
 * immediate value I reaches zero. Each execution decrement counter. If
 * immediate value I is set to zero at the beginning of loop then looped
 * instruction will not get executed.
 * Actually, this instruction simply prepares the loop stacks for the above.
 * The looping hardware takes care of the rest. */
void dspint_loopi(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state = in->state;
   const u16 cnt = opc & 0xff;
   const u16 loop_pc = state->pc;

   if (cnt != 0)
   {
      sdsp_push_stack(state, DSP_STACK_CALL, state->pc);
      sdsp_push_stack(state, DSP_STACK_LOOP_ADDRESS, loop_pc);
      sdsp_push_stack(state, DSP_STACK_LOOP_COUNTER, cnt);
   }
   else
      sdsp_skip(state);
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
void dspint_bloop(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state = in->state;
   const u16 reg = opc & 0x1f;
   const u16 cnt = dspint_op_read_register(in, reg);
   const u16 loop_pc = sdsp_fetch(state);

   if (cnt != 0)
   {
      sdsp_push_stack(state, DSP_STACK_CALL, state->pc);
      sdsp_push_stack(state, DSP_STACK_LOOP_ADDRESS, loop_pc);
      sdsp_push_stack(state, DSP_STACK_LOOP_COUNTER, cnt);
   }
   else
   {
      state->pc = loop_pc;
      sdsp_skip(state);
   }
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
void dspint_bloopi(dsp_interpreter_t *in, u16 opc)
{
   sdsp_t *state = in->state;
   const u16 cnt = opc & 0xff;
   const u16 loop_pc = sdsp_fetch(state);

   if (cnt != 0)
   {
      sdsp_push_stack(state, DSP_STACK_CALL, state->pc);
      sdsp_push_stack(state, DSP_STACK_LOOP_ADDRESS, loop_pc);
      sdsp_push_stack(state, DSP_STACK_LOOP_COUNTER, cnt);
   }
   else
   {
      state->pc = loop_pc;
      sdsp_skip(state);
   }
}
