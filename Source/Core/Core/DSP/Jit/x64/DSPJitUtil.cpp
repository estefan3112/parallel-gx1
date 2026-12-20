// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/DSP/Jit/x64/DSPEmitter.h"

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Core/DSP/DSPCore.h"


namespace DSP::JIT::x64
{
u16 DSPEmitter::ReadIFXRegisterHelper(DSPEmitter& emitter, u16 address)
{
  return emitter.m_dsp_core.DSPState().ReadIFX(address);
}

void DSPEmitter::WriteIFXRegisterHelper(DSPEmitter& emitter, u16 address, u16 value)
{
  emitter.m_dsp_core.DSPState().WriteIFX(address, value);
}

// clobbers:
// EAX = (s8)g_dsp.reg_stack_ptrs[reg_index]
// expects:
void DSPEmitter::dsp_reg_stack_push(StackRegister stack_reg)
{
  const auto reg_index = static_cast<size_t>(stack_reg);

  // g_dsp.reg_stack_ptrs[reg_index]++;
  // g_dsp.reg_stack_ptrs[reg_index] &= DSP_STACK_MASK;
  common_x64_mov(&m_code.emit, 8, common_x64_r(AL), M_SDSP_reg_stack_ptrs(reg_index));
  common_x64_add(&m_code.emit, 8, common_x64_r(AL), common_x64_imm8(1));
  common_x64_and(&m_code.emit, 8, common_x64_r(AL), common_x64_imm8(DSP_STACK_MASK));
  common_x64_mov(&m_code.emit, 8, M_SDSP_reg_stack_ptrs(reg_index), common_x64_r(AL));

  X64Reg tmp1 = m_gpr.GetFreeXReg();
  X64Reg tmp2 = m_gpr.GetFreeXReg();
  // g_dsp.reg_stack[reg_index][g_dsp.reg_stack_ptrs[reg_index]] = g_dsp.r[DSP_REG_ST0 + reg_index];
  common_x64_mov(&m_code.emit, 16, common_x64_r(tmp1), M_SDSP_r_st(reg_index));
  common_x64_movzx(&m_code.emit, 64, 8, RAX, common_x64_r(AL));
  common_x64_mov(&m_code.emit, 64, common_x64_r(tmp2),
                 common_x64_imm_ptr(m_dsp_core.DSPState().reg_stacks[reg_index]));
  common_x64_mov(&m_code.emit, 16, common_x64_mcomplex(tmp2, EAX, SCALE_2, 0), common_x64_r(tmp1));
  m_gpr.PutXReg(tmp1);
  m_gpr.PutXReg(tmp2);
}

// clobbers:
// EAX = (s8)g_dsp.reg_stack_ptrs[reg_index]
// expects:
void DSPEmitter::dsp_reg_stack_pop(StackRegister stack_reg)
{
  const auto reg_index = static_cast<size_t>(stack_reg);

  // g_dsp.r[DSP_REG_ST0 + reg_index] = g_dsp.reg_stack[reg_index][g_dsp.reg_stack_ptrs[reg_index]];
  common_x64_mov(&m_code.emit, 8, common_x64_r(AL), M_SDSP_reg_stack_ptrs(reg_index));
  X64Reg tmp1 = m_gpr.GetFreeXReg();
  X64Reg tmp2 = m_gpr.GetFreeXReg();
  common_x64_movzx(&m_code.emit, 64, 8, RAX, common_x64_r(AL));
  common_x64_mov(&m_code.emit, 64, common_x64_r(tmp2),
                 common_x64_imm_ptr(m_dsp_core.DSPState().reg_stacks[reg_index]));
  common_x64_mov(&m_code.emit, 16, common_x64_r(tmp1), common_x64_mcomplex(tmp2, EAX, SCALE_2, 0));
  common_x64_mov(&m_code.emit, 16, M_SDSP_r_st(reg_index), common_x64_r(tmp1));
  m_gpr.PutXReg(tmp1);
  m_gpr.PutXReg(tmp2);

  // g_dsp.reg_stack_ptrs[reg_index]--;
  // g_dsp.reg_stack_ptrs[reg_index] &= DSP_STACK_MASK;
  common_x64_sub(&m_code.emit, 8, common_x64_r(AL), common_x64_imm8(1));
  common_x64_and(&m_code.emit, 8, common_x64_r(AL), common_x64_imm8(DSP_STACK_MASK));
  common_x64_mov(&m_code.emit, 8, M_SDSP_reg_stack_ptrs(reg_index), common_x64_r(AL));
}

void DSPEmitter::dsp_reg_store_stack(StackRegister stack_reg, X64Reg host_sreg)
{
  if (host_sreg != EDX)
  {
    common_x64_mov(&m_code.emit, 16, common_x64_r(EDX), common_x64_r(host_sreg));
  }

  dsp_reg_stack_push(stack_reg);

  // g_dsp.r[DSP_REG_ST0 + stack_reg] = val;
  common_x64_mov(&m_code.emit, 16, M_SDSP_r_st(static_cast<size_t>(stack_reg)), common_x64_r(EDX));
}

void DSPEmitter::dsp_reg_load_stack(StackRegister stack_reg, X64Reg host_dreg)
{
  // u16 val = g_dsp.r[DSP_REG_ST0 + stack_reg];
  common_x64_mov(&m_code.emit, 16, common_x64_r(EDX), M_SDSP_r_st(static_cast<size_t>(stack_reg)));

  dsp_reg_stack_pop(stack_reg);

  if (host_dreg != EDX)
  {
    common_x64_mov(&m_code.emit, 16, common_x64_r(host_dreg), common_x64_r(EDX));
  }
}

void DSPEmitter::dsp_reg_store_stack_imm(StackRegister stack_reg, u16 val)
{
  dsp_reg_stack_push(stack_reg);

  // g_dsp.r[DSP_REG_ST0 + stack_reg] = val;
  common_x64_mov(&m_code.emit, 16, M_SDSP_r_st(static_cast<size_t>(stack_reg)),
                 common_x64_imm16(val));
}

void DSPEmitter::dsp_op_write_reg(int reg, X64Reg host_sreg)
{
  switch (reg & 0x1f)
  {
  // Stack registers.
  case DSP_REG_ST0:
  case DSP_REG_ST1:
  case DSP_REG_ST2:
  case DSP_REG_ST3:
    dsp_reg_store_stack(static_cast<StackRegister>(reg - DSP_REG_ST0), host_sreg);
    break;

  default:
    m_gpr.WriteReg(reg, common_x64_r(host_sreg));
    break;
  }
}

void DSPEmitter::dsp_op_write_reg_imm(int reg, u16 val)
{
  switch (reg & 0x1f)
  {
  // Stack registers.
  case DSP_REG_ST0:
  case DSP_REG_ST1:
  case DSP_REG_ST2:
  case DSP_REG_ST3:
    dsp_reg_store_stack_imm(static_cast<StackRegister>(reg - DSP_REG_ST0), val);
    break;

  default:
    m_gpr.WriteReg(reg, common_x64_imm16(val));
    break;
  }
}

void DSPEmitter::dsp_conditional_extend_accum(int reg)
{
  switch (reg)
  {
  case DSP_REG_ACM0:
  case DSP_REG_ACM1:
  {
    const x64_oparg_t sr_reg = m_gpr.GetReg(DSP_REG_SR);
    DSPJitRegCache c(m_gpr);
    common_x64_test(&m_code.emit, 16, sr_reg, common_x64_imm16(SR_40_MODE_BIT));
    x64_fixup_branch_t not_40bit = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_NEAR);
    // if (g_dsp.r[DSP_REG_SR] & SR_40_MODE_BIT)
    //{
    // Sign extend into whole accum.
    // u16 val = g_dsp.r[reg];
    get_acc_m(reg - DSP_REG_ACM0, EAX);
    common_x64_shr(&m_code.emit, 32, common_x64_r(EAX), common_x64_imm8(16));
    // g_dsp.r[reg - DSP_REG_ACM0 + DSP_REG_ACH0] = (val & 0x8000) ? 0xFFFF : 0x0000;
    // g_dsp.r[reg - DSP_REG_ACM0 + DSP_REG_ACL0] = 0;
    set_acc_h(reg - DSP_REG_ACM0, common_x64_r(RAX));
    set_acc_l(reg - DSP_REG_ACM0, common_x64_imm16(0));
    //}
    m_gpr.FlushRegs(c);
    common_x64_set_jump_target(&m_code.emit, not_40bit);
    m_gpr.PutReg(DSP_REG_SR, false);
  }
  }
}

