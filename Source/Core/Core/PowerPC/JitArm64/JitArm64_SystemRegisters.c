/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/JitArm64/Jit.h"

#include <string.h>

#include "Common/MathUtil.h"
#include "Core/CoreTiming.h"
#include "Core/PowerPC/Interpreter/ExceptionUtils.h"

static void fix_gt_before_setting_cr_field_bit(jit_arm64_t *jit, ARM64Reg reg)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   /* GT is considered unset if the internal representation is <= 0, or in other words,
    * if the internal representation either has bit 63 set or has all bits set to zero.
    * If all bits are zero and we set some bit that's unrelated to GT, we need to set bit 63 so GT
    * doesn't accidentally become considered set. Gross but necessary; this can break actual
    * games. */
   ARM64Reg WA = arm64_rc_get_reg(gpr);
   ARM64Reg XA = common_arm64_encode_reg_to_64(WA);

   common_arm64_movi2r(emit, XA, UINT64_C(1) << 63);
   common_arm64_cmp(emit, reg, ARM64_REG_ZR);
   common_arm64_csel(emit, reg, reg, XA, CC_NEQ);
   arm64_rc_unlock_reg(gpr, WA);
}

static void get_cr_field_bit(jit_arm64_t *jit, int field, int bit, ARM64Reg out)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   ARM64Reg CR = arm64_gpr_cr(gpr, field);
   ARM64Reg WCR = common_arm64_encode_reg_to_32(CR);

   switch (bit)
   {
      case PPC_CR_SO_BIT: /* check bit 59 set */
         common_arm64_ubfx(emit, out, CR, PPC_CR_EMU_SO_BIT, 1);
         break;

      case PPC_CR_EQ_BIT: /* check bits 31-0 == 0 */
         common_arm64_cmp(emit, WCR, ARM64_REG_WZR);
         common_arm64_cset(emit, out, CC_EQ);
         break;

      case PPC_CR_GT_BIT: /* check val > 0 */
         common_arm64_cmp(emit, CR, ARM64_REG_ZR);
         common_arm64_cset(emit, out, CC_GT);
         break;

      case PPC_CR_LT_BIT: /* check bit 62 set */
         common_arm64_ubfx(emit, out, CR, PPC_CR_EMU_LT_BIT, 1);
         break;

      default:
         JIT_ARM64_REPORT("Invalid CR bit", 0);
   }
}

static void write_cr_field_bit(
      jit_arm64_t *jit, int field, int bit, ARM64Reg in, bool negate, bool bits_1_to_31_are_set)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   ARM64Reg CR;

   arm64_gpr_bind_cr(gpr, field, true, true);
   CR = arm64_gpr_cr(gpr, field);

   if (bit != PPC_CR_GT_BIT)
      fix_gt_before_setting_cr_field_bit(jit, CR);

   switch (bit)
   {
      case PPC_CR_SO_BIT: /* set bit 59 to input */
         common_arm64_bfi(emit, CR, in, PPC_CR_EMU_SO_BIT, 1);
         if (negate)
            common_arm64_eor_imm(emit, CR, CR,
                  common_arm64_logical_imm(UINT64_C(1) << PPC_CR_EMU_SO_BIT, ARM64_GPR_B64));
         break;

      case PPC_CR_EQ_BIT: /* clear low 32 bits, set bit 0 to !input */
         common_arm64_and_imm(
               emit, CR, CR, common_arm64_logical_imm(UINT64_C(0xFFFFFFFF00000000), ARM64_GPR_B64));
         common_arm64_orr(emit, CR, CR, in);
         if (!negate)
            common_arm64_eor_imm(emit, CR, CR,
                  common_arm64_logical_imm(
                        bits_1_to_31_are_set ? UINT64_C(0xFFFFFFFF) : UINT64_C(1), ARM64_GPR_B64));
         else if (bits_1_to_31_are_set)
            common_arm64_and_imm(emit, CR, CR,
                  common_arm64_logical_imm(UINT64_C(0xFFFFFFFF00000001), ARM64_GPR_B64));
         break;

      case PPC_CR_GT_BIT: /* set bit 63 to !input */
         common_arm64_bfi(emit, CR, in, 63, 1);
         if (!negate)
            common_arm64_eor_imm(
                  emit, CR, CR, common_arm64_logical_imm(UINT64_C(1) << 63, ARM64_GPR_B64));
         break;

      case PPC_CR_LT_BIT: /* set bit 62 to input */
         common_arm64_bfi(emit, CR, in, PPC_CR_EMU_LT_BIT, 1);
         if (negate)
            common_arm64_eor_imm(emit, CR, CR,
                  common_arm64_logical_imm(UINT64_C(1) << PPC_CR_EMU_LT_BIT, ARM64_GPR_B64));
         break;
   }

   common_arm64_orr_imm(emit, CR, CR, common_arm64_logical_imm(UINT64_C(1) << 32, ARM64_GPR_B64));
}

static void clear_cr_field_bit(jit_arm64_t *jit, int field, int bit)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   ARM64Reg XA;

   arm64_gpr_bind_cr(gpr, field, true, true);
   XA = arm64_gpr_cr(gpr, field);

   switch (bit)
   {
      case PPC_CR_SO_BIT:
         common_arm64_and_imm(emit, XA, XA,
               common_arm64_logical_imm(~((u64)(1) << PPC_CR_EMU_SO_BIT), ARM64_GPR_B64));
         break;

      case PPC_CR_EQ_BIT:
         fix_gt_before_setting_cr_field_bit(jit, XA);
         common_arm64_orr_imm(emit, XA, XA, common_arm64_logical_imm(1, ARM64_GPR_B64));
         break;

      case PPC_CR_GT_BIT:
         common_arm64_orr_imm(
               emit, XA, XA, common_arm64_logical_imm((u64)(1) << 63, ARM64_GPR_B64));
         break;

      case PPC_CR_LT_BIT:
         common_arm64_and_imm(emit, XA, XA,
               common_arm64_logical_imm(~((u64)(1) << PPC_CR_EMU_LT_BIT), ARM64_GPR_B64));
         break;
   }
}

