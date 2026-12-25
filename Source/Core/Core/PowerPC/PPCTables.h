/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_PPC_TABLES_H
#define CORE_POWERPC_PPC_TABLES_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/CommonTypes.h"
#include "Core/PowerPC/Gekko.h"

RETRO_BEGIN_DECLS

/* What an instruction can do. */
#define FL_SET_CR0 (UINT64_C(1) << 0) /* Sets CR0. */
#define FL_SET_CR1 (UINT64_C(1) << 1) /* Sets CR1. */
#define FL_SET_CRn (UINT64_C(1) << 2) /* Sets a CR determined by the CRFD field. */
#define FL_SET_CA (UINT64_C(1) << 3) /* Sets the carry flag. */
#define FL_READ_CA (UINT64_C(1) << 4) /* Reads the carry flag. */
#define FL_RC_BIT (UINT64_C(1) << 5) /* Sets the record bit. */
/* Sets the record bit. Used for floating point instructions that do this. */
#define FL_RC_BIT_F (UINT64_C(1) << 6)
/* Specifies that the instruction can be used as an exit point for a JIT block. */
#define FL_ENDBLOCK (UINT64_C(1) << 7)
#define FL_IN_A (UINT64_C(1) << 8) /* Uses rA as an input. */
/* Uses rA as an input. Indicates that if rA is zero, the value zero is used, not the contents of
 * r0. */
#define FL_IN_A0 (UINT64_C(1) << 9)
#define FL_IN_B (UINT64_C(1) << 10) /* Uses rB as an input. */
#define FL_IN_C (UINT64_C(1) << 11) /* Uses rC as an input. */
#define FL_IN_S (UINT64_C(1) << 12) /* Uses rS as an input. */
#define FL_IN_AB (FL_IN_A | FL_IN_B)
#define FL_IN_AC (FL_IN_A | FL_IN_C)
#define FL_IN_ABC (FL_IN_A | FL_IN_B | FL_IN_C)
#define FL_IN_SB (FL_IN_S | FL_IN_B)
#define FL_IN_A0B (FL_IN_A0 | FL_IN_B)
#define FL_IN_A0BC (FL_IN_A0 | FL_IN_B | FL_IN_C)
#define FL_OUT_D (UINT64_C(1) << 13) /* rD is used as a destination. */
#define FL_OUT_A (UINT64_C(1) << 14) /* rA is used as a destination. */
#define FL_OUT_AD (FL_OUT_A | FL_OUT_D)
#define FL_TIMER (UINT64_C(1) << 15) /* Used only for mftb. */
#define FL_CHECKEXCEPTIONS (UINT64_C(1) << 16) /* Used with rfi/rfid. */
/* Instruction should not be reordered by our optimizations. */
#define FL_NO_REORDER (UINT64_C(1) << 17)
#define FL_USE_FPU (UINT64_C(1) << 18) /* Used to indicate a floating point instruction. */
#define FL_LOADSTORE (UINT64_C(1) << 19) /* Used to indicate a load/store instruction. */
#define FL_SET_FPRF (UINT64_C(1) << 20) /* Sets bits in the FPRF. */
#define FL_READ_FPRF (UINT64_C(1) << 21) /* Reads bits from the FPRF. */
#define FL_SET_OE (UINT64_C(1) << 22) /* Sets the overflow flag. */
#define FL_IN_FLOAT_A (UINT64_C(1) << 23) /* frA is used as an input. */
#define FL_IN_FLOAT_B (UINT64_C(1) << 24) /* frB is used as an input. */
#define FL_IN_FLOAT_C (UINT64_C(1) << 25) /* frC is used as an input. */
#define FL_IN_FLOAT_S (UINT64_C(1) << 26) /* frS is used as an input. */
#define FL_IN_FLOAT_D (UINT64_C(1) << 27) /* frD is used as an input. */
#define FL_IN_FLOAT_AB (FL_IN_FLOAT_A | FL_IN_FLOAT_B)
#define FL_IN_FLOAT_AC (FL_IN_FLOAT_A | FL_IN_FLOAT_C)
#define FL_IN_FLOAT_ABC (FL_IN_FLOAT_A | FL_IN_FLOAT_B | FL_IN_FLOAT_C)
#define FL_OUT_FLOAT_D (UINT64_C(1) << 28) /* frD is used as a destination. */
/* Used in the case of double ops (they don't modify the top half of the output) */
#define FL_INOUT_FLOAT_D (FL_IN_FLOAT_D | FL_OUT_FLOAT_D)
/* The output is based on the exact bits in frA. */
#define FL_IN_FLOAT_A_BITEXACT (UINT64_C(1) << 29)
/* The output is based on the exact bits in frB. */
#define FL_IN_FLOAT_B_BITEXACT (UINT64_C(1) << 30)
/* The output is based on the exact bits in frC. */
#define FL_IN_FLOAT_C_BITEXACT (UINT64_C(1) << 31)
#define FL_IN_FLOAT_AB_BITEXACT (FL_IN_FLOAT_A_BITEXACT | FL_IN_FLOAT_B_BITEXACT)
#define FL_IN_FLOAT_BC_BITEXACT (FL_IN_FLOAT_B_BITEXACT | FL_IN_FLOAT_C_BITEXACT)
/* May generate a program exception (not floating point). */
#define FL_PROGRAMEXCEPTION (UINT64_C(1) << 32)
/* May generate a program exception (floating point). */
#define FL_FLOAT_EXCEPTION (UINT64_C(1) << 33)
/* May generate a program exception (FP) due to division by 0. */
#define FL_FLOAT_DIV (UINT64_C(1) << 34)
#define FL_SET_ALL_CR (UINT64_C(1) << 35) /* Sets every CR. */
#define FL_READ_CRn (UINT64_C(1) << 36) /* Reads a CR determined by the CRFS field. */
#define FL_READ_CR_BI (UINT64_C(1) << 37) /* Reads a CR determined by the BI field. */
#define FL_READ_ALL_CR (UINT64_C(1) << 38) /* Reads every CR. */
#define FL_SET_CRx (FL_SET_CR0 | FL_SET_CR1 | FL_SET_CRn | FL_SET_ALL_CR)
#define FL_READ_CRx (FL_READ_CRn | FL_READ_CR_BI | FL_READ_ALL_CR)
#define FL_SET_MSR (UINT64_C(1) << 39)
/* What the analyzer told apart by the name: stfd*, frsp*, lfs*, mtfs* */
/* Stores a float register as a double, its bits as they are. */
#define FL_STORE_DOUBLE (UINT64_C(1) << 40)
#define FL_ROUND_SINGLE (UINT64_C(1) << 41) /* Rounds to single precision. */
#define FL_LOAD_SINGLE (UINT64_C(1) << 42) /* Loads a single as a double. */
/* Writes the FPSCR, its rounding and flush-to-zero modes. */
#define FL_SET_FP_MODE (UINT64_C(1) << 43)

