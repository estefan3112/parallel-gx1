// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Additional copyrights go to Duddie and Tratax (c) 2004

#include "Core/DSP/Jit/x64/DSPEmitter.h"

#include "Common/Assert.h"
#include "Core/DSP/DSPCore.h"


namespace DSP::JIT::x64
{
// In: val: s64 _Value
// Clobbers scratch
void DSPEmitter::Update_SR_Register(X64Reg val, X64Reg scratch)
{
  ASSERT(val != scratch);

  const x64_oparg_t sr_reg = m_gpr.GetReg(DSP_REG_SR);
  //	// 0x04
  //	if (_Value == 0) g_dsp.r[DSP_REG_SR] |= SR_ARITH_ZERO;
  common_x64_test(&m_code.emit, 64, common_x64_r(val), common_x64_r(val));
  x64_fixup_branch_t notZero = common_x64_j_cc(&m_code.emit, CC_NZ, X64_JUMP_SHORT);
  common_x64_or(&m_code.emit, 16, sr_reg, common_x64_imm16(SR_ARITH_ZERO | SR_TOP2BITS));
  x64_fixup_branch_t end = common_x64_j(&m_code.emit, X64_JUMP_SHORT);
  common_x64_set_jump_target(&m_code.emit, notZero);

  //	// 0x08
  //	if (_Value < 0) g_dsp.r[DSP_REG_SR] |= SR_SIGN;
  x64_fixup_branch_t greaterThanEqual = common_x64_j_cc(&m_code.emit, CC_GE, X64_JUMP_SHORT);
  common_x64_or(&m_code.emit, 16, sr_reg, common_x64_imm16(SR_SIGN));
  common_x64_set_jump_target(&m_code.emit, greaterThanEqual);

  //	// 0x10
  //	if (_Value != (s32)_Value) g_dsp.r[DSP_REG_SR] |= SR_OVER_S32;
  common_x64_movsx(&m_code.emit, 64, 32, scratch, common_x64_r(val));
  common_x64_cmp(&m_code.emit, 64, common_x64_r(scratch), common_x64_r(val));
  x64_fixup_branch_t noOverS32 = common_x64_j_cc(&m_code.emit, CC_E, X64_JUMP_SHORT);
  common_x64_or(&m_code.emit, 16, sr_reg, common_x64_imm16(SR_OVER_S32));
  common_x64_set_jump_target(&m_code.emit, noOverS32);

  //	// 0x20 - Checks if top bits of m are equal
  //	if (((_Value & 0xc0000000) == 0) || ((_Value & 0xc0000000) == 0xc0000000))
  common_x64_mov(&m_code.emit, 32, common_x64_r(scratch), common_x64_imm32(0xc0000000));
  common_x64_and(&m_code.emit, 32, common_x64_r(val), common_x64_r(scratch));
  x64_fixup_branch_t zeroC = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_SHORT);
  common_x64_cmp(&m_code.emit, 32, common_x64_r(val), common_x64_r(scratch));
  x64_fixup_branch_t cC = common_x64_j_cc(&m_code.emit, CC_NE, X64_JUMP_SHORT);
  common_x64_set_jump_target(&m_code.emit, zeroC);
  //		g_dsp.r[DSP_REG_SR] |= SR_TOP2BITS;
  common_x64_or(&m_code.emit, 16, sr_reg, common_x64_imm16(SR_TOP2BITS));
  common_x64_set_jump_target(&m_code.emit, cC);
  common_x64_set_jump_target(&m_code.emit, end);
  m_gpr.PutReg(DSP_REG_SR);
}

// In: val: s64 _Value
// Clobbers scratch
void DSPEmitter::Update_SR_Register64(X64Reg val, X64Reg scratch)
{
  //	g_dsp.r[DSP_REG_SR] &= ~SR_CMP_MASK;
  const x64_oparg_t sr_reg = m_gpr.GetReg(DSP_REG_SR);
  common_x64_and(&m_code.emit, 16, sr_reg, common_x64_imm16(~SR_CMP_MASK));
  m_gpr.PutReg(DSP_REG_SR);
  Update_SR_Register(val, scratch);
}

