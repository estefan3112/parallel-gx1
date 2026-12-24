// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <cstddef>

#include "Common/BitUtils.h"
#include "Common/CommonTypes.h"
#include "Common/SmallRangeSet.h"
#include "Core/PowerPC/PPCTables.h"

typedef struct symbol_db symbol_db_t;
typedef struct symbol symbol_t;

namespace PPCAnalyst
{
struct CodeOp  // 16B
{
  UGeckoInstruction inst;
  const GekkoOPInfo* opinfo = nullptr;
  u32 address = 0;
  u32 branchTo = 0;  // if UINT32_MAX, not a branch
  u32 regsIn = 0;
  u32 regsOut = 0;
  u32 fregsIn = 0;
  s8 fregOut = 0;
  u8 crIn = 0;
  u8 crOut = 0;
  bool branchUsesCtr = false;
  bool branchIsIdleLoop = false;
  u8 wantsCR = 0;
  bool wantsFPRF = false;
  bool wantsCA = false;
  bool wantsCAInFlags = false;
  u8 outputCR = 0;
  bool outputFPRF = false;
  bool outputCA = false;
  bool canEndBlock = false;
  bool canCauseException = false;
  bool skipLRStack = false;
  bool skip = false;  // followed BL-s for example
  u8 crWillBeRead = 0;
  u8 crWillBeWritten = 0;
  u8 crDiscardable = 0;
  // which registers are still needed after this instruction in this block
  u32 gprWillBeRead = 0;
  u32 gprWillBeWritten = 0;
  u32 fprWillBeRead = 0;
  u32 fprWillBeWritten = 0;
  // which registers have values which are known to be unused after this instruction
  u32 gprDiscardable = 0;
  u32 fprDiscardable = 0;
  // we do double stores from GPRs, so we don't want to load a PowerPC floating point register into
  // an XMM only to move it again to a GPR afterwards.
  u32 fprInXmm = 0;
  // whether an fpr is known to be an actual single-precision value at this point in the block.
  u32 fprIsSingle = 0;
  // whether an fpr is known to have identical top and bottom halves (e.g. due to a single
  // instruction)
  u32 fprIsDuplicated = 0;
  // whether an fpr is the output of a single-precision arithmetic instruction, i.e. whether we can
  // convert between single and double formats by just using the host machine's instruction for it.
  // (The reason why we can't always do this is because some games rely on the exact bits of
  // denormals and SNaNs being preserved as long as no arithmetic operation is performed on them.)
  u32 fprIsStoreSafeBeforeInst = 0;
  u32 fprIsStoreSafeAfterInst = 0;

  u32 GetFregsOut() const
  {
    u32 result = 0;

    if (fregOut >= 0)
      result |= COMMON_BIT(fregOut);

    return result;
  }
};

struct BlockStats
{
  u32 numCycles;
};

struct BlockRegStats
{
  bool any;
};

struct CodeBlock
{
  // Beginning PPC address.
  u32 m_address = 0;

  // Number of instructions
  // Gives us the size of the block.
  u32 m_num_instructions = 0;

  // Some basic statistics about the block.
  BlockStats* m_stats = nullptr;

  // Register statistics about the block.
  BlockRegStats* m_gpa = nullptr;
  BlockRegStats* m_fpa = nullptr;

  // Are we a broken block?
  bool m_broken = false;

  // Did we have a memory_exception?
  bool m_memory_exception = false;

  // Which GQRs this block uses, if any.
  u8 m_gqr_used = 0;

  // Which GQRs this block modifies, if any.
  u8 m_gqr_modified = 0;

  // Which GPRs this block reads from before defining, if any.
  u32 m_gpr_inputs = 0;

  // Which memory locations are occupied by this block: in place, copied whole into the JIT's block.
  SmallRangeSet m_physical_addresses;

  // The instructions in the order they were fetched, which is not the order they are left in:
  // a run for each stretch of addresses, and none where there were more runs than fit.
  static constexpr u32 FETCH_RUNS = 4;
  u32 m_fetch_from[FETCH_RUNS];
  u32 m_fetch_count[FETCH_RUNS];
  u32 m_num_fetch_runs = 0;
  bool m_fetch_runs_fit = true;
};

class PPCAnalyzer
{
public:
  enum AnalystOption
  {
    // Conditional branch continuing
    // If the JIT core supports conditional branches within the blocks
    // Block will end on unconditional branch or other ENDBLOCK flagged instruction.
    // Requires JIT support to be enabled.
    OPTION_CONDITIONAL_CONTINUE = (1 << 0),

    // Try to inline unconditional branches/calls/returns.
    // Also track the LR value to follow unconditional return instructions.
    // Might require JIT intervention to support it correctly.
    // Especially if the BLR optimization is used.
    OPTION_BRANCH_FOLLOW = (1 << 1),

    // Complex blocks support jumping backwards on to themselves.
    // Happens commonly in loops, pretty complex to support.
    // May require register caches to use register usage metrics.
    // XXX: NOT COMPLETE
    OPTION_COMPLEX_BLOCK = (1 << 2),

    // Similar to complex blocks.
    // Instead of jumping backwards, this jumps forwards within the block.
    // Requires JIT support to work.
    // XXX: NOT COMPLETE
    OPTION_FORWARD_JUMP = (1 << 3),

    // Reorder compare/Rc instructions next to their associated branches and
    // merge in the JIT (for common cases, anyway).
    OPTION_BRANCH_MERGE = (1 << 4),

    // Reorder carry instructions next to their associated branches and pass
    // carry flags in the x86 flags between them, instead of in XER.
    OPTION_CARRY_MERGE = (1 << 5),

    // Reorder cror instructions next to their associated fcmp.
    OPTION_CROR_MERGE = (1 << 6),
  };

  // Option setting/getting
  void SetOption(AnalystOption option) { m_options |= option; }
  void ClearOption(AnalystOption option) { m_options &= ~(option); }
  bool HasOption(AnalystOption option) const { return !!(m_options & option); }
  void SetBranchFollowingEnabled(bool enabled) { m_enable_branch_following = enabled; }
  void SetFloatExceptionsEnabled(bool enabled) { m_enable_float_exceptions = enabled; }
  void SetDivByZeroExceptionsEnabled(bool enabled) { m_enable_div_by_zero_exceptions = enabled; }
  u32 Analyze(u32 address, CodeBlock* block, CodeOp* buffer, std::size_t block_size) const;

private:
  enum class ReorderType
  {
    Carry,
    CMP,
    CROR
  };

  bool CanSwapAdjacentOps(const CodeOp& a, const CodeOp& b) const;
  void ReorderInstructionsCore(u32 instructions, CodeOp* code, bool reverse,
                               ReorderType type) const;
  void ReorderInstructions(u32 instructions, CodeOp* code) const;
  void SetInstructionStats(CodeBlock* block, CodeOp* code, const GekkoOPInfo* opinfo) const;
  bool IsBusyWaitLoop(CodeBlock* block, CodeOp* code, size_t instructions) const;

  // Options
  u32 m_options = 0;

  bool m_enable_branch_following = false;
  bool m_enable_float_exceptions = false;
  bool m_enable_div_by_zero_exceptions = false;
};

bool AnalyzeFunction(u32 startAddr, symbol_t& func, u32 max_size = 0);

}  // namespace PPCAnalyst
