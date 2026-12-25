/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/Jit64/Jit.h"

#include <string.h>

#include "Common/CPUDetect.h"
#include "Common/MathUtil.h"
#include "Core/CoreTiming.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/SystemTimers.h"
#include "Core/PowerPC/MMU.h"

static void fix_gt_before_setting_cr_field_bit(jit64_t *jit, X64Reg reg);

static x64_oparg_t cr_arg(int field)
{
   return PPCSTATE_CR(field);
}

static void get_cr_field_bit(jit64_t *jit, int field, int bit, X64Reg out, bool negate)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   switch (bit)
   {
      case PPC_CR_SO_BIT:
         /* check bit 59 set */
         common_x64_bt(emit, 64, cr_arg(field), common_x64_imm8(PPC_CR_EMU_SO_BIT));
         common_x64_setcc(emit, negate ? CC_NC : CC_C, common_x64_r(out));
         break;

      case PPC_CR_EQ_BIT:
         /* check bits 31-0 == 0 */
         common_x64_cmp(emit, 32, cr_arg(field), common_x64_imm8(0));
         common_x64_setcc(emit, negate ? CC_NZ : CC_Z, common_x64_r(out));
         break;

      case PPC_CR_GT_BIT:
         /* check val > 0 */
         common_x64_cmp(emit, 64, cr_arg(field), common_x64_imm8(0));
         common_x64_setcc(emit, negate ? CC_NG : CC_G, common_x64_r(out));
         break;

      case PPC_CR_LT_BIT:
         /* check bit 62 set */
         common_x64_bt(emit, 64, cr_arg(field), common_x64_imm8(PPC_CR_EMU_LT_BIT));
         common_x64_setcc(emit, negate ? CC_NC : CC_C, common_x64_r(out));
         break;

      default:
         JIT64_REPORT("Invalid CR bit", 0);
   }
}

static void write_cr_field_bit(jit64_t *jit, int field, int bit, X64Reg in)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   common_x64_mov(emit, 64, common_x64_r(RSCRATCH2), cr_arg(field));
   common_x64_movzx(emit, 32, 8, in, common_x64_r(in));

   if (bit != PPC_CR_GT_BIT)
      fix_gt_before_setting_cr_field_bit(jit, RSCRATCH2);

   switch (bit)
   {
      case PPC_CR_SO_BIT:
         /* set bit 59 to input */
         common_x64_btr(emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(PPC_CR_EMU_SO_BIT));
         common_x64_shl(emit, 64, common_x64_r(in), common_x64_imm8(PPC_CR_EMU_SO_BIT));
         common_x64_or(emit, 64, common_x64_r(RSCRATCH2), common_x64_r(in));
         break;

      case PPC_CR_EQ_BIT:
         /* clear low 32 bits, set bit 0 to !input */
         common_x64_shr(emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(32));
         common_x64_shl(emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(32));
         common_x64_xor(emit, 32, common_x64_r(in), common_x64_imm8(1));
         common_x64_or(emit, 64, common_x64_r(RSCRATCH2), common_x64_r(in));
         break;

      case PPC_CR_GT_BIT:
         /* set bit 63 to !input */
         common_x64_btr(emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(63));
         common_x64_not(emit, 32, common_x64_r(in));
         common_x64_shl(emit, 64, common_x64_r(in), common_x64_imm8(63));
         common_x64_or(emit, 64, common_x64_r(RSCRATCH2), common_x64_r(in));
         break;

      case PPC_CR_LT_BIT:
         /* set bit 62 to input */
         common_x64_btr(emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(PPC_CR_EMU_LT_BIT));
         common_x64_shl(emit, 64, common_x64_r(in), common_x64_imm8(PPC_CR_EMU_LT_BIT));
         common_x64_or(emit, 64, common_x64_r(RSCRATCH2), common_x64_r(in));
         break;
   }

   common_x64_bts(emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(32));
   common_x64_mov(emit, 64, cr_arg(field), common_x64_r(RSCRATCH2));
}

static void clear_cr_field_bit(jit64_t *jit, int field, int bit)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   switch (bit)
   {
      case PPC_CR_SO_BIT:
         common_x64_btr(emit, 64, cr_arg(field), common_x64_imm8(PPC_CR_EMU_SO_BIT));
         break;

      case PPC_CR_EQ_BIT:
         common_x64_mov(emit, 64, common_x64_r(RSCRATCH), cr_arg(field));
         fix_gt_before_setting_cr_field_bit(jit, RSCRATCH);
         common_x64_or(emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(1));
         common_x64_mov(emit, 64, cr_arg(field), common_x64_r(RSCRATCH));
         break;

      case PPC_CR_GT_BIT:
         common_x64_bts(emit, 64, cr_arg(field), common_x64_imm8(63));
         break;

      case PPC_CR_LT_BIT:
         common_x64_btr(emit, 64, cr_arg(field), common_x64_imm8(PPC_CR_EMU_LT_BIT));
         break;
   }
   /* We don't need to set bit 32; the cases where that's needed only come up when setting bits, not
    * clearing. */
}