void DSPEmitter::dsp_conditional_extend_accum_imm(int reg, u16 val)
{
  switch (reg)
  {
  case DSP_REG_ACM0:
  case DSP_REG_ACM1:
  {
    const x64_oparg_t sr_reg = m_gpr.GetReg(DSP_REG_SR);
    DSPJitRegCache c(m_gpr);
    common_x64_test(&m_code.emit, 16, sr_reg, common_x64_imm16(SR_40_MODE_BIT));
    x64_fixup_branch_t not_40bit = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_NEAR);
    // if (g_dsp.r[DSP_REG_SR] & SR_40_MODE_BIT)
    //{
    // Sign extend into whole accum.
    // g_dsp.r[reg - DSP_REG_ACM0 + DSP_REG_ACH0] = (val & 0x8000) ? 0xFFFF : 0x0000;
    // g_dsp.r[reg - DSP_REG_ACM0 + DSP_REG_ACL0] = 0;
    set_acc_h(reg - DSP_REG_ACM0, common_x64_imm16((val & 0x8000) ? 0xffff : 0x0000));
    set_acc_l(reg - DSP_REG_ACM0, common_x64_imm16(0));
    //}
    m_gpr.FlushRegs(c);
    common_x64_set_jump_target(&m_code.emit, not_40bit);
    m_gpr.PutReg(DSP_REG_SR, false);
  }
  }
}

