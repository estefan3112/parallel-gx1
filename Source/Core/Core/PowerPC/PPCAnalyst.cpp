// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/PPCAnalyst.h"
#include "Common/SymbolDB.h"

#include <cstdio>

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Core/Core.h"
#include "Core/HLE/HLE.h"
#include "Core/PowerPC/JitCommon/JitBase.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PPCSymbolDB.h"
#include "Core/PowerPC/PPCTables.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"

// Analyzes PowerPC code in memory to find functions
// After running, for each function we will know what functions it calls
// and what functions calls it. That is, we will have an incomplete call graph,
// but only missing indirect branches.

// The results of this analysis is displayed in the code browsing sections at the bottom left
// of the disassembly window (debugger).

// It is also useful for finding function boundaries so that we can find, fingerprint and detect
// library functions.
// We don't do this much currently. Only for the special case Super Monkey Ball.

namespace PPCAnalyst
{
// 0 does not perform block merging
constexpr u32 BRANCH_FOLLOWING_THRESHOLD = 2;

constexpr u32 INVALID_BRANCH_TARGET = 0xFFFFFFFF;

static u32 EvaluateBranchTarget(UGeckoInstruction instr, u32 pc)
{
  switch (instr.OPCD)
  {
  case 16:  // bcx - Branch Conditional instructions
  {
    u32 target = SignExt16(instr.BD << 2);
    if (!instr.AA)
      target += pc;

    return target;
  }
  case 18:  // bx - Branch instructions
  {
    u32 target = SignExt26(instr.LI << 2);
    if (!instr.AA)
      target += pc;

    return target;
  }
  default:
    return INVALID_BRANCH_TARGET;
  }
}

// To find the size of each found function, scan
// forward until we hit blr or rfi. In the meantime, collect information
// about which functions this function calls.
// Also collect which internal branch goes the farthest.
// If any one goes farther than the blr or rfi, assume that there is more than
// one blr or rfi, and keep scanning.
bool AnalyzeFunction(u32 startAddr, symbol_t& func, u32 max_size)
{
  if (!func.name || !*func.name)
  {
    char name[16];
    snprintf(name, sizeof(name), "zz_%08x_", startAddr);
    symbol_rename(&func, name);
  }
  if (func.analyzed)
    return true;  // No error, just already did it.

  auto& mmu = Core::System::GetInstance().GetMMU();

  func.size = 0;

  u32 farthestInternalBranchTarget = startAddr;
  for (u32 addr = startAddr; true; addr += 4)
  {
    func.size += 4;
    if (func.size >= JitBase::code_buffer_size * 4 || !mmu_host_is_instruction_ram_address(addr))
    {
      return false;
    }

    if (max_size && func.size > max_size)
    {
      func.address = startAddr;
      func.analyzed = true;
      func.size -= 4;
      return true;
    }
    const PowerPC::TryReadInstResult read_result = mmu_try_read_instruction(&mmu, addr);
    const UGeckoInstruction instr = read_result.hex;
    if (read_result.valid && PPCTables::IsValidInstruction(instr, addr))
    {
      // BLR or RFI
      // 4e800021 is blrl, not the end of a function
      if (instr.hex == 0x4e800020 || instr.hex == 0x4C000064)
      {
        // Not this one, continue..
        if (farthestInternalBranchTarget > addr)
          continue;

        // A final blr!
        // We're done! Looks like we have a neat valid function. Perfect.
        // Let's calc the checksum and get outta here
        func.address = startAddr;
        func.analyzed = true;
        return true;
      }
      else if (instr.hex == 0x4e800021 || instr.hex == 0x4e800420 || instr.hex == 0x4e800421 ||
               instr.hex == 0x4c000064)
      {
        // calls through a register, and rfi, which the branch target check cannot follow
      }
      else
      {
        u32 target = EvaluateBranchTarget(instr, addr);
        if (target == INVALID_BRANCH_TARGET)
          continue;

        const bool is_external = target < startAddr || (max_size && target >= startAddr + max_size);
        if (instr.LK || is_external)
        {
          // Found a function call
        }
        else if (instr.OPCD == 16)
        {
          // Found a conditional branch
          if (target > farthestInternalBranchTarget)
            farthestInternalBranchTarget = target;
        }
      }
    }
    else
    {
      return false;
    }
  }
}

static bool IsMfspr(UGeckoInstruction inst)
{
  return inst.OPCD == 31 && inst.SUBOP10 == 339;
}

static bool IsMtspr(UGeckoInstruction inst)
{
  return inst.OPCD == 31 && inst.SUBOP10 == 467;
}

static u32 GetSPRIndex(UGeckoInstruction inst)
{
  DEBUG_ASSERT(IsMfspr(inst) || IsMtspr(inst));
  return (inst.SPRU << 5) | (inst.SPRL & 0x1F);
}

static bool InstructionCanEndBlock(const CodeOp& op)
{
  return (op.opinfo->flags & FL_ENDBLOCK) &&
         (!IsMtspr(op.inst) || GetSPRIndex(op.inst) == SPR_MMCR0 ||
          GetSPRIndex(op.inst) == SPR_MMCR1);
}

bool PPCAnalyzer::CanSwapAdjacentOps(const CodeOp& a, const CodeOp& b) const
{
  const GekkoOPInfo* a_info = a.opinfo;
  const GekkoOPInfo* b_info = b.opinfo;
  u64 a_flags = a_info->flags;
  u64 b_flags = b_info->flags;

  // Any instruction which can raise an interrupt is *not* a possible swap candidate:
  // see [1] for an example of a crash caused by this error.
  //
  // [1] https://bugs.dolphin-emu.org/issues/5864#note-7
  if (a.canCauseException || b.canCauseException)
    return false;
  if (a.canEndBlock || b.canEndBlock)
    return false;
  if (a_flags & (FL_TIMER | FL_NO_REORDER | FL_SET_OE))
    return false;
  if (b_flags & (FL_TIMER | FL_NO_REORDER | FL_SET_OE))
    return false;
  if ((a_flags & (FL_SET_CA | FL_READ_CA)) && (b_flags & (FL_SET_CA | FL_READ_CA)))
    return false;

  // For now, only integer ops are acceptable.
  if (b_info->type != OpType::Integer)
    return false;

  // Check that we have no register collisions.
  // That is, check that none of b's outputs matches any of a's inputs,
  // and that none of a's outputs matches any of b's inputs.

  // register collision: b outputs to one of a's inputs
  if (b.regsOut & a.regsIn)
    return false;
  if (b.crOut & a.crIn)
    return false;
  // register collision: a outputs to one of b's inputs
  if (a.regsOut & b.regsIn)
    return false;
  if (a.crOut & b.crIn)
    return false;
  // register collision: b outputs to one of a's outputs (overwriting it)
  if (b.regsOut & a.regsOut)
    return false;
  if (b.crOut & a.crOut)
    return false;

  return true;
}

static bool isCarryOp(const CodeOp& a)
{
  return (a.opinfo->flags & FL_SET_CA) && !(a.opinfo->flags & FL_SET_OE) &&
         a.opinfo->type == OpType::Integer;
}

static bool isCror(const CodeOp& a)
{
  return a.inst.OPCD == 19 && a.inst.SUBOP10 == 449;
}

void PPCAnalyzer::ReorderInstructionsCore(u32 instructions, CodeOp* code, bool reverse,
                                          ReorderType type) const
{
  // Instruction Reordering Pass
  // Carry pass: bubble carry-using instructions as close to each other as possible, so we can avoid
  // storing the carry flag.
  // Compare pass: bubble compare instructions next to branches, so they can be merged.

  const int start = reverse ? instructions - 1 : 0;
  const int end = reverse ? 0 : instructions - 1;
  const int increment = reverse ? -1 : 1;

  int i = start;
  int next = start;
  bool go_backwards = false;

  while (true)
  {
    if (go_backwards)
    {
      i -= increment;
      go_backwards = false;
    }
    else
    {
      i = next;
      next += increment;
    }

    if (i == end)
      break;

    CodeOp& a = code[i];
    CodeOp& b = code[i + increment];

    // Reorder integer compares, rlwinm., and carry-affecting ops
    // (if we add more merged branch instructions, add them here!)
    if ((type == ReorderType::CROR && isCror(a)) || (type == ReorderType::Carry && isCarryOp(a)) ||
        (type == ReorderType::CMP && a.crOut))
    {
      // once we're next to a carry instruction, don't move away!
      if (type == ReorderType::Carry && i != start)
      {
        // if we read the CA flag, and the previous instruction sets it, don't move away.
        if (!reverse && (a.opinfo->flags & FL_READ_CA) &&
            (code[i - increment].opinfo->flags & FL_SET_CA))
        {
          continue;
        }

        // if we set the CA flag, and the next instruction reads it, don't move away.
        if (reverse && (a.opinfo->flags & FL_SET_CA) &&
            (code[i - increment].opinfo->flags & FL_READ_CA))
        {
          continue;
        }
      }

      if (CanSwapAdjacentOps(a, b))
      {
        // Alright, let's bubble it!
        const CodeOp swapped = a;
        a = b;
        b = swapped;

        if (i != start)
        {
          // Bubbling an instruction sometimes reveals another opportunity to bubble an instruction,
          // so go one step backwards and check if we have such an opportunity.
          go_backwards = true;
        }
      }
    }
  }
}

void PPCAnalyzer::ReorderInstructions(u32 instructions, CodeOp* code) const
{
  // For carry, bubble instructions *towards* each other; one direction often isn't enough
  // to get pairs like addc/adde next to each other.
  if (HasOption(OPTION_CARRY_MERGE))
  {
    ReorderInstructionsCore(instructions, code, false, ReorderType::Carry);
    ReorderInstructionsCore(instructions, code, true, ReorderType::Carry);
  }

  // Reorder instructions which write to CR (typically compare instructions) towards branches.
  if (HasOption(OPTION_BRANCH_MERGE))
    ReorderInstructionsCore(instructions, code, false, ReorderType::CMP);

  // Reorder cror instructions upwards (e.g. towards an fcmp). Technically we should be more
  // picky about this, but cror seems to almost solely be used for this purpose in real code.
  // Additionally, the other boolean ops seem to almost never be used.
  if (HasOption(OPTION_CROR_MERGE))
    ReorderInstructionsCore(instructions, code, true, ReorderType::CROR);
}

void PPCAnalyzer::SetInstructionStats(CodeBlock* block, CodeOp* code,
                                      const GekkoOPInfo* opinfo) const
{
  bool first_fpu_instruction = false;
  if (opinfo->flags & FL_USE_FPU)
  {
    first_fpu_instruction = !block->m_fpa->any;
    block->m_fpa->any = true;
  }

  code->crIn = 0;
  if (opinfo->flags & FL_READ_ALL_CR)
  {
    code->crIn = 0xFF;
  }
  else if (opinfo->flags & FL_READ_CRn)
  {
    code->crIn |= COMMON_BIT(code->inst.CRFS);
  }
  else if (opinfo->flags & FL_READ_CR_BI)
  {
    code->crIn |= COMMON_BIT(code->inst.BI >> 2);
  }
  else if (opinfo->type == OpType::CR)
  {
    code->crIn |= COMMON_BIT(code->inst.CRBA >> 2);
    code->crIn |= COMMON_BIT(code->inst.CRBB >> 2);

    // CR instructions only write to one bit of the destination CR,
    // so treat the other three bits of the destination as inputs
    code->crIn |= COMMON_BIT(code->inst.CRBD >> 2);
  }

  code->crOut = 0;
  if (opinfo->flags & FL_SET_ALL_CR)
    code->crOut = 0xFF;
  else if (opinfo->flags & FL_SET_CRn)
    code->crOut |= COMMON_BIT(code->inst.CRFD);
  else if ((opinfo->flags & FL_SET_CR0) || ((opinfo->flags & FL_RC_BIT) && code->inst.Rc))
    code->crOut |= COMMON_BIT(0);
  else if ((opinfo->flags & FL_SET_CR1) || ((opinfo->flags & FL_RC_BIT_F) && code->inst.Rc))
    code->crOut |= COMMON_BIT(1);
  else if (opinfo->type == OpType::CR)
    code->crOut |= COMMON_BIT(code->inst.CRBD >> 2);

  code->wantsFPRF = (opinfo->flags & FL_READ_FPRF) != 0;
  code->outputFPRF = (opinfo->flags & FL_SET_FPRF) != 0;
  code->canEndBlock = InstructionCanEndBlock(*code);

  code->canCauseException = first_fpu_instruction ||
                            (opinfo->flags & (FL_LOADSTORE | FL_PROGRAMEXCEPTION)) != 0 ||
                            (m_enable_float_exceptions && (opinfo->flags & FL_FLOAT_EXCEPTION)) ||
                            (m_enable_div_by_zero_exceptions && (opinfo->flags & FL_FLOAT_DIV));

  code->wantsCA = (opinfo->flags & FL_READ_CA) != 0;
  code->outputCA = (opinfo->flags & FL_SET_CA) != 0;

  // We're going to try to avoid storing carry in XER if we can avoid it -- keep it in the x86 carry
  // flag!
  // If the instruction reads CA but doesn't write it, we still need to store CA in XER; we can't
  // leave it in flags.
  if (HasOption(OPTION_CARRY_MERGE))
    code->wantsCAInFlags = code->wantsCA && code->outputCA && opinfo->type == OpType::Integer;
  else
    code->wantsCAInFlags = false;

  // mfspr/mtspr can affect/use XER, so be super careful here
  // we need to note specifically that mfspr needs CA in XER, not in the x86 carry flag
  if (IsMfspr(code->inst))
    code->wantsCA = GetSPRIndex(code->inst) == SPR_XER;
  if (IsMtspr(code->inst))
    code->outputCA = GetSPRIndex(code->inst) == SPR_XER;

  code->regsIn = 0;
  code->regsOut = 0;
  if (opinfo->flags & FL_OUT_A)
  {
    code->regsOut |= COMMON_BIT(code->inst.RA);
  }
  if (opinfo->flags & FL_OUT_D)
  {
    code->regsOut |= COMMON_BIT(code->inst.RD);
  }
  if ((opinfo->flags & FL_IN_A) || ((opinfo->flags & FL_IN_A0) && code->inst.RA != 0))
  {
    code->regsIn |= COMMON_BIT(code->inst.RA);
  }
  if (opinfo->flags & FL_IN_B)
  {
    code->regsIn |= COMMON_BIT(code->inst.RB);
  }
  if (opinfo->flags & FL_IN_C)
  {
    code->regsIn |= COMMON_BIT(code->inst.RC);
  }
  if (opinfo->flags & FL_IN_S)
  {
    code->regsIn |= COMMON_BIT(code->inst.RS);
  }
  if (code->inst.OPCD == 46)  // lmw
  {
    for (int iReg = code->inst.RD; iReg < 32; ++iReg)
    {
      code->regsOut |= COMMON_BIT(iReg);
    }
  }
  else if (code->inst.OPCD == 47)  // stmw
  {
    for (int iReg = code->inst.RS; iReg < 32; ++iReg)
    {
      code->regsIn |= COMMON_BIT(iReg);
    }
  }

  code->fregOut = -1;
  if (opinfo->flags & FL_OUT_FLOAT_D)
    code->fregOut = code->inst.FD;

  code->fregsIn = 0;
  if (opinfo->flags & FL_IN_FLOAT_A)
    code->fregsIn |= COMMON_BIT(code->inst.FA);
  if (opinfo->flags & FL_IN_FLOAT_B)
    code->fregsIn |= COMMON_BIT(code->inst.FB);
  if (opinfo->flags & FL_IN_FLOAT_C)
    code->fregsIn |= COMMON_BIT(code->inst.FC);
  if (opinfo->flags & FL_IN_FLOAT_D)
    code->fregsIn |= COMMON_BIT(code->inst.FD);
  if (opinfo->flags & FL_IN_FLOAT_S)
    code->fregsIn |= COMMON_BIT(code->inst.FS);

  code->branchUsesCtr = false;
  code->branchTo = UINT32_MAX;

  // For branch with immediate addresses (bx/bcx), compute the destination.
  if (code->inst.OPCD == 18)  // bx
  {
    if (code->inst.AA)  // absolute
      code->branchTo = SignExt26(code->inst.LI << 2);
    else
      code->branchTo = code->address + SignExt26(code->inst.LI << 2);
  }
  else if (code->inst.OPCD == 16)  // bcx
  {
    if (code->inst.AA)  // absolute
      code->branchTo = SignExt16(code->inst.BD << 2);
    else
      code->branchTo = code->address + SignExt16(code->inst.BD << 2);
    if (!(code->inst.BO & BO_DONT_DECREMENT_FLAG))
      code->branchUsesCtr = true;
  }
  else if (code->inst.OPCD == 19 && code->inst.SUBOP10 == 16)  // bclrx
  {
    if (!(code->inst.BO & BO_DONT_DECREMENT_FLAG))
      code->branchUsesCtr = true;
  }
  else if (code->inst.OPCD == 19 && code->inst.SUBOP10 == 528)  // bcctrx
  {
    if (!(code->inst.BO & BO_DONT_DECREMENT_FLAG))
      code->branchUsesCtr = true;
  }
}

bool PPCAnalyzer::IsBusyWaitLoop(CodeBlock* block, CodeOp* code, size_t instructions) const
{
  // Very basic algorithm to detect busy wait loops:
  //   * It loops to itself and does not contain any other branches.
  //   * It does not write to memory.
  //   * It only reads from registers it wrote to earlier in the loop, or it
  //     does not write to these registers.
  //
  // Would benefit a lot from basic inlining support - a lot of the most
  // used busy loops are DSP register interactions, which are bl/cmp/bne
  // (with the bl target a pure function that follows the above rules). We
  // don't detect these at the moment.
  u32 write_disallowed_regs = 0;
  u32 written_regs = 0;
  for (size_t i = 0; i <= instructions; ++i)
  {
    if (code[i].opinfo->type == OpType::Branch)
    {
      if (code[i].branchUsesCtr)
        return false;
      if (code[i].branchTo == block->m_address && i == instructions)
        return true;
    }
    // A `nop` is actually a `ori r0, r0, 0`, which would violate the rules (unless `r0` was written
    // earlier).
    else if (code[i].inst.hex == 0x60000000)
    {
      continue;
    }
    else if (code[i].opinfo->type != OpType::Integer && code[i].opinfo->type != OpType::Load)
    {
      // In the future, some subsets of other instruction types might get
      // supported. Right now, only try loops that have this very
      // restricted instruction set.
      return false;
    }
    else
    {
      for (u32 left = code[i].regsIn; left != 0; left &= left - 1)
      {
        const int reg = compat_ctz(left);
        if (reg == -1)
          continue;
        if (written_regs & (1u << reg))
          continue;
        write_disallowed_regs |= 1u << reg;
      }
      for (u32 left = code[i].regsOut; left != 0; left &= left - 1)
      {
        const int reg = compat_ctz(left);
        if (reg == -1)
          continue;
        if (write_disallowed_regs & (1u << reg))
          return false;
        written_regs |= 1u << reg;
      }
    }
  }
  return false;
}

static bool CanCauseGatherPipeInterruptCheck(const CodeOp& op)
{
  // eieio
  if (op.inst.OPCD == 31 && op.inst.SUBOP10 == 854)
    return true;

  return op.opinfo->type == OpType::Store || op.opinfo->type == OpType::StoreFP ||
         op.opinfo->type == OpType::StorePS;
}

u32 PPCAnalyzer::Analyze(u32 address, CodeBlock* block, CodeOp* buffer,
                         std::size_t block_size) const
{
  // Clear block stats
  *block->m_stats = {};

  // Clear register stats
  block->m_gpa->any = true;
  block->m_fpa->any = false;

  // Set the blocks start address
  block->m_address = address;

  // Reset our block state
  block->m_broken = false;
  block->m_memory_exception = false;
  block->m_num_instructions = 0;
  block->m_num_fetch_runs = 0;
  block->m_fetch_runs_fit = true;
  block->m_gqr_used = 0;
  block->m_physical_addresses.clear();

  CodeOp* const code = buffer;

  bool found_exit = false;
  bool found_call = false;
  size_t caller = 0;
  u32 numFollows = 0;
  u32 num_inst = 0;

  const bool enable_follow = m_enable_branch_following;

  auto& system = Core::System::GetInstance();
  auto& mmu = system.GetMMU();
  for (std::size_t i = 0; i < block_size; ++i)
  {
    auto result = mmu_try_read_instruction(&mmu, address);
    if (!result.valid)
    {
      if (i == 0)
        block->m_memory_exception = true;
      break;
    }

    num_inst++;
    {
      const u32 runs = block->m_num_fetch_runs;
      if (runs && address == block->m_fetch_from[runs - 1] + 4 * block->m_fetch_count[runs - 1])
      {
        block->m_fetch_count[runs - 1]++;
      }
      else if (runs < CodeBlock::FETCH_RUNS)
      {
        block->m_fetch_from[runs] = address;
        block->m_fetch_count[runs] = 1;
        block->m_num_fetch_runs = runs + 1;
      }
      else
      {
        block->m_fetch_runs_fit = false;
      }
    }

    const UGeckoInstruction inst = result.hex;
    const GekkoOPInfo* opinfo = PPCTables::GetOpInfo(inst, address);
    code[i] = {};
    code[i].opinfo = opinfo;
    code[i].address = address;
    code[i].inst = inst;
    code[i].skip = false;
    block->m_stats->numCycles += opinfo->num_cycles;
    block->m_physical_addresses.insert(result.physical_address,
                                       result.physical_address + sizeof(UGeckoInstruction));

    SetInstructionStats(block, &code[i], opinfo);

    bool follow = false;

    bool conditional_continue = false;

    // TODO: Find the optimal value for BRANCH_FOLLOWING_THRESHOLD.
    //       If it is small, the performance will be down.
    //       If it is big, the size of generated code will be big and
    //       cache clearning will happen many times.
    if (enable_follow && HasOption(OPTION_BRANCH_FOLLOW))
    {
      if (inst.OPCD == 18 && block_size > 1)
      {
        // Always follow BX instructions.
        follow = true;
        if (inst.LK)
        {
          found_call = true;
          caller = i;
        }
      }
      else if (inst.OPCD == 16 && (inst.BO & BO_DONT_DECREMENT_FLAG) &&
               (inst.BO & BO_DONT_CHECK_CONDITION) && block_size > 1)
      {
        // Always follow unconditional BCX instructions, but they are very rare.
        follow = true;
        if (inst.LK)
        {
          found_call = true;
          caller = i;
        }
      }
      else if (inst.OPCD == 19 && inst.SUBOP10 == 16 && !inst.LK && found_call)
      {
        code[i].branchTo = code[caller].address + 4;
        if ((inst.BO & BO_DONT_DECREMENT_FLAG) && (inst.BO & BO_DONT_CHECK_CONDITION) &&
            numFollows < BRANCH_FOLLOWING_THRESHOLD)
        {
          // bclrx with unconditional branch = return
          // Follow it if we can propagate the LR value of the last CALL instruction.
          // Through it would be easy to track the upper level of call/return,
          // we can't guarantee the LR value. The PPC ABI forces all functions to push
          // the LR value on the stack as there are no spare registers. So we'd need
          // to check all store instructions to not alias with the stack.
          follow = true;
          found_call = false;
          code[i].skip = true;

          // Skip the RET, so also don't generate the stack entry for the BLR optimization.
          code[caller].skipLRStack = true;
        }
      }
      else if (IsMtspr(inst) && GetSPRIndex(inst) == SPR_LR)
      {
        // LR has been overwritten, so we give up on following the return address.
        found_call = false;
      }
    }

    if (HasOption(OPTION_CONDITIONAL_CONTINUE))
    {
      if (inst.OPCD == 16 &&
          ((inst.BO & BO_DONT_DECREMENT_FLAG) == 0 || (inst.BO & BO_DONT_CHECK_CONDITION) == 0))
      {
        // bcx with conditional branch
        conditional_continue = true;
      }
      else if (inst.OPCD == 19 && inst.SUBOP10 == 16 &&
               ((inst.BO & BO_DONT_DECREMENT_FLAG) == 0 ||
                (inst.BO & BO_DONT_CHECK_CONDITION) == 0))
      {
        // bclrx with conditional branch
        conditional_continue = true;
      }
      else if (inst.OPCD == 3 || (inst.OPCD == 31 && inst.SUBOP10 == 4))
      {
        // tw/twi tests and raises an exception
        conditional_continue = true;
      }
      else if (inst.OPCD == 19 && inst.SUBOP10 == 528 && (inst.BO_2 & BO_DONT_CHECK_CONDITION) == 0)
      {
        // Rare bcctrx with conditional branch
        // Seen in NES games
        conditional_continue = true;
      }
    }

    code[i].branchIsIdleLoop =
        code[i].branchTo == block->m_address && IsBusyWaitLoop(block, code, i);

    if (follow && numFollows < BRANCH_FOLLOWING_THRESHOLD)
    {
      // Follow the unconditional branch.
      numFollows++;
      address = code[i].branchTo;
    }
    else
    {
      // Just pick the next instruction
      address += 4;
      if (!conditional_continue && InstructionCanEndBlock(code[i]))  // right now we stop early
      {
        found_exit = true;
        break;
      }
      if (conditional_continue)
      {
        // If we skip any conditional branch, we can't guarantee to get the matching CALL/RET pair.
        // So we stop inlining the RET here and let the BLR optimization handle this case.
        found_call = false;
      }
    }
  }

  block->m_num_instructions = num_inst;

  if (block->m_num_instructions > 1)
    ReorderInstructions(block->m_num_instructions, code);

  if ((!found_exit && num_inst > 0) || block_size == 1)
  {
    // We couldn't find an exit
    block->m_broken = true;
  }

  power_pc_t* const power_pc = system.GetPowerPC();
  auto& ppc_symbol_db = power_pc->symbol_db;
  // Scan for flag dependencies; assume the next block (or any branch that can leave the block)
  // wants flags, to be safe.
  bool wantsFPRF = true;
  bool wantsCA = true;
  u8 crWillBeRead = 0, crWillBeWritten = 0, crDiscardable = 0;
  u32 gprWillBeRead = 0, gprWillBeWritten = 0, gprDiscardable = 0;
  u32 fprWillBeRead = 0, fprWillBeWritten = 0, fprDiscardable = 0, fprInXmm = 0;
  for (int i = block->m_num_instructions - 1; i >= 0; i--)
  {
    CodeOp& op = code[i];

    if (CanCauseGatherPipeInterruptCheck(op))
    {
      // If we're doing a gather pipe interrupt check after this instruction, we need to
      // be able to flush all registers, so we can't have any discarded registers.
      gprDiscardable = 0;
      fprDiscardable = 0;
      crDiscardable = 0;
    }

    u32 hook_index;
    const bool hle = hle_try_replace_function(&ppc_symbol_db, op.address, ppc_mode(power_pc),
                                              &hook_index) != HLE_HOOK_NONE;
    const bool may_exit_block = hle || op.canEndBlock || op.canCauseException;

    const bool opWantsFPRF = op.wantsFPRF;
    const bool opWantsCA = op.wantsCA;
    op.wantsFPRF = wantsFPRF || may_exit_block;
    op.wantsCA = wantsCA || may_exit_block;
    wantsFPRF |= opWantsFPRF || may_exit_block;
    wantsCA |= opWantsCA || may_exit_block;
    wantsFPRF &= !op.outputFPRF || opWantsFPRF;
    wantsCA &= !op.outputCA || opWantsCA;
    op.gprWillBeRead = gprWillBeRead;
    op.gprWillBeWritten = gprWillBeWritten;
    op.fprWillBeRead = fprWillBeRead;
    op.fprWillBeWritten = fprWillBeWritten;
    op.crWillBeRead = crWillBeRead;
    op.crWillBeWritten = crWillBeWritten;
    op.gprDiscardable = gprDiscardable;
    op.fprDiscardable = fprDiscardable;
    op.crDiscardable = crDiscardable;
    op.fprInXmm = fprInXmm;
    gprWillBeRead &= ~op.regsOut;
    gprWillBeRead |= op.regsIn;
    gprWillBeWritten |= op.regsOut;
    fprWillBeRead &= ~op.GetFregsOut();
    fprWillBeRead |= op.fregsIn;
    fprWillBeWritten |= op.GetFregsOut();
    crWillBeRead &= ~op.crOut;
    crWillBeRead |= op.crIn;
    crWillBeWritten |= op.crOut;

    if (!(op.opinfo->flags & FL_STORE_DOUBLE))
      fprInXmm |= op.fregsIn;

    if (hle)
    {
      gprWillBeRead = 0;
      gprWillBeWritten = 0;
      fprWillBeRead = 0;
      fprWillBeWritten = 0;
      fprInXmm = 0;
      crWillBeRead = 0;
      crWillBeWritten = 0;
      gprDiscardable = 0;
      fprDiscardable = 0;
      crDiscardable = 0;
    }
    else if (op.canEndBlock || op.canCauseException)
    {
      gprDiscardable = 0;
      fprDiscardable = 0;
      crDiscardable = 0;
    }
    else
    {
      gprDiscardable |= op.regsOut;
      gprDiscardable &= ~op.regsIn;
      fprDiscardable |= op.GetFregsOut();
      fprDiscardable &= ~op.fregsIn;
      crDiscardable |= op.crOut;
      crDiscardable &= ~op.crIn;
    }
  }

  // Forward scan, for flags that need the other direction for calculation.
  u32 fprIsSingle = 0, fprIsDuplicated = 0, fprIsStoreSafe = 0;
  u8 gqrUsed = 0, gqrModified = 0;
  for (u32 i = 0; i < block->m_num_instructions; i++)
  {
    CodeOp& op = code[i];

    op.fprIsSingle = fprIsSingle;
    op.fprIsDuplicated = fprIsDuplicated;
    op.fprIsStoreSafeBeforeInst = fprIsStoreSafe;
    if (op.fregOut >= 0)
    {
      u32 bitexact_inputs = 0;
      if (op.opinfo->flags &
          (FL_IN_FLOAT_A_BITEXACT | FL_IN_FLOAT_B_BITEXACT | FL_IN_FLOAT_C_BITEXACT))
      {
        if (op.opinfo->flags & FL_IN_FLOAT_A_BITEXACT)
          bitexact_inputs |= COMMON_BIT(op.inst.FA);
        if (op.opinfo->flags & FL_IN_FLOAT_B_BITEXACT)
          bitexact_inputs |= COMMON_BIT(op.inst.FB);
        if (op.opinfo->flags & FL_IN_FLOAT_C_BITEXACT)
          bitexact_inputs |= COMMON_BIT(op.inst.FC);
      }

      if (op.opinfo->type == OpType::SingleFP || (op.opinfo->flags & FL_ROUND_SINGLE))
      {
        fprIsSingle |= COMMON_BIT(op.fregOut);
        fprIsDuplicated |= COMMON_BIT(op.fregOut);
      }
      else if (op.opinfo->flags & FL_LOAD_SINGLE)
      {
        fprIsSingle |= COMMON_BIT(op.fregOut);
        fprIsDuplicated |= COMMON_BIT(op.fregOut);
      }
      else if (bitexact_inputs)
      {
        fprIsSingle = common_with_bit(fprIsSingle, op.fregOut,
                                      (fprIsSingle & bitexact_inputs) == bitexact_inputs);
        fprIsDuplicated &= ~COMMON_BIT(op.fregOut);
      }
      else if (op.opinfo->type == OpType::PS || op.opinfo->type == OpType::LoadPS)
      {
        fprIsSingle |= COMMON_BIT(op.fregOut);
        fprIsDuplicated &= ~COMMON_BIT(op.fregOut);
      }
      else
      {
        fprIsSingle &= ~COMMON_BIT(op.fregOut);
        fprIsDuplicated &= ~COMMON_BIT(op.fregOut);
      }

      if (op.opinfo->flags & FL_SET_FP_MODE)
      {
        // Careful: changing the float mode in a block breaks the store-safe optimization,
        // since a previous float op might have had FTZ off while the later store has FTZ on.
        // So, discard all information we have.
        fprIsStoreSafe = 0;
      }
      else if (bitexact_inputs)
      {
        // If the instruction copies bits between registers (without flushing denormals to zero
        // or turning SNaN into QNaN), the output is store-safe if the inputs are.
        fprIsStoreSafe = common_with_bit(fprIsStoreSafe, op.fregOut,
                                         (fprIsStoreSafe & bitexact_inputs) == bitexact_inputs);
      }
      else
      {
        // Other FPU instructions are store-safe if they perform a single-precision
        // arithmetic operation.

        // TODO: if we go directly from a load to store, skip conversion entirely?
        // TODO: if we go directly from a load to a float instruction, and the value isn't used
        // for anything else, we can use fast single -> double conversion after the load.

        fprIsStoreSafe =
            common_with_bit(fprIsStoreSafe, op.fregOut,
                            op.opinfo->type == OpType::SingleFP || op.opinfo->type == OpType::PS ||
                                (op.opinfo->flags & FL_ROUND_SINGLE));
      }
    }
    op.fprIsStoreSafeAfterInst = fprIsStoreSafe;

    if (op.opinfo->type == OpType::StorePS || op.opinfo->type == OpType::LoadPS)
    {
      const int gqr = op.inst.OPCD == 4 ? op.inst.Ix : op.inst.I;
      gqrUsed |= COMMON_BIT(gqr);
    }

    if (IsMtspr(op.inst))
    {
      const int gqr = GetSPRIndex(op.inst) - SPR_GQR0;
      if (gqr >= 0 && gqr <= 7)
        gqrModified |= COMMON_BIT(gqr);
    }
  }
  block->m_gqr_used = gqrUsed;
  block->m_gqr_modified = gqrModified;
  block->m_gpr_inputs = gprWillBeRead;
  return address;
}

}  // namespace PPCAnalyst