static void set_cr_field_bit(jit_arm64_t *jit, int field, int bit)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   ARM64Reg XA;

   arm64_gpr_bind_cr(gpr, field, true, true);
   XA = arm64_gpr_cr(gpr, field);

   if (bit != PPC_CR_GT_BIT)
      fix_gt_before_setting_cr_field_bit(jit, XA);

   switch (bit)
   {
      case PPC_CR_SO_BIT:
         common_arm64_orr_imm(emit, XA, XA,
               common_arm64_logical_imm((u64)(1) << PPC_CR_EMU_SO_BIT, ARM64_GPR_B64));
         break;

      case PPC_CR_EQ_BIT:
         common_arm64_and_imm(
               emit, XA, XA, common_arm64_logical_imm(UINT64_C(0xFFFFFFFF00000000), ARM64_GPR_B64));
         break;

      case PPC_CR_GT_BIT:
         common_arm64_and_imm(
               emit, XA, XA, common_arm64_logical_imm(~((u64)(1) << 63), ARM64_GPR_B64));
         break;

      case PPC_CR_LT_BIT:
         common_arm64_orr_imm(emit, XA, XA,
               common_arm64_logical_imm((u64)(1) << PPC_CR_EMU_LT_BIT, ARM64_GPR_B64));
         break;
   }

   common_arm64_orr_imm(emit, XA, XA, common_arm64_logical_imm((u64)(1) << 32, ARM64_GPR_B64));
}

arm64_fixup_branch_t jit_arm64_jump_if_cr_field_bit(
      jit_arm64_t *jit, int field, int bit, bool jump_if_set)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   ARM64Reg XA = arm64_gpr_cr(gpr, field);
   ARM64Reg WA = common_arm64_encode_reg_to_32(XA);
   arm64_fixup_branch_t fixup;

   switch (bit)
   {
      case PPC_CR_SO_BIT: /* check bit 59 set */
         return jump_if_set ? common_arm64_tbnz(emit, XA, PPC_CR_EMU_SO_BIT)
                            : common_arm64_tbz(emit, XA, PPC_CR_EMU_SO_BIT);
      case PPC_CR_EQ_BIT: /* check bits 31-0 == 0 */
         return jump_if_set ? common_arm64_cbz(emit, WA) : common_arm64_cbnz(emit, WA);
      case PPC_CR_GT_BIT: /* check val > 0 */
         common_arm64_cmp_imm(emit, XA, 0, false);
         return common_arm64_b_cc(emit, jump_if_set ? CC_GT : CC_LE);
      case PPC_CR_LT_BIT: /* check bit 62 set */
         return jump_if_set ? common_arm64_tbnz(emit, XA, PPC_CR_EMU_LT_BIT)
                            : common_arm64_tbz(emit, XA, PPC_CR_EMU_LT_BIT);
      default:
         JIT_ARM64_REPORT("Invalid CR bit", 0);
         memset(&fixup, 0, sizeof(fixup));
         return fixup;
   }
}

static void update_fp_exception_summary(jit_arm64_t *jit, ARM64Reg fpscr)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   ARM64Reg WA = arm64_rc_get_reg(gpr);

   /* fpscr.VX = (fpscr & FPSCR_VX_ANY) != 0 */
   common_arm64_movi2r(emit, WA, FPSCR_VX_ANY);
   common_arm64_tst(emit, WA, fpscr);
   common_arm64_cset(emit, WA, CC_NEQ);
   common_arm64_bfi(emit, fpscr, WA, common_int_log2(FPSCR_VX), 1);

   /* fpscr.FEX = ((fpscr >> 22) & (fpscr & FPSCR_ANY_E)) != 0 */
   common_arm64_and_imm(emit, WA, fpscr, common_arm64_logical_imm(FPSCR_ANY_E, ARM64_GPR_B32));
   common_arm64_tst_opt(
         emit, WA, fpscr, common_arm64_arith_option_shift(fpscr, ARM64_SHIFT_LSR, 22));
   common_arm64_cset(emit, WA, CC_NEQ);
   common_arm64_bfi(emit, fpscr, WA, common_int_log2(FPSCR_FEX), 1);
   arm64_rc_unlock_reg(gpr, WA);
}

static void update_rounding_mode(jit_arm64_t *jit)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   const u32 gprs_to_save = arm64_rc_caller_saved_used(gpr);
   const u32 fprs_to_save = arm64_rc_caller_saved_used(fpr);

   common_arm64_abi_push_registers(emit, gprs_to_save);
   common_arm64_fp_abi_push_registers(emit, fprs_to_save, ARM64_REG_X8);
   common_arm64_abi_call_function1(emit, (const void *)(&ppc_rounding_mode_updated),
         common_arm64_arg_ptr(jit->base.m_ppc_state));
   common_arm64_fp_abi_pop_registers(emit, fprs_to_save, ARM64_REG_X8);
   common_arm64_abi_pop_registers(emit, gprs_to_save, 0);
}

void jit_arm64_mtmsr(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   bool imm_value;

   JIT_ARM64_DISABLE(bJITSystemRegistersOff);
   JIT_ARM64_FALLBACK_IF(jit->base.jo.fp_exceptions);

   imm_value = arm64_gpr_is_imm(gpr, inst.RS);
   if (imm_value)
      jit_arm64_msr_updated_imm(jit, arm64_gpr_imm(gpr, inst.RS));

   common_arm64_str(
         emit, ARM64_INDEX_UNSIGNED, arm64_gpr_r(gpr, inst.RS), PPC_REG, PPCSTATE_OFF(msr));

   if (!imm_value)
      jit_arm64_msr_updated(jit, arm64_gpr_r(gpr, inst.RS));

   arm64_gpr_flush(gpr, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);
   arm64_fpr_flush(fpr, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);

   jit_arm64_write_exception_exit(jit, js->compilerPC + 4, true, false);
}

