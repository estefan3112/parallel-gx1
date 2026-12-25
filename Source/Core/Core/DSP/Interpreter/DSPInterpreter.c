/* Copyright 2008 Dolphin Emulator Project
 * Copyright 2004 Duddie & Tratax
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/DSP/Interpreter/DSPIntUtil.h"

#include "Common/Logging/LogC.h"
#include "Common/MemoryUtil.h"

#include "Core/DSP/DSPHost.h"
#include "Core/DSP/DSPTables.h"

void dspint_init(dsp_interpreter_t *in, sdsp_t *state)
{
   int i;
   in->state = state;
   for (i = 0; i < DSPINT_WRITEBACK_LOG_SIZE; i++)
   {
      in->write_back_log[i]     = 0;
      in->write_back_log_idx[i] = -1;
   }
   dspint_init_instruction_tables();
}

void dspint_step(dsp_interpreter_t *in)
{
   sdsp_t *state = in->state;
   u16 opc;

   sdsp_check_exceptions(state);
   state->step_counter++;

   opc = sdsp_fetch(state);
   if ((dsp_opcode(opc)->flags & DSP_OP_EXTENDED) != 0)
   {
      dspint_get_ext_op(opc)(in, opc);
      dspint_get_op(opc)(in, opc);
      dspint_apply_write_back_log(in);
   }
   else
      dspint_get_op(opc)(in, opc);

   if (dsp_analyzer_is_loop_end(&state->analyzer, (u16)(state->pc - 1)))
      dspint_handle_loop(in);
}

/* Used by thread mode. */
int dspint_run_cycles_thread(dsp_interpreter_t *in, int cycles)
{
   sdsp_t *state = in->state;

   while ((state->control_reg & CR_HALT) == 0)
   {
      if (retro_atomic_exchange_int(&state->external_interrupt_waiting, 0))
         sdsp_check_external_interrupt(state);

      dspint_step(in);
      cycles--;
      if (cycles <= 0)
         break;
   }
   return 0;
}

/* Used by non-thread mode. Meant to be efficient. */
int dspint_run_cycles(dsp_interpreter_t *in, int cycles)
{
   sdsp_t *state = in->state;
   int i;

   /* First, let's run a few cycles with no idle skipping so that things can
    * progress a bit. */
   for (i = 0; i < 8; i++)
   {
      if ((state->control_reg & CR_HALT) != 0)
         return 0;

      dspint_step(in);
      cycles--;

      if (cycles <= 0)
         return 0;
   }

   for (;;)
   {
      /* Next, let's run a few cycles with idle skipping, so that we can skip
       * idle loops. */
      for (i = 0; i < 8; i++)
      {
         if ((state->control_reg & CR_HALT) != 0)
            return 0;

         if (dsp_analyzer_is_idle_skip(&state->analyzer, state->pc))
            return 0;

         dspint_step(in);
         cycles--;

         if (cycles <= 0)
            return 0;
      }

      /* Now, lets run some more without idle skipping. */
      for (i = 0; i < 200; i++)
      {
         dspint_step(in);
         cycles--;
         if (cycles <= 0)
            return 0;
         /* We don't bother directly supporting pause - if the main emu pauses,
          * it just won't call this function anymore. */
      }
   }
}

