/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_PPC_ANALYST_H
#define CORE_POWERPC_PPC_ANALYST_H

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/BitUtils.h"
#include "Common/CommonTypes.h"
#include "Common/SmallRangeSet.h"
#include "Core/PowerPC/PPCTables.h"

RETRO_BEGIN_DECLS

struct symbol;

/* The most instructions a block has */
#define PPC_ANALYST_MAX_BLOCK_SIZE 32000u
/* The branch_to of what is not a branch */
#define PPC_ANALYST_NO_BRANCH 0xffffffffu

/* An instruction of a block */
typedef struct ppc_code_op
{
   UGeckoInstruction inst;
   const ppc_op_info_t *opinfo;
   u32 address;
   u32 branchTo; /* PPC_ANALYST_NO_BRANCH when it is not one, or not to a fixed address */
   u32 regsIn;
   u32 regsOut;
   u32 fregsIn;
   s8 fregOut; /* negative for none */
   u8 crIn;
   u8 crOut;
   bool branchUsesCtr;
   bool branchIsIdleLoop;
   bool wantsFPRF;
   bool wantsCA;
   bool wantsCAInFlags;
   bool outputFPRF;
   bool outputCA;
   bool canEndBlock;
   bool canCauseException;
   bool skipLRStack;
   bool skip; /* followed BL-s for example */
   u8 crWillBeRead;
   u8 crWillBeWritten;
   u8 crDiscardable;
   /* which registers are still needed after this instruction in this block */
   u32 gprWillBeRead;
   u32 gprWillBeWritten;
   u32 fprWillBeRead;
   u32 fprWillBeWritten;
   /* which registers have values which are known to be unused after this instruction */
   u32 gprDiscardable;
   u32 fprDiscardable;
   /* we do double stores from GPRs, so we don't want to load a PowerPC floating point register
    * into an XMM only to move it again to a GPR afterwards. */
   u32 fprInXmm;
   /* whether an fpr is known to be an actual single-precision value at this point in the block. */
   u32 fprIsSingle;
   /* whether an fpr is known to have identical top and bottom halves (e.g. due to a single
    * instruction) */
   u32 fprIsDuplicated;
   /* whether an fpr is the output of a single-precision arithmetic instruction, i.e. whether we
    * can convert between single and double formats by just using the host machine's instruction
    * for it. (The reason why we can't always do this is because some games rely on the exact bits
    * of denormals and SNaNs being preserved as long as no arithmetic operation is performed on
    * them.) */
   u32 fprIsStoreSafeBeforeInst;
   u32 fprIsStoreSafeAfterInst;
} ppc_code_op_t;

/* The FPR it writes, as a set */
static INLINE u32 ppc_code_op_fregs_out(const ppc_code_op_t *op)
{
   return op->fregOut >= 0 ? COMMON_BIT(op->fregOut) : 0;
}

#define PPC_CODE_BLOCK_FETCH_RUNS 4u

typedef struct ppc_code_block
{
   u32 address;
   u32 num_instructions;
   u32 num_cycles;

   /* Whether it uses the FPU */
   bool uses_fpu;

   /* Are we a broken block? */
   bool broken;

   /* Did we have a memory exception? */
   bool memory_exception;

   /* Which GQRs this block uses, if any. */
   u8 gqr_used;

   /* Which GQRs this block modifies, if any. */
   u8 gqr_modified;

   /* Which GPRs this block reads from before defining, if any. */
   u32 gpr_inputs;

   /* Which memory locations are occupied by this block: in place, copied whole into the JIT's
    * block. */
   small_range_set_t physical_addresses;

   /* The instructions in the order they were fetched, which is not the order they are left in:
    * a run for each stretch of addresses, and none where there were more runs than fit. */
   u32 fetch_from[PPC_CODE_BLOCK_FETCH_RUNS];
   u32 fetch_count[PPC_CODE_BLOCK_FETCH_RUNS];
   u32 num_fetch_runs;
   bool fetch_runs_fit;
} ppc_code_block_t;

/* What a JIT can take */
enum
{
   /* Conditional branches within the blocks: they end on an unconditional branch or other
    * ENDBLOCK flagged instruction. */
   PPC_ANALYST_CONDITIONAL_CONTINUE = 1 << 0,

   /* Inline unconditional branches/calls/returns, and track the LR value to follow
    * unconditional return instructions. */
   PPC_ANALYST_BRANCH_FOLLOW = 1 << 1,

   /* Reorder compare/Rc instructions next to their associated branches and
    * merge in the JIT (for common cases, anyway). */
   PPC_ANALYST_BRANCH_MERGE = 1 << 2,

   /* Reorder carry instructions next to their associated branches and pass
    * carry flags in the x86 flags between them, instead of in XER. */
   PPC_ANALYST_CARRY_MERGE = 1 << 3,

   /* Reorder cror instructions next to their associated fcmp. */
   PPC_ANALYST_CROR_MERGE = 1 << 4
};

typedef struct ppc_analyzer
{
   u32 options; /* PPC_ANALYST_* */
   bool enable_branch_following;
   bool enable_float_exceptions;
   bool enable_div_by_zero_exceptions;
} ppc_analyzer_t;

/* The block at address, its instructions into ops: at most block_size of them. The address after
 * it. */
u32 ppc_analyze_block(const ppc_analyzer_t *analyzer, u32 address, ppc_code_block_t *block,
      ppc_code_op_t *ops, u32 block_size);

/* Finds the end of the function at address, for the symbol's size. False when it has none. A
 * max_size other than 0 is where to stop. */
bool ppc_analyze_function(u32 address, struct symbol *function, u32 max_size);

RETRO_END_DECLS

#endif