void jit_arm64_mfmsr(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   JIT_ARM64_DISABLE(bJITSystemRegistersOff);

   arm64_gpr_bind(gpr, inst.RD, false, true);
   common_arm64_ldr(
         emit, ARM64_INDEX_UNSIGNED, arm64_gpr_r(gpr, inst.RD), PPC_REG, PPCSTATE_OFF(msr));
}

void jit_arm64_mcrf(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   JIT_ARM64_DISABLE(bJITSystemRegistersOff);

   if (inst.CRFS != inst.CRFD)
   {
      arm64_gpr_bind_cr(gpr, inst.CRFD, false, true);
      common_arm64_mov(emit, arm64_gpr_cr(gpr, inst.CRFD), arm64_gpr_cr(gpr, inst.CRFS));
   }
}

void jit_arm64_mcrxr(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   ARM64Reg WA, XA, XB, WB;

   JIT_ARM64_DISABLE(bJITSystemRegistersOff);

   arm64_gpr_bind_cr(gpr, inst.CRFD, false, true);
   WA = arm64_rc_get_reg(gpr);
   XA = common_arm64_encode_reg_to_64(WA);
   XB = arm64_gpr_cr(gpr, inst.CRFD);
   WB = common_arm64_encode_reg_to_32(XB);

   /* Copy XER[0-3] into CR[inst.CRFD] */
   common_arm64_ldrb(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_ca));
   common_arm64_ldrb(emit, ARM64_INDEX_UNSIGNED, WB, PPC_REG, PPCSTATE_OFF(xer_so_ov));

   /* [0 SO OV CA] */
   common_arm64_bfi(emit, WA, WB, 1, 2);
   /* [SO OV CA 0] << 3 */
   common_arm64_lsl(emit, WA, WA, 4);

   common_arm64_movp2r(emit, XB, ppc_cr_table);
   common_arm64_ldr_reg(emit, XB, XB, common_arm64_arith_option(XA, false));

   /* Clear XER[0-3] */
   common_arm64_strh(emit, ARM64_INDEX_UNSIGNED, ARM64_REG_WZR, PPC_REG, PPCSTATE_OFF(xer_ca));
   arm64_rc_unlock_reg(gpr, WA);
}

void jit_arm64_mfsr(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   JIT_ARM64_DISABLE(bJITSystemRegistersOff);

   arm64_gpr_bind(gpr, inst.RD, false, true);
   common_arm64_ldr(
         emit, ARM64_INDEX_UNSIGNED, arm64_gpr_r(gpr, inst.RD), PPC_REG, PPCSTATE_OFF_SR(inst.SR));
}

void jit_arm64_mfsrin(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   u32 b = inst.RB;
   u32 d = inst.RD;
   ARM64Reg RB, RD, index, addr;

   JIT_ARM64_DISABLE(bJITSystemRegistersOff);

   arm64_gpr_bind(gpr, d, d == b, true);

   RB = arm64_gpr_r(gpr, b);
   RD = arm64_gpr_r(gpr, d);
   index = arm64_rc_get_reg(gpr);
   addr = common_arm64_encode_reg_to_64(RD);

   common_arm64_ubfm(emit, index, RB, 28, 31);
   common_arm64_addi2r(emit, addr, PPC_REG, PPCSTATE_OFF_SR(0), addr);
   common_arm64_ldr_reg(
         emit, RD, addr, common_arm64_arith_option(common_arm64_encode_reg_to_64(index), true));
   arm64_rc_unlock_reg(gpr, index);
}

void jit_arm64_twx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   s32 a = inst.RA;
   ARM64Reg WA;
   static const u8 conditions[5] = {CC_HI, CC_LO, CC_EQ, CC_GT, CC_LT};
   arm64_fixup_branch_t fixups[5];
   u32 num_fixups = 0;
   u32 i;
   arm64_fixup_branch_t dont_trap, far_addr;

   JIT_ARM64_DISABLE(bJITSystemRegistersOff);

   WA = arm64_rc_get_reg(gpr);

   if (inst.OPCD == 3)
   {
      /* twi */
      common_arm64_cmpi2r(emit, arm64_gpr_r(gpr, a), (s32)(s16)inst.SIMM_16, WA);
   }
   else
   /* tw */
   {
      common_arm64_cmp(emit, arm64_gpr_r(gpr, a), arm64_gpr_r(gpr, inst.RB));
   }

   for (i = 0; i < 5; i++)
   {
      if (inst.TO & (1U << i))
         fixups[num_fixups++] = common_arm64_b_cc(emit, (CCFlags)conditions[i]);
   }
   dont_trap = common_arm64_b(emit);

   for (i = 0; i < num_fixups; i++)
      common_arm64_set_jump_target(emit, fixups[i]);

   far_addr = common_arm64_b(emit);
   jit_arm64_switch_to_far_code(jit);
   common_arm64_set_jump_target(emit, far_addr);

   arm64_gpr_flush(gpr, ARM64_FLUSH_MAINTAIN_STATE, WA);
   arm64_fpr_flush(fpr, ARM64_FLUSH_MAINTAIN_STATE, ARM64_REG_INVALID_REG);

   common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(Exceptions));
   common_arm64_orr_imm(emit, WA, WA, common_arm64_logical_imm(EXCEPTION_PROGRAM, ARM64_GPR_B32));
   common_arm64_str(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(Exceptions));

   common_arm64_movi2r(emit, WA, PROGRAM_EXCEPTION_TRAP);
   common_arm64_str(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF_SPR(SPR_SRR1));

   jit_arm64_write_exception_exit(jit, js->compilerPC, false, true);

   jit_arm64_switch_to_near_code(jit);

   common_arm64_set_jump_target(emit, dont_trap);

   if (!(jit->base.analyzer.options & PPC_ANALYST_CONDITIONAL_CONTINUE))
   {
      arm64_gpr_flush(gpr, ARM64_FLUSH_FULL, WA);
      arm64_fpr_flush(fpr, ARM64_FLUSH_FULL, ARM64_REG_INVALID_REG);
      jit_arm64_write_exit(jit, js->compilerPC + 4, false, 0, ARM64_REG_INVALID_REG);
   }
   arm64_rc_unlock_reg(gpr, WA);
}