/* NOTE: These have nothing to do with sdsp_t's r.cr! */
void dspint_write_control_register(dsp_interpreter_t *in, u16 val)
{
   sdsp_t *state = in->state;

   /* This bit is handled by dspint_run_cycles and dspjit_compile_dispatcher */
   if ((state->control_reg & CR_HALT) != (val & CR_HALT))
      common_log(COMMON_LOG_LINFO, COMMON_LOG_DSPLLE, __FILE__, __LINE__,
            "DSP_CONTROL halt bit changed: %04x -> %04x, PC %04x", (unsigned)state->control_reg,
            (unsigned)val, (unsigned)state->pc);

   /* The CR_EXTERNAL_INT bit is handled by dsp_lle_write_control_register */

   /* reset */
   if ((val & CR_RESET) != 0)
   {
      common_log(COMMON_LOG_LINFO, COMMON_LOG_DSPLLE, __FILE__, __LINE__, "DSP_CONTROL RESET");
      dsp_core_reset(state->core);
      val &= ~CR_RESET;
   }
   /* init - unclear if writing CR_INIT_CODE does something. Clearing CR_INIT immediately sets
    * CR_INIT_CODE, which gets unset a bit later... */
   if ((state->control_reg & CR_INIT) != 0 && (val & CR_INIT) == 0)
   {
      common_log(COMMON_LOG_LINFO, COMMON_LOG_DSPLLE, __FILE__, __LINE__, "DSP_CONTROL INIT");
      /* Copy 1024(?) bytes of uCode from main memory 0x81000000 (or is it ARAM 00000000?)
       * to IMEM 0000 and jump to that code
       * TODO: Determine exactly how this initialization works */
      state->pc = 0;

      common_unwrite_protect_memory(state->iram, DSP_IRAM_BYTE_SIZE, false);
      dsp_host_dma_to_dsp(state->iram, 0x81000000, 0x1000);
      common_write_protect_memory(state->iram, DSP_IRAM_BYTE_SIZE, false);

      dsp_host_code_loaded_from(state->core, 0x81000000, 0x1000);

      val &= ~CR_INIT;
      val |= CR_INIT_CODE;
      /* Number obtained from real hardware on a Wii, but it's not perfectly consistent */
      state->control_reg_init_code_clear_time = dsp_host_time_base() + 130;
   }

   /* update cr */
   state->control_reg = val;
}

u16 dspint_read_control_register(dsp_interpreter_t *in)
{
   sdsp_t *state = in->state;

   if ((state->control_reg & CR_INIT_CODE) != 0)
   {
      if (dsp_host_time_base() >= state->control_reg_init_code_clear_time)
         state->control_reg &= ~CR_INIT_CODE;
      else
         dsp_host_check_again(50); /* Keep checking */
   }
   return state->control_reg;
}

bool dspint_check_condition(const dsp_interpreter_t *in, u8 condition)
{
   const u16 sr = in->state->r.sr;
   const bool is_less = ((sr & SR_OVERFLOW) != 0) != ((sr & SR_SIGN) != 0);
   const bool is_zero = (sr & SR_ARITH_ZERO) != 0;
   /* B: not over s32 and not top two bits, or zero */
   const bool is_condition_b = !(sr & (SR_OVER_S32 | SR_TOP2BITS)) || is_zero;

   switch (condition & 0xf)
   {
      case 0x0: /* GE - Greater Equal */
         return !is_less;
      case 0x1: /* L - Less */
         return is_less;
      case 0x2: /* G - Greater */
         return !is_less && !is_zero;
      case 0x3: /* LE - Less Equal */
         return is_less || is_zero;
      case 0x4: /* NZ - Not Zero */
         return !is_zero;
      case 0x5: /* Z - Zero */
         return is_zero;
      case 0x6: /* NC - Not carry */
         return (sr & SR_CARRY) == 0;
      case 0x7: /* C - Carry */
         return (sr & SR_CARRY) != 0;
      case 0x8: /* ? - Not over s32 */
         return (sr & SR_OVER_S32) == 0;
      case 0x9: /* ? - Over s32 */
         return (sr & SR_OVER_S32) != 0;
      case 0xa: /* ? */
         return !is_condition_b;
      case 0xb: /* ? */
         return is_condition_b;
      case 0xc: /* LNZ  - Logic Not Zero */
         return (sr & SR_LOGIC_ZERO) == 0;
      case 0xd: /* LZ - Logic Zero */
         return (sr & SR_LOGIC_ZERO) != 0;
      case 0xe: /* O - Overflow */
         return (sr & SR_OVERFLOW) != 0;
      default: /* Always true. */
         return true;
   }
}

