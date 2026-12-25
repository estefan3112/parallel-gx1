/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_JITCOMMON_CONSTANT_PROPAGATION_H
#define CORE_POWERPC_JITCOMMON_CONSTANT_PROPAGATION_H

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/BitUtils.h"
#include "Common/CommonTypes.h"
#include "Core/PowerPC/Gekko.h"

RETRO_BEGIN_DECLS

/* What an instruction writes to a flag: nothing, or the flag cleared or set */
enum
{
   FLAG_UNWRITTEN = 0,
   FLAG_CLEAR,
   FLAG_SET
};

typedef struct const_prop_result
{
   /* If gpr is non-negative, this is the value the instruction writes to that GPR. */
   u32 gpr_value;

   /* If the instruction couldn't be evaluated or doesn't output to a GPR, this is -1.
    * Otherwise, this is the GPR that the instruction writes to. */
   s8 gpr;

   /* Whether the instruction was able to be fully evaluated with no side effects unaccounted for,
    * or in other words, whether the JIT can skip emitting code for this instruction. */
   bool instruction_fully_executed;

   /* If true, CR0 needs to be set based on gpr_value. */
   bool compute_rc;

   /* What the instruction writes to the carry and overflow flags (FLAG_*) */
   u8 carry;
   u8 overflow;
} const_prop_result_t;

/* The GPRs whose values are known where a block is being compiled. All zero knows none. */
typedef struct const_prop
{
   u32 gpr_values[32];
   u32 known; /* a bit per GPR */
} const_prop_t;

const_prop_result_t const_prop_evaluate(const const_prop_t *cp, UGeckoInstruction inst, u64 flags);

static INLINE bool const_prop_has(const const_prop_t *cp, size_t gpr)
{
   return (cp->known & COMMON_BIT(gpr)) != 0;
}

static INLINE u32 const_prop_get(const const_prop_t *cp, size_t gpr)
{
   return cp->gpr_values[gpr];
}

static INLINE void const_prop_set(const_prop_t *cp, size_t gpr, u32 value)
{
   cp->known |= COMMON_BIT(gpr);
   cp->gpr_values[gpr] = value;
}

/* Forgets the GPRs of a mask */
static INLINE void const_prop_forget(const_prop_t *cp, u32 gprs)
{
   cp->known &= ~gprs;
}

static INLINE void const_prop_apply(const_prop_t *cp, const const_prop_result_t *result)
{
   if (result->gpr >= 0)
      const_prop_set(cp, (size_t)result->gpr, result->gpr_value);
}

RETRO_END_DECLS

#endif
