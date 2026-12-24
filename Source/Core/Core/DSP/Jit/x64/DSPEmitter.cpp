// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/DSP/Jit/x64/DSPEmitter.h"

#include <algorithm>
#include <cstddef>
#include <cstring>

#include "Common/Assert.h"
#include "Common/BitUtils.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"

#include "Core/DSP/DSPAnalyzer.h"
#include "Core/DSP/DSPCore.h"
#include "Core/DSP/DSPHost.h"
#include "Core/DSP/DSPTables.h"
#include "Core/DSP/Interpreter/DSPInterpreter.h"
#include "Core/DSP/Jit/x64/DSPJitTables.h"


namespace DSP::JIT::x64
{
constexpr size_t COMPILED_CODE_SIZE = 2097152;
constexpr size_t MAX_BLOCK_SIZE = 250;
constexpr u16 DSP_IDLE_SKIP_CYCLES = 0x1000;

DSPEmitter::DSPEmitter(DSPCore& dsp)
    : m_compile_status_register{SR_INT_ENABLE | SR_EXT_INT_ENABLE}, m_dsp_core{dsp}
{
  ResetUnresolvedJumps();
  x64::InitInstructionTables();
  common_x64_block_alloc_code_space(&m_code, COMPILED_CODE_SIZE);

  CompileDispatcher();
  m_stub_entry_point = CompileStub();

  // Clear all of the block references
  for (size_t i = 0; i < MAX_BLOCKS; i++)
    m_blocks[i] = (DSPCompiledCode)m_stub_entry_point;
}

void DSPEmitter::ResetUnresolvedJumps()
{
  for (u32 i = 0; i < MAX_UNRESOLVED_JUMPS; i++)
    m_jump_pool[i].next = i + 1 < MAX_UNRESOLVED_JUMPS ? i + 1 : NO_JUMP;
  m_free_jump = 0;
  m_waiting_jumps = 0;
  for (size_t i = 0; i < MAX_BLOCKS; i++)
    m_unresolved_jumps[i] = NO_JUMP;
}

void DSPEmitter::ClearUnresolvedJumps(u16 block)
{
  u32 node = m_unresolved_jumps[block];
  while (node != NO_JUMP)
  {
    const u32 next = m_jump_pool[node].next;
    m_jump_pool[node].next = m_free_jump;
    m_free_jump = node;
    m_waiting_jumps--;
    node = next;
  }
  m_unresolved_jumps[block] = NO_JUMP;
}

void DSPEmitter::AddUnresolvedJump(u16 block, u16 dest)
{
  u32* link = &m_unresolved_jumps[block];
  u32 node = m_free_jump;

  // A full pool only costs block linking: the jump keeps going through the dispatcher.
  if (node == NO_JUMP)
  {
    ERROR_LOG(DSPLLE, "Too many unresolved DSP JIT jumps, not linking %#06x", (unsigned)dest);
    return;
  }

  m_free_jump = m_jump_pool[node].next;
  m_waiting_jumps++;
  m_jump_pool[node].dest = dest;
  m_jump_pool[node].next = NO_JUMP;
  while (*link != NO_JUMP)
    link = &m_jump_pool[*link].next;
  *link = node;
}

u32 DSPEmitter::RemoveUnresolvedJumps(u16 block, u16 dest)
{
  u32* link = &m_unresolved_jumps[block];
  u32 removed = 0;

  while (*link != NO_JUMP)
  {
    const u32 node = *link;
    if (m_jump_pool[node].dest == dest)
    {
      *link = m_jump_pool[node].next;
      m_jump_pool[node].next = m_free_jump;
      m_free_jump = node;
      m_waiting_jumps--;
      removed++;
    }
    else
    {
      link = &m_jump_pool[node].next;
    }
  }
  return removed;
}

DSPEmitter::~DSPEmitter()
{
  common_x64_block_free_code_space(&m_code);
}

u16 DSPEmitter::RunCycles(u16 cycles)
{
  if (retro_atomic_exchange_int(&m_dsp_core.DSPState().external_interrupt_waiting, 0))
  {
    m_dsp_core.CheckExternalInterrupt();
    m_dsp_core.CheckExceptions();
  }

  m_cycles_left = cycles;
  auto exec_addr = (DSPCompiledCode)m_enter_dispatcher;
  exec_addr();

  if (m_dsp_core.DSPState().reset_dspjit_codespace)
    ClearIRAMandDSPJITCodespaceReset();

  return m_cycles_left;
}

void DSPEmitter::DoState(pointer_wrap_t* p)
{
  POINTER_WRAP_DO(p, m_cycles_left);
}

void DSPEmitter::ClearIRAM()
{
  for (size_t i = 0; i < DSP_IRAM_SIZE; i++)
  {
    m_blocks[i] = (DSPCompiledCode)m_stub_entry_point;
    m_block_links[i] = nullptr;
    m_block_size[i] = 0;
    ClearUnresolvedJumps(static_cast<u16>(i));
  }
  m_dsp_core.DSPState().reset_dspjit_codespace = true;
}

void DSPEmitter::ClearIRAMandDSPJITCodespaceReset()
{
  common_x64_block_clear_code_space(&m_code);
  CompileDispatcher();
  m_stub_entry_point = CompileStub();

  for (size_t i = 0; i < MAX_BLOCKS; i++)
  {
    m_blocks[i] = (DSPCompiledCode)m_stub_entry_point;
    m_block_links[i] = nullptr;
    m_block_size[i] = 0;
  }
  ResetUnresolvedJumps();
  m_dsp_core.DSPState().reset_dspjit_codespace = false;
}

static u32 CheckExceptionsThunk(DSPCore& dsp)
{
  return dsp.CheckExceptions() ? 1u : 0u;
}

// Must go out of block if exception is detected
void DSPEmitter::checkExceptions(u32 retval)
{
  // Check for interrupts and exceptions
  common_x64_test(&m_code.emit, 8, M_SDSP_exceptions(), common_x64_imm8(0xff));
  x64_fixup_branch_t skipCheck = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_NEAR);