u16 dspint_increment_address_register(const dsp_interpreter_t *in, u16 reg)
{
   const sdsp_t *state = in->state;
   const u32 ar = state->r.ar[reg];
   const u32 wr = state->r.wr[reg];
   u32 nar = ar + 1;

   if ((nar ^ ar) > ((wr | 1) << 1))
      nar -= wr + 1;

   return (u16)nar;
}

u16 dspint_decrement_address_register(const dsp_interpreter_t *in, u16 reg)
{
   const sdsp_t *state = in->state;
   const u32 ar = state->r.ar[reg];
   const u32 wr = state->r.wr[reg];
   u32 nar = ar + wr;

   if (((nar ^ ar) & ((wr | 1) << 1)) > wr)
      nar -= wr + 1;

   return (u16)nar;
}

u16 dspint_increase_address_register(const dsp_interpreter_t *in, u16 reg, s16 ix_)
{
   const sdsp_t *state = in->state;
   const u32 ar = state->r.ar[reg];
   const u32 wr = state->r.wr[reg];
   const s32 ix = ix_;

   const u32 mx = (wr | 1) << 1;
   u32 nar = ar + ix;
   const u32 dar = (nar ^ ar ^ ix) & mx;

   if (ix >= 0)
   {
      /* Overflow */
      if (dar > wr)
         nar -= wr + 1;
   }
   else
   {
      /* Underflow or below min for mask */
      if ((((nar + wr + 1) ^ nar) & dar) <= wr)
         nar += wr + 1;
   }

   return (u16)nar;
}

u16 dspint_decrease_address_register(const dsp_interpreter_t *in, u16 reg, s16 ix_)
{
   const sdsp_t *state = in->state;
   const u32 ar = state->r.ar[reg];
   const u32 wr = state->r.wr[reg];
   const s32 ix = ix_;

   const u32 mx = (wr | 1) << 1;
   u32 nar = ar - ix;
   const u32 dar = (nar ^ ar ^ ~ix) & mx;

   /* (ix < 0 && ix != -0x8000) */
   if ((u32)ix > 0xFFFF8000)
   {
      /* overflow */
      if (dar > wr)
         nar -= wr + 1;
   }
   else
   {
      /* Underflow or below min for mask */
      if ((((nar + wr + 1) ^ nar) & dar) <= wr)
         nar += wr + 1;
   }

   return (u16)nar;
}

void dspint_update_sr16(
      dsp_interpreter_t *in, s16 value, bool carry, bool overflow, bool over_s32)
{
   const unsigned top2 = (u16)value >> 14;
   unsigned sr         = in->state->r.sr & ~SR_CMP_MASK;

   if (carry)
      sr |= SR_CARRY;
   if (overflow)
      sr |= SR_OVERFLOW | SR_OVERFLOW_STICKY;
   if (value == 0)
      sr |= SR_ARITH_ZERO;
   if (value < 0)
      sr |= SR_SIGN;
   if (over_s32)
      sr |= SR_OVER_S32;
   /* Checks if top bits of m are equal */
   if (top2 == 0 || top2 == 3)
      sr |= SR_TOP2BITS;

   in->state->r.sr = (u16)sr;
}

void dspint_update_sr64(dsp_interpreter_t *in, s64 value, bool carry, bool overflow)
{
   const u32 top2 = (u32)value >> 30;
   unsigned sr    = in->state->r.sr & ~SR_CMP_MASK;

   if (carry)
      sr |= SR_CARRY;
   if (overflow)
      sr |= SR_OVERFLOW | SR_OVERFLOW_STICKY;
   if (value == 0)
      sr |= SR_ARITH_ZERO;
   if (value < 0)
      sr |= SR_SIGN;
   if (dspint_is_over_s32(value))
      sr |= SR_OVER_S32;
   /* Checks if top bits of m are equal */
   if (top2 == 0 || top2 == 3)
      sr |= SR_TOP2BITS;

   in->state->r.sr = (u16)sr;
}

