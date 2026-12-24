// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/DSP/Jit/x64/DSPEmitter.h"

#include "Common/CommonTypes.h"

#include "Core/DSP/DSPAnalyzer.h"
#include "Core/DSP/DSPCore.h"
#include "Core/DSP/DSPTables.h"


namespace DSP::JIT::x64
{
void DSPEmitter::ReJitConditional(const UDSPInstruction opc,
                                  void (DSPEmitter::*conditional_fn)(UDSPInstruction))
{
  u8 cond = opc & 0xf;
  if (cond == 0xf)  // Always true.
  {
    (this->*conditional_fn)(opc);
    return;
  }

  dsp_op_read_reg(DSP_REG_SR, EAX);

  switch (cond)
  {
  case 0x0:  // GE - Greater Equal
  case 0x1:  // L - Less
    common_x64_lea(&m_code.emit, 16, EDX, common_x64_mscaled(EAX, SCALE_4, 0));
    common_x64_xor(&m_code.emit, 16, common_x64_r(EAX), common_x64_r(EDX));
    common_x64_test(&m_code.emit, 16, common_x64_r(EAX), common_x64_imm16(8));
    break;
  case 0x2:  // G - Greater
  case 0x3:  // LE - Less Equal
    common_x64_lea(&m_code.emit, 16, EDX, common_x64_mscaled(EAX, SCALE_4, 0));
    common_x64_xor(&m_code.emit, 16, common_x64_r(EAX), common_x64_r(EDX));
    common_x64_add(&m_code.emit, 16, common_x64_r(EAX), common_x64_r(EAX));
    common_x64_or(&m_code.emit, 16, common_x64_r(EAX), common_x64_r(EDX));
    common_x64_test(&m_code.emit, 16, common_x64_r(EAX), common_x64_imm16(0x10));
    break;
  case 0x4:  // NZ - Not Zero
  case 0x5:  // Z - Zero
    common_x64_test(&m_code.emit, 16, common_x64_r(EAX), common_x64_imm16(SR_ARITH_ZERO));
    break;
  case 0x6:  // NC - Not carry
  case 0x7:  // C - Carry
    common_x64_test(&m_code.emit, 16, common_x64_r(EAX), common_x64_imm16(SR_CARRY));
    break;
  case 0x8:  // ? - Not over s32
  case 0x9:  // ? - Over s32
    common_x64_test(&m_code.emit, 16, common_x64_r(EAX), common_x64_imm16(SR_OVER_S32));
    break;
  case 0xa:  // ?
  case 0xb:  // ?
    // We want to test this expression, which corresponds to xB:
    // (!(IsSRFlagSet(SR_OVER_S32) || IsSRFlagSet(SR_TOP2BITS))) || IsSRFlagSet(SR_ARITH_ZERO)
    // The xB expression is used due to even instructions (i.e. xA) looking for the expression to
    // evaluate to false, while odd ones look for it to be true.

    // Since SR_OVER_S32 is bit 4 (0x10) and SR_TOP2BITS is bit 5 (0x20),
    // set EDX to 2*EAX, so that SR_OVER_S32 is in bit 5 of EDX.
    common_x64_lea(&m_code.emit, 16, EDX, common_x64_mreg_sum(EAX, EAX));
    // Now OR them together, so bit 5 of EDX is
    // (IsSRFlagSet(SR_OVER_S32) || IsSRFlagSet(SR_TOP2BITS))
    common_x64_or(&m_code.emit, 16, common_x64_r(EDX), common_x64_r(EAX));
    // EDX bit 5 is !(IsSRFlagSet(SR_OVER_S32) || IsSRFlagSet(SR_TOP2BITS))
    common_x64_not(&m_code.emit, 16, common_x64_r(EDX));
    // SR_ARITH_ZERO is bit 2 (0x04).  We want that in bit 5, so shift left by 3.
    common_x64_shl(&m_code.emit, 16, common_x64_r(EAX), common_x64_imm8(3));
    // Bit 5 of EAX is IsSRFlagSet(SR_OVER_S32), so or-ing EDX with EAX gives our target expression.
    common_x64_or(&m_code.emit, 16, common_x64_r(EDX), common_x64_r(EAX));
    // Test bit 5
    common_x64_test(&m_code.emit, 16, common_x64_r(EDX), common_x64_imm16(0x20));
    break;
  case 0xc:  // LNZ  - Logic Not Zero
  case 0xd:  // LZ - Logic Zero
    common_x64_test(&m_code.emit, 16, common_x64_r(EAX), common_x64_imm16(SR_LOGIC_ZERO));
    break;
  case 0xe:  // O - Overflow
    common_x64_test(&m_code.emit, 16, common_x64_r(EAX), common_x64_imm16(SR_OVERFLOW));
    break;
  }
  DSPJitRegCache c1(m_gpr);
  CCFlags flag;
  if (cond == 0xe)  // Overflow, special case as there is no inverse case
    flag = CC_Z;
  else if ((cond & 1) == 0)  // Even conditions run if the bit is zero, so jump if it IS NOT zero
    flag = CC_NZ;
  else  // Odd conditions run if the bit IS NOT zero, so jump if it IS zero
    flag = CC_Z;
  x64_fixup_branch_t skip_code = common_x64_j_cc(&m_code.emit, flag, X64_JUMP_NEAR);
  (this->*conditional_fn)(opc);
  m_gpr.FlushRegs(c1);
  common_x64_set_jump_target(&m_code.emit, skip_code);
}

void DSPEmitter::WriteBranchExit()
{
  DSPJitRegCache c(m_gpr);
  m_gpr.SaveRegs();
  if (dsp_analyzer_is_idle_skip(m_dsp_core.DSPState().GetAnalyzer(), m_start_address))
  {
    common_x64_mov(&m_code.emit, 16, common_x64_r(EAX), common_x64_imm16(0x1000));
  }
  else
  {
    /* a block of the branch alone takes a cycle too, or the dispatcher runs it for ever */
    const u16 size = m_block_size[m_start_address];
    common_x64_mov(&m_code.emit, 16, common_x64_r(EAX), common_x64_imm16(size ? size : 1));
  }
  common_x64_jmp(&m_code.emit, m_return_dispatcher, false);
  m_gpr.LoadRegs(false);
  m_gpr.FlushRegs(c, false);
}

void DSPEmitter::WriteBlockLink(u16 dest)
{
  // Jump directly to the called block if it has already been compiled.
  if (!(dest >= m_start_address && dest <= m_compile_pc))
  {
    if (m_block_links[dest] != nullptr)
    {
      m_gpr.FlushRegs();
      // Check if we have enough cycles to execute the next block
      common_x64_mov(&m_code.emit, 64, common_x64_r(RAX), common_x64_imm_ptr(&m_cycles_left));
      common_x64_mov(&m_code.emit, 16, common_x64_r(ECX), common_x64_mat_r(RAX));
      common_x64_cmp(&m_code.emit, 16, common_x64_r(ECX),
                     common_x64_imm16(m_block_size[m_start_address] + m_block_size[dest]));
      x64_fixup_branch_t notEnoughCycles = common_x64_j_cc(&m_code.emit, CC_BE, X64_JUMP_SHORT);

      common_x64_sub(&m_code.emit, 16, common_x64_r(ECX),
                     common_x64_imm16(m_block_size[m_start_address]));
      common_x64_mov(&m_code.emit, 16, common_x64_mat_r(RAX), common_x64_r(ECX));
      common_x64_jmp(&m_code.emit, m_block_links[dest], false);
      common_x64_set_jump_target(&m_code.emit, notEnoughCycles);
    }
    else
    {
      // The destination has not been compiled yet.  Add it to the list
      // of blocks that this block is waiting on.
      AddUnresolvedJump(m_start_address, dest);
    }
  }
}

void DSPEmitter::r_jcc(const UDSPInstruction opc)
{
  const u16 dest = m_dsp_core.DSPState().ReadIMEM(m_compile_pc + 1);
  const DSPOPCTemplate* opcode = GetOpTemplate(opc);

  // If the block is unconditional, attempt to link block
  if (opcode->uncond_branch)
    WriteBlockLink(dest);
  common_x64_mov(&m_code.emit, 16, M_SDSP_pc(), common_x64_imm16(dest));
  WriteBranchExit();
}
// Generic jmp implementation
// Jcc addressA
// 0000 0010 1001 cccc
// aaaa aaaa aaaa aaaa
// Jump to addressA if condition cc has been met. Set program counter to
// address represented by value that follows this "jmp" instruction.
// NOTE: Cannot use FallBackToInterpreter(opc) here because of the need to write branch exit
void DSPEmitter::jcc(const UDSPInstruction opc)
{
  common_x64_mov(&m_code.emit, 16, M_SDSP_pc(), common_x64_imm16(m_compile_pc + 2));
  ReJitConditional(opc, &DSPEmitter::r_jcc);
}

void DSPEmitter::r_jmprcc(const UDSPInstruction opc)
{
  u8 reg = (opc >> 5) & 0x7;
  // reg can only be DSP_REG_ARx and DSP_REG_IXx now,
  // no need to handle DSP_REG_STx.
  dsp_op_read_reg(reg, RAX);
  common_x64_mov(&m_code.emit, 16, M_SDSP_pc(), common_x64_r(EAX));
  WriteBranchExit();
}
// Generic jmpr implementation
// JRcc $R
// 0001 0111 rrr0 cccc
// Jump to address if condition cc has been met. Set program counter to
// a value from register $R.
// NOTE: Cannot use FallBackToInterpreter(opc) here because of the need to write branch exit
void DSPEmitter::jmprcc(const UDSPInstruction opc)
{
  common_x64_mov(&m_code.emit, 16, M_SDSP_pc(), common_x64_imm16(m_compile_pc + 1));
  ReJitConditional(opc, &DSPEmitter::r_jmprcc);
}

void DSPEmitter::r_call(const UDSPInstruction opc)
{
  common_x64_mov(&m_code.emit, 16, common_x64_r(DX), common_x64_imm16(m_compile_pc + 2));
  dsp_reg_store_stack(StackRegister::Call);
  const u16 dest = m_dsp_core.DSPState().ReadIMEM(m_compile_pc + 1);
  const DSPOPCTemplate* opcode = GetOpTemplate(opc);

  // If the block is unconditional, attempt to link block
  if (opcode->uncond_branch)
    WriteBlockLink(dest);
  common_x64_mov(&m_code.emit, 16, M_SDSP_pc(), common_x64_imm16(dest));
  WriteBranchExit();
}
// Generic call implementation
// CALLcc addressA
// 0000 0010 1011 cccc
// aaaa aaaa aaaa aaaa
// Call function if condition cc has been met. Push program counter of
// instruction following "call" to $st0. Set program counter to address
// represented by value that follows this "call" instruction.
// NOTE: Cannot use FallBackToInterpreter(opc) here because of the need to write branch exit
void DSPEmitter::call(const UDSPInstruction opc)
{
  common_x64_mov(&m_code.emit, 16, M_SDSP_pc(), common_x64_imm16(m_compile_pc + 2));
  ReJitConditional(opc, &DSPEmitter::r_call);
}

void DSPEmitter::r_callr(const UDSPInstruction opc)
{
  u8 reg = (opc >> 5) & 0x7;
  common_x64_mov(&m_code.emit, 16, common_x64_r(DX), common_x64_imm16(m_compile_pc + 1));
  dsp_reg_store_stack(StackRegister::Call);
  dsp_op_read_reg(reg, RAX);
  common_x64_mov(&m_code.emit, 16, M_SDSP_pc(), common_x64_r(EAX));
  WriteBranchExit();
}
// Generic callr implementation
// CALLRcc $R
// 0001 0111 rrr1 cccc
// Call function if condition cc has been met. Push program counter of
// instruction following "call" to call stack $st0. Set program counter to
// register $R.
// NOTE: Cannot use FallBackToInterpreter(opc) here because of the need to write branch exit
void DSPEmitter::callr(const UDSPInstruction opc)
{
  common_x64_mov(&m_code.emit, 16, M_SDSP_pc(), common_x64_imm16(m_compile_pc + 1));
  ReJitConditional(opc, &DSPEmitter::r_callr);
}

void DSPEmitter::r_ifcc(const UDSPInstruction opc)
{
  common_x64_mov(&m_code.emit, 16, M_SDSP_pc(), common_x64_imm16(m_compile_pc + 1));
}
// Generic if implementation
// IFcc
// 0000 0010 0111 cccc
// Execute following opcode if the condition has been met.
// NOTE: Cannot use FallBackToInterpreter(opc) here because of the need to write branch exit
void DSPEmitter::ifcc(const UDSPInstruction opc)
{
  const auto& state = m_dsp_core.DSPState();
  const u16 address = m_compile_pc + 1;
  const DSPOPCTemplate* const op_template = GetOpTemplate(state.ReadIMEM(address));

  common_x64_mov(&m_code.emit, 16, M_SDSP_pc(), common_x64_imm16(address + op_template->size));
  ReJitConditional(opc, &DSPEmitter::r_ifcc);
  WriteBranchExit();
}

void DSPEmitter::r_ret(const UDSPInstruction opc)
{
  dsp_reg_load_stack(StackRegister::Call);
  common_x64_mov(&m_code.emit, 16, M_SDSP_pc(), common_x64_r(DX));
  WriteBranchExit();
}

// Generic ret implementation
// RETcc
// 0000 0010 1101 cccc
// Return from subroutine if condition cc has been met. Pops stored PC
// from call stack $st0 and sets $pc to this location.
// NOTE: Cannot use FallBackToInterpreter(opc) here because of the need to write branch exit
void DSPEmitter::ret(const UDSPInstruction opc)
{
  common_x64_mov(&m_code.emit, 16, M_SDSP_pc(), common_x64_imm16(m_compile_pc + 1));
  ReJitConditional(opc, &DSPEmitter::r_ret);
}

void DSPEmitter::r_rti(const UDSPInstruction opc)
{
  //	g_dsp.r[DSP_REG_SR] = dsp_reg_load_stack(StackRegister::Data);
  dsp_reg_load_stack(StackRegister::Data);
  dsp_op_write_reg(DSP_REG_SR, RDX);
  //	g_dsp.pc = dsp_reg_load_stack(StackRegister::Call);
  dsp_reg_load_stack(StackRegister::Call);
  common_x64_mov(&m_code.emit, 16, M_SDSP_pc(), common_x64_r(DX));
  WriteBranchExit();
}

// RTIcc
// 0000 0010 1111 1111
// Return from exception. Pops stored status register $sr from data stack
// $st1 and program counter PC from call stack $st0 and sets $pc to this
// location.
// This instruction has a conditional form, but it is not used by any official ucode.
// NOTE: Cannot use FallBackToInterpreter(opc) here because of the need to write branch exit
void DSPEmitter::rti(const UDSPInstruction opc)
{
  common_x64_mov(&m_code.emit, 16, M_SDSP_pc(), common_x64_imm16(m_compile_pc + 1));
  ReJitConditional(opc, &DSPEmitter::r_rti);
}

// HALT
// 0000 0000 0010 0001
// Stops execution of DSP code. Sets bit DSP_CR_HALT in register DREG_CR.
void DSPEmitter::halt(const UDSPInstruction)
{
  common_x64_or(&m_code.emit, 16, M_SDSP_control_reg(), common_x64_imm16(CR_HALT));
  //	g_dsp.pc = dsp_reg_load_stack(StackRegister::Call);
  dsp_reg_load_stack(StackRegister::Call);
  common_x64_mov(&m_code.emit, 16, M_SDSP_pc(), common_x64_r(DX));
}

// LOOP handling: Loop stack is used to control execution of repeated blocks of
// instructions. Whenever there is value on stack $st2 and current PC is equal
// value at $st2, then value at stack $st3 is decremented. If value is not zero
// then PC is modified with value from call stack $st0. Otherwise values from
// call stack $st0 and both loop stacks $st2 and $st3 are popped and execution
// continues at next opcode.
void DSPEmitter::HandleLoop()
{
  common_x64_movzx(&m_code.emit, 32, 16, EAX, M_SDSP_r_st(2));
  common_x64_movzx(&m_code.emit, 32, 16, ECX, M_SDSP_r_st(3));

  common_x64_test(&m_code.emit, 32, common_x64_r(RCX), common_x64_r(RCX));
  x64_fixup_branch_t rLoopCntG = common_x64_j_cc(&m_code.emit, CC_E, X64_JUMP_NEAR);
  common_x64_cmp(&m_code.emit, 16, common_x64_r(RAX), common_x64_imm16(m_compile_pc - 1));
  x64_fixup_branch_t rLoopAddrG = common_x64_j_cc(&m_code.emit, CC_NE, X64_JUMP_NEAR);

  common_x64_sub(&m_code.emit, 16, M_SDSP_r_st(3), common_x64_imm16(1));
  common_x64_cmp(&m_code.emit, 16, M_SDSP_r_st(3), common_x64_imm16(0));

  x64_fixup_branch_t loadStack = common_x64_j_cc(&m_code.emit, CC_E, X64_JUMP_NEAR);
  common_x64_movzx(&m_code.emit, 32, 16, ECX, M_SDSP_r_st(0));
  common_x64_mov(&m_code.emit, 16, M_SDSP_pc(), common_x64_r(RCX));
  x64_fixup_branch_t loopUpdated = common_x64_j(&m_code.emit, X64_JUMP_NEAR);

  common_x64_set_jump_target(&m_code.emit, loadStack);
  DSPJitRegCache c(m_gpr);
  dsp_reg_load_stack(StackRegister::Call);
  dsp_reg_load_stack(StackRegister::LoopAddress);
  dsp_reg_load_stack(StackRegister::LoopCounter);
  m_gpr.FlushRegs(c);

  common_x64_set_jump_target(&m_code.emit, loopUpdated);
  common_x64_set_jump_target(&m_code.emit, rLoopAddrG);
  common_x64_set_jump_target(&m_code.emit, rLoopCntG);
}

// LOOP $R
// 0000 0000 010r rrrr
// Repeatedly execute following opcode until counter specified by value
// from register $R reaches zero. Each execution decrement counter. Register
// $R remains unchanged. If register $R is set to zero at the beginning of loop
// then looped instruction will not get executed.
// Actually, this instruction simply prepares the loop stacks for the above.
// The looping hardware takes care of the rest.
void DSPEmitter::loop(const UDSPInstruction opc)
{
  u16 reg = opc & 0x1f;
  //	u16 cnt = g_dsp.r[reg];
  dsp_op_read_reg(reg, RDX, RegisterExtension::Zero);
  u16 loop_pc = m_compile_pc + 1;

  common_x64_test(&m_code.emit, 16, common_x64_r(EDX), common_x64_r(EDX));
  DSPJitRegCache c(m_gpr);
  x64_fixup_branch_t cnt = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_NEAR);
  dsp_reg_store_stack(StackRegister::LoopCounter);
  common_x64_mov(&m_code.emit, 16, common_x64_r(RDX), common_x64_imm16(m_compile_pc + 1));
  dsp_reg_store_stack(StackRegister::Call);
  common_x64_mov(&m_code.emit, 16, common_x64_r(RDX), common_x64_imm16(loop_pc));
  dsp_reg_store_stack(StackRegister::LoopAddress);
  m_gpr.FlushRegs(c);
  common_x64_mov(&m_code.emit, 16, M_SDSP_pc(), common_x64_imm16(m_compile_pc + 1));
  x64_fixup_branch_t exit = common_x64_j(&m_code.emit, X64_JUMP_NEAR);

