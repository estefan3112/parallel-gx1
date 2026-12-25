/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_GP_FIFO_H
#define CORE_HW_GP_FIFO_H

/* The write gather pipe: what the CPU writes to GATHER_PIPE_PHYSICAL_ADDRESS gathers here, and
 * goes into the FIFO in emulated RAM a block of GATHER_PIPE_SIZE at a time. More room than one
 * block, for the JIT's fast writes; overfilling it is no problem up to the real limit, the
 * update sends it in blocks. A plain struct and functions on it, as everything here is to be. */

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;

#define GATHER_PIPE_PHYSICAL_ADDRESS 0x0C008000u
#define GATHER_PIPE_SIZE 32u
#define GATHER_PIPE_EXTRA_SIZE (GATHER_PIPE_SIZE * 16)

struct command_processor;
struct jit_interface;
struct memory_manager;
struct processor_interface;

typedef struct gp_fifo
{
  /* first, aligned as the system has this */
  u8 gather_pipe[GATHER_PIPE_EXTRA_SIZE];

  /* the CPU's: where the next write goes, moved by the JITs' code too, and the pipe */
  u8** write_ptr;
  u8** base_ptr;

  struct processor_interface* pi;
  struct memory_manager* memory;
  struct command_processor* cp;
  struct jit_interface* jit;
} gp_fifo_t;

/* Made with the system, and what it goes through, before Init */
void gp_fifo_construct(gp_fifo_t* gp, u8** write_ptr, u8** base_ptr,
                       struct processor_interface* pi, struct memory_manager* memory,
                       struct command_processor* cp, struct jit_interface* jit);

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
static INLINE bool gp_fifo_is_bne(const gp_fifo_t* gp)
{
  (void)gp;
  return false;
}

void gp_fifo_write8(gp_fifo_t* gp, u8 value);
void gp_fifo_write16(gp_fifo_t* gp, u16 value);
void gp_fifo_write32(gp_fifo_t* gp, u32 value);

RETRO_END_DECLS

#endif