u16 dspint_op_read_register(dsp_interpreter_t *in, int reg_)
{
   const int reg = reg_ & 0x1f;
   sdsp_t *state = in->state;

   switch (reg)
   {
      case DSP_REG_ST0:
      case DSP_REG_ST1:
      case DSP_REG_ST2:
      case DSP_REG_ST3:
         return sdsp_pop_stack(state, reg - DSP_REG_ST0);
      case DSP_REG_AR0:
      case DSP_REG_AR1:
      case DSP_REG_AR2:
      case DSP_REG_AR3:
         return state->r.ar[reg - DSP_REG_AR0];
      case DSP_REG_IX0:
      case DSP_REG_IX1:
      case DSP_REG_IX2:
      case DSP_REG_IX3:
         return state->r.ix[reg - DSP_REG_IX0];
      case DSP_REG_WR0:
      case DSP_REG_WR1:
      case DSP_REG_WR2:
      case DSP_REG_WR3:
         return state->r.wr[reg - DSP_REG_WR0];
      case DSP_REG_ACH0:
      case DSP_REG_ACH1:
         return state->r.ac[reg - DSP_REG_ACH0].part.h;
      case DSP_REG_CR:
         return state->r.cr;
      case DSP_REG_SR:
         return state->r.sr;
      case DSP_REG_PRODL:
         return state->r.prod.part.l;
      case DSP_REG_PRODM:
         return state->r.prod.part.m;
      case DSP_REG_PRODH:
         return state->r.prod.part.h;
      case DSP_REG_PRODM2:
         return state->r.prod.part.m2;
      case DSP_REG_AXL0:
      case DSP_REG_AXL1:
         return state->r.ax[reg - DSP_REG_AXL0].part.l;
      case DSP_REG_AXH0:
      case DSP_REG_AXH1:
         return state->r.ax[reg - DSP_REG_AXH0].part.h;
      case DSP_REG_ACL0:
      case DSP_REG_ACL1:
         return state->r.ac[reg - DSP_REG_ACL0].part.l;
      case DSP_REG_ACM0:
      case DSP_REG_ACM1:
         /* Saturate reads from $ac0.m or $ac1.m if that mode is enabled. */
         if (dspint_is_sr_flag_set(in, SR_40_MODE_BIT))
         {
            const s64 acc = dspint_get_long_acc(in, reg - DSP_REG_ACM0);
            if (acc != (s32)acc)
               return acc > 0 ? 0x7fff : 0x8000;
         }
         return state->r.ac[reg - DSP_REG_ACM0].part.m;
      default: /* cannot happen */
         return 0;
   }
}

void dspint_op_write_register(dsp_interpreter_t *in, int reg_, u16 val)
{
   const int reg = reg_ & 0x1f;
   sdsp_t *state = in->state;

   switch (reg)
   {
      /* 8-bit sign extended registers. */
      case DSP_REG_ACH0:
      case DSP_REG_ACH1: /* Sign extend from the bottom 8 bits. */
         state->r.ac[reg - DSP_REG_ACH0].part.h = (s8)val;
         break;

      /* Stack registers. */
      case DSP_REG_ST0:
      case DSP_REG_ST1:
      case DSP_REG_ST2:
      case DSP_REG_ST3:
         sdsp_push_stack(state, reg - DSP_REG_ST0, val);
         break;
      case DSP_REG_AR0:
      case DSP_REG_AR1:
      case DSP_REG_AR2:
      case DSP_REG_AR3:
         state->r.ar[reg - DSP_REG_AR0] = val;
         break;
      case DSP_REG_IX0:
      case DSP_REG_IX1:
      case DSP_REG_IX2:
      case DSP_REG_IX3:
         state->r.ix[reg - DSP_REG_IX0] = val;
         break;
      case DSP_REG_WR0:
      case DSP_REG_WR1:
      case DSP_REG_WR2:
      case DSP_REG_WR3:
         state->r.wr[reg - DSP_REG_WR0] = val;
         break;
      case DSP_REG_CR:
         state->r.cr = val & 0x00ff;
         break;
      case DSP_REG_SR:
         state->r.sr = val & ~SR_100;
         break;
      case DSP_REG_PRODL:
         state->r.prod.part.l = val;
         break;
      case DSP_REG_PRODM:
         state->r.prod.part.m = val;
         break;
      case DSP_REG_PRODH: /* Unlike ac0.h and ac1.h, prod.h is not sign-extended */
         state->r.prod.part.h = val & 0x00ff;
         break;
      case DSP_REG_PRODM2:
         state->r.prod.part.m2 = val;
         break;
      case DSP_REG_AXL0:
      case DSP_REG_AXL1:
         state->r.ax[reg - DSP_REG_AXL0].part.l = val;
         break;
      case DSP_REG_AXH0:
      case DSP_REG_AXH1:
         state->r.ax[reg - DSP_REG_AXH0].part.h = val;
         break;
      case DSP_REG_ACL0:
      case DSP_REG_ACL1:
         state->r.ac[reg - DSP_REG_ACL0].part.l = val;
         break;
      case DSP_REG_ACM0:
      case DSP_REG_ACM1:
         state->r.ac[reg - DSP_REG_ACM0].part.m = val;
         break;
   }
}

