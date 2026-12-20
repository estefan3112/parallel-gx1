// Copyright 2014 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/JitArm64/Jit.h"

#include "Common/Arm64Emitter.h"
#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/MathUtil.h"
#include "Common/SmallVector.h"

#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/PowerPC/Interpreter/ExceptionUtils.h"
#include "Core/PowerPC/PPCTables.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"


void JitArm64::GetCRFieldBit(int field, int bit, ARM64Reg out)
{
  ARM64Reg CR = gpr.CR(field);
  ARM64Reg WCR = common_arm64_encode_reg_to_32(CR);

  switch (bit)
  {
  case PowerPC::CR_SO_BIT:  // check bit 59 set
    common_arm64_ubfx(&m_code.emit, out, CR, PowerPC::CR_EMU_SO_BIT, 1);
    break;

  case PowerPC::CR_EQ_BIT:  // check bits 31-0 == 0
    common_arm64_cmp(&m_code.emit, WCR, ARM64_REG_WZR);
    common_arm64_cset(&m_code.emit, out, CC_EQ);
    break;

  case PowerPC::CR_GT_BIT:  // check val > 0
    common_arm64_cmp(&m_code.emit, CR, ARM64_REG_ZR);
    common_arm64_cset(&m_code.emit, out, CC_GT);
    break;

  case PowerPC::CR_LT_BIT:  // check bit 62 set
    common_arm64_ubfx(&m_code.emit, out, CR, PowerPC::CR_EMU_LT_BIT, 1);
    break;

  default:
    ASSERT_MSG(DYNA_REC, false, "Invalid CR bit");
  }
}

