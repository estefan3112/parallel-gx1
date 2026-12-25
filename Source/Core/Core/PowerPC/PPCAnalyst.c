/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/PPCAnalyst.h"

#include <stdio.h>
#include <string.h>

#include "Common/SymbolDB.h"
#include "Core/HLE/HLE.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/SystemC.h"

/* How many branches a block follows: 0 does not perform block merging.
 * TODO: Find the optimal value. If it is small, the performance will be down. If it is big, the
 * size of generated code will be big and cache clearing will happen many times. */
#define MAX_FOLLOWED_BRANCHES 2

#define INST_NOP 0x60000000u
#define INST_BLR 0x4e800020u
#define INST_RFI 0x4c000064u

/* ---- Instructions */

static bool is_mfspr(UGeckoInstruction inst)
{
   return inst.OPCD == 31 && inst.SUBOP10 == 339;
}

static bool is_mtspr(UGeckoInstruction inst)
{
   return inst.OPCD == 31 && inst.SUBOP10 == 467;
}

/* The one a mfspr or mtspr is for */
static u32 get_spr(UGeckoInstruction inst)
{
   return inst.SPRU << 5 | (inst.SPRL & 0x1f);
}

static bool is_bcx(UGeckoInstruction inst)
{
   return inst.OPCD == 16;
}

static bool is_bx(UGeckoInstruction inst)
{
   return inst.OPCD == 18;
}

static bool is_bclrx(UGeckoInstruction inst)
{
   return inst.OPCD == 19 && inst.SUBOP10 == 16;
}

static bool is_bcctrx(UGeckoInstruction inst)
{
   return inst.OPCD == 19 && inst.SUBOP10 == 528;
}

/* Of bcx and bclrx */
static bool is_unconditional(UGeckoInstruction inst)
{
   return (inst.BO & BO_DONT_DECREMENT_FLAG) && (inst.BO & BO_DONT_CHECK_CONDITION);
}

/* Where a bx or bcx goes to, or PPC_ANALYST_NO_BRANCH */
static u32 get_branch_target(UGeckoInstruction inst, u32 address)
{
   u32 target;
   if (is_bcx(inst))
      target = (u32)SignExt16((s16)(inst.BD << 2));
   else if (is_bx(inst))
      target = (u32)SignExt26(inst.LI << 2);
   else
      return PPC_ANALYST_NO_BRANCH;
   return inst.AA ? target : target + address;
}

/* ---- Functions
 *
 * To find the size of each found function, scan
 * forward until we hit blr or rfi. Also collect which internal branch goes the farthest.
 * If any one goes farther than the blr or rfi, assume that there is more than
 * one blr or rfi, and keep scanning. */

bool ppc_analyze_function(u32 start, symbol_t *function, u32 max_size)
{
   mmu_t *const mmu = core_system_mmu(core_system_instance());
   u32 farthest     = start;
   u32 address;

   if (!function->name || !*function->name)
   {
      char name[16];
      snprintf(name, sizeof(name), "zz_%08x_", (unsigned)start);
      symbol_rename(function, name);
   }
   if (function->analyzed)
      return true; /* No error, just already did it. */

   function->size = 0;
   for (address = start;; address += 4)
   {
      mmu_read_instruction_t read;
      UGeckoInstruction inst;
      u32 target;

      function->size += 4;
      if (       function->size >= PPC_ANALYST_MAX_BLOCK_SIZE * 4
            || !mmu_host_is_instruction_ram_address(address))
         return false;
      if (max_size && function->size > max_size)
      {
         function->size -= 4;
         break;
      }
      read     = mmu_try_read_instruction(mmu, address);
      inst.hex = read.hex;
      if (!read.valid || !ppc_is_valid_instruction(inst))
         return false;

      if (inst.hex == INST_BLR || inst.hex == INST_RFI)
      {
         /* the final one, unless a branch goes past it */
         if (farthest <= address)
            break;
         continue;
      }
      /* A conditional branch within it: the others are calls and what leaves it */
      target = get_branch_target(inst, address);
      if (       target != PPC_ANALYST_NO_BRANCH && is_bcx(inst) && !inst.LK && target > farthest
            && target >= start && (!max_size || target < start + max_size))
         farthest = target;
   }
   function->address  = start;
   function->analyzed = true;
   return true;
}

