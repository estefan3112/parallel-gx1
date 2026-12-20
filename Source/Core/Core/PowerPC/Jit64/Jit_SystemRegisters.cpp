// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/Jit64/Jit.h"

#include "Common/BitSet.h"
#include "Common/CPUDetect.h"
#include "Common/CommonTypes.h"
#include "Common/MathUtil.h"
#include "Common/x64Emitter.h"

#include "Core/CoreTiming.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/PowerPC/Jit64/RegCache/JitRegCache.h"
#include "Core/PowerPC/Jit64Common/Jit64PowerPCState.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"

static x64_oparg_t CROffset(int field)
{
  return PPCSTATE_CR(field);
}

void Jit64::GetCRFieldBit(int field, int bit, X64Reg out, bool negate)
{
  switch (bit)
  {
  case PowerPC::CR_SO_BIT:  // check bit 59 set
    common_x64_bt(&m_code.emit, 64, CROffset(field), common_x64_imm8(PowerPC::CR_EMU_SO_BIT));
    common_x64_setcc(&m_code.emit, negate ? CC_NC : CC_C, common_x64_r(out));
    break;

  case PowerPC::CR_EQ_BIT:  // check bits 31-0 == 0
    common_x64_cmp(&m_code.emit, 32, CROffset(field), common_x64_imm8(0));
    common_x64_setcc(&m_code.emit, negate ? CC_NZ : CC_Z, common_x64_r(out));
    break;

  case PowerPC::CR_GT_BIT:  // check val > 0
    common_x64_cmp(&m_code.emit, 64, CROffset(field), common_x64_imm8(0));
    common_x64_setcc(&m_code.emit, negate ? CC_NG : CC_G, common_x64_r(out));
    break;

  case PowerPC::CR_LT_BIT:  // check bit 62 set
    common_x64_bt(&m_code.emit, 64, CROffset(field), common_x64_imm8(PowerPC::CR_EMU_LT_BIT));
    common_x64_setcc(&m_code.emit, negate ? CC_NC : CC_C, common_x64_r(out));
    break;

  default:
    ASSERT_MSG(DYNA_REC, false, "Invalid CR bit");
  }
}

void Jit64::SetCRFieldBit(int field, int bit, X64Reg in)
{
  common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH2), CROffset(field));
  common_x64_movzx(&m_code.emit, 32, 8, in, common_x64_r(in));

  if (bit != PowerPC::CR_GT_BIT)
    FixGTBeforeSettingCRFieldBit(RSCRATCH2);

  switch (bit)
  {
  case PowerPC::CR_SO_BIT:  // set bit 59 to input
    common_x64_btr(&m_code.emit, 64, common_x64_r(RSCRATCH2),
                   common_x64_imm8(PowerPC::CR_EMU_SO_BIT));
    common_x64_shl(&m_code.emit, 64, common_x64_r(in), common_x64_imm8(PowerPC::CR_EMU_SO_BIT));
    common_x64_or(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_r(in));
    break;

  case PowerPC::CR_EQ_BIT:  // clear low 32 bits, set bit 0 to !input
    common_x64_shr(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(32));
    common_x64_shl(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(32));
    common_x64_xor(&m_code.emit, 32, common_x64_r(in), common_x64_imm8(1));
    common_x64_or(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_r(in));
    break;

  case PowerPC::CR_GT_BIT:  // set bit 63 to !input
    common_x64_btr(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(63));
    common_x64_not(&m_code.emit, 32, common_x64_r(in));
    common_x64_shl(&m_code.emit, 64, common_x64_r(in), common_x64_imm8(63));
    common_x64_or(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_r(in));
    break;

  case PowerPC::CR_LT_BIT:  // set bit 62 to input
    common_x64_btr(&m_code.emit, 64, common_x64_r(RSCRATCH2),
                   common_x64_imm8(PowerPC::CR_EMU_LT_BIT));
    common_x64_shl(&m_code.emit, 64, common_x64_r(in), common_x64_imm8(PowerPC::CR_EMU_LT_BIT));
    common_x64_or(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_r(in));
    break;
  }

  common_x64_bts(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_imm8(32));
  common_x64_mov(&m_code.emit, 64, CROffset(field), common_x64_r(RSCRATCH2));
}