void JitArm64::SetCRFieldBit(int field, int bit, ARM64Reg in, bool negate,
                             bool bits_1_to_31_are_set)
{
  gpr.BindCRToRegister(field, true);
  ARM64Reg CR = gpr.CR(field);

  if (bit != PowerPC::CR_GT_BIT)
    FixGTBeforeSettingCRFieldBit(CR);

  switch (bit)
  {
  case PowerPC::CR_SO_BIT:  // set bit 59 to input
    common_arm64_bfi(&m_code.emit, CR, in, PowerPC::CR_EMU_SO_BIT, 1);
    if (negate)
      common_arm64_eor_imm(&m_code.emit, CR, CR,
                           common_arm64_logical_imm(1ULL << PowerPC::CR_EMU_SO_BIT, ARM64_GPR_B64));
    break;

  case PowerPC::CR_EQ_BIT:  // clear low 32 bits, set bit 0 to !input
    common_arm64_and_imm(&m_code.emit, CR, CR,
                         common_arm64_logical_imm(0xFFFF'FFFF'0000'0000, ARM64_GPR_B64));
    common_arm64_orr(&m_code.emit, CR, CR, in);
    if (!negate)
      common_arm64_eor_imm(
          &m_code.emit, CR, CR,
          common_arm64_logical_imm(bits_1_to_31_are_set ? 0xFFFF'FFFFULL : 1ULL, ARM64_GPR_B64));
    else if (bits_1_to_31_are_set)
      common_arm64_and_imm(&m_code.emit, CR, CR,
                           common_arm64_logical_imm(0xFFFF'FFFF'0000'0001ULL, ARM64_GPR_B64));
    break;

  case PowerPC::CR_GT_BIT:  // set bit 63 to !input
    common_arm64_bfi(&m_code.emit, CR, in, 63, 1);
    if (!negate)
      common_arm64_eor_imm(&m_code.emit, CR, CR,
                           common_arm64_logical_imm(1ULL << 63, ARM64_GPR_B64));
    break;

  case PowerPC::CR_LT_BIT:  // set bit 62 to input
    common_arm64_bfi(&m_code.emit, CR, in, PowerPC::CR_EMU_LT_BIT, 1);
    if (negate)
      common_arm64_eor_imm(&m_code.emit, CR, CR,
                           common_arm64_logical_imm(1ULL << PowerPC::CR_EMU_LT_BIT, ARM64_GPR_B64));
    break;
  }

  common_arm64_orr_imm(&m_code.emit, CR, CR, common_arm64_logical_imm(1ULL << 32, ARM64_GPR_B64));
}

void JitArm64::ClearCRFieldBit(int field, int bit)
{
  gpr.BindCRToRegister(field, true);
  ARM64Reg XA = gpr.CR(field);

  switch (bit)
  {
  case PowerPC::CR_SO_BIT:
    common_arm64_and_imm(
        &m_code.emit, XA, XA,
        common_arm64_logical_imm(~(u64(1) << PowerPC::CR_EMU_SO_BIT), ARM64_GPR_B64));
    break;

  case PowerPC::CR_EQ_BIT:
    FixGTBeforeSettingCRFieldBit(XA);
    common_arm64_orr_imm(&m_code.emit, XA, XA, common_arm64_logical_imm(1, ARM64_GPR_B64));
    break;

  case PowerPC::CR_GT_BIT:
    common_arm64_orr_imm(&m_code.emit, XA, XA,
                         common_arm64_logical_imm(u64(1) << 63, ARM64_GPR_B64));
    break;

  case PowerPC::CR_LT_BIT:
    common_arm64_and_imm(
        &m_code.emit, XA, XA,
        common_arm64_logical_imm(~(u64(1) << PowerPC::CR_EMU_LT_BIT), ARM64_GPR_B64));
    break;
  }
}

void JitArm64::SetCRFieldBit(int field, int bit)
{
  gpr.BindCRToRegister(field, true);
  ARM64Reg XA = gpr.CR(field);

  if (bit != PowerPC::CR_GT_BIT)
    FixGTBeforeSettingCRFieldBit(XA);

  switch (bit)
  {
  case PowerPC::CR_SO_BIT:
    common_arm64_orr_imm(&m_code.emit, XA, XA,
                         common_arm64_logical_imm(u64(1) << PowerPC::CR_EMU_SO_BIT, ARM64_GPR_B64));
    break;

  case PowerPC::CR_EQ_BIT:
    common_arm64_and_imm(&m_code.emit, XA, XA,
                         common_arm64_logical_imm(0xFFFF'FFFF'0000'0000, ARM64_GPR_B64));
    break;

  case PowerPC::CR_GT_BIT:
    common_arm64_and_imm(&m_code.emit, XA, XA,
                         common_arm64_logical_imm(~(u64(1) << 63), ARM64_GPR_B64));
    break;

  case PowerPC::CR_LT_BIT:
    common_arm64_orr_imm(&m_code.emit, XA, XA,
                         common_arm64_logical_imm(u64(1) << PowerPC::CR_EMU_LT_BIT, ARM64_GPR_B64));
    break;
  }

  common_arm64_orr_imm(&m_code.emit, XA, XA, common_arm64_logical_imm(u64(1) << 32, ARM64_GPR_B64));
}

void JitArm64::FixGTBeforeSettingCRFieldBit(ARM64Reg reg)
{
  // GT is considered unset if the internal representation is <= 0, or in other words,
  // if the internal representation either has bit 63 set or has all bits set to zero.
  // If all bits are zero and we set some bit that's unrelated to GT, we need to set bit 63 so GT
  // doesn't accidentally become considered set. Gross but necessary; this can break actual games.
  auto WA = gpr.GetScopedReg();
  ARM64Reg XA = common_arm64_encode_reg_to_64(WA);
  common_arm64_movi2r(&m_code.emit, XA, 1ULL << 63);
  common_arm64_cmp(&m_code.emit, reg, ARM64_REG_ZR);
  common_arm64_csel(&m_code.emit, reg, reg, XA, CC_NEQ);
}

arm64_fixup_branch_t JitArm64::JumpIfCRFieldBit(int field, int bit, bool jump_if_set)
{
  ARM64Reg XA = gpr.CR(field);
  ARM64Reg WA = common_arm64_encode_reg_to_32(XA);

  switch (bit)
  {
  case PowerPC::CR_SO_BIT:  // check bit 59 set
    return jump_if_set ? common_arm64_tbnz(&m_code.emit, XA, PowerPC::CR_EMU_SO_BIT) :
                         common_arm64_tbz(&m_code.emit, XA, PowerPC::CR_EMU_SO_BIT);
  case PowerPC::CR_EQ_BIT:  // check bits 31-0 == 0
    return jump_if_set ? common_arm64_cbz(&m_code.emit, WA) : common_arm64_cbnz(&m_code.emit, WA);
  case PowerPC::CR_GT_BIT:  // check val > 0
    common_arm64_cmp_imm(&m_code.emit, XA, 0, false);
    return common_arm64_b_cc(&m_code.emit, jump_if_set ? CC_GT : CC_LE);
  case PowerPC::CR_LT_BIT:  // check bit 62 set
    return jump_if_set ? common_arm64_tbnz(&m_code.emit, XA, PowerPC::CR_EMU_LT_BIT) :
                         common_arm64_tbz(&m_code.emit, XA, PowerPC::CR_EMU_LT_BIT);
  default:
    ASSERT_MSG(DYNA_REC, false, "Invalid CR bit");
    return {};
  }
}

void JitArm64::UpdateFPExceptionSummary(ARM64Reg fpscr)
{
  auto WA = gpr.GetScopedReg();

  // fpscr.VX = (fpscr & FPSCR_VX_ANY) != 0
  common_arm64_movi2r(&m_code.emit, WA, FPSCR_VX_ANY);
  common_arm64_tst(&m_code.emit, WA, fpscr);
  common_arm64_cset(&m_code.emit, WA, CCFlags::CC_NEQ);
  common_arm64_bfi(&m_code.emit, fpscr, WA, MathUtil::IntLog2(FPSCR_VX), 1);

  // fpscr.FEX = ((fpscr >> 22) & (fpscr & FPSCR_ANY_E)) != 0
  common_arm64_and_imm(&m_code.emit, WA, fpscr,
                       common_arm64_logical_imm(FPSCR_ANY_E, ARM64_GPR_B32));
  common_arm64_tst_opt(&m_code.emit, WA, fpscr,
                       common_arm64_arith_option_shift(fpscr, ARM64_SHIFT_LSR, 22));
  common_arm64_cset(&m_code.emit, WA, CCFlags::CC_NEQ);
  common_arm64_bfi(&m_code.emit, fpscr, WA, MathUtil::IntLog2(FPSCR_FEX), 1);
}

void JitArm64::UpdateRoundingMode()
{
  const BitSet32 gprs_to_save = gpr.GetCallerSavedUsed();
  const BitSet32 fprs_to_save = fpr.GetCallerSavedUsed();

  common_arm64_abi_push_registers(&m_code.emit, gprs_to_save.m_val);
  common_arm64_fp_abi_push_registers(&m_code.emit, fprs_to_save.m_val, ARM64_REG_X8);
  common_arm64_abi_call_function1(&m_code.emit, (const void*)(&PowerPC::RoundingModeUpdated),
                                  common_arm64_arg_ptr(&m_ppc_state));
  common_arm64_fp_abi_pop_registers(&m_code.emit, fprs_to_save.m_val, ARM64_REG_X8);
  common_arm64_abi_pop_registers(&m_code.emit, gprs_to_save.m_val, 0);
}

void JitArm64::mtmsr(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);
  FALLBACK_IF(jo.fp_exceptions);

  const bool imm_value = gpr.IsImm(inst.RS);
  if (imm_value)
    MSRUpdated(gpr.GetImm(inst.RS));

  common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, gpr.R(inst.RS), PPC_REG, PPCSTATE_OFF(msr));

  if (!imm_value)
    MSRUpdated(gpr.R(inst.RS));

  gpr.Flush(FlushMode::Full, ARM64_REG_INVALID_REG);
  fpr.Flush(FlushMode::Full, ARM64_REG_INVALID_REG);

  WriteExceptionExit(js.compilerPC + 4, true);
}

void JitArm64::mfmsr(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);

  gpr.BindToRegister(inst.RD, false);
  common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, gpr.R(inst.RD), PPC_REG, PPCSTATE_OFF(msr));
}

void JitArm64::mcrf(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);

  if (inst.CRFS != inst.CRFD)
  {
    gpr.BindCRToRegister(inst.CRFD, false);
    common_arm64_mov(&m_code.emit, gpr.CR(inst.CRFD), gpr.CR(inst.CRFS));
  }
}

void JitArm64::mcrxr(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);

  gpr.BindCRToRegister(inst.CRFD, false);
  auto WA = gpr.GetScopedReg();
  ARM64Reg XA = common_arm64_encode_reg_to_64(WA);
  ARM64Reg XB = gpr.CR(inst.CRFD);
  ARM64Reg WB = common_arm64_encode_reg_to_32(XB);

  // Copy XER[0-3] into CR[inst.CRFD]
  common_arm64_ldrb(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_ca));
  common_arm64_ldrb(&m_code.emit, ARM64_INDEX_UNSIGNED, WB, PPC_REG, PPCSTATE_OFF(xer_so_ov));

  // [0 SO OV CA]
  common_arm64_bfi(&m_code.emit, WA, WB, 1, 2);
  // [SO OV CA 0] << 3
  common_arm64_lsl(&m_code.emit, WA, WA, 4);

  common_arm64_movp2r(&m_code.emit, XB, PowerPC::ConditionRegister::s_crTable);
  common_arm64_ldr_reg(&m_code.emit, XB, XB, common_arm64_arith_option(XA, false));

  // Clear XER[0-3]
  static_assert(PPCSTATE_OFF(xer_ca) + 1 == PPCSTATE_OFF(xer_so_ov));
  common_arm64_strh(&m_code.emit, ARM64_INDEX_UNSIGNED, ARM64_REG_WZR, PPC_REG,
                    PPCSTATE_OFF(xer_ca));
}

void JitArm64::mfsr(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);

  gpr.BindToRegister(inst.RD, false);
  common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, gpr.R(inst.RD), PPC_REG,
                   PPCSTATE_OFF_SR(inst.SR));
}