static void set_cr_field_bit(jit64_t *jit, int field, int bit)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   common_x64_mov(emit, 64, common_x64_r(RSCRATCH), cr_arg(field));
   if (bit != PPC_CR_GT_BIT)
      fix_gt_before_setting_cr_field_bit(jit, RSCRATCH);

   switch (bit)
   {
      case PPC_CR_SO_BIT:
         common_x64_bts(emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(PPC_CR_EMU_SO_BIT));
         break;

      case PPC_CR_EQ_BIT:
         common_x64_shr(emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(32));
         common_x64_shl(emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(32));
         break;

      case PPC_CR_GT_BIT:
         common_x64_btr(emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(63));
         break;

      case PPC_CR_LT_BIT:
         common_x64_bts(emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(PPC_CR_EMU_LT_BIT));
         break;
   }

   common_x64_bts(emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(32));
   common_x64_mov(emit, 64, cr_arg(field), common_x64_r(RSCRATCH));
}

static void fix_gt_before_setting_cr_field_bit(jit64_t *jit, X64Reg reg)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   x64_fixup_branch_t dont_clear_gt;

   /* GT is considered unset if the internal representation is <= 0, or in other words,
    * if the internal representation either has bit 63 set or has all bits set to zero.
    * If all bits are zero and we set some bit that's unrelated to GT, we need to set bit 63 so GT
    * doesn't accidentally become considered set. Gross but necessary; this can break actual
    * games. */
   common_x64_test(emit, 64, common_x64_r(reg), common_x64_r(reg));
   dont_clear_gt = common_x64_j_cc(emit, CC_NZ, X64_JUMP_SHORT);
   common_x64_bts(emit, 64, common_x64_r(reg), common_x64_imm8(63));
   common_x64_set_jump_target(emit, dont_clear_gt);
}

x64_fixup_branch_t jit64_jump_if_cr_field_bit(jit64_t *jit, int field, int bit, bool jump_if_set)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   switch (bit)
   {
      case PPC_CR_SO_BIT:
         /* check bit 59 set */
         common_x64_bt(emit, 64, cr_arg(field), common_x64_imm8(PPC_CR_EMU_SO_BIT));
         return common_x64_j_cc(emit, jump_if_set ? CC_C : CC_NC, X64_JUMP_NEAR);

      case PPC_CR_EQ_BIT:
         /* check bits 31-0 == 0 */
         common_x64_cmp(emit, 32, cr_arg(field), common_x64_imm8(0));
         return common_x64_j_cc(emit, jump_if_set ? CC_Z : CC_NZ, X64_JUMP_NEAR);

      case PPC_CR_GT_BIT:
         /* check val > 0 */
         common_x64_cmp(emit, 64, cr_arg(field), common_x64_imm8(0));
         return common_x64_j_cc(emit, jump_if_set ? CC_G : CC_LE, X64_JUMP_NEAR);

      case PPC_CR_LT_BIT:
         /* check bit 62 set */
         common_x64_bt(emit, 64, cr_arg(field), common_x64_imm8(PPC_CR_EMU_LT_BIT));
         return common_x64_j_cc(emit, jump_if_set ? CC_C : CC_NC, X64_JUMP_NEAR);

      default:
         JIT64_REPORT("Invalid CR bit", 0);
   }

   /* Should never happen. */
   {
      x64_fixup_branch_t never;

      memset(&never, 0, sizeof(never));
      return never;
   }
}

/* Could be done with one temp register, but with two temp registers it's faster */
static void update_fp_exception_summary(jit64_t *jit, X64Reg fpscr, X64Reg tmp1, X64Reg tmp2)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   /* Kill dependency on tmp1 (not required for correctness, since SHL will shift out upper
    * bytes) */
   common_x64_xor(emit, 32, common_x64_r(tmp1), common_x64_r(tmp1));

   /* fpscr.VX = (fpscr & FPSCR_VX_ANY) != 0 */
   common_x64_test(emit, 32, common_x64_r(fpscr), common_x64_imm32(FPSCR_VX_ANY));
   common_x64_setcc(emit, CC_NZ, common_x64_r(tmp1));
   common_x64_shl(emit, 32, common_x64_r(tmp1), common_x64_imm8(common_int_log2(FPSCR_VX)));
   common_x64_and(emit, 32, common_x64_r(fpscr), common_x64_imm32(~(FPSCR_VX | FPSCR_FEX)));
   common_x64_or(emit, 32, common_x64_r(fpscr), common_x64_r(tmp1));

   /* fpscr.FEX = ((fpscr >> 22) & (fpscr & FPSCR_ANY_E)) != 0 */
   common_x64_mov(emit, 32, common_x64_r(tmp1), common_x64_r(fpscr));
   common_x64_mov(emit, 32, common_x64_r(tmp2), common_x64_r(fpscr));
   common_x64_shr(emit, 32, common_x64_r(tmp1), common_x64_imm8(22));
   common_x64_and(emit, 32, common_x64_r(tmp2), common_x64_imm32(FPSCR_ANY_E));
   common_x64_test(emit, 32, common_x64_r(tmp1), common_x64_r(tmp2));
   /* Unfortunately we eat a partial register stall below - we can't zero any of the registers
    * before
    * the TEST, and we can't use XOR right after the TEST since that would overwrite flags. However,
    * there is no false dependency, since SETcc depends on TEST's flags and TEST depends on tmp1. */
   common_x64_setcc(emit, CC_NZ, common_x64_r(tmp1));
   common_x64_shl(emit, 32, common_x64_r(tmp1), common_x64_imm8(common_int_log2(FPSCR_FEX)));
   common_x64_or(emit, 32, common_x64_r(fpscr), common_x64_r(tmp1));
}