void jit_arm64_mfspr(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   u32 iIndex = (inst.SPRU << 5) | (inst.SPRL & 0x1F);
   int d = inst.RD;

   JIT_ARM64_DISABLE(bJITSystemRegistersOff);

   switch (iIndex)
   {
      case SPR_TL:
      case SPR_TU:
      {
         ARM64Reg Wg = arm64_rc_get_reg(gpr);
         ARM64Reg Xg = common_arm64_encode_reg_to_64(Wg);

         ARM64Reg Wresult = arm64_rc_get_reg(gpr);
         ARM64Reg Xresult = common_arm64_encode_reg_to_64(Wresult);

         ARM64Reg WA = arm64_rc_get_reg(gpr);
         ARM64Reg WB = arm64_rc_get_reg(gpr);
         ARM64Reg XA = common_arm64_encode_reg_to_64(WA);
         ARM64Reg XB = common_arm64_encode_reg_to_64(WB);

         ARM64Reg VC = arm64_rc_get_reg(fpr);
         ARM64Reg VD = arm64_rc_get_reg(fpr);
         ARM64Reg SC = common_arm64_encode_reg_to_single(VC);
         ARM64Reg SD = common_arm64_encode_reg_to_single(VD);

         /* An inline implementation of CoreTiming::GetFakeTimeBase, since in timer-heavy games the
          * cost of calling out to C for this is actually significant. */

         common_arm64_movp2r(emit, Xg, &core_system_timing(jit->base.m_system)->globals);

         common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(downcount));
         common_arm64_fp_scvtf(emit, SC, WA);
         common_arm64_fp_ldr(emit, 32, ARM64_INDEX_UNSIGNED, SD, Xg,
               offsetof(ct_globals_t, last_OC_factor_inverted));
         common_arm64_fp_fmul(emit, SC, SC, SD);
         common_arm64_fp_fcvts(emit, Xresult, SC, ARM64_ROUND_Z);

         common_arm64_ldp(
               emit, ARM64_INDEX_SIGNED, XA, XB, Xg, offsetof(ct_globals_t, global_timer));
         common_arm64_sxtw(emit, XB, WB);
         common_arm64_sub(emit, Xresult, XB, Xresult);
         common_arm64_add(emit, Xresult, Xresult, XA);

         /* It might seem convenient to correct the timer for the block position here for even more
          * accurate timing, but as of currently, this can break games. If we end up reading a time
          * *after* the time at which an interrupt was supposed to occur, e.g. because we're 100
          * cycles into a block with only 50 downcount remaining, some games don't function
          * correctly, such as Karaoke Party Revolution, which won't get past the loading screen. */

         common_arm64_ldp(
               emit, ARM64_INDEX_SIGNED, XA, XB, Xg, offsetof(ct_globals_t, fake_TB_start_value));
         common_arm64_sub(emit, Xresult, Xresult, XB);

         /* a / 12 = (a * 0xAAAAAAAAAAAAAAAB) >> 67 */
         common_arm64_orr_imm(emit, XB, ARM64_REG_ZR,
               common_arm64_logical_imm(UINT64_C(0xAAAAAAAAAAAAAAAA), ARM64_GPR_B64));
         common_arm64_add_imm(emit, XB, XB, 1, false);
         common_arm64_umulh(emit, Xresult, Xresult, XB);

         common_arm64_add_opt(emit, Xresult, XA, Xresult,
               common_arm64_arith_option_shift(Xresult, ARM64_SHIFT_LSR, 3));
         common_arm64_str(emit, ARM64_INDEX_UNSIGNED, Xresult, PPC_REG, PPCSTATE_OFF_SPR(SPR_TL));

         if (jit_base_can_merge_next_instructions(&jit->base, 1))
         {
            const UGeckoInstruction next = js->op[1].inst;
            /* Two calls of TU/TL next to each other are extremely common in typical usage, so
             * merge them if we can. */
            u32 nextIndex = (next.SPRU << 5) | (next.SPRL & 0x1F);
            /* Be careful; the actual opcode is for mftb (371), not mfspr (339) */
            int n = next.RD;

            if (next.OPCD == 31 && next.SUBOP10 == 371
                  && (nextIndex == SPR_TU || nextIndex == SPR_TL) && n != d)
            {
               js->downcountAmount++;
               js->skipInstructions = 1;
               arm64_gpr_bind(gpr, d, false, true);
               arm64_gpr_bind(gpr, n, false, true);
               if (iIndex == SPR_TL)
                  common_arm64_mov(emit, arm64_gpr_r(gpr, d), Wresult);
               else
                  common_arm64_lsr(
                        emit, common_arm64_encode_reg_to_64(arm64_gpr_r(gpr, d)), Xresult, 32);

               if (nextIndex == SPR_TL)
                  common_arm64_mov(emit, arm64_gpr_r(gpr, n), Wresult);
               else
                  common_arm64_lsr(
                        emit, common_arm64_encode_reg_to_64(arm64_gpr_r(gpr, n)), Xresult, 32);

               arm64_rc_unlock_reg(gpr, Wg);
               arm64_rc_unlock_reg(gpr, Wresult);
               arm64_rc_unlock_reg(gpr, WA);
               arm64_rc_unlock_reg(gpr, WB);
               arm64_rc_unlock_reg(fpr, VC);
               arm64_rc_unlock_reg(fpr, VD);
               break;
            }
         }
         arm64_gpr_bind(gpr, d, false, true);
         if (iIndex == SPR_TU)
            common_arm64_lsr(emit, common_arm64_encode_reg_to_64(arm64_gpr_r(gpr, d)), Xresult, 32);
         else
            common_arm64_mov(emit, arm64_gpr_r(gpr, d), Wresult);
         arm64_rc_unlock_reg(gpr, Wg);
         arm64_rc_unlock_reg(gpr, Wresult);
         arm64_rc_unlock_reg(gpr, WA);
         arm64_rc_unlock_reg(gpr, WB);
         arm64_rc_unlock_reg(fpr, VC);
         arm64_rc_unlock_reg(fpr, VD);
      }
      break;
      case SPR_XER:
      {
         ARM64Reg RD, WA;

         arm64_gpr_bind(gpr, d, false, true);
         RD = arm64_gpr_r(gpr, d);
         WA = arm64_rc_get_reg(gpr);
         common_arm64_ldrh(emit, ARM64_INDEX_UNSIGNED, RD, PPC_REG, PPCSTATE_OFF(xer_stringctrl));
         common_arm64_ldrb(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_ca));
         common_arm64_orr_opt(emit, RD, RD, WA,
               common_arm64_arith_option_shift(WA, ARM64_SHIFT_LSL, XER_CA_SHIFT));
         common_arm64_ldrb(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_so_ov));
         common_arm64_orr_opt(emit, RD, RD, WA,
               common_arm64_arith_option_shift(WA, ARM64_SHIFT_LSL, XER_OV_SHIFT));
         arm64_rc_unlock_reg(gpr, WA);
      }
      break;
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
         JIT_ARM64_FALLBACK_IF(true);
      default:
         arm64_gpr_bind(gpr, d, false, true);
         common_arm64_ldr(
               emit, ARM64_INDEX_UNSIGNED, arm64_gpr_r(gpr, d), PPC_REG, PPCSTATE_OFF_SPR(iIndex));
         break;
   }
}