void Jit64::ClearCRFieldBit(int field, int bit)
{
  switch (bit)
  {
  case PowerPC::CR_SO_BIT:
    common_x64_btr(&m_code.emit, 64, CROffset(field), common_x64_imm8(PowerPC::CR_EMU_SO_BIT));
    break;

  case PowerPC::CR_EQ_BIT:
    common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH), CROffset(field));
    FixGTBeforeSettingCRFieldBit(RSCRATCH);
    common_x64_or(&m_code.emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(1));
    common_x64_mov(&m_code.emit, 64, CROffset(field), common_x64_r(RSCRATCH));
    break;

  case PowerPC::CR_GT_BIT:
    common_x64_bts(&m_code.emit, 64, CROffset(field), common_x64_imm8(63));
    break;

  case PowerPC::CR_LT_BIT:
    common_x64_btr(&m_code.emit, 64, CROffset(field), common_x64_imm8(PowerPC::CR_EMU_LT_BIT));
    break;
  }
  // We don't need to set bit 32; the cases where that's needed only come up when setting bits, not
  // clearing.
}

void Jit64::SetCRFieldBit(int field, int bit)
{
  common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH), CROffset(field));
  if (bit != PowerPC::CR_GT_BIT)
    FixGTBeforeSettingCRFieldBit(RSCRATCH);

  switch (bit)
  {
  case PowerPC::CR_SO_BIT:
    common_x64_bts(&m_code.emit, 64, common_x64_r(RSCRATCH),
                   common_x64_imm8(PowerPC::CR_EMU_SO_BIT));
    break;

  case PowerPC::CR_EQ_BIT:
    common_x64_shr(&m_code.emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(32));
    common_x64_shl(&m_code.emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(32));
    break;

  case PowerPC::CR_GT_BIT:
    common_x64_btr(&m_code.emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(63));
    break;

  case PowerPC::CR_LT_BIT:
    common_x64_bts(&m_code.emit, 64, common_x64_r(RSCRATCH),
                   common_x64_imm8(PowerPC::CR_EMU_LT_BIT));
    break;
  }

  common_x64_bts(&m_code.emit, 64, common_x64_r(RSCRATCH), common_x64_imm8(32));
  common_x64_mov(&m_code.emit, 64, CROffset(field), common_x64_r(RSCRATCH));
}

void Jit64::FixGTBeforeSettingCRFieldBit(X64Reg reg)
{
  // GT is considered unset if the internal representation is <= 0, or in other words,
  // if the internal representation either has bit 63 set or has all bits set to zero.
  // If all bits are zero and we set some bit that's unrelated to GT, we need to set bit 63 so GT
  // doesn't accidentally become considered set. Gross but necessary; this can break actual games.
  common_x64_test(&m_code.emit, 64, common_x64_r(reg), common_x64_r(reg));
  x64_fixup_branch_t dont_clear_gt = common_x64_j_cc(&m_code.emit, CC_NZ, X64_JUMP_SHORT);
  common_x64_bts(&m_code.emit, 64, common_x64_r(reg), common_x64_imm8(63));
  common_x64_set_jump_target(&m_code.emit, dont_clear_gt);
}

x64_fixup_branch_t Jit64::JumpIfCRFieldBit(int field, int bit, bool jump_if_set)
{
  switch (bit)
  {
  case PowerPC::CR_SO_BIT:  // check bit 59 set
    common_x64_bt(&m_code.emit, 64, CROffset(field), common_x64_imm8(PowerPC::CR_EMU_SO_BIT));
    return common_x64_j_cc(&m_code.emit, jump_if_set ? CC_C : CC_NC, X64_JUMP_NEAR);

  case PowerPC::CR_EQ_BIT:  // check bits 31-0 == 0
    common_x64_cmp(&m_code.emit, 32, CROffset(field), common_x64_imm8(0));
    return common_x64_j_cc(&m_code.emit, jump_if_set ? CC_Z : CC_NZ, X64_JUMP_NEAR);

  case PowerPC::CR_GT_BIT:  // check val > 0
    common_x64_cmp(&m_code.emit, 64, CROffset(field), common_x64_imm8(0));
    return common_x64_j_cc(&m_code.emit, jump_if_set ? CC_G : CC_LE, X64_JUMP_NEAR);

  case PowerPC::CR_LT_BIT:  // check bit 62 set
    common_x64_bt(&m_code.emit, 64, CROffset(field), common_x64_imm8(PowerPC::CR_EMU_LT_BIT));
    return common_x64_j_cc(&m_code.emit, jump_if_set ? CC_C : CC_NC, X64_JUMP_NEAR);

  default:
    ASSERT_MSG(DYNA_REC, false, "Invalid CR bit");
  }

  // Should never happen.
  return x64_fixup_branch_t();
}