void dspint_conditional_extend_accum(dsp_interpreter_t *in, int reg)
{
   sdsp_t *state;
   u16 val;

   if (reg != DSP_REG_ACM0 && reg != DSP_REG_ACM1)
      return;

   if (!dspint_is_sr_flag_set(in, SR_40_MODE_BIT))
      return;

   /* Sign extend into whole accum. */
   state = in->state;
   val = state->r.ac[reg - DSP_REG_ACM0].part.m;
   state->r.ac[reg - DSP_REG_ACM0].part.h = (val & 0x8000) != 0 ? 0xFFFFFFFF : 0x0000;
   state->r.ac[reg - DSP_REG_ACM0].part.l = 0;
}

/* The ext op are writing their output into the backlog which is
 * being applied to the real registers after the main op was executed */
void dspint_apply_write_back_log(dsp_interpreter_t *in)
{
   int i;

   /* Always make sure to have an extra entry at the end w/ -1 to avoid
    * infinite loops */
   for (i = 0; in->write_back_log_idx[i] != -1; i++)
   {
      u16 value = in->write_back_log[i];

#ifdef DSPINT_PRECISE_BACKLOG
      value |= dspint_op_read_register(in, in->write_back_log_idx[i]);
#endif
      dspint_op_write_register(in, in->write_back_log_idx[i], value);

      /* Clear back log */
      in->write_back_log_idx[i] = -1;
   }
}

#ifdef DSPINT_PRECISE_BACKLOG
/* This function is being called in the main op after all input regs were read
 * and before it writes into any regs. This way we can always use bitwise or to
 * apply the ext command output, because if the main op didn't change the value
 * then 0 | ext output = ext output and if it did then bitwise or is still the
 * right thing to do
 * Only needed for cases when mainop and extended are modifying the same ACC
 * Games are not doing that + in motorola (similar DSP) dox this is forbidden to do. */
void dspint_zero_write_back_log(dsp_interpreter_t *in)
{
   int i;
   /* always make sure to have an extra entry at the end w/ -1 to avoid
    * infinite loops */
   for (i = 0; in->write_back_log_idx[i] != -1; i++)
      dspint_op_write_register(in, in->write_back_log_idx[i], 0);
}

void dspint_zero_write_back_log_preserve_acc(dsp_interpreter_t *in, u8 acc)
{
   int i;
   for (i = 0; in->write_back_log_idx[i] != -1; i++)
   {
      const int reg = in->write_back_log_idx[i];
      if (acc > 1 || (reg != DSP_REG_ACL0 + acc && reg != DSP_REG_ACM0 + acc &&
                           reg != DSP_REG_ACH0 + acc))
         dspint_op_write_register(in, reg, 0);
   }
}
#endif

void dspint_nop(dsp_interpreter_t *in, u16 opc)
{
   (void)in;
   /* The real nop is 0. Anything else is bad. */
   if (opc != 0)
      common_log(COMMON_LOG_LERROR, COMMON_LOG_DSPLLE, __FILE__, __LINE__,
            "LLE: Unrecognized opcode %#06x", (unsigned)opc);
}