void jit64_mtspr(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   u32 iIndex = (inst.SPRU << 5) | (inst.SPRL & 0x1F);
   int d = inst.RD;
   rc_reg_t Rs;

   JIT64_DISABLE(bJITSystemRegistersOff);

   switch (iIndex)
   {
      case SPR_DMAU:

      case SPR_SPRG0:
      case SPR_SPRG1:
      case SPR_SPRG2:
      case SPR_SPRG3:

      case SPR_SRR0:
      case SPR_SRR1:

      case SPR_LR:
      case SPR_CTR:

      case SPR_GQR0:
      case SPR_GQR0 + 1:
      case SPR_GQR0 + 2:
      case SPR_GQR0 + 3:
      case SPR_GQR0 + 4:
      case SPR_GQR0 + 5:
      case SPR_GQR0 + 6:
      case SPR_GQR0 + 7:
         /* These are safe to do the easy way, see the bottom of this function. */
         break;

      case SPR_XER:
      {
         rc_reg_t Rd = rc_bind(gpr, d, RC_READ);

         rc_realize(&Rd);

         common_x64_mov(emit, 32, common_x64_r(RSCRATCH), rc_arg(&Rd));
         common_x64_and(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(0xff7f));
         common_x64_mov(emit, 16, PPCSTATE(xer_stringctrl), common_x64_r(RSCRATCH));

         common_x64_mov(emit, 32, common_x64_r(RSCRATCH), rc_arg(&Rd));
         common_x64_shr(emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(XER_CA_SHIFT));
         common_x64_and(emit, 8, common_x64_r(RSCRATCH), common_x64_imm8(1));
         common_x64_mov(emit, 8, PPCSTATE(xer_ca), common_x64_r(RSCRATCH));

         common_x64_mov(emit, 32, common_x64_r(RSCRATCH), rc_arg(&Rd));
         common_x64_shr(emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(XER_OV_SHIFT));
         common_x64_mov(emit, 8, PPCSTATE(xer_so_ov), common_x64_r(RSCRATCH));

         rc_unlock(&Rd);
         return;
      }

      case SPR_HID0:
      {
         rc_reg_t Rd = rc_use(gpr, d, RC_READ);
         x64_fixup_branch_t dont_reset_icache;
         u32 regs;

         rc_realize(&Rd);

         common_x64_mov(emit, 32, common_x64_r(RSCRATCH), rc_arg(&Rd));
         common_x64_btr(emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(31 - 20)); /* ICFI */
         common_x64_mov(emit, 32, PPCSTATE_SPR(iIndex), common_x64_r(RSCRATCH));
         dont_reset_icache = common_x64_j_cc(emit, CC_NC, X64_JUMP_SHORT);
         regs = jit64_caller_saved_registers_in_use(jit, 0);
         common_x64_abi_push_registers_and_adjust_stack(emit, regs, 0, 0);
         common_x64_abi_call_function_p(emit, (const void *)ppc_invalidate_instructions,
               core_system_ppc(jit->base.m_system));
         common_x64_abi_pop_registers_and_adjust_stack(emit, regs, 0, 0);
         common_x64_set_jump_target(emit, dont_reset_icache);
         rc_unlock(&Rd);
         return;
      }

      default:
         JIT64_FALLBACK_IF(true);
   }

   /* OK, this is easy. */
   Rs = rc_bind_or_imm(gpr, d, RC_READ);
   rc_realize(&Rs);
   common_x64_mov(emit, 32, PPCSTATE_SPR(iIndex), rc_arg(&Rs));
   rc_unlock(&Rs);
}