// Could be done with one temp register, but with two temp registers it's faster
void Jit64::UpdateFPExceptionSummary(X64Reg fpscr, X64Reg tmp1, X64Reg tmp2)
{
  // Kill dependency on tmp1 (not required for correctness, since SHL will shift out upper bytes)
  common_x64_xor(&m_code.emit, 32, common_x64_r(tmp1), common_x64_r(tmp1));

  // fpscr.VX = (fpscr & FPSCR_VX_ANY) != 0
  common_x64_test(&m_code.emit, 32, common_x64_r(fpscr), common_x64_imm32(FPSCR_VX_ANY));
  common_x64_setcc(&m_code.emit, CC_NZ, common_x64_r(tmp1));
  common_x64_shl(&m_code.emit, 32, common_x64_r(tmp1),
                 common_x64_imm8(MathUtil::IntLog2(FPSCR_VX)));
  common_x64_and(&m_code.emit, 32, common_x64_r(fpscr), common_x64_imm32(~(FPSCR_VX | FPSCR_FEX)));
  common_x64_or(&m_code.emit, 32, common_x64_r(fpscr), common_x64_r(tmp1));

  // fpscr.FEX = ((fpscr >> 22) & (fpscr & FPSCR_ANY_E)) != 0
  common_x64_mov(&m_code.emit, 32, common_x64_r(tmp1), common_x64_r(fpscr));
  common_x64_mov(&m_code.emit, 32, common_x64_r(tmp2), common_x64_r(fpscr));
  common_x64_shr(&m_code.emit, 32, common_x64_r(tmp1), common_x64_imm8(22));
  common_x64_and(&m_code.emit, 32, common_x64_r(tmp2), common_x64_imm32(FPSCR_ANY_E));
  common_x64_test(&m_code.emit, 32, common_x64_r(tmp1), common_x64_r(tmp2));
  // Unfortunately we eat a partial register stall below - we can't zero any of the registers before
  // the TEST, and we can't use XOR right after the TEST since that would overwrite flags. However,
  // there is no false dependency, since SETcc depends on TEST's flags and TEST depends on tmp1.
  common_x64_setcc(&m_code.emit, CC_NZ, common_x64_r(tmp1));
  common_x64_shl(&m_code.emit, 32, common_x64_r(tmp1),
                 common_x64_imm8(MathUtil::IntLog2(FPSCR_FEX)));
  common_x64_or(&m_code.emit, 32, common_x64_r(fpscr), common_x64_r(tmp1));
}

static void DoICacheReset(PowerPC::PowerPCState& ppc_state, jit_interface_t* jit_interface)
{
  ppc_icache_reset(&ppc_state.iCache, jit_interface);
}

void Jit64::mtspr(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);
  u32 iIndex = (inst.SPRU << 5) | (inst.SPRL & 0x1F);
  int d = inst.RD;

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
    // These are safe to do the easy way, see the bottom of this function.
    break;

  case SPR_XER:
  {
    RCX64Reg Rd = gpr.Bind(d, RCMode::Read);
    RegCache::Realize(Rd);

    common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), Rd);
    common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(0xff7f));
    common_x64_mov(&m_code.emit, 16, PPCSTATE(xer_stringctrl), common_x64_r(RSCRATCH));

    common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), Rd);
    common_x64_shr(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(XER_CA_SHIFT));
    common_x64_and(&m_code.emit, 8, common_x64_r(RSCRATCH), common_x64_imm8(1));
    common_x64_mov(&m_code.emit, 8, PPCSTATE(xer_ca), common_x64_r(RSCRATCH));

    common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), Rd);
    common_x64_shr(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(XER_OV_SHIFT));
    common_x64_mov(&m_code.emit, 8, PPCSTATE(xer_so_ov), common_x64_r(RSCRATCH));

    return;
  }

  case SPR_HID0:
  {
    RCOpArg Rd = gpr.Use(d, RCMode::Read);
    RegCache::Realize(Rd);

    common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), Rd);
    common_x64_btr(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(31 - 20));  // ICFI
    common_x64_mov(&m_code.emit, 32, PPCSTATE_SPR(iIndex), common_x64_r(RSCRATCH));
    x64_fixup_branch_t dont_reset_icache = common_x64_j_cc(&m_code.emit, CC_NC, X64_JUMP_SHORT);
    BitSet32 regs = CallerSavedRegistersInUse();
    common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, regs.m_val, 0, 0);
    common_x64_abi_call_function_pp(&m_code.emit, (const void*)DoICacheReset, &m_ppc_state,
                                    m_system.GetJitInterface());
    common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, regs.m_val, 0, 0);
    common_x64_set_jump_target(&m_code.emit, dont_reset_icache);
    return;
  }

  default:
    FALLBACK_IF(true);
  }

  // OK, this is easy.
  RCOpArg Rd = gpr.BindOrImm(d, RCMode::Read);
  RegCache::Realize(Rd);
  common_x64_mov(&m_code.emit, 32, PPCSTATE_SPR(iIndex), Rd);
}