void DSPEmitter::dsp_op_read_reg(int reg, X64Reg host_dreg, RegisterExtension extend)
{
  switch (reg & 0x1f)
  {
  case DSP_REG_ST0:
  case DSP_REG_ST1:
  case DSP_REG_ST2:
  case DSP_REG_ST3:
    dsp_reg_load_stack(static_cast<StackRegister>(reg - DSP_REG_ST0), host_dreg);
    switch (extend)
    {
    case RegisterExtension::Sign:
      common_x64_movsx(&m_code.emit, 64, 16, host_dreg, common_x64_r(host_dreg));
      break;
    case RegisterExtension::Zero:
      common_x64_movzx(&m_code.emit, 64, 16, host_dreg, common_x64_r(host_dreg));
      break;
    case RegisterExtension::None:
    default:
      break;
    }
    return;
  case DSP_REG_ACM0:
  case DSP_REG_ACM1:
  {
    // we already know this is ACCM0 or ACCM1
    const x64_oparg_t acc_reg = m_gpr.GetReg(reg - DSP_REG_ACM0 + DSP_REG_ACC0_64);
    const x64_oparg_t sr_reg = m_gpr.GetReg(DSP_REG_SR);

    DSPJitRegCache c(m_gpr);
    common_x64_test(&m_code.emit, 16, sr_reg, common_x64_imm16(SR_40_MODE_BIT));
    x64_fixup_branch_t not_40bit = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_NEAR);

    common_x64_movsx(&m_code.emit, 64, 32, host_dreg, acc_reg);
    common_x64_cmp(&m_code.emit, 64, common_x64_r(host_dreg), acc_reg);
    x64_fixup_branch_t no_saturate = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_SHORT);

    common_x64_test(&m_code.emit, 64, acc_reg, acc_reg);
    x64_fixup_branch_t negative = common_x64_j_cc(&m_code.emit, CC_LE, X64_JUMP_SHORT);

    common_x64_mov(&m_code.emit, 64, common_x64_r(host_dreg),
                   common_x64_imm32(0x7fff));  // this works for all extend modes
    x64_fixup_branch_t done_positive = common_x64_j(&m_code.emit, X64_JUMP_SHORT);

    common_x64_set_jump_target(&m_code.emit, negative);
    if (extend == RegisterExtension::None || extend == RegisterExtension::Zero)
      common_x64_mov(&m_code.emit, 64, common_x64_r(host_dreg), common_x64_imm32(0x00008000));
    else
      common_x64_mov(&m_code.emit, 64, common_x64_r(host_dreg), common_x64_imm32(0xffff8000));
    x64_fixup_branch_t done_negative = common_x64_j(&m_code.emit, X64_JUMP_SHORT);

    common_x64_set_jump_target(&m_code.emit, no_saturate);
    common_x64_set_jump_target(&m_code.emit, not_40bit);

    common_x64_mov(&m_code.emit, 64, common_x64_r(host_dreg), acc_reg);
    if (extend == RegisterExtension::None || extend == RegisterExtension::Zero)
      common_x64_shr(&m_code.emit, 64, common_x64_r(host_dreg), common_x64_imm8(16));
    else
      common_x64_sar(&m_code.emit, 64, common_x64_r(host_dreg), common_x64_imm8(16));
    common_x64_set_jump_target(&m_code.emit, done_positive);
    common_x64_set_jump_target(&m_code.emit, done_negative);
    m_gpr.FlushRegs(c);
    m_gpr.PutReg(reg - DSP_REG_ACM0 + DSP_REG_ACC0_64, false);

    m_gpr.PutReg(DSP_REG_SR, false);
  }
    return;
  default:
    m_gpr.ReadReg(reg, host_dreg, extend);
    return;
  }
}

// addr math
//
// These functions detect overflow by checking if
// the bit past the top of the mask(WR) has changed in AR.
// They detect values under the minimum for a mask by adding wr + 1
// and checking if the bit past the top of the mask doesn't change.
// Both are done while ignoring changes due to values/holes in IX
// above the mask.

// EAX = g_dsp.r.ar[reg]
// EDX = g_dsp.r.wr[reg]
void DSPEmitter::increment_addr_reg(int reg)
{
  const x64_oparg_t wr_reg = m_gpr.GetReg(DSP_REG_WR0 + reg);
  common_x64_movzx(&m_code.emit, 32, 16, EDX, wr_reg);
  m_gpr.PutReg(DSP_REG_WR0 + reg, false);

  const x64_oparg_t ar_reg = m_gpr.GetReg(DSP_REG_AR0 + reg);
  X64Reg tmp1 = m_gpr.GetFreeXReg();
  common_x64_movzx(&m_code.emit, 32, 16, tmp1, ar_reg);

  // u32 nar = ar + 1;
  common_x64_lea(&m_code.emit, 32, EAX, common_x64_mdisp(tmp1, 1));

  // if ((nar ^ ar) > ((wr | 1) << 1))
  //		nar -= wr + 1;
  common_x64_xor(&m_code.emit, 32, common_x64_r(tmp1), common_x64_r(EAX));
  common_x64_lea(&m_code.emit, 32, ECX, common_x64_mreg_sum(EDX, EDX));
  common_x64_or(&m_code.emit, 32, common_x64_r(ECX), common_x64_imm8(2));
  common_x64_cmp(&m_code.emit, 32, common_x64_r(tmp1), common_x64_r(ECX));
  x64_fixup_branch_t nowrap = common_x64_j_cc(&m_code.emit, CC_BE, X64_JUMP_SHORT);
  common_x64_sub(&m_code.emit, 16, common_x64_r(AX), common_x64_r(DX));
  common_x64_sub(&m_code.emit, 16, common_x64_r(AX), common_x64_imm8(1));
  common_x64_set_jump_target(&m_code.emit, nowrap);
  m_gpr.PutXReg(tmp1);
  // g_dsp.r.ar[reg] = nar;

  common_x64_mov(&m_code.emit, 16, ar_reg, common_x64_r(AX));
  m_gpr.PutReg(DSP_REG_AR0 + reg);
}