void jit64_mfspr(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   reg_cache_t *gpr = &jit->gpr;
   u32 iIndex = (inst.SPRU << 5) | (inst.SPRL & 0x1F);
   int d = inst.RD;

   JIT64_DISABLE(bJITSystemRegistersOff);
   switch (iIndex)
   {
      case SPR_TL:
      case SPR_TU:
      {
         /* TODO: we really only need to call st_fake_time_base once per JIT block; this matters
          * because
          * typical use of this instruction is to call it three times, e.g.
          * mftbu/mftbl/mftbu/cmpw/bne
          * to deal with possible timer wraparound. This makes the second two (out of three)
          * completely
          * redundant for the JIT. no register choice */

         rc_reg_t rdx = rc_scratch_xreg(gpr, RDX);
         rc_reg_t rax = rc_scratch_xreg(gpr, RAX);
         rc_reg_t rcx = rc_scratch_xreg(gpr, RCX);
         rc_reg_t Rd;

         common_x64_mov(emit, 64, rc_arg(&rcx),
               common_x64_imm_ptr(&core_system_timing(jit->base.m_system)->globals));

         /* An inline implementation of st_fake_time_base, since in timer-heavy games the
          * cost of calling out to C for this is actually significant.
          * Scale downcount by the CPU overclocking factor. */
         common_x64_cvtsi2ss(emit, XMM0, PPCSTATE(downcount));
         common_x64_mulss(emit, XMM0,
               common_x64_mdisp(rc_reg(&rcx), offsetof(ct_globals_t, last_OC_factor_inverted)));
         common_x64_cvtss2si(emit, rc_reg(&rdx),
               common_x64_r(XMM0)); /* RDX is downcount scaled by the overclocking factor */
         common_x64_mov(emit, 32, rc_arg(&rax),
               common_x64_mdisp(rc_reg(&rcx), offsetof(ct_globals_t, slice_length)));
         common_x64_sub(
               emit, 64, rc_arg(&rax), rc_arg(&rdx)); /* cycles since the last ct_advance */
         /* event is (slicelength - Scaled_downcount) */
         common_x64_add(emit, 64, rc_arg(&rax),
               common_x64_mdisp(rc_reg(&rcx), offsetof(ct_globals_t, global_timer)));
         common_x64_sub(emit, 64, rc_arg(&rax),
               common_x64_mdisp(rc_reg(&rcx), offsetof(ct_globals_t, fake_TB_start_ticks)));
         /* It might seem convenient to correct the timer for the block position here for even more
          * accurate timing, but as of currently, this can break games. If we end up reading a time
          * *after* the
          * time
          * at which an interrupt was supposed to occur, e.g. because we're 100 cycles into a block
          * with
          * only 50 downcount remaining, some games don't function correctly, such as Karaoke Party
          * Revolution, which won't get past the loading screen.
          * if (js.downcountAmount)
          * 	ADD(64, rax, Imm32(js.downcountAmount)); */

         /* a / 12 = (a * 0xAAAAAAAAAAAAAAAB) >> 67 */
         common_x64_mov(emit, 64, rc_arg(&rdx), common_x64_imm64(UINT64_C(0xAAAAAAAAAAAAAAAB)));
         common_x64_mul(emit, 64, rc_arg(&rdx));
         common_x64_mov(emit, 64, rc_arg(&rax),
               common_x64_mdisp(rc_reg(&rcx), offsetof(ct_globals_t, fake_TB_start_value)));
         common_x64_shr(emit, 64, rc_arg(&rdx), common_x64_imm8(3));
         common_x64_add(emit, 64, rc_arg(&rax), rc_arg(&rdx));
         common_x64_mov(emit, 64, PPCSTATE_SPR(SPR_TL), rc_arg(&rax));

         if (jit_base_can_merge_next_instructions(&jit->base, 1))
         {
            const UGeckoInstruction next = js->op[1].inst;
            /* Two calls of TU/TL next to each other are extremely common in typical usage, so merge
             * them
             * if we can. */
            u32 nextIndex = (next.SPRU << 5) | (next.SPRL & 0x1F);
            /* Be careful; the actual opcode is for mftb (371), not mfspr (339) */
            int n = next.RD;

            if (next.OPCD == 31 && next.SUBOP10 == 371
                  && (nextIndex == SPR_TU || nextIndex == SPR_TL) && n != d)
            {
               rc_reg_t Rfirst, Rn;

               js->downcountAmount++;
               js->skipInstructions = 1;
               Rfirst = rc_bind(gpr, d, RC_WRITE);
               Rn = rc_bind(gpr, n, RC_WRITE);
               rc_realize2(&Rfirst, &Rn);
               if (iIndex == SPR_TL)
                  common_x64_mov(emit, 32, rc_arg(&Rfirst), rc_arg(&rax));
               if (nextIndex == SPR_TL)
                  common_x64_mov(emit, 32, rc_arg(&Rn), rc_arg(&rax));
               common_x64_shr(emit, 64, rc_arg(&rax), common_x64_imm8(32));
               if (iIndex == SPR_TU)
                  common_x64_mov(emit, 32, rc_arg(&Rfirst), rc_arg(&rax));
               if (nextIndex == SPR_TU)
                  common_x64_mov(emit, 32, rc_arg(&Rn), rc_arg(&rax));
               rc_unlock5(&rdx, &rax, &rcx, &Rfirst, &Rn);
               break;
            }
         }
         Rd = rc_bind(gpr, d, RC_WRITE);
         rc_realize(&Rd);
         if (iIndex == SPR_TU)
            common_x64_shr(emit, 64, rc_arg(&rax), common_x64_imm8(32));
         common_x64_mov(emit, 32, rc_arg(&Rd), rc_arg(&rax));
         rc_unlock4(&rdx, &rax, &rcx, &Rd);
         break;
      }
      case SPR_XER:
      {
         rc_reg_t Rd = rc_bind(gpr, d, RC_WRITE);

         rc_realize(&Rd);
         common_x64_movzx(emit, 32, 16, rc_reg(&Rd), PPCSTATE(xer_stringctrl));
         common_x64_movzx(emit, 32, 8, RSCRATCH, PPCSTATE(xer_ca));
         common_x64_shl(emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(XER_CA_SHIFT));
         common_x64_or(emit, 32, rc_arg(&Rd), common_x64_r(RSCRATCH));

         common_x64_movzx(emit, 32, 8, RSCRATCH, PPCSTATE(xer_so_ov));
         common_x64_shl(emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(XER_OV_SHIFT));
         common_x64_or(emit, 32, rc_arg(&Rd), common_x64_r(RSCRATCH));
         rc_unlock(&Rd);
         break;
      }
      case SPR_WPAR:
      case SPR_DEC:
      case SPR_PMC1:
      case SPR_PMC2:
      case SPR_PMC3:
      case SPR_PMC4:
      case SPR_UPMC1:
      case SPR_UPMC2:
      case SPR_UPMC3:
      case SPR_UPMC4:
      case SPR_IABR:
         JIT64_FALLBACK_IF(true);
      default:
      {
         rc_reg_t Rd = rc_bind(gpr, d, RC_WRITE);

         rc_realize(&Rd);
         common_x64_mov(emit, 32, rc_arg(&Rd), PPCSTATE_SPR(iIndex));
         rc_unlock(&Rd);
         break;
      }
   }
}