enum ppc_op_type
{
   PPC_OP_INTEGER,
   PPC_OP_CR,
   PPC_OP_SPR,
   PPC_OP_SYSTEM,
   PPC_OP_SYSTEM_FP,
   PPC_OP_LOAD,
   PPC_OP_STORE,
   PPC_OP_LOAD_FP,
   PPC_OP_STORE_FP,
   PPC_OP_DOUBLE_FP,
   PPC_OP_SINGLE_FP,
   PPC_OP_LOAD_PS,
   PPC_OP_STORE_PS,
   PPC_OP_PS,
   PPC_OP_DATA_CACHE,
   PPC_OP_INSTRUCTION_CACHE,
   PPC_OP_BRANCH,
   PPC_OP_UNKNOWN
};

struct interpreter;

/* What the interpreter runs an instruction with */
typedef void (*interp_instruction_t)(struct interpreter *interpreter, UGeckoInstruction inst);

typedef struct ppc_op_info
{
   const char *opname;
   interp_instruction_t interpret;
   enum ppc_op_type type;
   u32 num_cycles;
   u64 flags; /* FL_* */
} ppc_op_info_t;

/* Before the others, once */
void ppc_tables_init(void);

const ppc_op_info_t *ppc_get_op_info(UGeckoInstruction inst);
/* False for what is not an instruction, which has an info too */
bool ppc_is_valid_instruction(UGeckoInstruction inst);

RETRO_END_DECLS

#endif