void JitArm64::mfsrin(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);

  u32 b = inst.RB, d = inst.RD;
  gpr.BindToRegister(d, d == b);

  ARM64Reg RB = gpr.R(b);
  ARM64Reg RD = gpr.R(d);
  auto index = gpr.GetScopedReg();
  ARM64Reg addr = common_arm64_encode_reg_to_64(RD);

  common_arm64_ubfm(&m_code.emit, index, RB, 28, 31);
  common_arm64_addi2r(&m_code.emit, addr, PPC_REG, PPCSTATE_OFF_SR(0), addr);
  common_arm64_ldr_reg(&m_code.emit, RD, addr,
                       common_arm64_arith_option(common_arm64_encode_reg_to_64(index), true));
}

void JitArm64::twx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);

  s32 a = inst.RA;

  auto WA = gpr.GetScopedReg();

  if (inst.OPCD == 3)  // twi
  {
    common_arm64_cmpi2r(&m_code.emit, gpr.R(a), (s32)(s16)inst.SIMM_16, WA);
  }
  else  // tw
  {
    common_arm64_cmp(&m_code.emit, gpr.R(a), gpr.R(inst.RB));
  }

  constexpr CCFlags conditions[5] = {CC_HI, CC_LO, CC_EQ, CC_GT, CC_LT};
  Common::SmallVector<arm64_fixup_branch_t, 5> fixups;

  for (size_t i = 0; i < 5; i++)
  {
    if (inst.TO & (1U << i))
    {
      arm64_fixup_branch_t f = common_arm64_b_cc(&m_code.emit, conditions[i]);
      fixups.push_back(f);
    }
  }
  arm64_fixup_branch_t dont_trap = common_arm64_b(&m_code.emit);

  for (const arm64_fixup_branch_t& fixup : fixups)
  {
    common_arm64_set_jump_target(&m_code.emit, fixup);
  }

  arm64_fixup_branch_t far_addr = common_arm64_b(&m_code.emit);
  SwitchToFarCode();
  common_arm64_set_jump_target(&m_code.emit, far_addr);

  gpr.Flush(FlushMode::MaintainState, WA);
  fpr.Flush(FlushMode::MaintainState, ARM64_REG_INVALID_REG);

  common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(Exceptions));
  common_arm64_orr_imm(&m_code.emit, WA, WA,
                       common_arm64_logical_imm(EXCEPTION_PROGRAM, ARM64_GPR_B32));
  common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(Exceptions));

  common_arm64_movi2r(&m_code.emit, WA, static_cast<u32>(ProgramExceptionCause::Trap));
  common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF_SPR(SPR_SRR1));

  WriteExceptionExit(js.compilerPC, false, true);

  SwitchToNearCode();

  common_arm64_set_jump_target(&m_code.emit, dont_trap);

  if (!analyzer.HasOption(PPCAnalyst::PPCAnalyzer::OPTION_CONDITIONAL_CONTINUE))
  {
    gpr.Flush(FlushMode::Full, WA);
    fpr.Flush(FlushMode::Full, ARM64_REG_INVALID_REG);
    WriteExit(js.compilerPC + 4);
  }
}