void jit64_mtmsr(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   jit_state_t *js = &jit->base.js;
   reg_cache_t *gpr = &jit->gpr;
   reg_cache_t *fpr = &jit->fpr;
   x64_fixup_branch_t eeDisabled, noExceptionsPending, cpInt;

   JIT64_DISABLE(bJITSystemRegistersOff);
   JIT64_FALLBACK_IF(jit->base.jo.fp_exceptions);

   {
      x64_oparg_t Rs_op_arg;

      {
         rc_reg_t Rs = rc_bind_or_imm(gpr, inst.RS, RC_READ);

         rc_realize(&Rs);
         common_x64_mov(emit, 32, PPCSTATE(msr), rc_arg(&Rs));
         Rs_op_arg = rc_arg(&Rs);
         rc_unlock(&Rs);
      }
      jit64_msr_updated(jit, Rs_op_arg, RSCRATCH2);
   }

   rc_flush(gpr, RC_ALL_PREGS, RC_FLUSH_FULL);
   rc_flush(fpr, RC_ALL_PREGS, RC_FLUSH_FULL);

   /* If some exceptions are pending and EE are now enabled, force checking
    * external exceptions when going out of mtmsr in order to execute delayed
    * interrupts as soon as possible. */
   common_x64_test(emit, 32, PPCSTATE(msr), common_x64_imm32(0x8000));
   eeDisabled = common_x64_j_cc(emit, CC_Z, X64_JUMP_NEAR);

   common_x64_test(emit, 32, PPCSTATE(Exceptions),
         common_x64_imm32(
               EXCEPTION_EXTERNAL_INT | EXCEPTION_PERFORMANCE_MONITOR | EXCEPTION_DECREMENTER));
   noExceptionsPending = common_x64_j_cc(emit, CC_Z, X64_JUMP_NEAR);

   /* Check if a CP interrupt is waiting and keep the GPU emulation in sync (issue 4336) */
   common_x64_mov(emit, 64, common_x64_r(RSCRATCH),
         common_x64_imm_ptr(&core_system_processor_interface(jit->base.m_system)->interrupt_cause));
   common_x64_test(emit, 32, common_x64_mat_r(RSCRATCH), common_x64_imm32(PI_INT_CAUSE_CP));
   cpInt = common_x64_j_cc(emit, CC_NZ, X64_JUMP_NEAR);

   common_x64_mov(emit, 32, PPCSTATE(pc), common_x64_imm32(js->compilerPC + 4));
   jit64_write_external_exception_exit(jit);

   common_x64_set_jump_target(emit, cpInt);
   common_x64_set_jump_target(emit, noExceptionsPending);
   common_x64_set_jump_target(emit, eeDisabled);

   common_x64_mov(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(js->compilerPC + 4));
   jit64_write_exit_dest_in_rscratch(jit, false, 0);
}

void jit64_mfmsr(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   rc_reg_t Rd;

   JIT64_DISABLE(bJITSystemRegistersOff);
   /* Privileged? */
   Rd = rc_bind(gpr, inst.RD, RC_WRITE);
   rc_realize(&Rd);
   common_x64_mov(emit, 32, rc_arg(&Rd), PPCSTATE(msr));
   rc_unlock(&Rd);
}

void jit64_mftb(jit64_t *jit, UGeckoInstruction inst)
{
   JIT64_DISABLE(bJITSystemRegistersOff);
   jit64_mfspr(jit, inst);
}

void jit64_mfcr(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   int d = inst.RD;
   rc_reg_t scratch_guard, Rd;

   JIT64_DISABLE(bJITSystemRegistersOff);

   scratch_guard = rc_scratch_xreg(gpr, RSCRATCH_EXTRA);
   common_x64_call(emit, jit->base.routines->mfcr);

   Rd = rc_bind(gpr, d, RC_WRITE);
   rc_realize(&Rd);
   common_x64_mov(emit, 32, rc_arg(&Rd), common_x64_r(RSCRATCH));
   rc_unlock2(&scratch_guard, &Rd);
}

void jit64_mtcrf(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   /* USES_CR */
   u32 crm = inst.CRM;

   JIT64_DISABLE(bJITSystemRegistersOff);

   if (crm != 0)
   {
      if (rc_preg_is_imm(gpr, inst.RS))
      {
         int i;

         for (i = 0; i < 8; i++)
         {
            if ((crm & (0x80 >> i)) != 0)
            {
               u8 newcr = (rc_preg_imm32(gpr, inst.RS) >> (28 - (i * 4))) & 0xF;
               u64 newcrval = ppc_cr_table[newcr];

               if ((s64)newcrval == (s32)newcrval)
               {
                  common_x64_mov(emit, 64, cr_arg(i), common_x64_imm32((s32)newcrval));
               }
               else
               {
                  common_x64_mov(emit, 64, common_x64_r(RSCRATCH), common_x64_imm64(newcrval));
                  common_x64_mov(emit, 64, cr_arg(i), common_x64_r(RSCRATCH));
               }
            }
         }
      }
      else
      {
         rc_reg_t Rs;
         int i;

         common_x64_mov(emit, 64, common_x64_r(RSCRATCH2), common_x64_imm_ptr(ppc_cr_table));
         Rs = rc_bind(gpr, inst.RS, RC_READ);
         rc_realize(&Rs);
         for (i = 0; i < 8; i++)
         {
            if ((crm & (0x80 >> i)) != 0)
            {
               common_x64_mov(emit, 32, common_x64_r(RSCRATCH), rc_arg(&Rs));
               if (i != 7)
                  common_x64_shr(emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(28 - (i * 4)));
               if (i != 0)
                  common_x64_and(emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(0xF));
               common_x64_mov(emit, 64, common_x64_r(RSCRATCH),
                     common_x64_mcomplex(RSCRATCH2, RSCRATCH, SCALE_8, 0));
               common_x64_mov(emit, 64, cr_arg(i), common_x64_r(RSCRATCH));
            }
         }
         rc_unlock(&Rs);
      }
   }
}