void Jit64::mfspr(UGeckoInstruction inst)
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
    // TODO: we really only need to call GetFakeTimeBase once per JIT block; this matters because
    // typical use of this instruction is to call it three times, e.g. mftbu/mftbl/mftbu/cmpw/bne
    // to deal with possible timer wraparound. This makes the second two (out of three) completely
    // redundant for the JIT.
    // no register choice

    RCX64Reg rdx = gpr.Scratch(RDX);
    RCX64Reg rax = gpr.Scratch(RAX);
    RCX64Reg rcx = gpr.Scratch(RCX);

    auto& core_timing_globals = m_system.GetCoreTiming().globals;
    common_x64_mov(&m_code.emit, 64, rcx, common_x64_imm_ptr(&core_timing_globals));

    // An inline implementation of CoreTiming::GetFakeTimeBase, since in timer-heavy games the
    // cost of calling out to C for this is actually significant.
    // Scale downcount by the CPU overclocking factor.
    common_x64_cvtsi2ss(&m_code.emit, XMM0, PPCSTATE(downcount));
    common_x64_mulss(&m_code.emit, XMM0,
                     common_x64_mdisp(rcx, offsetof(ct_globals_t, last_OC_factor_inverted)));
    common_x64_cvtss2si(&m_code.emit, rdx,
                        common_x64_r(XMM0));  // RDX is downcount scaled by the overclocking factor
    common_x64_mov(&m_code.emit, 32, rax,
                   common_x64_mdisp(rcx, offsetof(ct_globals_t, slice_length)));
    common_x64_sub(&m_code.emit, 64, rax, rdx);  // cycles since the last CoreTiming::Advance()
                                                 // event is (slicelength - Scaled_downcount)
    common_x64_add(&m_code.emit, 64, rax,
                   common_x64_mdisp(rcx, offsetof(ct_globals_t, global_timer)));
    common_x64_sub(&m_code.emit, 64, rax,
                   common_x64_mdisp(rcx, offsetof(ct_globals_t, fake_TB_start_ticks)));
    // It might seem convenient to correct the timer for the block position here for even more
    // accurate
    // timing, but as of currently, this can break games. If we end up reading a time *after* the
    // time
    // at which an interrupt was supposed to occur, e.g. because we're 100 cycles into a block with
    // only
    // 50 downcount remaining, some games don't function correctly, such as Karaoke Party
    // Revolution,
    // which won't get past the loading screen.
    // if (js.downcountAmount)
    //	ADD(64, rax, Imm32(js.downcountAmount));

    // a / 12 = (a * 0xAAAAAAAAAAAAAAAB) >> 67
    common_x64_mov(&m_code.emit, 64, rdx, common_x64_imm64(0xAAAAAAAAAAAAAAABULL));
    common_x64_mul(&m_code.emit, 64, rdx);
    common_x64_mov(&m_code.emit, 64, rax,
                   common_x64_mdisp(rcx, offsetof(ct_globals_t, fake_TB_start_value)));
    common_x64_shr(&m_code.emit, 64, rdx, common_x64_imm8(3));
    common_x64_add(&m_code.emit, 64, rax, rdx);
    common_x64_mov(&m_code.emit, 64, PPCSTATE_SPR(SPR_TL), rax);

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
        RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
        RCX64Reg Rn = gpr.Bind(n, RCMode::Write);
        RegCache::Realize(Rd, Rn);
        if (iIndex == SPR_TL)
          common_x64_mov(&m_code.emit, 32, Rd, rax);
        if (nextIndex == SPR_TL)
          common_x64_mov(&m_code.emit, 32, Rn, rax);
        common_x64_shr(&m_code.emit, 64, rax, common_x64_imm8(32));
        if (iIndex == SPR_TU)
          common_x64_mov(&m_code.emit, 32, Rd, rax);
        if (nextIndex == SPR_TU)
          common_x64_mov(&m_code.emit, 32, Rn, rax);
        break;
      }
    }
    RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
    RegCache::Realize(Rd);
    if (iIndex == SPR_TU)
      common_x64_shr(&m_code.emit, 64, rax, common_x64_imm8(32));
    common_x64_mov(&m_code.emit, 32, Rd, rax);
    break;
  }
  case SPR_XER:
  {
    RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
    RegCache::Realize(Rd);
    common_x64_movzx(&m_code.emit, 32, 16, Rd, PPCSTATE(xer_stringctrl));
    common_x64_movzx(&m_code.emit, 32, 8, RSCRATCH, PPCSTATE(xer_ca));
    common_x64_shl(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(XER_CA_SHIFT));
    common_x64_or(&m_code.emit, 32, Rd, common_x64_r(RSCRATCH));

    common_x64_movzx(&m_code.emit, 32, 8, RSCRATCH, PPCSTATE(xer_so_ov));
    common_x64_shl(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(XER_OV_SHIFT));
    common_x64_or(&m_code.emit, 32, Rd, common_x64_r(RSCRATCH));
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
    FALLBACK_IF(true);
  default:
  {
    RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
    RegCache::Realize(Rd);
    common_x64_mov(&m_code.emit, 32, Rd, PPCSTATE_SPR(iIndex));
    break;
  }
  }
}