// EAX = g_dsp.r.ar[reg]
// EDX = g_dsp.r.wr[reg]
void DSPEmitter::decrement_addr_reg(int reg)
{
  const x64_oparg_t wr_reg = m_gpr.GetReg(DSP_REG_WR0 + reg);
  common_x64_movzx(&m_code.emit, 32, 16, EDX, wr_reg);
  m_gpr.PutReg(DSP_REG_WR0 + reg, false);

  const x64_oparg_t ar_reg = m_gpr.GetReg(DSP_REG_AR0 + reg);
  common_x64_movzx(&m_code.emit, 32, 16, EAX, ar_reg);

  X64Reg tmp1 = m_gpr.GetFreeXReg();
  // u32 nar = ar + wr;
  // edi = nar
  common_x64_lea(&m_code.emit, 32, tmp1, common_x64_mreg_sum(EAX, EDX));

  // if (((nar ^ ar) & ((wr | 1) << 1)) > wr)
  //		nar -= wr + 1;
  common_x64_xor(&m_code.emit, 32, common_x64_r(EAX), common_x64_r(tmp1));
  common_x64_lea(&m_code.emit, 32, ECX, common_x64_mreg_sum(EDX, EDX));
  common_x64_or(&m_code.emit, 32, common_x64_r(ECX), common_x64_imm8(2));
  common_x64_and(&m_code.emit, 32, common_x64_r(EAX), common_x64_r(ECX));
  common_x64_cmp(&m_code.emit, 32, common_x64_r(EAX), common_x64_r(EDX));
  x64_fixup_branch_t nowrap = common_x64_j_cc(&m_code.emit, CC_BE, X64_JUMP_SHORT);
  common_x64_sub(&m_code.emit, 16, common_x64_r(tmp1), common_x64_r(DX));
  common_x64_sub(&m_code.emit, 16, common_x64_r(tmp1), common_x64_imm8(1));
  common_x64_set_jump_target(&m_code.emit, nowrap);
  // g_dsp.r.ar[reg] = nar;

  common_x64_mov(&m_code.emit, 16, ar_reg, common_x64_r(tmp1));
  m_gpr.PutReg(DSP_REG_AR0 + reg);
  m_gpr.PutXReg(tmp1);
}

// Increase addr register according to the correspond ix register
// EAX = g_dsp.r.ar[reg]
// EDX = g_dsp.r.wr[reg]
// ECX = g_dsp.r.ix[reg]
void DSPEmitter::increase_addr_reg(int reg, int _ix_reg)
{
  const x64_oparg_t wr_reg = m_gpr.GetReg(DSP_REG_WR0 + reg);
  common_x64_movzx(&m_code.emit, 32, 16, EDX, wr_reg);
  m_gpr.PutReg(DSP_REG_WR0 + reg, false);

  const x64_oparg_t ix_reg = m_gpr.GetReg(DSP_REG_IX0 + _ix_reg);
  common_x64_movsx(&m_code.emit, 32, 16, ECX, ix_reg);
  m_gpr.PutReg(DSP_REG_IX0 + _ix_reg, false);

  const x64_oparg_t ar_reg = m_gpr.GetReg(DSP_REG_AR0 + reg);
  common_x64_movzx(&m_code.emit, 32, 16, EAX, ar_reg);

  X64Reg tmp1 = m_gpr.GetFreeXReg();
  // u32 nar = ar + ix;
  // edi = nar
  common_x64_lea(&m_code.emit, 32, tmp1, common_x64_mreg_sum(EAX, ECX));

  // u32 dar = (nar ^ ar ^ ix) & ((wr | 1) << 1);
  // eax = dar
  common_x64_xor(&m_code.emit, 32, common_x64_r(EAX), common_x64_r(ECX));
  common_x64_xor(&m_code.emit, 32, common_x64_r(EAX), common_x64_r(tmp1));

  // if (ix >= 0)
  common_x64_test(&m_code.emit, 32, common_x64_r(ECX), common_x64_r(ECX));
  x64_fixup_branch_t negative = common_x64_j_cc(&m_code.emit, CC_S, X64_JUMP_SHORT);
  common_x64_lea(&m_code.emit, 32, ECX, common_x64_mreg_sum(EDX, EDX));
  common_x64_or(&m_code.emit, 32, common_x64_r(ECX), common_x64_imm8(2));
  common_x64_and(&m_code.emit, 32, common_x64_r(EAX), common_x64_r(ECX));

  // if (dar > wr)
  common_x64_cmp(&m_code.emit, 32, common_x64_r(EAX), common_x64_r(EDX));
  x64_fixup_branch_t done = common_x64_j_cc(&m_code.emit, CC_BE, X64_JUMP_SHORT);
  // nar -= wr + 1;
  common_x64_sub(&m_code.emit, 16, common_x64_r(tmp1), common_x64_r(DX));
  common_x64_sub(&m_code.emit, 16, common_x64_r(tmp1), common_x64_imm8(1));
  x64_fixup_branch_t done2 = common_x64_j(&m_code.emit, X64_JUMP_SHORT);

  // else
  common_x64_set_jump_target(&m_code.emit, negative);
  common_x64_lea(&m_code.emit, 32, ECX, common_x64_mreg_sum(EDX, EDX));
  common_x64_or(&m_code.emit, 32, common_x64_r(ECX), common_x64_imm8(2));
  common_x64_and(&m_code.emit, 32, common_x64_r(EAX), common_x64_r(ECX));

  // if ((((nar + wr + 1) ^ nar) & dar) <= wr)
  common_x64_lea(&m_code.emit, 32, ECX, common_x64_mcomplex(tmp1, EDX, SCALE_1, 1));
  common_x64_xor(&m_code.emit, 32, common_x64_r(ECX), common_x64_r(tmp1));
  common_x64_and(&m_code.emit, 32, common_x64_r(ECX), common_x64_r(EAX));
  common_x64_cmp(&m_code.emit, 32, common_x64_r(ECX), common_x64_r(EDX));
  x64_fixup_branch_t done3 = common_x64_j_cc(&m_code.emit, CC_A, X64_JUMP_SHORT);
  // nar += wr + 1;
  common_x64_lea(&m_code.emit, 32, tmp1, common_x64_mcomplex(tmp1, EDX, SCALE_1, 1));

  common_x64_set_jump_target(&m_code.emit, done);
  common_x64_set_jump_target(&m_code.emit, done2);
  common_x64_set_jump_target(&m_code.emit, done3);
  // g_dsp.r.ar[reg] = nar;

  common_x64_mov(&m_code.emit, 16, ar_reg, common_x64_r(tmp1));
  m_gpr.PutReg(DSP_REG_AR0 + reg);
  m_gpr.PutXReg(tmp1);
}