void jit64_mcrf(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   JIT64_DISABLE(bJITSystemRegistersOff);

   /* USES_CR */
   if (inst.CRFS != inst.CRFD)
   {
      common_x64_mov(emit, 64, common_x64_r(RSCRATCH), cr_arg(inst.CRFS));
      common_x64_mov(emit, 64, cr_arg(inst.CRFD), common_x64_r(RSCRATCH));
   }
}

void jit64_mcrxr(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   JIT64_DISABLE(bJITSystemRegistersOff);

   /* Copy XER[0-3] into CR[inst.CRFD] */
   common_x64_movzx(emit, 32, 8, RSCRATCH, PPCSTATE(xer_ca));
   common_x64_movzx(emit, 32, 8, RSCRATCH2, PPCSTATE(xer_so_ov));
   /* [0 SO OV CA] */
   common_x64_lea(emit, 32, RSCRATCH, common_x64_mcomplex(RSCRATCH, RSCRATCH2, SCALE_2, 0));
   /* [SO OV CA 0] << 3 */
   common_x64_shl(emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(4));

   common_x64_mov(emit, 64, common_x64_r(RSCRATCH2), common_x64_imm_ptr(ppc_cr_table));
   common_x64_mov(emit, 64, common_x64_r(RSCRATCH), common_x64_mreg_sum(RSCRATCH, RSCRATCH2));
   common_x64_mov(emit, 64, cr_arg(inst.CRFD), common_x64_r(RSCRATCH));

   /* Clear XER[0-3] */
   common_x64_mov(emit, 16, PPCSTATE(xer_ca), common_x64_imm16(0));
}

void jit64_crxxx(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   /* creqv or crnand or crnor */
   bool negateA = inst.SUBOP10 == 289 || inst.SUBOP10 == 225 || inst.SUBOP10 == 33;
   /* crandc or crorc or crnand or crnor */
   bool negateB =
         inst.SUBOP10 == 129 || inst.SUBOP10 == 417 || inst.SUBOP10 == 225 || inst.SUBOP10 == 33;

   JIT64_DISABLE(bJITSystemRegistersOff);
   JIT64_DEBUG_ASSERT(inst.OPCD == 19);

   /* TODO(merry): Further optimizations can be performed here. For example,
    * instead of extracting each CR field bit then setting it, the operation
    * could be performed on the internal format directly instead and the
    * relevant bit result can be masked out. */

   if (inst.CRBA == inst.CRBB)
   {
      switch (inst.SUBOP10)
      {
         /* crclr */
         case 129:
         /* crandc: A && ~B => 0 */
         case 193:
            /* crxor:  A ^ B   => 0 */
            clear_cr_field_bit(jit, inst.CRBD >> 2, 3 - (inst.CRBD & 3));
            return;

         /* crset */
         case 289:
         /* creqv: ~(A ^ B) => 1 */
         case 417:
            /* crorc: A || ~B  => 1 */
            set_cr_field_bit(jit, inst.CRBD >> 2, 3 - (inst.CRBD & 3));
            return;

         case 257:
         /* crand: A && B => A */
         case 449:
            /* cror:  A || B => A */
            get_cr_field_bit(jit, inst.CRBA >> 2, 3 - (inst.CRBA & 3), RSCRATCH, false);
            write_cr_field_bit(jit, inst.CRBD >> 2, 3 - (inst.CRBD & 3), RSCRATCH);
            return;

         case 33:
         /* crnor:  ~(A || B) => ~A */
         case 225:
            /* crnand: ~(A && B) => ~A */
            get_cr_field_bit(jit, inst.CRBA >> 2, 3 - (inst.CRBA & 3), RSCRATCH, true);
            write_cr_field_bit(jit, inst.CRBD >> 2, 3 - (inst.CRBD & 3), RSCRATCH);
            return;
      }
   }

   get_cr_field_bit(jit, inst.CRBA >> 2, 3 - (inst.CRBA & 3), RSCRATCH, negateA);
   get_cr_field_bit(jit, inst.CRBB >> 2, 3 - (inst.CRBB & 3), RSCRATCH2, negateB);

   /* Compute combined bit */
   switch (inst.SUBOP10)
   {
      case 33:
      /* crnor: ~(A || B) == (~A && ~B) */
      case 129:
      /* crandc: A && ~B */
      case 257:
         /* crand:  A && B */
         common_x64_and(emit, 8, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH2));
         break;

      case 193:
      /* crxor: A ^ B */
      case 289:
         /* creqv: ~(A ^ B) = ~A ^ B */
         common_x64_xor(emit, 8, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH2));
         break;

      case 225:
      /* crnand: ~(A && B) == (~A || ~B) */
      case 417:
      /* crorc: A || ~B */
      case 449:
         /* cror:  A || B */
         common_x64_or(emit, 8, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH2));
         break;
   }

   /* Store result bit in CRBD */
   write_cr_field_bit(jit, inst.CRBD >> 2, 3 - (inst.CRBD & 3), RSCRATCH);
}