void jit_arm64_mftb(jit_arm64_t *jit, UGeckoInstruction inst)
{
   JIT_ARM64_DISABLE(bJITSystemRegistersOff);
   jit_arm64_mfspr(jit, inst);
}

void jit_arm64_mtspr(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   u32 iIndex = (inst.SPRU << 5) | (inst.SPRL & 0x1F);
   ARM64Reg RS;

   JIT_ARM64_DISABLE(bJITSystemRegistersOff);

   switch (iIndex)
   {
      case SPR_DMAU:

      case SPR_SPRG0:
      case SPR_SPRG1:
      case SPR_SPRG2:
      case SPR_SPRG3:

      case SPR_SRR0:
      case SPR_SRR1: /* These are safe to do the easy way, see the bottom of this function. */
         break;

      case SPR_LR:
      case SPR_CTR:
      case SPR_GQR0:
      case SPR_GQR0 + 1:
      case SPR_GQR0 + 2:
      case SPR_GQR0 + 3:
      case SPR_GQR0 + 4:
      case SPR_GQR0 + 5:
      case SPR_GQR0 + 6:
      case SPR_GQR0 + 7: /* These are safe to do the easy way, see the bottom of this function. */
         break;
      case SPR_XER:
      {
         ARM64Reg RD = arm64_gpr_r(gpr, inst.RD);
         ARM64Reg WA = arm64_rc_get_reg(gpr);

         common_arm64_and_imm(emit, WA, RD, common_arm64_logical_imm(0xFFFFFF7F, ARM64_GPR_B32));
         common_arm64_strh(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_stringctrl));
         common_arm64_ubfm(emit, WA, RD, XER_CA_SHIFT, XER_CA_SHIFT + 1);
         common_arm64_strb(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_ca));
         common_arm64_ubfm(emit, WA, RD, XER_OV_SHIFT, 31); /* Same as WA = RD >> XER_OV_SHIFT */
         common_arm64_strb(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_so_ov));
         arm64_rc_unlock_reg(gpr, WA);
      }
      break;
      default:
         JIT_ARM64_FALLBACK_IF(true);
   }

   /* OK, this is easy. */
   RS = arm64_gpr_is_imm_value(gpr, inst.RD, 0) ? ARM64_REG_WZR : arm64_gpr_r(gpr, inst.RD);
   common_arm64_str(emit, ARM64_INDEX_UNSIGNED, RS, PPC_REG, PPCSTATE_OFF_SPR(iIndex));
}