void Jit64::mtmsr(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);
  FALLBACK_IF(jo.fp_exceptions);

  {
    x64_oparg_t Rs_op_arg = {};
    {
      RCOpArg Rs = gpr.BindOrImm(inst.RS, RCMode::Read);
      RegCache::Realize(Rs);
      common_x64_mov(&m_code.emit, 32, PPCSTATE(msr), Rs);
      Rs_op_arg = Rs;
    }
    MSRUpdated(Rs_op_arg, RSCRATCH2);
  }

  gpr.Flush();
  fpr.Flush();

  // If some exceptions are pending and EE are now enabled, force checking
  // external exceptions when going out of mtmsr in order to execute delayed
  // interrupts as soon as possible.
  common_x64_test(&m_code.emit, 32, PPCSTATE(msr), common_x64_imm32(0x8000));
  x64_fixup_branch_t eeDisabled = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_NEAR);

  common_x64_test(&m_code.emit, 32, PPCSTATE(Exceptions),
                  common_x64_imm32(EXCEPTION_EXTERNAL_INT | EXCEPTION_PERFORMANCE_MONITOR |
                                   EXCEPTION_DECREMENTER));
  x64_fixup_branch_t noExceptionsPending = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_NEAR);

  // Check if a CP interrupt is waiting and keep the GPU emulation in sync (issue 4336)
  common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH),
                 common_x64_imm_ptr(&m_system.GetProcessorInterface().interrupt_cause));
  common_x64_test(&m_code.emit, 32, common_x64_mat_r(RSCRATCH), common_x64_imm32(PI_INT_CAUSE_CP));
  x64_fixup_branch_t cpInt = common_x64_j_cc(&m_code.emit, CC_NZ, X64_JUMP_NEAR);

  common_x64_mov(&m_code.emit, 32, PPCSTATE(pc), common_x64_imm32(js.compilerPC + 4));
  WriteExternalExceptionExit();

  common_x64_set_jump_target(&m_code.emit, cpInt);
  common_x64_set_jump_target(&m_code.emit, noExceptionsPending);
  common_x64_set_jump_target(&m_code.emit, eeDisabled);

  common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(js.compilerPC + 4));
  WriteExitDestInRSCRATCH();
}

void Jit64::mfmsr(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);
  // Privileged?
  RCX64Reg Rd = gpr.Bind(inst.RD, RCMode::Write);
  RegCache::Realize(Rd);
  common_x64_mov(&m_code.emit, 32, Rd, PPCSTATE(msr));
}

void Jit64::mftb(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);
  mfspr(inst);
}

void Jit64::mfcr(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);
  int d = inst.RD;

  RCX64Reg scratch_guard = gpr.Scratch(RSCRATCH_EXTRA);
  common_x64_call(&m_code.emit, asm_routines.mfcr);

  RCX64Reg Rd = gpr.Bind(d, RCMode::Write);
  RegCache::Realize(Rd);
  common_x64_mov(&m_code.emit, 32, Rd, common_x64_r(RSCRATCH));
}

void Jit64::mtcrf(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);

  // USES_CR
  u32 crm = inst.CRM;
  if (crm != 0)
  {
    if (gpr.IsImm(inst.RS))
    {
      for (int i = 0; i < 8; i++)
      {
        if ((crm & (0x80 >> i)) != 0)
        {
          u8 newcr = (gpr.Imm32(inst.RS) >> (28 - (i * 4))) & 0xF;
          u64 newcrval = PowerPC::ConditionRegister::PPCToInternal(newcr);
          if ((s64)newcrval == (s32)newcrval)
          {
            common_x64_mov(&m_code.emit, 64, CROffset(i), common_x64_imm32((s32)newcrval));
          }
          else
          {
            common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH), common_x64_imm64(newcrval));
            common_x64_mov(&m_code.emit, 64, CROffset(i), common_x64_r(RSCRATCH));
          }
        }
      }
    }
    else
    {
      common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH2),
                     common_x64_imm_ptr(PowerPC::ConditionRegister::s_crTable));
      RCX64Reg Rs = gpr.Bind(inst.RS, RCMode::Read);
      RegCache::Realize(Rs);
      for (int i = 0; i < 8; i++)
      {
        if ((crm & (0x80 >> i)) != 0)
        {
          common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), Rs);
          if (i != 7)
            common_x64_shr(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(28 - (i * 4)));
          if (i != 0)
            common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(0xF));
          common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH),
                         common_x64_mcomplex(RSCRATCH2, RSCRATCH, SCALE_8, 0));
          common_x64_mov(&m_code.emit, 64, CROffset(i), common_x64_r(RSCRATCH));
        }
      }
    }
  }
}