void JitArm64::mfspr(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);

  u32 iIndex = (inst.SPRU << 5) | (inst.SPRL & 0x1F);
  int d = inst.RD;
  switch (iIndex)
  {
  case SPR_TL:
  case SPR_TU:
  {
    auto Wg = gpr.GetScopedReg();
    ARM64Reg Xg = common_arm64_encode_reg_to_64(Wg);

    auto Wresult = gpr.GetScopedReg();
    ARM64Reg Xresult = common_arm64_encode_reg_to_64(Wresult);

    auto WA = gpr.GetScopedReg();
    auto WB = gpr.GetScopedReg();
    ARM64Reg XA = common_arm64_encode_reg_to_64(WA);
    ARM64Reg XB = common_arm64_encode_reg_to_64(WB);

    auto VC = fpr.GetScopedReg();
    auto VD = fpr.GetScopedReg();
    ARM64Reg SC = common_arm64_encode_reg_to_single(VC);
    ARM64Reg SD = common_arm64_encode_reg_to_single(VD);

    // An inline implementation of CoreTiming::GetFakeTimeBase, since in timer-heavy games the
    // cost of calling out to C for this is actually significant.

    auto& core_timing_globals = m_system.GetCoreTiming().globals;
    common_arm64_movp2r(&m_code.emit, Xg, &core_timing_globals);

    common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(downcount));
    common_arm64_fp_scvtf(&m_code.emit, SC, WA);
    common_arm64_fp_ldr(&m_code.emit, 32, ARM64_INDEX_UNSIGNED, SD, Xg,
                        offsetof(ct_globals_t, last_OC_factor_inverted));
    common_arm64_fp_fmul(&m_code.emit, SC, SC, SD);
    common_arm64_fp_fcvts(&m_code.emit, Xresult, SC, ARM64_ROUND_Z);

    common_arm64_ldp(&m_code.emit, ARM64_INDEX_SIGNED, XA, XB, Xg,
                     offsetof(ct_globals_t, global_timer));
    common_arm64_sxtw(&m_code.emit, XB, WB);
    common_arm64_sub(&m_code.emit, Xresult, XB, Xresult);
    common_arm64_add(&m_code.emit, Xresult, Xresult, XA);

    // It might seem convenient to correct the timer for the block position here for even more
    // accurate timing, but as of currently, this can break games. If we end up reading a time
    // *after* the time at which an interrupt was supposed to occur, e.g. because we're 100 cycles
    // into a block with only 50 downcount remaining, some games don't function correctly, such as
    // Karaoke Party Revolution, which won't get past the loading screen.

    common_arm64_ldp(&m_code.emit, ARM64_INDEX_SIGNED, XA, XB, Xg,
                     offsetof(ct_globals_t, fake_TB_start_value));
    common_arm64_sub(&m_code.emit, Xresult, Xresult, XB);

    // a / 12 = (a * 0xAAAAAAAAAAAAAAAB) >> 67
    common_arm64_orr_imm(&m_code.emit, XB, ARM64_REG_ZR,
                         common_arm64_logical_imm(0xAAAAAAAAAAAAAAAA, ARM64_GPR_B64));
    common_arm64_add_imm(&m_code.emit, XB, XB, 1, false);
    common_arm64_umulh(&m_code.emit, Xresult, Xresult, XB);

    common_arm64_add_opt(&m_code.emit, Xresult, XA, Xresult,
                         common_arm64_arith_option_shift(Xresult, ARM64_SHIFT_LSR, 3));
    common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, Xresult, PPC_REG,
                     PPCSTATE_OFF_SPR(SPR_TL));
    static_assert((PPCSTATE_OFF_SPR(SPR_TL) & 0x7) == 0);

    if (CanMergeNextInstructions(1))
    {
      const UGeckoInstruction& next = js.op[1].inst;
      // Two calls of TU/TL next to each other are extremely common in typical usage, so merge them
      // if we can.
      u32 nextIndex = (next.SPRU << 5) | (next.SPRL & 0x1F);
      // Be careful; the actual opcode is for mftb (371), not mfspr (339)
      int n = next.RD;
      if (next.OPCD == 31 && next.SUBOP10 == 371 && (nextIndex == SPR_TU || nextIndex == SPR_TL) &&
          n != d)
      {
        js.downcountAmount++;
        js.skipInstructions = 1;
        gpr.BindToRegister(d, false);
        gpr.BindToRegister(n, false);
        if (iIndex == SPR_TL)
          common_arm64_mov(&m_code.emit, gpr.R(d), Wresult);
        else
          common_arm64_lsr(&m_code.emit, common_arm64_encode_reg_to_64(gpr.R(d)), Xresult, 32);

        if (nextIndex == SPR_TL)
          common_arm64_mov(&m_code.emit, gpr.R(n), Wresult);
        else
          common_arm64_lsr(&m_code.emit, common_arm64_encode_reg_to_64(gpr.R(n)), Xresult, 32);

        break;
      }
    }
    gpr.BindToRegister(d, false);
    if (iIndex == SPR_TU)
      common_arm64_lsr(&m_code.emit, common_arm64_encode_reg_to_64(gpr.R(d)), Xresult, 32);
    else
      common_arm64_mov(&m_code.emit, gpr.R(d), Wresult);
  }
  break;
  case SPR_XER:
  {
    gpr.BindToRegister(d, false);
    ARM64Reg RD = gpr.R(d);
    auto WA = gpr.GetScopedReg();
    common_arm64_ldrh(&m_code.emit, ARM64_INDEX_UNSIGNED, RD, PPC_REG,
                      PPCSTATE_OFF(xer_stringctrl));
    common_arm64_ldrb(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_ca));
    common_arm64_orr_opt(&m_code.emit, RD, RD, WA,
                         common_arm64_arith_option_shift(WA, ARM64_SHIFT_LSL, XER_CA_SHIFT));
    common_arm64_ldrb(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_so_ov));
    common_arm64_orr_opt(&m_code.emit, RD, RD, WA,
                         common_arm64_arith_option_shift(WA, ARM64_SHIFT_LSL, XER_OV_SHIFT));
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
    FALLBACK_IF(true);
  default:
    gpr.BindToRegister(d, false);
    ARM64Reg RD = gpr.R(d);
    common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, RD, PPC_REG, PPCSTATE_OFF_SPR(iIndex));
    break;
  }
}