  common_x64_set_jump_target(&m_code.emit, cnt);
  // dsp_skip_inst();
  const auto& state = m_dsp_core.DSPState();
  common_x64_mov(&m_code.emit, 16, M_SDSP_pc(),
                 common_x64_imm16(loop_pc + GetOpTemplate(state.ReadIMEM(loop_pc))->size));
  WriteBranchExit();
  m_gpr.FlushRegs(c, false);
  common_x64_set_jump_target(&m_code.emit, exit);
}

// LOOPI #I
// 0001 0000 iiii iiii
// Repeatedly execute following opcode until counter specified by
// immediate value I reaches zero. Each execution decrement counter. If
// immediate value I is set to zero at the beginning of loop then looped
// instruction will not get executed.
// Actually, this instruction simply prepares the loop stacks for the above.
// The looping hardware takes care of the rest.
void DSPEmitter::loopi(const UDSPInstruction opc)
{
  u16 cnt = opc & 0xff;
  u16 loop_pc = m_compile_pc + 1;

  if (cnt)
  {
    common_x64_mov(&m_code.emit, 16, common_x64_r(RDX), common_x64_imm16(m_compile_pc + 1));
    dsp_reg_store_stack(StackRegister::Call);
    common_x64_mov(&m_code.emit, 16, common_x64_r(RDX), common_x64_imm16(loop_pc));
    dsp_reg_store_stack(StackRegister::LoopAddress);
    common_x64_mov(&m_code.emit, 16, common_x64_r(RDX), common_x64_imm16(cnt));
    dsp_reg_store_stack(StackRegister::LoopCounter);

    common_x64_mov(&m_code.emit, 16, M_SDSP_pc(), common_x64_imm16(m_compile_pc + 1));
  }
  else
  {
    // dsp_skip_inst();
    const auto& state = m_dsp_core.DSPState();
    common_x64_mov(&m_code.emit, 16, M_SDSP_pc(),
                   common_x64_imm16(loop_pc + GetOpTemplate(state.ReadIMEM(loop_pc))->size));
    WriteBranchExit();
  }
}