void Jit64::mcrf(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);

  // USES_CR
  if (inst.CRFS != inst.CRFD)
  {
    common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH), CROffset(inst.CRFS));
    common_x64_mov(&m_code.emit, 64, CROffset(inst.CRFD), common_x64_r(RSCRATCH));
  }
}

void Jit64::mcrxr(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);

  // Copy XER[0-3] into CR[inst.CRFD]
  common_x64_movzx(&m_code.emit, 32, 8, RSCRATCH, PPCSTATE(xer_ca));
  common_x64_movzx(&m_code.emit, 32, 8, RSCRATCH2, PPCSTATE(xer_so_ov));
  // [0 SO OV CA]
  common_x64_lea(&m_code.emit, 32, RSCRATCH, common_x64_mcomplex(RSCRATCH, RSCRATCH2, SCALE_2, 0));
  // [SO OV CA 0] << 3
  common_x64_shl(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm8(4));

  common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH2),
                 common_x64_imm_ptr(PowerPC::ConditionRegister::s_crTable));
  common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH),
                 common_x64_mreg_sum(RSCRATCH, RSCRATCH2));
  common_x64_mov(&m_code.emit, 64, CROffset(inst.CRFD), common_x64_r(RSCRATCH));

  // Clear XER[0-3]
  static_assert(PPCSTATE_OFF(xer_ca) + 1 == PPCSTATE_OFF(xer_so_ov));
  common_x64_mov(&m_code.emit, 16, PPCSTATE(xer_ca), common_x64_imm16(0));
}

void Jit64::crXXX(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);
  DEBUG_ASSERT_MSG(DYNA_REC, inst.OPCD == 19, "Invalid crXXX");

  // TODO(merry): Further optimizations can be performed here. For example,
  // instead of extracting each CR field bit then setting it, the operation
  // could be performed on the internal format directly instead and the
  // relevant bit result can be masked out.

  if (inst.CRBA == inst.CRBB)
  {
    switch (inst.SUBOP10)
    {
    // crclr
    case 129:  // crandc: A && ~B => 0
    case 193:  // crxor:  A ^ B   => 0
      ClearCRFieldBit(inst.CRBD >> 2, 3 - (inst.CRBD & 3));
      return;

    // crset
    case 289:  // creqv: ~(A ^ B) => 1
    case 417:  // crorc: A || ~B  => 1
      SetCRFieldBit(inst.CRBD >> 2, 3 - (inst.CRBD & 3));
      return;

    case 257:  // crand: A && B => A
    case 449:  // cror:  A || B => A
      GetCRFieldBit(inst.CRBA >> 2, 3 - (inst.CRBA & 3), RSCRATCH, false);
      SetCRFieldBit(inst.CRBD >> 2, 3 - (inst.CRBD & 3), RSCRATCH);
      return;

    case 33:   // crnor:  ~(A || B) => ~A
    case 225:  // crnand: ~(A && B) => ~A
      GetCRFieldBit(inst.CRBA >> 2, 3 - (inst.CRBA & 3), RSCRATCH, true);
      SetCRFieldBit(inst.CRBD >> 2, 3 - (inst.CRBD & 3), RSCRATCH);
      return;
    }
  }

  // creqv or crnand or crnor
  bool negateA = inst.SUBOP10 == 289 || inst.SUBOP10 == 225 || inst.SUBOP10 == 33;
  // crandc or crorc or crnand or crnor
  bool negateB =
      inst.SUBOP10 == 129 || inst.SUBOP10 == 417 || inst.SUBOP10 == 225 || inst.SUBOP10 == 33;

  GetCRFieldBit(inst.CRBA >> 2, 3 - (inst.CRBA & 3), RSCRATCH, negateA);
  GetCRFieldBit(inst.CRBB >> 2, 3 - (inst.CRBB & 3), RSCRATCH2, negateB);

  // Compute combined bit
  switch (inst.SUBOP10)
  {
  case 33:   // crnor: ~(A || B) == (~A && ~B)
  case 129:  // crandc: A && ~B
  case 257:  // crand:  A && B
    common_x64_and(&m_code.emit, 8, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH2));
    break;

  case 193:  // crxor: A ^ B
  case 289:  // creqv: ~(A ^ B) = ~A ^ B
    common_x64_xor(&m_code.emit, 8, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH2));
    break;

  case 225:  // crnand: ~(A && B) == (~A || ~B)
  case 417:  // crorc: A || ~B
  case 449:  // cror:  A || B
    common_x64_or(&m_code.emit, 8, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH2));
    break;
  }

  // Store result bit in CRBD
  SetCRFieldBit(inst.CRBD >> 2, 3 - (inst.CRBD & 3), RSCRATCH);
}