void JitArm64::mftb(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);
  mfspr(inst);
}

void JitArm64::mtspr(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);

  u32 iIndex = (inst.SPRU << 5) | (inst.SPRL & 0x1F);

  switch (iIndex)
  {
  case SPR_DMAU:

  case SPR_SPRG0:
  case SPR_SPRG1:
  case SPR_SPRG2:
  case SPR_SPRG3:

  case SPR_SRR0:
  case SPR_SRR1:
    // These are safe to do the easy way, see the bottom of this function.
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
  case SPR_GQR0 + 7:
    // These are safe to do the easy way, see the bottom of this function.
    break;
  case SPR_XER:
  {
    ARM64Reg RD = gpr.R(inst.RD);
    auto WA = gpr.GetScopedReg();
    common_arm64_and_imm(&m_code.emit, WA, RD, common_arm64_logical_imm(0xFFFFFF7F, ARM64_GPR_B32));
    common_arm64_strh(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG,
                      PPCSTATE_OFF(xer_stringctrl));
    common_arm64_ubfm(&m_code.emit, WA, RD, XER_CA_SHIFT, XER_CA_SHIFT + 1);
    common_arm64_strb(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_ca));
    common_arm64_ubfm(&m_code.emit, WA, RD, XER_OV_SHIFT, 31);  // Same as WA = RD >> XER_OV_SHIFT
    common_arm64_strb(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(xer_so_ov));
  }
  break;
  default:
    FALLBACK_IF(true);
  }

  // OK, this is easy.
  ARM64Reg RD = gpr.IsImm(inst.RD, 0) ? ARM64_REG_WZR : gpr.R(inst.RD);
  common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, RD, PPC_REG, PPCSTATE_OFF_SPR(iIndex));
}