void jit64_mcrfs(jit64_t *jit, UGeckoInstruction inst)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   u8 shift = 4 * (7 - inst.CRFS);
   u32 mask = 0xF << shift;
   rc_reg_t scratch_guard;
   X64Reg scratch;

   JIT64_DISABLE(bJITSystemRegistersOff);

   /* Only clear exception bits (but not FEX/VX). */
   mask &= FPSCR_FX | FPSCR_ANY_X;

   scratch_guard = rc_none();
   if (mask != 0)
   {
      scratch_guard = rc_scratch(gpr);
      rc_realize(&scratch_guard);
      scratch = rc_reg(&scratch_guard);
   }
   else
   {
      scratch = RSCRATCH;
   }

   if (cpu_info.bBMI1)
   {
      common_x64_mov(emit, 32, common_x64_r(RSCRATCH), PPCSTATE(fpscr));
      common_x64_mov(emit, 32, common_x64_r(RSCRATCH2), common_x64_imm32((4 << 8) | shift));
      common_x64_bextr(emit, 32, RSCRATCH2, common_x64_r(RSCRATCH), RSCRATCH2);
   }
   else
   {
      common_x64_mov(emit, 32, common_x64_r(RSCRATCH2), PPCSTATE(fpscr));
      if (mask != 0)
         common_x64_mov(emit, 32, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH2));

      common_x64_shr(emit, 32, common_x64_r(RSCRATCH2), common_x64_imm8(shift));
      common_x64_and(emit, 32, common_x64_r(RSCRATCH2), common_x64_imm32(0xF));
   }

   common_x64_lea(emit, 64, scratch, JIT64_MCONST(e, ppc_cr_table));
   common_x64_mov(
         emit, 64, common_x64_r(scratch), common_x64_mcomplex(scratch, RSCRATCH2, SCALE_8, 0));
   common_x64_mov(emit, 64, cr_arg(inst.CRFD), common_x64_r(scratch));

   if (mask != 0)
   {
      common_x64_and(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(~mask));
      update_fp_exception_summary(jit, RSCRATCH, RSCRATCH2, scratch);
      common_x64_mov(emit, 32, PPCSTATE(fpscr), common_x64_r(RSCRATCH));
   }
   rc_unlock(&scratch_guard);
}

void jit64_mffsx(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *fpr = &jit->fpr;
   int d = inst.FD;
   rc_reg_t Rd;

   JIT64_DISABLE(bJITSystemRegistersOff);
   JIT64_FALLBACK_IF(inst.Rc);

   common_x64_mov(emit, 32, common_x64_r(RSCRATCH), PPCSTATE(fpscr));

   Rd = rc_bind(fpr, d, RC_WRITE);
   rc_realize(&Rd);
   common_x64_mov(
         emit, 64, common_x64_r(RSCRATCH2), common_x64_imm64(UINT64_C(0xFFF8000000000000)));
   common_x64_or(emit, 64, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH2));
   common_x64_movq_xmm_rm(emit, XMM0, common_x64_r(RSCRATCH));
   common_x64_movsd_rm(emit, rc_reg(&Rd), common_x64_r(XMM0));
   rc_unlock(&Rd);
}

/* MXCSR = s_fpscr_to_mxcsr[FPSCR & 7] */
static const u32 s_fpscr_to_mxcsr[8] = {
      0x1F80,
      0x7F80,
      0x5F80,
      0x3F80,
      0x9F80,
      0xFF80,
      0xDF80,
      0xBF80,
};

/* Needs value of FPSCR in RSCRATCH. */
static void update_mxcsr(jit64_t *jit)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   common_x64_lea(emit, 64, RSCRATCH2, JIT64_MCONST(e, s_fpscr_to_mxcsr));
   common_x64_and(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(7));
   common_x64_ldmxcsr(emit, common_x64_mcomplex(RSCRATCH2, RSCRATCH, SCALE_4, 0));
}

void jit64_mtfsb0x(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   const u32 mask = 0x80000000 >> inst.CRBD;
   const u32 inverted_mask = ~mask;

   JIT64_DISABLE(bJITSystemRegistersOff);
   JIT64_FALLBACK_IF(inst.Rc);

   if (mask == FPSCR_FEX || mask == FPSCR_VX)
      return;

   if (inst.CRBD < 29 && (mask & (FPSCR_ANY_X | FPSCR_ANY_E)) == 0)
   {
      common_x64_and(emit, 32, PPCSTATE(fpscr), common_x64_imm32(inverted_mask));
   }
   else
   {
      common_x64_mov(emit, 32, common_x64_r(RSCRATCH), PPCSTATE(fpscr));
      common_x64_and(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(inverted_mask));

      if ((mask & (FPSCR_ANY_X | FPSCR_ANY_E)) != 0)
      {
         rc_reg_t scratch = rc_scratch(gpr);

         rc_realize(&scratch);

         update_fp_exception_summary(jit, RSCRATCH, RSCRATCH2, rc_reg(&scratch));
         rc_unlock(&scratch);
      }

      common_x64_mov(emit, 32, PPCSTATE(fpscr), common_x64_r(RSCRATCH));
      if (inst.CRBD >= 29)
         update_mxcsr(jit);
   }
}