void jit_arm64_crxxx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   const u32 crbd_bit = 3 - (inst.CRBD & 3);
   bool negate_result;
   bool bits_1_to_31_are_set = false;
   ARM64Reg WA, XA;

   JIT_ARM64_DISABLE(bJITSystemRegistersOff);

   if (inst.CRBA == inst.CRBB)
   {
      switch (inst.SUBOP10)
      {
         /* crclr */
         case 129: /* crandc: A && ~B => 0 */
         case 193: /* crxor:  A ^ B   => 0 */
            {
               clear_cr_field_bit(jit, inst.CRBD >> 2, 3 - (inst.CRBD & 3));
               return;
            }
         /* crset */
         case 289: /* creqv: ~(A ^ B) => 1 */
         case 417: /* crorc: A || ~B  => 1 */
            {
               set_cr_field_bit(jit, inst.CRBD >> 2, 3 - (inst.CRBD & 3));
               return;
            }
         case 257: /* crand: A && B => A */
         case 449: /* cror:  A || B => A */
            {
               ARM64Reg WC = arm64_rc_get_reg(gpr);
               ARM64Reg XC = common_arm64_encode_reg_to_64(WC);

               get_cr_field_bit(jit, inst.CRBA >> 2, 3 - (inst.CRBA & 3), XC);
               write_cr_field_bit(jit, inst.CRBD >> 2, 3 - (inst.CRBD & 3), XC, false, false);
               arm64_rc_unlock_reg(gpr, WC);
               return;
            }
         case 33: /* crnor:  ~(A || B) => ~A */
         case 225: /* crnand: ~(A && B) => ~A */
            {
               ARM64Reg WC = arm64_rc_get_reg(gpr);
               ARM64Reg XC = common_arm64_encode_reg_to_64(WC);

               get_cr_field_bit(jit, inst.CRBA >> 2, 3 - (inst.CRBA & 3), XC);
               write_cr_field_bit(jit, inst.CRBD >> 2, 3 - (inst.CRBD & 3), XC, true, false);
               arm64_rc_unlock_reg(gpr, WC);
               return;
            }
      }
   }

   /* crnor, crnand and sometimes creqv */
   negate_result = inst.SUBOP10 == 33 || inst.SUBOP10 == 225
         || (inst.SUBOP10 == 289 && (crbd_bit == PPC_CR_EQ_BIT || crbd_bit == PPC_CR_GT_BIT));

   WA = arm64_rc_get_reg(gpr);
   XA = common_arm64_encode_reg_to_64(WA);
   {
      ARM64Reg WB = arm64_rc_get_reg(gpr);
      ARM64Reg XB = common_arm64_encode_reg_to_64(WB);

      get_cr_field_bit(jit, inst.CRBA >> 2, 3 - (inst.CRBA & 3), XA);
      get_cr_field_bit(jit, inst.CRBB >> 2, 3 - (inst.CRBB & 3), XB);

      /* Compute combined bit */
      switch (inst.SUBOP10)
      {
         case 225: /* crnand: ~(A && B) */
         case 257: /* crand:  A && B */
            common_arm64_and(emit, XA, XA, XB);
            break;

         case 129: /* crandc: A && ~B */
            common_arm64_bic(emit, XA, XA, XB);
            break;

         case 193: /* crxor: A ^ B */
            common_arm64_eor(emit, XA, XA, XB);
            break;

         case 289: /* creqv: ~(A ^ B) = A ^ ~B */
            /* Both of these two implementations are equally correct, but which one is more
             * efficient depends on which bit we're going to set in CRBD */
            if (negate_result)
            {
               common_arm64_eor(emit, XA, XA, XB);
            }
            else
            {
               common_arm64_eon(emit, WA, WA, WB);
               bits_1_to_31_are_set = true;
            }
            break;

         case 33: /* crnor: ~(A || B) */
         case 449: /* cror:  A || B */
            common_arm64_orr(emit, XA, XA, XB);
            break;

         case 417: /* crorc: A || ~B */
            common_arm64_orn(emit, WA, WA, WB);
            bits_1_to_31_are_set = true;
            break;
      }
      arm64_rc_unlock_reg(gpr, WB);
   }

   /* Store result bit in CRBD */
   write_cr_field_bit(
         jit, inst.CRBD >> 2, 3 - (inst.CRBD & 3), XA, negate_result, bits_1_to_31_are_set);
   arm64_rc_unlock_reg(gpr, WA);
}

void jit_arm64_mfcr(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   jit_state_t *js = &jit->base.js;
   arm64_reg_cache_t *gpr = &jit->gpr;
   ARM64Reg WA, WB, WC, XA, XB, XC;
   int i;

   JIT_ARM64_DISABLE(bJITSystemRegistersOff);

   arm64_gpr_bind(gpr, inst.RD, false, true);
   WA = arm64_gpr_r(gpr, inst.RD);
   WB = arm64_rc_get_reg(gpr);
   WC = arm64_rc_get_reg(gpr);
   XA = common_arm64_encode_reg_to_64(WA);
   XB = common_arm64_encode_reg_to_64(WB);
   XC = common_arm64_encode_reg_to_64(WC);

   for (i = 0; i < 8; i++)
   {
      ARM64Reg CR = arm64_gpr_cr(gpr, i);
      ARM64Reg WCR = common_arm64_encode_reg_to_32(CR);

      /* SO and LT */
      if (i == 0)
      {
         common_arm64_movi2r(emit, XB, PPC_CR_SO | PPC_CR_LT);
         common_arm64_and_opt(emit, XA, XB, CR,
               common_arm64_arith_option_shift(CR, ARM64_SHIFT_LSR, PPC_CR_EMU_SO_BIT));
      }
      else
      {
         common_arm64_and_opt(emit, XC, XB, CR,
               common_arm64_arith_option_shift(CR, ARM64_SHIFT_LSR, PPC_CR_EMU_SO_BIT));
         common_arm64_orr_opt(
               emit, XA, XC, XA, common_arm64_arith_option_shift(XA, ARM64_SHIFT_LSL, 4));
      }

      /* EQ */
      common_arm64_orr_imm(
            emit, WC, WA, common_arm64_logical_imm(1 << PPC_CR_EQ_BIT, ARM64_GPR_B32));
      common_arm64_cmp(emit, WCR, ARM64_REG_WZR);
      common_arm64_csel(emit, WA, WC, WA, CC_EQ);

      /* GT */
      common_arm64_orr_imm(
            emit, WC, WA, common_arm64_logical_imm(1 << PPC_CR_GT_BIT, ARM64_GPR_B32));
      common_arm64_cmp(emit, CR, ARM64_REG_ZR);
      common_arm64_csel(emit, WA, WC, WA, CC_GT);

      /* To reduce register pressure, flush registers that would be flushed after this instruction
       * anyway. */
      if (js->op->crDiscardable & COMMON_BIT(i))
         arm64_gpr_discard_crs(gpr, COMMON_BIT(i));
      else if (!((js->op->crWillBeRead | js->op->crWillBeWritten) & COMMON_BIT(i)))
         arm64_gpr_flush_crs(gpr, COMMON_BIT(i), ARM64_FLUSH_FULL, WC);
   }
   arm64_rc_unlock_reg(gpr, WB);
   arm64_rc_unlock_reg(gpr, WC);
}