void JitArm64::crXXX(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);

  if (inst.CRBA == inst.CRBB)
  {
    switch (inst.SUBOP10)
    {
    // crclr
    case 129:  // crandc: A && ~B => 0
    case 193:  // crxor:  A ^ B   => 0
    {
      ClearCRFieldBit(inst.CRBD >> 2, 3 - (inst.CRBD & 3));
      return;
    }
    // crset
    case 289:  // creqv: ~(A ^ B) => 1
    case 417:  // crorc: A || ~B  => 1
    {
      SetCRFieldBit(inst.CRBD >> 2, 3 - (inst.CRBD & 3));
      return;
    }
    case 257:  // crand: A && B => A
    case 449:  // cror:  A || B => A
    {
      auto WA = gpr.GetScopedReg();
      ARM64Reg XA = common_arm64_encode_reg_to_64(WA);
      GetCRFieldBit(inst.CRBA >> 2, 3 - (inst.CRBA & 3), XA);
      SetCRFieldBit(inst.CRBD >> 2, 3 - (inst.CRBD & 3), XA, false);
      return;
    }
    case 33:   // crnor:  ~(A || B) => ~A
    case 225:  // crnand: ~(A && B) => ~A
    {
      auto WA = gpr.GetScopedReg();
      ARM64Reg XA = common_arm64_encode_reg_to_64(WA);
      GetCRFieldBit(inst.CRBA >> 2, 3 - (inst.CRBA & 3), XA);
      SetCRFieldBit(inst.CRBD >> 2, 3 - (inst.CRBD & 3), XA, true);
      return;
    }
    }
  }

  const u32 crbd_bit = 3 - (inst.CRBD & 3);
  // crnor, crnand and sometimes creqv
  const bool negate_result =
      inst.SUBOP10 == 33 || inst.SUBOP10 == 225 ||
      (inst.SUBOP10 == 289 && (crbd_bit == PowerPC::CR_EQ_BIT || crbd_bit == PowerPC::CR_GT_BIT));
  bool bits_1_to_31_are_set = false;

  auto WA = gpr.GetScopedReg();
  ARM64Reg XA = common_arm64_encode_reg_to_64(WA);
  {
    auto WB = gpr.GetScopedReg();
    ARM64Reg XB = common_arm64_encode_reg_to_64(WB);

    GetCRFieldBit(inst.CRBA >> 2, 3 - (inst.CRBA & 3), XA);
    GetCRFieldBit(inst.CRBB >> 2, 3 - (inst.CRBB & 3), XB);

    // Compute combined bit
    switch (inst.SUBOP10)
    {
    case 225:  // crnand: ~(A && B)
    case 257:  // crand:  A && B
      common_arm64_and(&m_code.emit, XA, XA, XB);
      break;

    case 129:  // crandc: A && ~B
      common_arm64_bic(&m_code.emit, XA, XA, XB);
      break;

    case 193:  // crxor: A ^ B
      common_arm64_eor(&m_code.emit, XA, XA, XB);
      break;

    case 289:  // creqv: ~(A ^ B) = A ^ ~B
      // Both of these two implementations are equally correct, but which one is more efficient
      // depends on which bit we're going to set in CRBD
      if (negate_result)
      {
        common_arm64_eor(&m_code.emit, XA, XA, XB);
      }
      else
      {
        common_arm64_eon(&m_code.emit, WA, WA, WB);
        bits_1_to_31_are_set = true;
      }
      break;

    case 33:   // crnor: ~(A || B)
    case 449:  // cror:  A || B
      common_arm64_orr(&m_code.emit, XA, XA, XB);
      break;

    case 417:  // crorc: A || ~B
      common_arm64_orn(&m_code.emit, WA, WA, WB);
      bits_1_to_31_are_set = true;
      break;
    }
  }

  // Store result bit in CRBD
  SetCRFieldBit(inst.CRBD >> 2, 3 - (inst.CRBD & 3), XA, negate_result, bits_1_to_31_are_set);
}

void JitArm64::mfcr(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);

  gpr.BindToRegister(inst.RD, false);
  ARM64Reg WA = gpr.R(inst.RD);
  auto WB = gpr.GetScopedReg();
  auto WC = gpr.GetScopedReg();
  ARM64Reg XA = common_arm64_encode_reg_to_64(WA);
  ARM64Reg XB = common_arm64_encode_reg_to_64(WB);
  ARM64Reg XC = common_arm64_encode_reg_to_64(WC);

  for (int i = 0; i < 8; i++)
  {
    ARM64Reg CR = gpr.CR(i);
    ARM64Reg WCR = common_arm64_encode_reg_to_32(CR);

    // SO and LT
    static_assert(PowerPC::CR_SO_BIT == 0);
    static_assert(PowerPC::CR_LT_BIT == 3);
    static_assert(PowerPC::CR_EMU_LT_BIT - PowerPC::CR_EMU_SO_BIT == 3);
    if (i == 0)
    {
      common_arm64_movi2r(&m_code.emit, XB, PowerPC::CR_SO | PowerPC::CR_LT);
      common_arm64_and_opt(
          &m_code.emit, XA, XB, CR,
          common_arm64_arith_option_shift(CR, ARM64_SHIFT_LSR, PowerPC::CR_EMU_SO_BIT));
    }
    else
    {
      common_arm64_and_opt(
          &m_code.emit, XC, XB, CR,
          common_arm64_arith_option_shift(CR, ARM64_SHIFT_LSR, PowerPC::CR_EMU_SO_BIT));
      common_arm64_orr_opt(&m_code.emit, XA, XC, XA,
                           common_arm64_arith_option_shift(XA, ARM64_SHIFT_LSL, 4));
    }

    // EQ
    common_arm64_orr_imm(&m_code.emit, WC, WA,
                         common_arm64_logical_imm(1 << PowerPC::CR_EQ_BIT, ARM64_GPR_B32));
    common_arm64_cmp(&m_code.emit, WCR, ARM64_REG_WZR);
    common_arm64_csel(&m_code.emit, WA, WC, WA, CC_EQ);

    // GT
    common_arm64_orr_imm(&m_code.emit, WC, WA,
                         common_arm64_logical_imm(1 << PowerPC::CR_GT_BIT, ARM64_GPR_B32));
    common_arm64_cmp(&m_code.emit, CR, ARM64_REG_ZR);
    common_arm64_csel(&m_code.emit, WA, WC, WA, CC_GT);

    // To reduce register pressure, flush registers that would be flushed after this instruction
    // anyway.
    if (js.op->crDiscardable[i])
      gpr.DiscardCRRegisters(BitSet8{i});
    else if (!(js.op->crWillBeRead | js.op->crWillBeWritten)[i])
      gpr.FlushCRRegisters(BitSet8{i}, FlushMode::Full, WC);
  }
}