/* ---- Reordering */

static bool can_end_block(const ppc_code_op_t *op)
{
   if (!(op->opinfo->flags & FL_ENDBLOCK))
      return false;
   return    !is_mtspr(op->inst) || get_spr(op->inst) == SPR_MMCR0
          || get_spr(op->inst) == SPR_MMCR1;
}

static bool can_swap_ops(const ppc_code_op_t *a, const ppc_code_op_t *b)
{
   const u64 not_moved = FL_TIMER | FL_NO_REORDER | FL_SET_OE;
   const u64 carry     = FL_SET_CA | FL_READ_CA;
   const u64 a_flags   = a->opinfo->flags;
   const u64 b_flags   = b->opinfo->flags;

   /* Any instruction which can raise an interrupt is *not* a possible swap candidate:
    * see https://bugs.dolphin-emu.org/issues/5864#note-7 for an example of a crash caused by
    * this error. */
   if (a->canCauseException || b->canCauseException || a->canEndBlock || b->canEndBlock)
      return false;
   if (((a_flags | b_flags) & not_moved) || ((a_flags & carry) && (b_flags & carry)))
      return false;

   /* For now, only integer ops are acceptable. */
   if (b->opinfo->type != PPC_OP_INTEGER)
      return false;

   /* No outputs of either may be inputs or outputs of the other */
   return    !(b->regsOut & (a->regsIn | a->regsOut)) && !(a->regsOut & b->regsIn)
          && !(b->crOut & (a->crIn | a->crOut)) && !(a->crOut & b->crIn);
}

enum reorder_type
{
   REORDER_CARRY,
   REORDER_CMP,
   REORDER_CROR
};

static bool is_reordered(const ppc_code_op_t *op, enum reorder_type type)
{
   switch (type)
   {
      case REORDER_CARRY:
         return (op->opinfo->flags & (FL_SET_CA | FL_SET_OE)) == FL_SET_CA
            && op->opinfo->type == PPC_OP_INTEGER;
      case REORDER_CMP:
         return op->crOut != 0;
      default:
         return op->inst.OPCD == 19 && op->inst.SUBOP10 == 449; /* cror */
   }
}

/* Instruction Reordering Pass
 * Carry pass: bubble carry-using instructions as close to each other as possible, so we can avoid
 * storing the carry flag.
 * Compare pass: bubble compare instructions next to branches, so they can be merged.
 * (if we add more merged branch instructions, add them here!) */
static void reorder_pass(ppc_code_op_t *ops, u32 count, bool reverse, enum reorder_type type)
{
   const int start     = reverse ? (int)count - 1 : 0;
   const int end       = reverse ? 0 : (int)count - 1;
   const int step      = reverse ? -1 : 1;
   int i               = start;
   int next            = start;
   bool go_backwards   = false;

   for (;;)
   {
      ppc_code_op_t *a, *b;
      ppc_code_op_t swapped;

      if (go_backwards)
      {
         i           -= step;
         go_backwards = false;
      }
      else
      {
         i     = next;
         next += step;
      }
      if (i == end)
         return;

      a = &ops[i];
      b = &ops[i + step];
      if (!is_reordered(a, type))
         continue;
      /* once we're next to a carry instruction, don't move away: if we read the CA flag, and the
       * previous instruction sets it, or the other way round */
      if (type == REORDER_CARRY && i != start)
      {
         const u64 wants = reverse ? FL_SET_CA : FL_READ_CA;
         const u64 has   = reverse ? FL_READ_CA : FL_SET_CA;
         if ((a->opinfo->flags & wants) && (ops[i - step].opinfo->flags & has))
            continue;
      }
      if (!can_swap_ops(a, b))
         continue;

      /* Alright, let's bubble it! */
      swapped = *a;
      *a      = *b;
      *b      = swapped;
      /* Bubbling an instruction sometimes reveals another opportunity to bubble an instruction,
       * so go one step backwards and check if we have such an opportunity. */
      go_backwards = i != start;
   }
}