// Decrease addr register according to the correspond ix register
// EAX = g_dsp.r.ar[reg]
// EDX = g_dsp.r.wr[reg]
// ECX = g_dsp.r.ix[reg]
void DSPEmitter::decrease_addr_reg(int reg)
{
  const x64_oparg_t wr_reg = m_gpr.GetReg(DSP_REG_WR0 + reg);
  common_x64_movzx(&m_code.emit, 32, 16, EDX, wr_reg);
  m_gpr.PutReg(DSP_REG_WR0 + reg, false);

  const x64_oparg_t ix_reg = m_gpr.GetReg(DSP_REG_IX0 + reg);
  common_x64_movsx(&m_code.emit, 32, 16, ECX, ix_reg);
  m_gpr.PutReg(DSP_REG_IX0 + reg, false);

  const x64_oparg_t ar_reg = m_gpr.GetReg(DSP_REG_AR0 + reg);
  common_x64_movzx(&m_code.emit, 32, 16, EAX, ar_reg);

  common_x64_not(&m_code.emit, 32, common_x64_r(ECX));  // esi = ~ix

  X64Reg tmp1 = m_gpr.GetFreeXReg();
  // u32 nar = ar - ix; (ar + ~ix + 1)
  common_x64_lea(&m_code.emit, 32, tmp1, common_x64_mcomplex(EAX, ECX, SCALE_1, 1));

  // u32 dar = (nar ^ ar ^ ~ix) & ((wr | 1) << 1);
  // eax = dar
  common_x64_xor(&m_code.emit, 32, common_x64_r(EAX), common_x64_r(ECX));
  common_x64_xor(&m_code.emit, 32, common_x64_r(EAX), common_x64_r(tmp1));

  // if ((u32)ix > 0xFFFF8000)  ==> (~ix < 0x00007FFF)
  common_x64_cmp(&m_code.emit, 32, common_x64_r(ECX), common_x64_imm32(0x00007FFF));
  x64_fixup_branch_t positive = common_x64_j_cc(&m_code.emit, CC_AE, X64_JUMP_SHORT);
  common_x64_lea(&m_code.emit, 32, ECX, common_x64_mreg_sum(EDX, EDX));
  common_x64_or(&m_code.emit, 32, common_x64_r(ECX), common_x64_imm8(2));
  common_x64_and(&m_code.emit, 32, common_x64_r(EAX), common_x64_r(ECX));

  // if (dar > wr)
  common_x64_cmp(&m_code.emit, 32, common_x64_r(EAX), common_x64_r(EDX));
  x64_fixup_branch_t done = common_x64_j_cc(&m_code.emit, CC_BE, X64_JUMP_SHORT);
  // nar -= wr + 1;
  common_x64_sub(&m_code.emit, 16, common_x64_r(tmp1), common_x64_r(DX));
  common_x64_sub(&m_code.emit, 16, common_x64_r(tmp1), common_x64_imm8(1));
  x64_fixup_branch_t done2 = common_x64_j(&m_code.emit, X64_JUMP_SHORT);

  // else
  common_x64_set_jump_target(&m_code.emit, positive);
  common_x64_lea(&m_code.emit, 32, ECX, common_x64_mreg_sum(EDX, EDX));
  common_x64_or(&m_code.emit, 32, common_x64_r(ECX), common_x64_imm8(2));
  common_x64_and(&m_code.emit, 32, common_x64_r(EAX), common_x64_r(ECX));

  // if ((((nar + wr + 1) ^ nar) & dar) <= wr)
  common_x64_lea(&m_code.emit, 32, ECX, common_x64_mcomplex(tmp1, EDX, SCALE_1, 1));
  common_x64_xor(&m_code.emit, 32, common_x64_r(ECX), common_x64_r(tmp1));
  common_x64_and(&m_code.emit, 32, common_x64_r(ECX), common_x64_r(EAX));
  common_x64_cmp(&m_code.emit, 32, common_x64_r(ECX), common_x64_r(EDX));
  x64_fixup_branch_t done3 = common_x64_j_cc(&m_code.emit, CC_A, X64_JUMP_SHORT);
  // nar += wr + 1;
  common_x64_lea(&m_code.emit, 32, tmp1, common_x64_mcomplex(tmp1, EDX, SCALE_1, 1));

  common_x64_set_jump_target(&m_code.emit, done);
  common_x64_set_jump_target(&m_code.emit, done2);
  common_x64_set_jump_target(&m_code.emit, done3);
  // return nar

  common_x64_mov(&m_code.emit, 16, ar_reg, common_x64_r(tmp1));
  m_gpr.PutReg(DSP_REG_AR0 + reg);
  m_gpr.PutXReg(tmp1);
}