void JitArm64::mtcrf(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);

  u32 crm = inst.CRM;
  if (crm != 0)
  {
    ARM64Reg RS = gpr.R(inst.RS);
    auto WB = gpr.GetScopedReg();
    ARM64Reg XB = common_arm64_encode_reg_to_64(WB);
    common_arm64_movp2r(&m_code.emit, XB, PowerPC::ConditionRegister::s_crTable);
    for (int i = 0; i < 8; ++i)
    {
      if ((crm & (0x80 >> i)) != 0)
      {
        gpr.BindCRToRegister(i, false);
        ARM64Reg CR = gpr.CR(i);
        ARM64Reg WCR = common_arm64_encode_reg_to_32(CR);

        if (i != 7)
          common_arm64_lsr(&m_code.emit, WCR, RS, 28 - i * 4);
        if (i != 0)
        {
          if (i != 7)
            common_arm64_ubfx(&m_code.emit, WCR, WCR, 0, 4);
          else
            common_arm64_ubfx(&m_code.emit, WCR, RS, 0, 4);
        }

        common_arm64_ldr_reg(&m_code.emit, CR, XB, common_arm64_arith_option(CR, true));
      }
    }
  }
}

void JitArm64::mcrfs(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);

  u8 shift = 4 * (7 - inst.CRFS);
  u32 mask = 0xF << shift;
  u32 field = inst.CRFD;

  // Only clear exception bits (but not FEX/VX).
  mask &= FPSCR_FX | FPSCR_ANY_X;

  gpr.BindCRToRegister(field, false);
  ARM64Reg CR = gpr.CR(field);
  auto WA = gpr.GetScopedReg();
  ARM64Reg WCR = common_arm64_encode_reg_to_32(CR);
  ARM64Reg XA = common_arm64_encode_reg_to_64(WA);

  common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(fpscr));
  common_arm64_ubfx(&m_code.emit, WCR, WA, shift, 4);

  if (mask != 0)
  {
    const u32 inverted_mask = ~mask;
    common_arm64_and_imm(&m_code.emit, WA, WA,
                         common_arm64_logical_imm(inverted_mask, ARM64_GPR_B32));

    UpdateFPExceptionSummary(WA);
    common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(fpscr));
  }

  common_arm64_movp2r(&m_code.emit, XA, PowerPC::ConditionRegister::s_crTable);
  common_arm64_ldr_reg(&m_code.emit, CR, XA, common_arm64_arith_option(CR, true));
}

void JitArm64::mffsx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);
  FALLBACK_IF(inst.Rc);

  auto WA = gpr.GetScopedReg();
  ARM64Reg XA = common_arm64_encode_reg_to_64(WA);

  common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(fpscr));

  ARM64Reg VD = fpr.RW(inst.FD, RegType::LowerPair);

  common_arm64_orr_imm(&m_code.emit, XA, XA,
                       common_arm64_logical_imm(0xFFF8'0000'0000'0000, ARM64_GPR_B64));
  common_arm64_fp_fmov(&m_code.emit, common_arm64_encode_reg_to_double(VD), XA, false);
}

void JitArm64::mtfsb0x(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);
  FALLBACK_IF(inst.Rc);

  const u32 mask = 0x80000000 >> inst.CRBD;
  const u32 inverted_mask = ~mask;

  if (mask == FPSCR_FEX || mask == FPSCR_VX)
    return;

  {
    auto WA = gpr.GetScopedReg();

    common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(fpscr));

    common_arm64_and_imm(&m_code.emit, WA, WA,
                         common_arm64_logical_imm(inverted_mask, ARM64_GPR_B32));

    if ((mask & (FPSCR_ANY_X | FPSCR_ANY_E)) != 0)
      UpdateFPExceptionSummary(WA);
    common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(fpscr));
  }

  if (inst.CRBD >= 29)
    UpdateRoundingMode();
}