void Jit64::mcrfs(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);

  u8 shift = 4 * (7 - inst.CRFS);
  u32 mask = 0xF << shift;

  // Only clear exception bits (but not FEX/VX).
  mask &= FPSCR_FX | FPSCR_ANY_X;

  RCX64Reg scratch_guard;
  X64Reg scratch;
  if (mask != 0)
  {
    scratch_guard = gpr.Scratch();
    RegCache::Realize(scratch_guard);
    scratch = scratch_guard;
  }
  else
  {
    scratch = RSCRATCH;
  }

  if (cpu_info.bBMI1)
  {
    common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), PPCSTATE(fpscr));
    common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH2), common_x64_imm32((4 << 8) | shift));
    common_x64_bextr(&m_code.emit, 32, RSCRATCH2, common_x64_r(RSCRATCH), RSCRATCH2);
  }
  else
  {
    common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH2), PPCSTATE(fpscr));
    if (mask != 0)
      common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH2));

    common_x64_shr(&m_code.emit, 32, common_x64_r(RSCRATCH2), common_x64_imm8(shift));
    common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH2), common_x64_imm32(0xF));
  }

  common_x64_lea(&m_code.emit, 64, scratch, MConst(PowerPC::ConditionRegister::s_crTable));
  common_x64_mov(&m_code.emit, 64, common_x64_r(scratch),
                 common_x64_mcomplex(scratch, RSCRATCH2, SCALE_8, 0));
  common_x64_mov(&m_code.emit, 64, CROffset(inst.CRFD), common_x64_r(scratch));

  if (mask != 0)
  {
    common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(~mask));
    UpdateFPExceptionSummary(RSCRATCH, RSCRATCH2, scratch);
    common_x64_mov(&m_code.emit, 32, PPCSTATE(fpscr), common_x64_r(RSCRATCH));
  }
}

void Jit64::mffsx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);
  FALLBACK_IF(inst.Rc);

  common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), PPCSTATE(fpscr));

  int d = inst.FD;
  RCX64Reg Rd = fpr.Bind(d, RCMode::Write);
  RegCache::Realize(Rd);
  common_x64_mov(&m_code.emit, 64, common_x64_r(RSCRATCH2), common_x64_imm64(0xFFF8000000000000));
  common_x64_or(&m_code.emit, 64, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH2));
  common_x64_movq_xmm_rm(&m_code.emit, XMM0, common_x64_r(RSCRATCH));
  common_x64_movsd_rm(&m_code.emit, Rd, common_x64_r(XMM0));
}

// MXCSR = s_fpscr_to_mxcsr[FPSCR & 7]
static const u32 s_fpscr_to_mxcsr[8] = {
    0x1F80, 0x7F80, 0x5F80, 0x3F80, 0x9F80, 0xFF80, 0xDF80, 0xBF80,
};

// Needs value of FPSCR in RSCRATCH.
void Jit64::UpdateMXCSR()
{
  common_x64_lea(&m_code.emit, 64, RSCRATCH2, MConst(s_fpscr_to_mxcsr));
  common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(7));
  common_x64_ldmxcsr(&m_code.emit, common_x64_mcomplex(RSCRATCH2, RSCRATCH, SCALE_4, 0));
}

void Jit64::mtfsb0x(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);
  FALLBACK_IF(inst.Rc);

  const u32 mask = 0x80000000 >> inst.CRBD;
  const u32 inverted_mask = ~mask;

  if (mask == FPSCR_FEX || mask == FPSCR_VX)
    return;

  if (inst.CRBD < 29 && (mask & (FPSCR_ANY_X | FPSCR_ANY_E)) == 0)
  {
    common_x64_and(&m_code.emit, 32, PPCSTATE(fpscr), common_x64_imm32(inverted_mask));
  }
  else
  {
    common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), PPCSTATE(fpscr));
    common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(inverted_mask));

    if ((mask & (FPSCR_ANY_X | FPSCR_ANY_E)) != 0)
    {
      RCX64Reg scratch = gpr.Scratch();
      RegCache::Realize(scratch);

      UpdateFPExceptionSummary(RSCRATCH, RSCRATCH2, scratch);
    }

    common_x64_mov(&m_code.emit, 32, PPCSTATE(fpscr), common_x64_r(RSCRATCH));
    if (inst.CRBD >= 29)
      UpdateMXCSR();
  }
}