// EAX - destination address
// ECX - Base of DRAM
void DSPEmitter::dmem_write(X64Reg value)
{
  //	if (saddr == 0)
  common_x64_cmp(&m_code.emit, 16, common_x64_r(EAX), common_x64_imm16(0x0fff));
  x64_fixup_branch_t ifx = common_x64_j_cc(&m_code.emit, CC_A, X64_JUMP_SHORT);

  //  g_dsp.dram[addr & DSP_DRAM_MASK] = val;
  common_x64_and(&m_code.emit, 16, common_x64_r(EAX), common_x64_imm16(DSP_DRAM_MASK));
  common_x64_mov(&m_code.emit, 64, common_x64_r(ECX),
                 common_x64_imm_ptr(m_dsp_core.DSPState().dram));
  common_x64_mov(&m_code.emit, 16, common_x64_mcomplex(ECX, EAX, SCALE_2, 0), common_x64_r(value));

  x64_fixup_branch_t end = common_x64_j(&m_code.emit, X64_JUMP_NEAR);
  //	else if (saddr == 0xf)
  common_x64_set_jump_target(&m_code.emit, ifx);
  DSPJitRegCache c(m_gpr);
  X64Reg abisafereg = m_gpr.MakeABICallSafe(value);
  common_x64_movzx(&m_code.emit, 32, 16, abisafereg, common_x64_r(abisafereg));
  m_gpr.PushRegs();
  common_x64_abi_call_function_prr(&m_code.emit, (const void*)WriteIFXRegisterHelper, this, EAX,
                                   abisafereg);
  m_gpr.PopRegs();
  m_gpr.FlushRegs(c);
  common_x64_set_jump_target(&m_code.emit, end);
}

void DSPEmitter::dmem_write_imm(u16 address, X64Reg value)
{
  switch (address >> 12)
  {
  case 0x0:  // 0xxx DRAM
    common_x64_mov(&m_code.emit, 64, common_x64_r(RDX),
                   common_x64_imm_ptr(m_dsp_core.DSPState().dram));
    common_x64_mov(&m_code.emit, 16, common_x64_mdisp(RDX, (address & DSP_DRAM_MASK) * 2),
                   common_x64_r(value));
    break;

  case 0xf:  // Fxxx HW regs
  {
    common_x64_mov(&m_code.emit, 16, common_x64_r(EAX), common_x64_imm16(address));
    X64Reg abisafereg = m_gpr.MakeABICallSafe(value);
    m_gpr.PushRegs();
    common_x64_abi_call_function_prr(&m_code.emit, (const void*)WriteIFXRegisterHelper, this, EAX,
                                     abisafereg);
    m_gpr.PopRegs();
    break;
  }
  default:  // Unmapped/non-existing memory
    ERROR_LOG(DSPLLE, "%04x DSP ERROR: Write to UNKNOWN (%04x) memory",
              (unsigned)m_dsp_core.DSPState().pc, (unsigned)address);
    break;
  }
}

// In:  (address) - the address to read
// Out: EAX - the result of the read (used by caller)
// ECX - Base
void DSPEmitter::imem_read(X64Reg address)
{
  //	if (addr == 0)
  common_x64_cmp(&m_code.emit, 16, common_x64_r(address), common_x64_imm16(0x0fff));
  x64_fixup_branch_t irom = common_x64_j_cc(&m_code.emit, CC_A, X64_JUMP_SHORT);
  //	return g_dsp.iram[addr & DSP_IRAM_MASK];
  common_x64_and(&m_code.emit, 16, common_x64_r(address), common_x64_imm16(DSP_IRAM_MASK));
  common_x64_mov(&m_code.emit, 64, common_x64_r(ECX),
                 common_x64_imm_ptr(m_dsp_core.DSPState().iram));
  common_x64_mov(&m_code.emit, 16, common_x64_r(EAX),
                 common_x64_mcomplex(ECX, address, SCALE_2, 0));

  x64_fixup_branch_t end = common_x64_j(&m_code.emit, X64_JUMP_SHORT);
  common_x64_set_jump_target(&m_code.emit, irom);
  //	else if (addr == 0x8)
  //		return g_dsp.irom[addr & DSP_IROM_MASK];
  common_x64_and(&m_code.emit, 16, common_x64_r(address), common_x64_imm16(DSP_IROM_MASK));
  common_x64_mov(&m_code.emit, 64, common_x64_r(ECX),
                 common_x64_imm_ptr(m_dsp_core.DSPState().irom));
  common_x64_mov(&m_code.emit, 16, common_x64_r(EAX),
                 common_x64_mcomplex(ECX, address, SCALE_2, 0));

  common_x64_set_jump_target(&m_code.emit, end);
}