void jit64_mtfsb1x(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   const u32 mask = 0x80000000 >> inst.CRBD;

   JIT64_DISABLE(bJITSystemRegistersOff);
   JIT64_FALLBACK_IF(inst.Rc);
   JIT64_FALLBACK_IF(jit->base.jo.fp_exceptions);

   if (mask == FPSCR_FEX || mask == FPSCR_VX)
      return;

   common_x64_mov(emit, 32, common_x64_r(RSCRATCH), PPCSTATE(fpscr));
   if ((mask & FPSCR_ANY_X) != 0)
   {
      x64_fixup_branch_t dont_set_fx;

      common_x64_bts(emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(31 - inst.CRBD));
      dont_set_fx = common_x64_j_cc(emit, CC_C, X64_JUMP_SHORT);
      common_x64_or(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(1u << 31));
      common_x64_set_jump_target(emit, dont_set_fx);
   }
   else
   {
      common_x64_or(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(mask));
   }

   if ((mask & (FPSCR_ANY_X | FPSCR_ANY_E)) != 0)
   {
      rc_reg_t scratch = rc_scratch(gpr);

      rc_realize(&scratch);

      update_fp_exception_summary(jit, RSCRATCH, RSCRATCH2, rc_reg(&scratch));
      rc_unlock(&scratch);
   }

   common_x64_mov(emit, 32, PPCSTATE(fpscr), common_x64_r(RSCRATCH));
   if (inst.CRBD >= 29)
      update_mxcsr(jit);
}

void jit64_mtfsfix(jit64_t *jit, UGeckoInstruction inst)
{
   emu_code_block_t *e = &jit->block;
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   u8 imm = (inst.hex >> (31 - 19)) & 0xF;
   u32 mask = 0xF0000000 >> (4 * inst.CRFD);
   u32 or_mask = imm << (28 - 4 * inst.CRFD);
   u32 and_mask = ~mask;

   JIT64_DISABLE(bJITSystemRegistersOff);
   JIT64_FALLBACK_IF(inst.Rc);
   JIT64_FALLBACK_IF(jit->base.jo.fp_exceptions);

   common_x64_mov(emit, 32, common_x64_r(RSCRATCH), PPCSTATE(fpscr));
   common_x64_and(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(and_mask));
   common_x64_or(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(or_mask));

   if ((mask & (FPSCR_FEX | FPSCR_VX | FPSCR_ANY_X | FPSCR_ANY_E)) != 0)
   {
      rc_reg_t scratch = rc_scratch(gpr);

      rc_realize(&scratch);

      update_fp_exception_summary(jit, RSCRATCH, RSCRATCH2, rc_reg(&scratch));
      rc_unlock(&scratch);
   }

   common_x64_mov(emit, 32, PPCSTATE(fpscr), common_x64_r(RSCRATCH));

   /* Field 7 contains NI and RN. */
   if (inst.CRFD == 7)
      common_x64_ldmxcsr(emit, JIT64_MCONST_AT(e, s_fpscr_to_mxcsr, imm & 7));
}

void jit64_mtfsfx(jit64_t *jit, UGeckoInstruction inst)
{
   x64_emitter_t *emit = &jit->block.m_code.emit;
   reg_cache_t *gpr = &jit->gpr;
   reg_cache_t *fpr = &jit->fpr;
   u32 mask = 0;
   int i;
   int b = inst.FB;
   rc_reg_t Rb;

   JIT64_DISABLE(bJITSystemRegistersOff);
   JIT64_FALLBACK_IF(inst.Rc);
   JIT64_FALLBACK_IF(jit->base.jo.fp_exceptions);

   for (i = 0; i < 8; i++)
   {
      if (inst.FM & (1 << i))
         mask |= 0xF << (4 * i);
   }

   Rb = rc_use(fpr, b, RC_READ);
   rc_realize(&Rb);

   if (rc_is_simple_reg(&Rb))
      common_x64_movq_xmm_mr(emit, common_x64_r(RSCRATCH), rc_reg(&Rb));
   else
      common_x64_mov(emit, 32, common_x64_r(RSCRATCH), rc_arg(&Rb));

   if (mask != 0xFFFFFFFF)
   {
      common_x64_mov(emit, 32, common_x64_r(RSCRATCH2), PPCSTATE(fpscr));
      common_x64_and(emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(mask));
      common_x64_and(emit, 32, common_x64_r(RSCRATCH2), common_x64_imm32(~mask));
      common_x64_or(emit, 32, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH2));
   }

   if ((mask & (FPSCR_FEX | FPSCR_VX | FPSCR_ANY_X | FPSCR_ANY_E)) != 0)
   {
      rc_reg_t scratch = rc_scratch(gpr);

      rc_realize(&scratch);

      update_fp_exception_summary(jit, RSCRATCH, RSCRATCH2, rc_reg(&scratch));
      rc_unlock(&scratch);
   }

   common_x64_mov(emit, 32, PPCSTATE(fpscr), common_x64_r(RSCRATCH));

   if (inst.FM & 1)
      update_mxcsr(jit);
   rc_unlock(&Rb);
}
