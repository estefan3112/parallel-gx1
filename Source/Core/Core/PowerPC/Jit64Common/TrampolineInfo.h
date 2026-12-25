/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_POWERPC_JIT64COMMON_TRAMPOLINE_INFO_H
#define CORE_POWERPC_JIT64COMMON_TRAMPOLINE_INFO_H

#include "Common/CommonTypes.h"
#include "Common/x64Emitter.h"

/* Stores information we need to batch-patch a MOV with a call to the slow read/write path after
 * it faults. There will be 10s of thousands of these structs live, so be wary of making this too
 * big. They come zeroed from the map they are in. */
typedef struct trampoline_info
{
   /* The start of the store operation that failed -- we will patch a JMP here */
   u8 *start;

   /* The trampoline made for it, when it first faulted; made once, as the access can be put back */
   const u8 *trampoline;

   /* The start + len = end of the store operation (points to the next instruction) */
   u16 len;

   /* SAFE_LOADSTORE_* */
   u8 flags;

   /* Memory access size (in bytes) */
   u8 accessSize : 4;

   /* true if this is a read op vs a write */
   u8 read : 1;

   /* for read operations, true if needs sign-extension after load */
   u8 signExtend : 1;

   /* Set to true if we added the offset to the address and need to undo it */
   u8 offsetAddedToAddress : 1;

   /* The PPC PC for the current load/store block */
   u32 pc;

   /* Saved because we need these to make the ABI call in the trampoline */
   u32 registersInUse;

   /* The MOV operation */
   X64Reg nonAtomicSwapStoreSrc;

   /* src/dest for load/store */
   s32 offset;
   X64Reg op_reg;
   x64_oparg_t op_arg;
} trampoline_info_t;

#endif