// Updates SR based on a 64-bit value computed by result = val1 + val2 or result = val1 - val2
// Clobbers scratch
void DSPEmitter::UpdateSR64AddSub(X64Reg val1, X64Reg val2, X64Reg result, X64Reg scratch,
                                  bool subtract)
{
  const x64_oparg_t sr_reg = m_gpr.GetReg(DSP_REG_SR);
  // g_dsp.r[DSP_REG_SR] &= ~SR_CMP_MASK;
  common_x64_and(&m_code.emit, 16, sr_reg, common_x64_imm16(~SR_CMP_MASK));

  common_x64_cmp(&m_code.emit, 64, common_x64_r(val1), common_x64_r(result));
  // x86 ZF set if val1 == result
  // x86 CF set if val1 < result
  // Note that x86 uses a different definition of carry than the DSP

  // 0x01
  // g_dsp.r[DSP_REG_SR] |= SR_CARRY;
  // isCarryAdd = (val1 > result) => skip setting if (val <= result) => jump if ZF or CF => use JBE
  // isCarrySubtract = (val1 >= result) => skip setting if (val < result) => jump if CF => use JB
  x64_fixup_branch_t noCarry =
      common_x64_j_cc(&m_code.emit, subtract ? CC_B : CC_BE, X64_JUMP_SHORT);
  common_x64_or(&m_code.emit, 16, sr_reg, common_x64_imm16(SR_CARRY));
  common_x64_set_jump_target(&m_code.emit, noCarry);

  // 0x02 and 0x80
  // g_dsp.r[DSP_REG_SR] |= SR_OVERFLOW;
  // g_dsp.r[DSP_REG_SR] |= SR_OVERFLOW_STICKY;
  // Overflow (add) = ((val1 ^ res) & (val2 ^ res)) < 0
  // Overflow (sub) = ((val1 ^ res) & (-val2 ^ res)) < 0
  common_x64_mov(&m_code.emit, 64, common_x64_r(scratch), common_x64_r(val1));
  common_x64_xor(&m_code.emit, 64, common_x64_r(scratch), common_x64_r(result));

  if (subtract)
    common_x64_neg(&m_code.emit, 64, common_x64_r(val2));
  common_x64_xor(&m_code.emit, 64, common_x64_r(result), common_x64_r(val2));

  common_x64_test(&m_code.emit, 64, common_x64_r(scratch),
                  common_x64_r(result));  // Test scratch & value
  x64_fixup_branch_t noOverflow = common_x64_j_cc(&m_code.emit, CC_GE, X64_JUMP_SHORT);
  common_x64_or(&m_code.emit, 16, sr_reg, common_x64_imm16(SR_OVERFLOW | SR_OVERFLOW_STICKY));
  common_x64_set_jump_target(&m_code.emit, noOverflow);

  // Restore result and val2 -- TODO: does this really matter?
  common_x64_xor(&m_code.emit, 64, common_x64_r(result), common_x64_r(val2));
  if (subtract)
    common_x64_neg(&m_code.emit, 64, common_x64_r(val2));

  m_gpr.PutReg(DSP_REG_SR);
  Update_SR_Register(result, scratch);
}

// In: RAX: s16 _Value (middle)
void DSPEmitter::Update_SR_Register16(X64Reg val)
{
  const x64_oparg_t sr_reg = m_gpr.GetReg(DSP_REG_SR);
  common_x64_and(&m_code.emit, 16, sr_reg, common_x64_imm16(~SR_CMP_MASK));

  //	// 0x04
  //	if (_Value == 0) g_dsp.r[DSP_REG_SR] |= SR_ARITH_ZERO;
  common_x64_test(&m_code.emit, 16, common_x64_r(val), common_x64_r(val));
  x64_fixup_branch_t notZero = common_x64_j_cc(&m_code.emit, CC_NZ, X64_JUMP_SHORT);
  common_x64_or(&m_code.emit, 16, sr_reg, common_x64_imm16(SR_ARITH_ZERO | SR_TOP2BITS));
  x64_fixup_branch_t end = common_x64_j(&m_code.emit, X64_JUMP_SHORT);
  common_x64_set_jump_target(&m_code.emit, notZero);

  //	// 0x08
  //	if (_Value < 0) g_dsp.r[DSP_REG_SR] |= SR_SIGN;
  x64_fixup_branch_t greaterThanEqual = common_x64_j_cc(&m_code.emit, CC_GE, X64_JUMP_SHORT);
  common_x64_or(&m_code.emit, 16, sr_reg, common_x64_imm16(SR_SIGN));
  common_x64_set_jump_target(&m_code.emit, greaterThanEqual);

  //	// 0x20 - Checks if top bits of m are equal
  //	if ((((u16)_Value >> 14) == 0) || (((u16)_Value >> 14) == 3))
  common_x64_shr(&m_code.emit, 16, common_x64_r(val), common_x64_imm8(14));
  common_x64_test(&m_code.emit, 16, common_x64_r(val), common_x64_r(val));
  x64_fixup_branch_t isZero = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_SHORT);
  common_x64_cmp(&m_code.emit, 16, common_x64_r(val), common_x64_imm16(3));
  x64_fixup_branch_t notThree = common_x64_j_cc(&m_code.emit, CC_NE, X64_JUMP_SHORT);
  common_x64_set_jump_target(&m_code.emit, isZero);
  //		g_dsp.r[DSP_REG_SR] |= SR_TOP2BITS;
  common_x64_or(&m_code.emit, 16, sr_reg, common_x64_imm16(SR_TOP2BITS));
  common_x64_set_jump_target(&m_code.emit, notThree);
  common_x64_set_jump_target(&m_code.emit, end);
  m_gpr.PutReg(DSP_REG_SR);
}

// In: RAX: s16 _Value (middle)
// In: RDX: s64 _FullValue
// Clobbers scratch
void DSPEmitter::Update_SR_Register16_OverS32(X64Reg val, X64Reg full_val, X64Reg scratch)
{
  Update_SR_Register16(val);

  const x64_oparg_t sr_reg = m_gpr.GetReg(DSP_REG_SR);

  //	// 0x10
  //	if (_FullValue != (s32)_FullValue) g_dsp.r[DSP_REG_SR] |= SR_OVER_S32;
  common_x64_movsx(&m_code.emit, 64, 32, scratch, common_x64_r(full_val));
  common_x64_cmp(&m_code.emit, 64, common_x64_r(scratch), common_x64_r(full_val));
  x64_fixup_branch_t noOverS32 = common_x64_j_cc(&m_code.emit, CC_E, X64_JUMP_SHORT);
  common_x64_or(&m_code.emit, 16, sr_reg, common_x64_imm16(SR_OVER_S32));
  common_x64_set_jump_target(&m_code.emit, noOverS32);

  m_gpr.PutReg(DSP_REG_SR);
}

}  // namespace DSP::JIT::x64
