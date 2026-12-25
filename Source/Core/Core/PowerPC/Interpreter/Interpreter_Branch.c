/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/PowerPC/Interpreter/Interpreter.h"

#include "Common/CommonTypes.h"
#include "Core/HLE/HLE.h"
#include "Core/PowerPC/Interpreter/ExceptionUtils.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/SystemC.h"

void interp_bx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;

   if (inst.LK)
      LR(*state) = state->pc + 4;

   state->npc = (u32)SignExt26(inst.LI << 2);
   if (!inst.AA)
      state->npc += state->pc;

   interpreter->end_block = true;
}

/* Whether a conditional branch is taken: what its BO says of the CTR, which it may count down,
 * and of the CR's bit bi */
static INLINE bool is_branch_taken(ppc_state_t *state, u32 bo, u32 bi)
{
   bool counter = true;
   if (!(bo & BO_DONT_DECREMENT_FLAG))
   {
      CTR(*state)--;
      counter = (CTR(*state) != 0) != ((bo >> 1 & 1) != 0);
   }
   return counter && ((bo & BO_DONT_CHECK_CONDITION) || ppc_cr_bit(state, bi) == (bo >> 3 & 1));
}

void interp_bcx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;

   if (is_branch_taken(state, inst.BO, inst.BI))
   {
      if (inst.LK)
         LR(*state) = state->pc + 4;

      state->npc = (u32)SignExt16((s16)(inst.BD << 2));
      if (!inst.AA)
         state->npc += state->pc;
   }

   interpreter->end_block = true;
}

void interp_bcctrx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;

   /* One that decrements the CTR it goes to is invalid, and does not */
   if (is_branch_taken(state, inst.BO_2 | BO_DONT_DECREMENT_FLAG, inst.BI_2))
   {
      state->npc = CTR(*state) & ~3u;
      if (inst.LK_3)
         LR(*state) = state->pc + 4;
   }

   interpreter->end_block = true;
}

void interp_bclrx(interpreter_t *interpreter, UGeckoInstruction inst)
{
   ppc_state_t *state = interpreter->ppc_state;

   if (is_branch_taken(state, inst.BO_2, inst.BI_2))
   {
      state->npc = LR(*state) & ~3u;
      if (inst.LK_3)
         LR(*state) = state->pc + 4;
   }

   interpreter->end_block = true;
}

void interp_hle_function(interpreter_t *interpreter, UGeckoInstruction inst)
{
   interpreter->end_block = true;
   hle_execute(inst.hex);
}

void interp_rfi(interpreter_t *interpreter, UGeckoInstruction inst)
{
   /* The bits of the MSR that SRR1 saves.
    * Gecko/Broadway can save more bits than explicitly defined in ppc spec */
   const u32 mask     = 0x87C0FFFF;
   ppc_state_t *state = interpreter->ppc_state;
   (void)inst;

   if (!is_privileged(state))
      return;

   /* MSR[13] is set to 0. */
   state->msr.Hex = ((state->msr.Hex & ~mask) | (SRR1(*state) & mask)) & 0xFFFBFFFF;
   /* Here we should check if there are pending exceptions, and if their corresponding enable bits
    * are set
    * if above is true, we'd do:
    * ppc_check_exceptions();
    * else
    * set NPC to saved offset and resume */
   state->npc = SRR0(*state);

   ppc_msr_updated(core_system_ppc(interpreter->system));

   interpreter->end_block = true;
}

/* sc isn't really used for anything important in GameCube games (just for a write barrier) so we
 * really don't have to emulate it.
 * We do it anyway, though :P */
void interp_sc(interpreter_t *interpreter, UGeckoInstruction inst)
{
   (void)inst;
   interpreter->ppc_state->Exceptions |= EXCEPTION_SYSCALL;
   interp_check_exceptions(interpreter);
}