  common_x64_mov(&m_code.emit, 16, M_SDSP_pc(), common_x64_imm16(m_compile_pc));

  DSPJitRegCache c(m_gpr);
  m_gpr.SaveRegs();
  common_x64_abi_call_function_p(&m_code.emit, (const void*)CheckExceptionsThunk, &m_dsp_core);
  common_x64_test(&m_code.emit, 32, common_x64_r(ABI_RETURN), common_x64_r(ABI_RETURN));
  x64_fixup_branch_t skip_return = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_SHORT);
  common_x64_mov(&m_code.emit, 32, common_x64_r(EAX), common_x64_imm32(retval));
  common_x64_jmp(&m_code.emit, m_return_dispatcher, false);
  common_x64_set_jump_target(&m_code.emit, skip_return);
  m_gpr.LoadRegs(false);
  m_gpr.FlushRegs(c, false);

  common_x64_set_jump_target(&m_code.emit, skipCheck);
}

bool DSPEmitter::FlagsNeeded() const
{
  const dsp_analyzer_t* const analyzer = m_dsp_core.DSPState().GetAnalyzer();

  return !dsp_analyzer_is_start_of_instruction(analyzer, m_compile_pc) ||
         dsp_analyzer_is_update_sr(analyzer, m_compile_pc);
}

void DSPEmitter::FallBackToInterpreter(UDSPInstruction inst)
{
  const DSPOPCTemplate* const op_template = GetOpTemplate(inst);

  if (op_template->reads_pc)
  {
    // Increment PC - we shouldn't need to do this for every instruction. only for branches and end
    // of block.
    // Fallbacks to interpreter need this for fetching immediate values

    common_x64_mov(&m_code.emit, 16, M_SDSP_pc(), common_x64_imm16(m_compile_pc + 1));
  }

  // Fall back to interpreter
  const dspint_fn_t interpreter_function = dspint_get_op(inst);

  m_gpr.PushRegs();
  ASSERT_MSG(DSPLLE, interpreter_function != nullptr, "No function for %04x", (unsigned)inst);
  common_x64_abi_call_function_pc(&m_code.emit, (const void*)interpreter_function,
                                  m_dsp_core.GetInterpreter(), inst);
  m_gpr.PopRegs();
}

