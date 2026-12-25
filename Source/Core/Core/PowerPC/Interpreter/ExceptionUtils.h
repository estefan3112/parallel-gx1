/* Copyright 2018 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_INTERPRETER_EXCEPTION_UTILS_H
#define CORE_POWERPC_INTERPRETER_EXCEPTION_UTILS_H

#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "Core/PowerPC/Gekko.h"
#include "Core/PowerPC/PowerPC.h"

/* What a program exception is for, as SRR1 has it */
#define PROGRAM_EXCEPTION_FLOATING_POINT (1u << (31 - 11))
#define PROGRAM_EXCEPTION_ILLEGAL (1u << (31 - 12))
#define PROGRAM_EXCEPTION_PRIVILEGED (1u << (31 - 13))
#define PROGRAM_EXCEPTION_TRAP (1u << (31 - 14))

static INLINE void raise_alignment(ppc_state_t *state, u32 address)
{
   state->Exceptions  |= EXCEPTION_ALIGNMENT;
   state->spr[SPR_DAR] = address;
}

static INLINE void raise_dsi(ppc_state_t *state, u32 address)
{
   state->Exceptions  |= EXCEPTION_DSI;
   state->spr[SPR_DAR] = address;
}

static INLINE void raise_program(ppc_state_t *state, u32 cause)
{
   state->Exceptions   |= EXCEPTION_PROGRAM;
   state->spr[SPR_SRR1] = cause;
}

/* Whether an instruction for the supervisor alone may run; raises the exception where not */
static INLINE bool is_privileged(ppc_state_t *state)
{
   if (!state->msr.PR)
      return true;
   raise_program(state, PROGRAM_EXCEPTION_PRIVILEGED);
   return false;
}

#endif