static void reorder_ops(u32 options, ppc_code_op_t *ops, u32 count)
{
   /* For carry, bubble instructions *towards* each other; one direction often isn't enough
    * to get pairs like addc/adde next to each other. */
   if (options & PPC_ANALYST_CARRY_MERGE)
   {
      reorder_pass(ops, count, false, REORDER_CARRY);
      reorder_pass(ops, count, true, REORDER_CARRY);
   }

   /* Reorder instructions which write to CR (typically compare instructions) towards branches. */
   if (options & PPC_ANALYST_BRANCH_MERGE)
      reorder_pass(ops, count, false, REORDER_CMP);

   /* Reorder cror instructions upwards (e.g. towards an fcmp). Technically we should be more
    * picky about this, but cror seems to almost solely be used for this purpose in real code.
    * Additionally, the other boolean ops seem to almost never be used. */
   if (options & PPC_ANALYST_CROR_MERGE)
      reorder_pass(ops, count, true, REORDER_CROR);
}

/* ---- What an instruction reads and writes */

static void set_op_cr(ppc_code_op_t *op)
{
   const UGeckoInstruction inst = op->inst;
   const u64 flags              = op->opinfo->flags;
   const bool is_cr             = op->opinfo->type == PPC_OP_CR;

   if (flags & FL_READ_ALL_CR)
      op->crIn = 0xff;
   else if (flags & FL_READ_CRn)
      op->crIn = (u8)COMMON_BIT(inst.CRFS);
   else if (flags & FL_READ_CR_BI)
      op->crIn = (u8)COMMON_BIT(inst.BI >> 2);
   /* CR instructions only write to one bit of the destination CR,
    * so treat the other three bits of the destination as inputs */
   else if (is_cr)
      op->crIn = (u8)(COMMON_BIT(inst.CRBA >> 2) | COMMON_BIT(inst.CRBB >> 2)
            | COMMON_BIT(inst.CRBD >> 2));

   if (flags & FL_SET_ALL_CR)
      op->crOut = 0xff;
   else if (flags & FL_SET_CRn)
      op->crOut = (u8)COMMON_BIT(inst.CRFD);
   else if ((flags & FL_SET_CR0) || ((flags & FL_RC_BIT) && inst.Rc))
      op->crOut = COMMON_BIT(0);
   else if ((flags & FL_SET_CR1) || ((flags & FL_RC_BIT_F) && inst.Rc))
      op->crOut = COMMON_BIT(1);
   else if (is_cr)
      op->crOut = (u8)COMMON_BIT(inst.CRBD >> 2);
}

static void set_op_registers(ppc_code_op_t *op)
{
   const UGeckoInstruction inst = op->inst;
   const u64 flags              = op->opinfo->flags;

   if (flags & FL_OUT_A)
      op->regsOut |= COMMON_BIT(inst.RA);
   if (flags & FL_OUT_D)
      op->regsOut |= COMMON_BIT(inst.RD);
   if ((flags & FL_IN_A) || ((flags & FL_IN_A0) && inst.RA != 0))
      op->regsIn |= COMMON_BIT(inst.RA);
   if (flags & FL_IN_B)
      op->regsIn |= COMMON_BIT(inst.RB);
   if (flags & FL_IN_C)
      op->regsIn |= COMMON_BIT(inst.RC);
   if (flags & FL_IN_S)
      op->regsIn |= COMMON_BIT(inst.RS);
   if (inst.OPCD == 46) /* lmw: from rD up */
      op->regsOut |= 0xffffffffu << inst.RD;
   else if (inst.OPCD == 47) /* stmw */
      op->regsIn |= 0xffffffffu << inst.RS;

   op->fregOut = -1;
   if (flags & FL_OUT_FLOAT_D)
      op->fregOut = (s8)inst.FD;
   if (flags & FL_IN_FLOAT_A)
      op->fregsIn |= COMMON_BIT(inst.FA);
   if (flags & FL_IN_FLOAT_B)
      op->fregsIn |= COMMON_BIT(inst.FB);
   if (flags & FL_IN_FLOAT_C)
      op->fregsIn |= COMMON_BIT(inst.FC);
   if (flags & FL_IN_FLOAT_D)
      op->fregsIn |= COMMON_BIT(inst.FD);
   if (flags & FL_IN_FLOAT_S)
      op->fregsIn |= COMMON_BIT(inst.FS);
}