void DSPEmitter::EmitInstruction(UDSPInstruction inst)
{
  const DSPOPCTemplate* const op_template = GetOpTemplate(inst);
  bool ext_is_jit = false;

  // Call extended
  if (op_template->extended)
  {
    const auto jit_function = GetExtOp(inst);

    if (jit_function)
    {
      (this->*jit_function)(inst);
      ext_is_jit = true;
    }
    else
    {
      // Fall back to interpreter
      m_gpr.PushRegs();
      common_x64_abi_call_function_pc(&m_code.emit, (const void*)(dspint_get_ext_op(inst)),
                                      m_dsp_core.GetInterpreter(), inst);
      m_gpr.PopRegs();
      INFO_LOG(DSPLLE, "Instruction not JITed(ext part): %04x", (unsigned)inst);
      ext_is_jit = false;
    }
  }

  // Main instruction
  const auto jit_function = GetOp(inst);
  if (jit_function)
  {
    (this->*jit_function)(inst);
  }
  else
  {
    FallBackToInterpreter(inst);
    INFO_LOG(DSPLLE, "Instruction not JITed(main part): %04x", (unsigned)inst);
  }

  // Backlog
  if (op_template->extended)
  {
    if (!ext_is_jit)
    {
      // need to call the online cleanup function because
      // the writeBackLog gets populated at runtime
      m_gpr.PushRegs();
      common_x64_abi_call_function_p(&m_code.emit, (const void*)dspint_apply_write_back_log,
                                     m_dsp_core.GetInterpreter());
      m_gpr.PopRegs();
    }
    else
    {
      popExtValueToReg();
    }
  }
}

void DSPEmitter::Compile(u16 start_addr)
{
  // Remember the current block address for later
  m_start_address = start_addr;
  ClearUnresolvedJumps(start_addr);

  const u8* entryPoint = common_x64_align_code16(&m_code.emit);

  m_gpr.LoadRegs();

  m_block_link_entry = common_x64_get_code_ptr(&m_code.emit);

  m_compile_pc = start_addr;
  bool fixup_pc = false;
  m_block_size[start_addr] = 0;

  const dsp_analyzer_t* const analyzer = m_dsp_core.DSPState().GetAnalyzer();
  while (m_compile_pc < start_addr + MAX_BLOCK_SIZE)
  {
    if (dsp_analyzer_is_check_exceptions(analyzer, m_compile_pc))
      checkExceptions(m_block_size[start_addr]);

    const UDSPInstruction inst = m_dsp_core.DSPState().ReadIMEM(m_compile_pc);
    const DSPOPCTemplate* opcode = GetOpTemplate(inst);

    EmitInstruction(inst);

    m_block_size[start_addr]++;
    m_compile_pc += opcode->size;

    // If the block was trying to link into itself, remove the link
    RemoveUnresolvedJumps(start_addr, m_compile_pc);

    fixup_pc = true;

    // Handle loop condition, only if current instruction was flagged as a loop destination
    // by the analyzer.
    if (dsp_analyzer_is_loop_end(analyzer, static_cast<u16>(m_compile_pc - 1u)))
    {
      common_x64_movzx(&m_code.emit, 32, 16, EAX, M_SDSP_r_st(2));
      common_x64_test(&m_code.emit, 32, common_x64_r(EAX), common_x64_r(EAX));
      x64_fixup_branch_t rLoopAddressExit = common_x64_j_cc(&m_code.emit, CC_LE, X64_JUMP_NEAR);

      common_x64_movzx(&m_code.emit, 32, 16, EAX, M_SDSP_r_st(3));
      common_x64_test(&m_code.emit, 32, common_x64_r(EAX), common_x64_r(EAX));
      x64_fixup_branch_t rLoopCounterExit = common_x64_j_cc(&m_code.emit, CC_LE, X64_JUMP_NEAR);

      if (!opcode->branch)
      {
        // branch insns update the g_dsp.pc
        common_x64_mov(&m_code.emit, 16, M_SDSP_pc(), common_x64_imm16(m_compile_pc));
      }

      // These functions branch and therefore only need to be called in the
      // end of each block and in this order
      DSPJitRegCache c(m_gpr);
      HandleLoop();
      m_gpr.SaveRegs();
      if (!Host::OnThread() && dsp_analyzer_is_idle_skip(analyzer, start_addr))
      {
        common_x64_mov(&m_code.emit, 16, common_x64_r(EAX), common_x64_imm16(DSP_IDLE_SKIP_CYCLES));
      }
      else
      {
        common_x64_mov(&m_code.emit, 16, common_x64_r(EAX),
                       common_x64_imm16(m_block_size[start_addr]));
      }
      common_x64_jmp(&m_code.emit, m_return_dispatcher, false);
      m_gpr.LoadRegs(false);
      m_gpr.FlushRegs(c, false);

      common_x64_set_jump_target(&m_code.emit, rLoopAddressExit);
      common_x64_set_jump_target(&m_code.emit, rLoopCounterExit);
    }

    if (opcode->branch)
    {
      // don't update g_dsp.pc -- the branch insn already did
      fixup_pc = false;
      if (opcode->uncond_branch)
      {
        break;
      }

      const auto jit_function = GetOp(inst);
      if (!jit_function)
      {
        // look at g_dsp.pc if we actually branched
        common_x64_mov(&m_code.emit, 16, common_x64_r(AX), M_SDSP_pc());
        common_x64_cmp(&m_code.emit, 16, common_x64_r(AX), common_x64_imm16(m_compile_pc));
        x64_fixup_branch_t rNoBranch = common_x64_j_cc(&m_code.emit, CC_Z, X64_JUMP_NEAR);

        DSPJitRegCache c(m_gpr);
        // don't update g_dsp.pc -- the branch insn already did
        m_gpr.SaveRegs();
        if (!Host::OnThread() && dsp_analyzer_is_idle_skip(analyzer, start_addr))
        {
          common_x64_mov(&m_code.emit, 16, common_x64_r(EAX),
                         common_x64_imm16(DSP_IDLE_SKIP_CYCLES));
        }
        else
        {
          common_x64_mov(&m_code.emit, 16, common_x64_r(EAX),
                         common_x64_imm16(m_block_size[start_addr]));
        }
        common_x64_jmp(&m_code.emit, m_return_dispatcher, false);
        m_gpr.LoadRegs(false);
        m_gpr.FlushRegs(c, false);

        common_x64_set_jump_target(&m_code.emit, rNoBranch);
      }
    }

    // End the block if we're before an idle skip address
    if (dsp_analyzer_is_idle_skip(analyzer, m_compile_pc))
    {
      break;
    }
  }

  if (fixup_pc)
  {
    common_x64_mov(&m_code.emit, 16, M_SDSP_pc(), common_x64_imm16(m_compile_pc));
  }

  m_blocks[start_addr] = (DSPCompiledCode)entryPoint;

  // Mark this block as a linkable destination if it does not contain
  // any unresolved CALL's
  if (!HasUnresolvedJumps(start_addr))
  {
    m_block_links[start_addr] = m_block_link_entry;

    for (size_t i = 0; m_waiting_jumps && i < 0x9000; i = i == 0xfff ? 0x8000 : i + 1)
    {
      if (HasUnresolvedJumps(static_cast<u16>(i)))
      {
        // Check if there were any blocks waiting for this block to be linkable
        if (RemoveUnresolvedJumps(static_cast<u16>(i), start_addr) != 0)
        {
          // Mark the block to be recompiled again
          m_blocks[i] = (DSPCompiledCode)m_stub_entry_point;
          m_block_links[i] = nullptr;
          m_block_size[i] = 0;
        }
      }
    }
  }

  if (m_block_size[start_addr] == 0)
  {
    // just a safeguard, should never happen anymore.
    // if it does we might get stuck over in RunForCycles.
    ERROR_LOG(DSPLLE, "Block at %#06x has zero size", (unsigned)start_addr);
    m_block_size[start_addr] = 1;
  }

  m_gpr.SaveRegs();
  if (!Host::OnThread() && dsp_analyzer_is_idle_skip(analyzer, start_addr))
  {
    common_x64_mov(&m_code.emit, 16, common_x64_r(EAX), common_x64_imm16(DSP_IDLE_SKIP_CYCLES));
  }
  else
  {
    common_x64_mov(&m_code.emit, 16, common_x64_r(EAX), common_x64_imm16(m_block_size[start_addr]));
  }
  common_x64_jmp(&m_code.emit, m_return_dispatcher, false);
}