// BLOOP $R, addrA
// 0000 0000 011r rrrr
// aaaa aaaa aaaa aaaa
// Repeatedly execute block of code starting at following opcode until
// counter specified by value from register $R reaches zero. Block ends at
// specified address addrA inclusive, ie. opcode at addrA is the last opcode
// included in loop. Counter is pushed on loop stack $st3, end of block address
// is pushed on loop stack $st2 and repeat address is pushed on call stack $st0.
// Up to 4 nested loops are allowed.
void DSPEmitter::bloop(const UDSPInstruction opc)
{
  const u16 reg = opc & 0x1f;
  //	u16 cnt = g_dsp.r[reg];
  dsp_op_read_reg(reg, RDX, RegisterExtension::Zero);
  const u16 loop_pc = m_dsp_core.DSPState().ReadIMEM(m_compile_pc + 1);

  common_x64_test(&m_code.emit, 16, common_x64_r(EDX), common_x64_r(EDX));
  DSPJitRegCache c(m_gpr);
  x64_fixup_branch_t cnt = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_NEAR);
  dsp_reg_store_stack(StackRegister::LoopCounter);
  common_x64_mov(&m_code.emit, 16, common_x64_r(RDX), common_x64_imm16(m_compile_pc + 2));
  dsp_reg_store_stack(StackRegister::Call);
  common_x64_mov(&m_code.emit, 16, common_x64_r(RDX), common_x64_imm16(loop_pc));
  dsp_reg_store_stack(StackRegister::LoopAddress);
  common_x64_mov(&m_code.emit, 16, M_SDSP_pc(), common_x64_imm16(m_compile_pc + 2));
  m_gpr.FlushRegs(c, true);
  x64_fixup_branch_t exit = common_x64_j(&m_code.emit, X64_JUMP_NEAR);

  common_x64_set_jump_target(&m_code.emit, cnt);
  // g_dsp.pc = loop_pc;
  // dsp_skip_inst();
  const auto& state = m_dsp_core.DSPState();
  common_x64_mov(&m_code.emit, 16, M_SDSP_pc(),
                 common_x64_imm16(loop_pc + GetOpTemplate(state.ReadIMEM(loop_pc))->size));
  WriteBranchExit();
  m_gpr.FlushRegs(c, false);
  common_x64_set_jump_target(&m_code.emit, exit);
}