void JitArm64::mtfsb1x(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);
  FALLBACK_IF(inst.Rc);
  FALLBACK_IF(jo.fp_exceptions);

  const u32 mask = 0x80000000 >> inst.CRBD;

  if (mask == FPSCR_FEX || mask == FPSCR_VX)
    return;

  {
    auto WA = gpr.GetScopedReg();

    common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(fpscr));

    if ((mask & FPSCR_ANY_X) != 0)
    {
      auto WB = gpr.GetScopedReg();
      common_arm64_tst_imm(&m_code.emit, WA, common_arm64_logical_imm(mask, ARM64_GPR_B32));
      common_arm64_orr_imm(&m_code.emit, WB, WA, common_arm64_logical_imm(1 << 31, ARM64_GPR_B32));
      common_arm64_csel(&m_code.emit, WA, WA, WB, CCFlags::CC_NEQ);
    }
    common_arm64_orr_imm(&m_code.emit, WA, WA, common_arm64_logical_imm(mask, ARM64_GPR_B32));

    if ((mask & (FPSCR_ANY_X | FPSCR_ANY_E)) != 0)
      UpdateFPExceptionSummary(WA);
    common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(fpscr));
  }

  if (inst.CRBD >= 29)
    UpdateRoundingMode();
}

void JitArm64::mtfsfix(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);
  FALLBACK_IF(inst.Rc);
  FALLBACK_IF(jo.fp_exceptions);

  u8 imm = (inst.hex >> (31 - 19)) & 0xF;
  u8 shift = 28 - 4 * inst.CRFD;
  u32 mask = 0xF << shift;

  {
    auto WA = gpr.GetScopedReg();

    common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(fpscr));

    if (imm == 0xF)
    {
      common_arm64_orr_imm(&m_code.emit, WA, WA, common_arm64_logical_imm(mask, ARM64_GPR_B32));
    }
    else if (imm == 0x0)
    {
      const u32 inverted_mask = ~mask;
      common_arm64_and_imm(&m_code.emit, WA, WA,
                           common_arm64_logical_imm(inverted_mask, ARM64_GPR_B32));
    }
    else
    {
      auto WB = gpr.GetScopedReg();
      common_arm64_movz(&m_code.emit, WB, imm, ARM64_SHIFT_AMOUNT_0);
      common_arm64_bfi(&m_code.emit, WA, WB, shift, 4);
    }

    if ((mask & (FPSCR_FEX | FPSCR_VX | FPSCR_ANY_X | FPSCR_ANY_E)) != 0)
      UpdateFPExceptionSummary(WA);
    common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(fpscr));
  }

  // Field 7 contains NI and RN.
  if (inst.CRFD == 7)
    UpdateRoundingMode();
}

void JitArm64::mtfsfx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);
  FALLBACK_IF(inst.Rc);
  FALLBACK_IF(jo.fp_exceptions);

  u32 mask = 0;
  for (int i = 0; i < 8; i++)
  {
    if (inst.FM & (1 << i))
      mask |= 0xFU << (4 * i);
  }

  if (mask == 0xFFFFFFFF)
  {
    ARM64Reg VB = fpr.R(inst.FB, RegType::LowerPair);
    auto WA = gpr.GetScopedReg();

    common_arm64_fp_fmov(&m_code.emit, WA, common_arm64_encode_reg_to_single(VB), false);

    UpdateFPExceptionSummary(WA);
    common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(fpscr));
  }
  else if (mask != 0)
  {
    ARM64Reg VB = fpr.R(inst.FB, RegType::LowerPair);
    auto WA = gpr.GetScopedReg();
    {
      auto WB = gpr.GetScopedReg();

      common_arm64_ldr(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(fpscr));
      common_arm64_fp_fmov(&m_code.emit, WB, common_arm64_encode_reg_to_single(VB), false);

      if (arm64_logical_imm_t imm = common_arm64_logical_imm(mask, ARM64_GPR_B32); imm.valid)
      {
        const u32 inverted_mask = ~mask;
        common_arm64_and_imm(&m_code.emit, WA, WA,
                             common_arm64_logical_imm(inverted_mask, ARM64_GPR_B32));
        common_arm64_and_imm(&m_code.emit, WB, WB, imm);
      }
      else
      {
        auto WC = gpr.GetScopedReg();

        common_arm64_movi2r(&m_code.emit, WC, mask);
        common_arm64_bic(&m_code.emit, WA, WA, WC);
        common_arm64_and(&m_code.emit, WB, WB, WC);
      }
      common_arm64_orr(&m_code.emit, WA, WA, WB);
    }

    if ((mask & (FPSCR_FEX | FPSCR_VX | FPSCR_ANY_X | FPSCR_ANY_E)) != 0)
      UpdateFPExceptionSummary(WA);
    common_arm64_str(&m_code.emit, ARM64_INDEX_UNSIGNED, WA, PPC_REG, PPCSTATE_OFF(fpscr));
  }

  if (inst.FM & 1)
    UpdateRoundingMode();
}