void DSPEmitter::CompileCurrent(DSPEmitter& emitter)
{
  emitter.Compile(emitter.m_dsp_core.DSPState().pc);

  bool retry = true;

  while (retry)
  {
    retry = false;
    for (size_t i = 0; emitter.m_waiting_jumps && i < 0x9000; i = i == 0xfff ? 0x8000 : i + 1)
    {
      if (emitter.HasUnresolvedJumps(static_cast<u16>(i)))
      {
        const u16 address_to_compile = emitter.m_jump_pool[emitter.m_unresolved_jumps[i]].dest;
        emitter.Compile(address_to_compile);
        if (emitter.HasUnresolvedJumps(static_cast<u16>(i)))
          retry = true;
      }
    }
  }
}

const u8* DSPEmitter::CompileStub()
{
  const u8* entryPoint = common_x64_align_code16(&m_code.emit);
  common_x64_mov(&m_code.emit, 64, common_x64_r(ABI_PARAM1),
                 common_x64_imm64(reinterpret_cast<u64>(this)));
  common_x64_abi_call_function(&m_code.emit, (const void*)CompileCurrent);
  common_x64_xor(&m_code.emit, 32, common_x64_r(EAX),
                 common_x64_r(EAX));  // Return 0 cycles executed
  common_x64_jmp(&m_code.emit, m_return_dispatcher, false);
  return entryPoint;
}