// BLOOPI #I, addrA
// 0001 0001 iiii iiii
// aaaa aaaa aaaa aaaa
// Repeatedly execute block of code starting at following opcode until
// counter specified by immediate value I reaches zero. Block ends at specified
// address addrA inclusive, ie. opcode at addrA is the last opcode included in
// loop. Counter is pushed on loop stack $st3, end of block address is pushed
// on loop stack $st2 and repeat address is pushed on call stack $st0. Up to 4
// nested loops are allowed.
void DSPEmitter::bloopi(const UDSPInstruction opc)
{
  const auto& state = m_dsp_core.DSPState();
  const u16 cnt = opc & 0xff;
  //	u16 loop_pc = dsp_fetch_code();
  const u16 loop_pc = state.ReadIMEM(m_compile_pc + 1);

  if (cnt != 0)
  {
    common_x64_mov(&m_code.emit, 16, common_x64_r(RDX), common_x64_imm16(m_compile_pc + 2));
    dsp_reg_store_stack(StackRegister::Call);
    common_x64_mov(&m_code.emit, 16, common_x64_r(RDX), common_x64_imm16(loop_pc));
    dsp_reg_store_stack(StackRegister::LoopAddress);
    common_x64_mov(&m_code.emit, 16, common_x64_r(RDX), common_x64_imm16(cnt));
    dsp_reg_store_stack(StackRegister::LoopCounter);

    common_x64_mov(&m_code.emit, 16, M_SDSP_pc(), common_x64_imm16(m_compile_pc + 2));
  }
  else
  {
    // g_dsp.pc = loop_pc;
    // dsp_skip_inst();
    common_x64_mov(&m_code.emit, 16, M_SDSP_pc(),
                   common_x64_imm16(loop_pc + GetOpTemplate(state.ReadIMEM(loop_pc))->size));
    WriteBranchExit();
  }
}

}  // namespace DSP::JIT::x64