void Jit64::mtfsb1x(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);
  FALLBACK_IF(inst.Rc);
  FALLBACK_IF(jo.fp_exceptions);

  const u32 mask = 0x80000000 >> inst.CRBD;

  if (mask == FPSCR_FEX || mask == FPSCR_VX)
    return;

  common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), PPCSTATE(fpscr));
  if ((mask & FPSCR_ANY_X) != 0)
  {
    common_x64_bts(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(31 - inst.CRBD));
    x64_fixup_branch_t dont_set_fx = common_x64_j_cc(&m_code.emit, CC_C, X64_JUMP_SHORT);
    common_x64_or(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(1u << 31));
    common_x64_set_jump_target(&m_code.emit, dont_set_fx);
  }
  else
  {
    common_x64_or(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(mask));
  }

  if ((mask & (FPSCR_ANY_X | FPSCR_ANY_E)) != 0)
  {
    RCX64Reg scratch = gpr.Scratch();
    RegCache::Realize(scratch);

    UpdateFPExceptionSummary(RSCRATCH, RSCRATCH2, scratch);
  }

  common_x64_mov(&m_code.emit, 32, PPCSTATE(fpscr), common_x64_r(RSCRATCH));
  if (inst.CRBD >= 29)
    UpdateMXCSR();
}

void Jit64::mtfsfix(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);
  FALLBACK_IF(inst.Rc);
  FALLBACK_IF(jo.fp_exceptions);

  u8 imm = (inst.hex >> (31 - 19)) & 0xF;
  u32 mask = 0xF0000000 >> (4 * inst.CRFD);
  u32 or_mask = imm << (28 - 4 * inst.CRFD);
  u32 and_mask = ~mask;

  common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), PPCSTATE(fpscr));
  common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(and_mask));
  common_x64_or(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(or_mask));

  if ((mask & (FPSCR_FEX | FPSCR_VX | FPSCR_ANY_X | FPSCR_ANY_E)) != 0)
  {
    RCX64Reg scratch = gpr.Scratch();
    RegCache::Realize(scratch);

    UpdateFPExceptionSummary(RSCRATCH, RSCRATCH2, scratch);
  }

  common_x64_mov(&m_code.emit, 32, PPCSTATE(fpscr), common_x64_r(RSCRATCH));

  // Field 7 contains NI and RN.
  if (inst.CRFD == 7)
    common_x64_ldmxcsr(&m_code.emit, MConst(s_fpscr_to_mxcsr, imm & 7));
}

void Jit64::mtfsfx(UGeckoInstruction inst)
{
  INSTRUCTION_START
  JITDISABLE(bJITSystemRegistersOff);
  FALLBACK_IF(inst.Rc);
  FALLBACK_IF(jo.fp_exceptions);

  u32 mask = 0;
  for (int i = 0; i < 8; i++)
  {
    if (inst.FM & (1 << i))
      mask |= 0xF << (4 * i);
  }

  int b = inst.FB;

  RCOpArg Rb = fpr.Use(b, RCMode::Read);
  RegCache::Realize(Rb);

  if (Rb.IsSimpleReg())
    common_x64_movq_xmm_mr(&m_code.emit, common_x64_r(RSCRATCH), Rb.GetSimpleReg());
  else
    common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH), Rb);

  if (mask != 0xFFFFFFFF)
  {
    common_x64_mov(&m_code.emit, 32, common_x64_r(RSCRATCH2), PPCSTATE(fpscr));
    common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_imm32(mask));
    common_x64_and(&m_code.emit, 32, common_x64_r(RSCRATCH2), common_x64_imm32(~mask));
    common_x64_or(&m_code.emit, 32, common_x64_r(RSCRATCH), common_x64_r(RSCRATCH2));
  }

  if ((mask & (FPSCR_FEX | FPSCR_VX | FPSCR_ANY_X | FPSCR_ANY_E)) != 0)
  {
    RCX64Reg scratch = gpr.Scratch();
    RegCache::Realize(scratch);

    UpdateFPExceptionSummary(RSCRATCH, RSCRATCH2, scratch);
  }

  common_x64_mov(&m_code.emit, 32, PPCSTATE(fpscr), common_x64_r(RSCRATCH));

  if (inst.FM & 1)
    UpdateMXCSR();
}