// In:  (address) - the address to read
// Out: EAX - the result of the read (used by caller)
// ECX - Base
void DSPEmitter::dmem_read(X64Reg address)
{
  //	if (saddr == 0)
  common_x64_cmp(&m_code.emit, 16, common_x64_r(address), common_x64_imm16(0x0fff));
  x64_fixup_branch_t dram = common_x64_j_cc(&m_code.emit, CC_A, X64_JUMP_SHORT);
  //	return g_dsp.dram[addr & DSP_DRAM_MASK];
  common_x64_and(&m_code.emit, 32, common_x64_r(address), common_x64_imm32(DSP_DRAM_MASK));
  common_x64_mov(&m_code.emit, 64, common_x64_r(ECX),
                 common_x64_imm_ptr(m_dsp_core.DSPState().dram));
  common_x64_mov(&m_code.emit, 16, common_x64_r(EAX),
                 common_x64_mcomplex(ECX, address, SCALE_2, 0));

  x64_fixup_branch_t end = common_x64_j(&m_code.emit, X64_JUMP_NEAR);
  common_x64_set_jump_target(&m_code.emit, dram);
  //	else if (saddr == 0x1)
  common_x64_cmp(&m_code.emit, 16, common_x64_r(address), common_x64_imm16(0x1fff));
  x64_fixup_branch_t ifx = common_x64_j_cc(&m_code.emit, CC_A, X64_JUMP_SHORT);
  //		return g_dsp.coef[addr & DSP_COEF_MASK];
  common_x64_and(&m_code.emit, 32, common_x64_r(address), common_x64_imm32(DSP_COEF_MASK));
  common_x64_mov(&m_code.emit, 64, common_x64_r(ECX),
                 common_x64_imm_ptr(m_dsp_core.DSPState().coef));
  common_x64_mov(&m_code.emit, 16, common_x64_r(EAX),
                 common_x64_mcomplex(ECX, address, SCALE_2, 0));

  x64_fixup_branch_t end2 = common_x64_j(&m_code.emit, X64_JUMP_NEAR);
  common_x64_set_jump_target(&m_code.emit, ifx);
  //	else if (saddr == 0xf)
  //		return gdsp_ifx_read(addr);
  DSPJitRegCache c(m_gpr);
  X64Reg abisafereg = m_gpr.MakeABICallSafe(address);
  m_gpr.PushRegs();
  common_x64_abi_call_function_pr(&m_code.emit, (const void*)ReadIFXRegisterHelper, this,
                                  abisafereg);
  m_gpr.PopRegs();
  m_gpr.FlushRegs(c);
  common_x64_set_jump_target(&m_code.emit, end);
  common_x64_set_jump_target(&m_code.emit, end2);
}

void DSPEmitter::dmem_read_imm(u16 address)
{
  switch (address >> 12)
  {
  case 0x0:  // 0xxx DRAM
    common_x64_mov(&m_code.emit, 64, common_x64_r(RDX),
                   common_x64_imm_ptr(m_dsp_core.DSPState().dram));
    common_x64_mov(&m_code.emit, 16, common_x64_r(EAX),
                   common_x64_mdisp(RDX, (address & DSP_DRAM_MASK) * 2));
    break;

  case 0x1:  // 1xxx COEF
    common_x64_mov(&m_code.emit, 64, common_x64_r(RDX),
                   common_x64_imm_ptr(m_dsp_core.DSPState().coef));
    common_x64_mov(&m_code.emit, 16, common_x64_r(EAX),
                   common_x64_mdisp(RDX, (address & DSP_COEF_MASK) * 2));
    break;

  case 0xf:  // Fxxx HW regs
  {
    m_gpr.PushRegs();
    common_x64_abi_call_function_pc(&m_code.emit, (const void*)ReadIFXRegisterHelper, this,
                                    address);
    m_gpr.PopRegs();
    break;
  }
  default:  // Unmapped/non-existing memory
    ERROR_LOG(DSPLLE, "%04x DSP ERROR: Read from UNKNOWN (%04x) memory",
              (unsigned)m_dsp_core.DSPState().pc, (unsigned)address);
  }
}

// Returns s64 in RAX
void DSPEmitter::get_long_prod(X64Reg long_prod)
{
  // s64 val   = (s8)(u8)g_dsp.r[DSP_REG_PRODH];
  const x64_oparg_t prod_reg = m_gpr.GetReg(DSP_REG_PROD_64);
  common_x64_mov(&m_code.emit, 64, common_x64_r(long_prod), prod_reg);
  m_gpr.PutReg(DSP_REG_PROD_64, false);
  // no use in keeping prod_reg any longer.
  X64Reg tmp = m_gpr.GetFreeXReg();
  common_x64_mov(&m_code.emit, 64, common_x64_r(tmp), common_x64_r(long_prod));
  common_x64_shl(&m_code.emit, 64, common_x64_r(long_prod),
                 common_x64_imm8(64 - 40));  // sign extend
  common_x64_sar(&m_code.emit, 64, common_x64_r(long_prod), common_x64_imm8(64 - 40));
  common_x64_shr(&m_code.emit, 64, common_x64_r(tmp), common_x64_imm8(48));
  common_x64_shl(&m_code.emit, 64, common_x64_r(tmp), common_x64_imm8(16));
  common_x64_add(&m_code.emit, 64, common_x64_r(long_prod), common_x64_r(tmp));
  m_gpr.PutXReg(tmp);
}