/* The rest of the op, which is zeroes but for its instruction, address and info */
static void set_op_stats(const ppc_analyzer_t *analyzer, ppc_code_block_t *block,
      ppc_code_op_t *op)
{
   const UGeckoInstruction inst = op->inst;
   const u64 flags              = op->opinfo->flags;

   set_op_cr(op);
   set_op_registers(op);

   op->wantsFPRF         = (flags & FL_READ_FPRF) != 0;
   op->outputFPRF        = (flags & FL_SET_FPRF) != 0;
   op->canEndBlock       = can_end_block(op);
   op->canCauseException = (flags & (FL_LOADSTORE | FL_PROGRAMEXCEPTION))
      || (analyzer->enable_float_exceptions && (flags & FL_FLOAT_EXCEPTION))
      || (analyzer->enable_div_by_zero_exceptions && (flags & FL_FLOAT_DIV));
   if ((flags & FL_USE_FPU) && !block->uses_fpu)
   {
      /* the first of them finds out whether the FPU is on */
      block->uses_fpu       = true;
      op->canCauseException = true;
   }

   /* We're going to try to avoid storing carry in XER if we can avoid it -- keep it in the x86
    * carry flag! If the instruction reads CA but doesn't write it, we still need to store CA in
    * XER; we can't leave it in flags. */
   op->wantsCA        = (flags & FL_READ_CA) != 0;
   op->outputCA       = (flags & FL_SET_CA) != 0;
   op->wantsCAInFlags = (analyzer->options & PPC_ANALYST_CARRY_MERGE) && op->wantsCA
      && op->outputCA && op->opinfo->type == PPC_OP_INTEGER;

   /* mfspr/mtspr can affect/use XER, so be super careful here
    * we need to note specifically that mfspr needs CA in XER, not in the x86 carry flag */
   if (is_mfspr(inst))
      op->wantsCA = get_spr(inst) == SPR_XER;
   if (is_mtspr(inst))
      op->outputCA = get_spr(inst) == SPR_XER;

   op->branchTo      = get_branch_target(inst, op->address);
   op->branchUsesCtr = (is_bcx(inst) || is_bclrx(inst) || is_bcctrx(inst))
      && !(inst.BO & BO_DONT_DECREMENT_FLAG);
}

/* Very basic algorithm to detect busy wait loops:
 *   * It loops to itself and does not contain any other branches.
 *   * It does not write to memory.
 *   * It only reads from registers it wrote to earlier in the loop, or it
 *     does not write to these registers.
 *
 * Would benefit a lot from basic inlining support - a lot of the most
 * used busy loops are DSP register interactions, which are bl/cmp/bne
 * (with the bl target a pure function that follows the above rules). We
 * don't detect these at the moment. */
static bool is_busy_wait_loop(const ppc_code_block_t *block, const ppc_code_op_t *ops, u32 last)
{
   u32 write_disallowed = 0;
   u32 written          = 0;
   u32 i;

   for (i = 0; i <= last; i++)
   {
      const ppc_code_op_t *const op = &ops[i];
      if (op->opinfo->type == PPC_OP_BRANCH)
      {
         if (op->branchUsesCtr)
            return false;
         if (op->branchTo == block->address && i == last)
            return true;
      }
      /* A `nop` is actually a `ori r0, r0, 0`, which would violate the rules (unless `r0` was
       * written earlier). In the future, some subsets of other instruction types might get
       * supported. Right now, only try loops that have this very restricted instruction set. */
      else if (op->inst.hex != INST_NOP)
      {
         if (op->opinfo->type != PPC_OP_INTEGER && op->opinfo->type != PPC_OP_LOAD)
            return false;
         write_disallowed |= op->regsIn & ~written;
         if (op->regsOut & write_disallowed)
            return false;
         written |= op->regsOut;
      }
   }
   return false;
}

/* ---- Blocks */