void DSPEmitter::CompileDispatcher()
{
  m_enter_dispatcher = common_x64_align_code16(&m_code.emit);
  // We don't use floating point (high 16 bits).
  u32 registers_used = ABI_ALL_CALLEE_SAVED & 0xffff;
  common_x64_abi_push_registers_and_adjust_stack(&m_code.emit, registers_used, 8, 0);

  common_x64_mov(&m_code.emit, 64, common_x64_r(R15), common_x64_imm_ptr(&m_dsp_core.DSPState()));

  const u8* dispatcherLoop = common_x64_get_code_ptr(&m_code.emit);

  x64_fixup_branch_t exceptionExit;
  if (Host::OnThread())
  {
    common_x64_cmp(&m_code.emit, 32, M_SDSP_external_interrupt_waiting(), common_x64_imm32(0));
    exceptionExit = common_x64_j_cc(&m_code.emit, CC_NE, X64_JUMP_SHORT);
  }

  // Check for DSP halt
  common_x64_test(&m_code.emit, 8, M_SDSP_control_reg(), common_x64_imm8(CR_HALT));
  x64_fixup_branch_t _halt = common_x64_j_cc(&m_code.emit, CC_NE, X64_JUMP_SHORT);

  // Execute block. Cycles executed returned in EAX.
  common_x64_movzx(&m_code.emit, 64, 16, ECX, M_SDSP_pc());
  common_x64_mov(&m_code.emit, 64, common_x64_r(RBX), common_x64_imm_ptr(m_blocks));
  common_x64_jmpptr(&m_code.emit, common_x64_mcomplex(RBX, RCX, SCALE_8, 0));

  m_return_dispatcher = common_x64_get_code_ptr(&m_code.emit);

  // Decrement cyclesLeft
  common_x64_mov(&m_code.emit, 64, common_x64_r(RCX), common_x64_imm_ptr(&m_cycles_left));
  common_x64_sub(&m_code.emit, 16, common_x64_mat_r(RCX), common_x64_r(EAX));

  common_x64_j_cc_to(&m_code.emit, CC_A, dispatcherLoop);

  // DSP gave up the remaining cycles.
  common_x64_set_jump_target(&m_code.emit, _halt);
  if (Host::OnThread())
  {
    common_x64_set_jump_target(&m_code.emit, exceptionExit);
  }
  // MOV(32, M(&cyclesLeft), Imm32(0));
  common_x64_abi_pop_registers_and_adjust_stack(&m_code.emit, registers_used, 8, 0);
  common_x64_ret(&m_code.emit);
}

#ifdef __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winvalid-offsetof"
#endif
x64_oparg_t DSPEmitter::M_SDSP_pc()
{
  return common_x64_mdisp(R15, static_cast<int>(offsetof(SDSP, pc)));
}

x64_oparg_t DSPEmitter::M_SDSP_exceptions()
{
  return common_x64_mdisp(R15, static_cast<int>(offsetof(SDSP, exceptions)));
}

x64_oparg_t DSPEmitter::M_SDSP_control_reg()
{
  return common_x64_mdisp(R15, static_cast<int>(offsetof(SDSP, control_reg)));
}

x64_oparg_t DSPEmitter::M_SDSP_external_interrupt_waiting()
{
  static_assert(sizeof(SDSP::external_interrupt_waiting) == sizeof(u32));

  return common_x64_mdisp(R15, static_cast<int>(offsetof(SDSP, external_interrupt_waiting)));
}

#define OFFSETOF(TYPE, ELEMENT) ((size_t)&(((TYPE *)0)->ELEMENT))

x64_oparg_t DSPEmitter::M_SDSP_r_st(size_t index)
{
  return common_x64_mdisp(R15,
                          static_cast<int>(offsetof(SDSP, r.st) + sizeof(SDSP::r.st[0]) * index));
}

x64_oparg_t DSPEmitter::M_SDSP_reg_stack_ptrs(size_t index)
{
  return common_x64_mdisp(R15, static_cast<int>(offsetof(SDSP, reg_stack_ptrs) +
                                                sizeof(SDSP::reg_stack_ptrs[0]) * index));
}
#ifdef __GNUC__
#pragma GCC diagnostic pop
#endif

}  // namespace DSP::JIT::x64