void jit_arm64_mtcrf(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   u32 crm = inst.CRM;

   JIT_ARM64_DISABLE(bJITSystemRegistersOff);

   if (crm != 0)
   {
      ARM64Reg RS = arm64_gpr_r(gpr, inst.RS);
      ARM64Reg WB = arm64_rc_get_reg(gpr);
      ARM64Reg XB = common_arm64_encode_reg_to_64(WB);
      int i;

      common_arm64_movp2r(emit, XB, ppc_cr_table);
      for (i = 0; i < 8; ++i)
      {
         if ((crm & (0x80 >> i)) != 0)
         {
            ARM64Reg CR, WCR;

            arm64_gpr_bind_cr(gpr, i, false, true);
            CR = arm64_gpr_cr(gpr, i);
            WCR = common_arm64_encode_reg_to_32(CR);

            if (i != 7)
               common_arm64_lsr(emit, WCR, RS, 28 - i * 4);
            if (i != 0)
            {
               if (i != 7)
                  common_arm64_ubfx(emit, WCR, WCR, 0, 4);
               else
                  common_arm64_ubfx(emit, WCR, RS, 0, 4);
            }

            common_arm64_ldr_reg(emit, CR, XB, common_arm64_arith_option(CR, true));
         }
      }
      arm64_rc_unlock_reg(gpr, WB);
   }
}

void jit_arm64_mcrfs(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   u8 shift = 4 * (7 - inst.CRFS);
   u32 mask = 0xF << shift;
   u32 field = inst.CRFD;
   ARM64Reg CR, WA, WCR, XA;

   JIT_ARM64_DISABLE(bJITSystemRegistersOff);

   /* Only clear exception bits (but not FEX/VX). */
   mask &= FPSCR_FX | FPSCR_ANY_X;

   arm64_gpr_bind_cr(gpr, field, false, true);
   CR = arm64_gpr_cr(gpr, field);
   WA = arm64_rc_get_reg(gpr);
   WCR = common_arm64_encode_reg_to_32(CR);
   XA = common_arm64_encode_reg_to_64(WA);

   common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(fpscr));
   common_arm64_ubfx(emit, WCR, WA, shift, 4);

   if (mask != 0)
   {
      /* The bits of a field are not always next to each other: a mask that no immediate can be */
      const arm64_logical_imm_t imm = common_arm64_logical_imm(~mask, ARM64_GPR_B32);

      if (imm.valid)
      {
         common_arm64_and_imm(emit, WA, WA, imm);
      }
      else
      {
         ARM64Reg WB = arm64_rc_get_reg(gpr);

         common_arm64_movi2r(emit, WB, mask);
         common_arm64_bic(emit, WA, WA, WB);
         arm64_rc_unlock_reg(gpr, WB);
      }

      update_fp_exception_summary(jit, WA);
      common_arm64_str(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(fpscr));
   }

   common_arm64_movp2r(emit, XA, ppc_cr_table);
   common_arm64_ldr_reg(emit, CR, XA, common_arm64_arith_option(CR, true));
   arm64_rc_unlock_reg(gpr, WA);
}

void jit_arm64_mffsx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   ARM64Reg WA, XA, VD;

   JIT_ARM64_DISABLE(bJITSystemRegistersOff);
   JIT_ARM64_FALLBACK_IF(inst.Rc);

   WA = arm64_rc_get_reg(gpr);
   XA = common_arm64_encode_reg_to_64(WA);

   common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(fpscr));

   VD = arm64_fpr_rw(fpr, inst.FD, ARM64_FPR_LOWER_PAIR, true);

   common_arm64_orr_imm(
         emit, XA, XA, common_arm64_logical_imm(UINT64_C(0xFFF8000000000000), ARM64_GPR_B64));
   common_arm64_fp_fmov(emit, common_arm64_encode_reg_to_double(VD), XA, false);
   arm64_rc_unlock_reg(gpr, WA);
}

void jit_arm64_mtfsb0x(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   const u32 mask = 0x80000000 >> inst.CRBD;
   const u32 inverted_mask = ~mask;

   JIT_ARM64_DISABLE(bJITSystemRegistersOff);
   JIT_ARM64_FALLBACK_IF(inst.Rc);

   if (mask == FPSCR_FEX || mask == FPSCR_VX)
      return;

   {
      ARM64Reg WA = arm64_rc_get_reg(gpr);

      common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(fpscr));

      common_arm64_and_imm(emit, WA, WA, common_arm64_logical_imm(inverted_mask, ARM64_GPR_B32));

      if ((mask & (FPSCR_ANY_X | FPSCR_ANY_E)) != 0)
         update_fp_exception_summary(jit, WA);
      common_arm64_str(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(fpscr));
      arm64_rc_unlock_reg(gpr, WA);
   }

   if (inst.CRBD >= 29)
      update_rounding_mode(jit);
}