static void note_fetch(ppc_code_block_t *block, u32 address)
{
   const u32 runs = block->num_fetch_runs;
   if (runs && address == block->fetch_from[runs - 1] + 4 * block->fetch_count[runs - 1])
      block->fetch_count[runs - 1]++;
   else if (runs < PPC_CODE_BLOCK_FETCH_RUNS)
   {
      block->fetch_from[runs]  = address;
      block->fetch_count[runs] = 1;
      block->num_fetch_runs    = runs + 1;
   }
   else
      block->fetch_runs_fit = false;
}

/* Whether the block can go on after a branch that is taken only on some condition, or a trap */
static bool is_conditional_exit(UGeckoInstruction inst)
{
   if (is_bcx(inst) || is_bclrx(inst))
      return !is_unconditional(inst);
   /* Rare bcctrx with conditional branch, seen in NES games */
   if (is_bcctrx(inst))
      return !(inst.BO_2 & BO_DONT_CHECK_CONDITION);
   return inst.OPCD == 3 || (inst.OPCD == 31 && inst.SUBOP10 == 4); /* twi, tw */
}

/* The instructions of the block, in the order they run. Whether it ends as a block does, and not
 * for another reason. */
static bool read_block(const ppc_analyzer_t *analyzer, u32 *address, ppc_code_block_t *block,
      ppc_code_op_t *ops, u32 block_size)
{
   mmu_t *const mmu   = core_system_mmu(core_system_instance());
   const bool follows = analyzer->enable_branch_following
      && (analyzer->options & PPC_ANALYST_BRANCH_FOLLOW);
   ppc_code_op_t *call = NULL; /* the last one followed, whose return is not yet */
   u32 followed        = 0;
   u32 i;

   for (i = 0; i < block_size; i++)
   {
      const mmu_read_instruction_t read = mmu_try_read_instruction(mmu, *address);
      ppc_code_op_t *const op           = &ops[i];
      bool follow                       = false;
      bool is_conditional;

      if (!read.valid)
      {
         if (i == 0)
            block->memory_exception = true;
         return false;
      }

      block->num_instructions++;
      note_fetch(block, *address);
      small_range_set_insert(&block->physical_addresses, read.physical_address,
            read.physical_address + 4);

      memset(op, 0, sizeof(*op));
      op->inst.hex = read.hex;
      op->opinfo   = ppc_get_op_info(op->inst);
      op->address  = *address;
      set_op_stats(analyzer, block, op);
      block->num_cycles += op->opinfo->num_cycles;

      if (follows)
      {
         const UGeckoInstruction inst = op->inst;
         /* Unconditional bcx instructions are very rare. */
         if (block_size > 1 && (is_bx(inst) || (is_bcx(inst) && is_unconditional(inst))))
         {
            follow = true;
            if (inst.LK)
               call = op;
         }
         else if (is_bclrx(inst) && !inst.LK && call)
         {
            op->branchTo = call->address + 4;
            if (is_unconditional(inst) && followed < MAX_FOLLOWED_BRANCHES)
            {
               /* bclrx with unconditional branch = return
                * Follow it if we can propagate the LR value of the last CALL instruction.
                * Through it would be easy to track the upper level of call/return,
                * we can't guarantee the LR value. The PPC ABI forces all functions to push
                * the LR value on the stack as there are no spare registers. So we'd need
                * to check all store instructions to not alias with the stack. */
               follow   = true;
               op->skip = true;

               /* Skip the RET, so also don't generate the stack entry for the BLR optimization. */
               call->skipLRStack = true;
               call              = NULL;
            }
         }
         /* LR has been overwritten, so we give up on following the return address. */
         else if (is_mtspr(inst) && get_spr(inst) == SPR_LR)
            call = NULL;
      }
      is_conditional       = (analyzer->options & PPC_ANALYST_CONDITIONAL_CONTINUE)
         && is_conditional_exit(op->inst);
      op->branchIsIdleLoop = op->branchTo == block->address && is_busy_wait_loop(block, ops, i);

      if (follow && followed < MAX_FOLLOWED_BRANCHES)
      {
         /* Follow the unconditional branch. */
         followed++;
         *address = op->branchTo;
         continue;
      }
      *address += 4;
      if (is_conditional)
      {
         /* If we skip any conditional branch, we can't guarantee to get the matching CALL/RET
          * pair. So we stop inlining the RET here and let the BLR optimization handle this
          * case. */
         call = NULL;
      }
      else if (op->canEndBlock) /* right now we stop early */
         return true;
   }
   return false;
}

