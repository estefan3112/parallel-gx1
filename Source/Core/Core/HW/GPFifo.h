// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

/* The write gather pipe: what the CPU writes to GATHER_PIPE_PHYSICAL_ADDRESS gathers here, and
 * goes into the FIFO in emulated RAM a block of GATHER_PIPE_SIZE at a time. More room than one
 * block, for the JIT's fast writes; overfilling it is no problem up to the real limit, the
 * update sends it in blocks. A plain struct and functions on it, as everything here is to be. */

#include <stddef.h>

#include "Common/CommonTypes.h"

struct pointer_wrap;

namespace Core
{
class System;
}

#define GATHER_PIPE_PHYSICAL_ADDRESS 0x0C008000u
#define GATHER_PIPE_SIZE 32u
#define GATHER_PIPE_EXTRA_SIZE (GATHER_PIPE_SIZE * 16)

typedef struct gp_fifo
{
  alignas(GATHER_PIPE_SIZE) u8 gather_pipe[GATHER_PIPE_EXTRA_SIZE];
  Core::System* system;
} gp_fifo_t;

/* Made with the system, before Init */
void gp_fifo_construct(gp_fifo_t* gp, Core::System* system);

void gp_fifo_init(gp_fifo_t* gp);
void gp_fifo_do_state(gp_fifo_t* gp, struct pointer_wrap* p);

void gp_fifo_reset_gather_pipe(gp_fifo_t* gp);
/* What has gathered goes into the FIFO, in whole blocks */
void gp_fifo_update_gather_pipe(gp_fifo_t* gp);
/* The same, where a whole block has gathered */
void gp_fifo_fast_check_gather_pipe(gp_fifo_t* gp);

/* Whether the buffer is not empty (WPAR's BNE bit). When the hardware sets it is not clear: the
 * 750CL manual has software read it to see that outstanding transfers are done, and
 * GXRedirectWriteGatherPipe and GXRestoreWriteGatherPipe (display lists) wait for it to clear,
 * so it cannot be any data in the FIFO; maybe more than a block pending transfer. Never set,
 * which keeps games that use display lists from hanging. */
static inline bool gp_fifo_is_bne(const gp_fifo_t* gp)
{
  return false;
}

void gp_fifo_write8(gp_fifo_t* gp, u8 value);
void gp_fifo_write16(gp_fifo_t* gp, u16 value);
void gp_fifo_write32(gp_fifo_t* gp, u32 value);