// Returns s64 in RAX
void DSPEmitter::get_long_prod_round_prodl(X64Reg long_prod)
{
  // s64 prod = dsp_get_long_prod();
  get_long_prod(long_prod);

  round_long_acc(long_prod);
}

// For accurate emulation, this is wrong - but the real prod registers behave
// in completely bizarre ways. Probably not meaningful to emulate them accurately.
// In: RAX = s64 val
void DSPEmitter::set_long_prod()
{
  X64Reg tmp = m_gpr.GetFreeXReg();

  common_x64_mov(&m_code.emit, 64, common_x64_r(tmp), common_x64_imm64(0x000000ffffffffffULL));
  common_x64_and(&m_code.emit, 64, common_x64_r(RAX), common_x64_r(tmp));
  m_gpr.PutXReg(tmp);
  const x64_oparg_t prod_reg = m_gpr.GetReg(DSP_REG_PROD_64, false);
  //	g_dsp.r[DSP_REG_PRODL] = (u16)val;
  common_x64_mov(&m_code.emit, 64, prod_reg, common_x64_r(RAX));

  m_gpr.PutReg(DSP_REG_PROD_64, true);
}

// s64 -> s40 in long_acc
void DSPEmitter::dsp_convert_long_acc(X64Reg long_acc)
{
  // return ((long_acc << (64 - 40)) >> (64 - 40))
  common_x64_shl(&m_code.emit, 64, common_x64_r(long_acc),
                 common_x64_imm8(64 - 40));  // sign extend
  common_x64_sar(&m_code.emit, 64, common_x64_r(long_acc), common_x64_imm8(64 - 40));
}

// Returns s64 in long_acc
void DSPEmitter::round_long_acc(X64Reg long_acc)
{
  // if (prod & 0x10000) prod = (prod + 0x8000) & ~0xffff;
  // else prod = (prod + 0x7fff) & ~0xffff;
  common_x64_bt(&m_code.emit, 32, common_x64_r(long_acc), common_x64_imm8(16));
  common_x64_adc(&m_code.emit, 64, common_x64_r(long_acc), common_x64_imm32(0x7FFF));
  common_x64_xor(&m_code.emit, 16, common_x64_r(long_acc), common_x64_r(long_acc));
  // return prod;
}

// Returns s64 in acc
void DSPEmitter::get_long_acc(int _reg, X64Reg acc)
{
  const x64_oparg_t reg = m_gpr.GetReg(DSP_REG_ACC0_64 + _reg);
  common_x64_mov(&m_code.emit, 64, common_x64_r(acc), reg);
  m_gpr.PutReg(DSP_REG_ACC0_64 + _reg, false);
}

// In: acc = s64 val
void DSPEmitter::set_long_acc(int _reg, X64Reg acc)
{
  const x64_oparg_t reg = m_gpr.GetReg(DSP_REG_ACC0_64 + _reg, false);
  common_x64_mov(&m_code.emit, 64, reg, common_x64_r(acc));
  m_gpr.PutReg(DSP_REG_ACC0_64 + _reg);
}

// Returns s16 in AX
void DSPEmitter::set_acc_l(int _reg, const x64_oparg_t& arg)
{
  //	return g_dsp.r[DSP_REG_ACM0 + _reg];
  m_gpr.WriteReg(_reg + DSP_REG_ACL0, arg);
}

// Returns s16 in AX
void DSPEmitter::get_acc_m(int _reg, X64Reg acm, bool sign)
{
  //	return g_dsp.r[DSP_REG_ACM0 + _reg];
  m_gpr.ReadReg(_reg + DSP_REG_ACM0, acm, sign ? RegisterExtension::Sign : RegisterExtension::Zero);
}

// In: s16 in AX
void DSPEmitter::set_acc_m(int _reg, const x64_oparg_t& arg)
{
  //	return g_dsp.r.ac[_reg].m;
  m_gpr.WriteReg(_reg + DSP_REG_ACM0, arg);
}

// Returns s16 in AX
// In: s16 in AX
void DSPEmitter::set_acc_h(int _reg, const x64_oparg_t& arg)
{
  //	return g_dsp.r[DSP_REG_ACM0 + _reg];
  m_gpr.WriteReg(_reg + DSP_REG_ACH0, arg);
}

// Returns u32 in EAX
void DSPEmitter::get_long_acx(int _reg, X64Reg acx)
{
  //	return ((u32)g_dsp.r[DSP_REG_AXH0 + _reg] << 16) | g_dsp.r[DSP_REG_AXL0 + _reg];
  m_gpr.ReadReg(_reg + DSP_REG_AX0_32, acx, RegisterExtension::Sign);
}

// Returns s16 in EAX
void DSPEmitter::get_ax_l(int _reg, X64Reg axl)
{
  //	return (s16)g_dsp.r[DSP_REG_AXL0 + _reg];
  m_gpr.ReadReg(_reg + DSP_REG_AXL0, axl, RegisterExtension::Sign);
}

// Returns s16 in EAX
void DSPEmitter::get_ax_h(int _reg, X64Reg axh)
{
  //	return (s16)g_dsp.r[DSP_REG_AXH0 + _reg];
  m_gpr.ReadReg(_reg + DSP_REG_AXH0, axh, RegisterExtension::Sign);
}

}  // namespace DSP::JIT::x64