static bool is_store(const ppc_code_op_t *op)
{
   return    op->opinfo->type == PPC_OP_STORE || op->opinfo->type == PPC_OP_STORE_FP
          || op->opinfo->type == PPC_OP_STORE_PS;
}

/* What of the registers and flags is used later. The next block (or any branch that can leave the
 * block) is assumed to want the flags, to be safe. */
static void scan_backwards(ppc_code_block_t *block, ppc_code_op_t *ops)
{
   power_pc_t *const ppc         = core_system_ppc(core_system_instance());
   const enum ppc_core_mode mode = ppc_mode(ppc);
   bool wants_fprf               = true;
   bool wants_ca                 = true;
   u32 cr_read = 0, cr_written = 0, cr_discardable = 0;
   u32 gpr_read = 0, gpr_written = 0, gpr_discardable = 0;
   u32 fpr_read = 0, fpr_written = 0, fpr_discardable = 0, fpr_in_xmm = 0;
   u32 i;

   for (i = block->num_instructions; i-- > 0;)
   {
      ppc_code_op_t *const op   = &ops[i];
      const u32 fregs_out       = ppc_code_op_fregs_out(op);
      const bool op_wants_fprf  = op->wantsFPRF;
      const bool op_wants_ca    = op->wantsCA;
      u32 hook_index;
      const bool hle            = hle_try_replace_function(&ppc->symbol_db, op->address, mode,
            &hook_index) != HLE_HOOK_NONE;
      const bool may_exit_block = hle || op->canEndBlock || op->canCauseException;

      /* If we're doing a gather pipe interrupt check after this instruction, we need to
       * be able to flush all registers, so we can't have any discarded registers. */
      if (is_store(op) || (op->inst.OPCD == 31 && op->inst.SUBOP10 == 854)) /* eieio */
      {
         gpr_discardable = 0;
         fpr_discardable = 0;
         cr_discardable  = 0;
      }

      op->wantsFPRF = wants_fprf || may_exit_block;
      op->wantsCA   = wants_ca || may_exit_block;
      wants_fprf    = op_wants_fprf || (op->wantsFPRF && !op->outputFPRF);
      wants_ca      = op_wants_ca || (op->wantsCA && !op->outputCA);

      op->gprWillBeRead    = gpr_read;
      op->gprWillBeWritten = gpr_written;
      op->fprWillBeRead    = fpr_read;
      op->fprWillBeWritten = fpr_written;
      op->crWillBeRead     = (u8)cr_read;
      op->crWillBeWritten  = (u8)cr_written;
      op->gprDiscardable   = gpr_discardable;
      op->fprDiscardable   = fpr_discardable;
      op->crDiscardable    = (u8)cr_discardable;
      op->fprInXmm         = fpr_in_xmm;

      if (hle)
      {
         gpr_read    = 0;
         gpr_written = 0;
         fpr_read    = 0;
         fpr_written = 0;
         fpr_in_xmm  = 0;
         cr_read     = 0;
         cr_written  = 0;
      }
      else
      {
         gpr_read     = (gpr_read & ~op->regsOut) | op->regsIn;
         gpr_written |= op->regsOut;
         fpr_read     = (fpr_read & ~fregs_out) | op->fregsIn;
         fpr_written |= fregs_out;
         cr_read      = (cr_read & ~(u32)op->crOut) | op->crIn;
         cr_written  |= op->crOut;
         if (!(op->opinfo->flags & FL_STORE_DOUBLE))
            fpr_in_xmm |= op->fregsIn;
      }
      if (may_exit_block)
      {
         gpr_discardable = 0;
         fpr_discardable = 0;
         cr_discardable  = 0;
      }
      else
      {
         gpr_discardable = (gpr_discardable | op->regsOut) & ~op->regsIn;
         fpr_discardable = (fpr_discardable | fregs_out) & ~op->fregsIn;
         cr_discardable  = (cr_discardable | op->crOut) & ~(u32)op->crIn;
      }
   }
   block->gpr_inputs = gpr_read;
}