void jit_arm64_mtfsb1x(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   const u32 mask = 0x80000000 >> inst.CRBD;

   JIT_ARM64_DISABLE(bJITSystemRegistersOff);
   JIT_ARM64_FALLBACK_IF(inst.Rc);
   JIT_ARM64_FALLBACK_IF(jit->base.jo.fp_exceptions);

   if (mask == FPSCR_FEX || mask == FPSCR_VX)
      return;

   {
      ARM64Reg WA = arm64_rc_get_reg(gpr);

      common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(fpscr));

      if ((mask & FPSCR_ANY_X) != 0)
      {
         ARM64Reg WB = arm64_rc_get_reg(gpr);

         common_arm64_tst_imm(emit, WA, common_arm64_logical_imm(mask, ARM64_GPR_B32));
         common_arm64_orr_imm(emit, WB, WA, common_arm64_logical_imm(1 << 31, ARM64_GPR_B32));
         common_arm64_csel(emit, WA, WA, WB, CC_NEQ);
         arm64_rc_unlock_reg(gpr, WB);
      }
      common_arm64_orr_imm(emit, WA, WA, common_arm64_logical_imm(mask, ARM64_GPR_B32));

      if ((mask & (FPSCR_ANY_X | FPSCR_ANY_E)) != 0)
         update_fp_exception_summary(jit, WA);
      common_arm64_str(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(fpscr));
      arm64_rc_unlock_reg(gpr, WA);
   }

   if (inst.CRBD >= 29)
      update_rounding_mode(jit);
}

void jit_arm64_mtfsfix(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   u8 imm = (inst.hex >> (31 - 19)) & 0xF;
   u8 shift = 28 - 4 * inst.CRFD;
   u32 mask = 0xF << shift;

   JIT_ARM64_DISABLE(bJITSystemRegistersOff);
   JIT_ARM64_FALLBACK_IF(inst.Rc);
   JIT_ARM64_FALLBACK_IF(jit->base.jo.fp_exceptions);

   {
      ARM64Reg WA = arm64_rc_get_reg(gpr);

      common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(fpscr));

      if (imm == 0xF)
      {
         common_arm64_orr_imm(emit, WA, WA, common_arm64_logical_imm(mask, ARM64_GPR_B32));
      }
      else if (imm == 0x0)
      {
         const u32 inverted_mask = ~mask;

         common_arm64_and_imm(emit, WA, WA, common_arm64_logical_imm(inverted_mask, ARM64_GPR_B32));
      }
      else
      {
         ARM64Reg WB = arm64_rc_get_reg(gpr);

         common_arm64_movz(emit, WB, imm, ARM64_SHIFT_AMOUNT_0);
         common_arm64_bfi(emit, WA, WB, shift, 4);
         arm64_rc_unlock_reg(gpr, WB);
      }

      if ((mask & (FPSCR_FEX | FPSCR_VX | FPSCR_ANY_X | FPSCR_ANY_E)) != 0)
         update_fp_exception_summary(jit, WA);
      common_arm64_str(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(fpscr));
      arm64_rc_unlock_reg(gpr, WA);
   }

   /* Field 7 contains NI and RN. */
   if (inst.CRFD == 7)
      update_rounding_mode(jit);
}

void jit_arm64_mtfsfx(jit_arm64_t *jit, UGeckoInstruction inst)
{
   arm64_emitter_t *emit = &jit->code.emit;
   arm64_reg_cache_t *gpr = &jit->gpr;
   arm64_reg_cache_t *fpr = &jit->fpr;
   u32 mask = 0;
   int i;

   JIT_ARM64_DISABLE(bJITSystemRegistersOff);
   JIT_ARM64_FALLBACK_IF(inst.Rc);
   JIT_ARM64_FALLBACK_IF(jit->base.jo.fp_exceptions);

   for (i = 0; i < 8; i++)
   {
      if (inst.FM & (1 << i))
         mask |= 0xFU << (4 * i);
   }

   if (mask == 0xFFFFFFFF)
   {
      ARM64Reg VB = arm64_fpr_r(fpr, inst.FB, ARM64_FPR_LOWER_PAIR);
      ARM64Reg WA = arm64_rc_get_reg(gpr);

      common_arm64_fp_fmov(emit, WA, common_arm64_encode_reg_to_single(VB), false);

      update_fp_exception_summary(jit, WA);
      common_arm64_str(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(fpscr));
      arm64_rc_unlock_reg(gpr, WA);
   }
   else if (mask != 0)
   {
      ARM64Reg VB = arm64_fpr_r(fpr, inst.FB, ARM64_FPR_LOWER_PAIR);
      ARM64Reg WA = arm64_rc_get_reg(gpr);

      {
         const arm64_logical_imm_t imm = common_arm64_logical_imm(mask, ARM64_GPR_B32);
         ARM64Reg WB = arm64_rc_get_reg(gpr);

         common_arm64_ldr(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(fpscr));
         common_arm64_fp_fmov(emit, WB, common_arm64_encode_reg_to_single(VB), false);

         if (imm.valid)
         {
            const u32 inverted_mask = ~mask;

            common_arm64_and_imm(
                  emit, WA, WA, common_arm64_logical_imm(inverted_mask, ARM64_GPR_B32));
            common_arm64_and_imm(emit, WB, WB, imm);
         }
         else
         {
            ARM64Reg WC = arm64_rc_get_reg(gpr);

            common_arm64_movi2r(emit, WC, mask);
            common_arm64_bic(emit, WA, WA, WC);
            common_arm64_and(emit, WB, WB, WC);
            arm64_rc_unlock_reg(gpr, WC);
         }
         common_arm64_orr(emit, WA, WA, WB);
         arm64_rc_unlock_reg(gpr, WB);
      }

      if ((mask & (FPSCR_FEX | FPSCR_VX | FPSCR_ANY_X | FPSCR_ANY_E)) != 0)
         update_fp_exception_summary(jit, WA);
      common_arm64_str(emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(fpscr));
      arm64_rc_unlock_reg(gpr, WA);
   }

   if (inst.FM & 1)
      update_rounding_mode(jit);
}