/* What is known of the FPRs' values, and the GQRs' uses */
static void scan_forwards(ppc_code_block_t *block, ppc_code_op_t *ops)
{
   u32 is_single = 0, is_duplicated = 0, is_store_safe = 0;
   u32 i;

   for (i = 0; i < block->num_instructions; i++)
   {
      ppc_code_op_t *const op     = &ops[i];
      const u64 flags             = op->opinfo->flags;
      const enum ppc_op_type type = op->opinfo->type;

      op->fprIsSingle             = is_single;
      op->fprIsDuplicated         = is_duplicated;
      op->fprIsStoreSafeBeforeInst = is_store_safe;
      if (op->fregOut >= 0)
      {
         const u32 out        = (u32)op->fregOut;
         const bool to_single = type == PPC_OP_SINGLE_FP || (flags & FL_ROUND_SINGLE);
         u32 copied           = 0; /* the inputs whose bits are copied */
         if (flags & FL_IN_FLOAT_A_BITEXACT)
            copied |= COMMON_BIT(op->inst.FA);
         if (flags & FL_IN_FLOAT_B_BITEXACT)
            copied |= COMMON_BIT(op->inst.FB);
         if (flags & FL_IN_FLOAT_C_BITEXACT)
            copied |= COMMON_BIT(op->inst.FC);

         is_duplicated = common_with_bit(is_duplicated, out,
               to_single || (flags & FL_LOAD_SINGLE));
         if (to_single || (flags & FL_LOAD_SINGLE))
            is_single |= COMMON_BIT(out);
         else if (copied)
            is_single = common_with_bit(is_single, out, (is_single & copied) == copied);
         else
            is_single = common_with_bit(is_single, out,
                  type == PPC_OP_PS || type == PPC_OP_LOAD_PS);

         /* If the instruction copies bits between registers (without flushing denormals to zero
          * or turning SNaN into QNaN), the output is store-safe if the inputs are. Other FPU
          * instructions are store-safe if they perform a single-precision arithmetic operation.
          * TODO: if we go directly from a load to store, skip conversion entirely?
          * TODO: if we go directly from a load to a float instruction, and the value isn't used
          * for anything else, we can use fast single -> double conversion after the load. */
         is_store_safe = common_with_bit(is_store_safe, out, copied
               ? (is_store_safe & copied) == copied : to_single || type == PPC_OP_PS);
      }
      /* Careful: changing the float mode in a block breaks the store-safe optimization,
       * since a previous float op might have had FTZ off while the later store has FTZ on.
       * So, discard all information we have. */
      if (flags & FL_SET_FP_MODE)
         is_store_safe = 0;
      op->fprIsStoreSafeAfterInst = is_store_safe;

      if (type == PPC_OP_STORE_PS || type == PPC_OP_LOAD_PS)
         block->gqr_used |= (u8)COMMON_BIT(op->inst.OPCD == 4 ? op->inst.Ix : op->inst.I);
      if (is_mtspr(op->inst))
      {
         const u32 gqr = get_spr(op->inst) - SPR_GQR0;
         if (gqr <= 7)
            block->gqr_modified |= (u8)COMMON_BIT(gqr);
      }
   }
}

u32 ppc_analyze_block(const ppc_analyzer_t *analyzer, u32 address, ppc_code_block_t *block,
      ppc_code_op_t *ops, u32 block_size)
{
   bool found_exit;

   memset(block, 0, sizeof(*block));
   block->address        = address;
   block->fetch_runs_fit = true;

   found_exit    = read_block(analyzer, &address, block, ops, block_size);
   block->broken = (!found_exit && block->num_instructions > 0) || block_size == 1;

   if (block->num_instructions > 1)
      reorder_ops(analyzer->options, ops, block->num_instructions);
   scan_backwards(block, ops);
   scan_forwards(block, ops);
   return address;
}
