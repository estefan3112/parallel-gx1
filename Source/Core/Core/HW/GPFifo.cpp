// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/GPFifo.h"

#include <stddef.h>
#include <string.h>

#include "Common/CommonTypes.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/PowerPC/JitInterface.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"
#include "VideoCommon/CommandProcessor.h"

/* Ways it could go faster: not linked to the FIFO, written to memory a word at a time; linked,
 * through a fast wrapping buffer, not written to memory. Which is decided as it runs, so the
 * same block would need both: two versions of each such block compiled. */

static size_t gp_fifo_count(gp_fifo_t* gp)
{
  return gp->system->GetPPCState().gather_pipe_ptr - gp->gather_pipe;
}

static void gp_fifo_set_count(gp_fifo_t* gp, size_t size)
{
  gp->system->GetPPCState().gather_pipe_ptr = gp->gather_pipe + size;
}

void gp_fifo_construct(gp_fifo_t* gp, Core::System* system)
{
  memset(gp->gather_pipe, 0, sizeof(gp->gather_pipe));
  gp->system = system;
}

void gp_fifo_do_state(gp_fifo_t* gp, pointer_wrap_t* p)
{
  u32 pipe_count;
  POINTER_WRAP_DO(p, gp->gather_pipe);
  pipe_count = (u32)gp_fifo_count(gp);
  POINTER_WRAP_DO(p, pipe_count);
  gp_fifo_set_count(gp, pipe_count);
}

void gp_fifo_init(gp_fifo_t* gp)
{
  gp_fifo_reset_gather_pipe(gp);
  gp->system->GetPPCState().gather_pipe_base_ptr = gp->gather_pipe;
  memset(gp->gather_pipe, 0, sizeof(gp->gather_pipe));
}

void gp_fifo_reset_gather_pipe(gp_fifo_t* gp)
{
  gp_fifo_set_count(gp, 0);
}

void gp_fifo_update_gather_pipe(gp_fifo_t* gp)
{
  Core::System* const system = gp->system;
  memory_manager_t& memory = system->GetMemory();
  processor_interface_t& processor_interface = system->GetProcessorInterface();
  size_t pipe_count = gp_fifo_count(gp);
  size_t processed;

  for (processed = 0; pipe_count >= GATHER_PIPE_SIZE; processed += GATHER_PIPE_SIZE)
  {
    mem_copy_to_emu(&memory, processor_interface.fifo_cpu_write_pointer,
                    gp->gather_pipe + processed, GATHER_PIPE_SIZE);
    pipe_count -= GATHER_PIPE_SIZE;

    /* the CPU's write pointer moves on */
    if (processor_interface.fifo_cpu_write_pointer == processor_interface.fifo_cpu_end)
      processor_interface.fifo_cpu_write_pointer = processor_interface.fifo_cpu_base;
    else
      processor_interface.fifo_cpu_write_pointer += GATHER_PIPE_SIZE;

    cp_gather_pipe_bursted(&system->GetCommandProcessor());
  }

  /* the bytes past the last block back to the start */
  memmove(gp->gather_pipe, gp->gather_pipe + processed, pipe_count);
  gp_fifo_set_count(gp, pipe_count);
}

void gp_fifo_fast_check_gather_pipe(gp_fifo_t* gp)
{
  if (gp_fifo_count(gp) >= GATHER_PIPE_SIZE)
    gp_fifo_update_gather_pipe(gp);
}

static void gp_fifo_check_gather_pipe(gp_fifo_t* gp)
{
  if (gp_fifo_count(gp) >= GATHER_PIPE_SIZE)
  {
    gp_fifo_update_gather_pipe(gp);
    /* where slow FIFO writes are, for the JIT to check after them */
    jiti_compile_exception_check(gp->system->GetJitInterface(), JITI_EXCEPTION_FIFO_WRITE);
  }
}

/* Byteswapped as given */
static void gp_fifo_fast_write8(gp_fifo_t* gp, u8 value)
{
  PowerPC::PowerPCState& ppc_state = gp->system->GetPPCState();
  *ppc_state.gather_pipe_ptr = value;
  ppc_state.gather_pipe_ptr += sizeof(u8);
}

static void gp_fifo_fast_write16(gp_fifo_t* gp, u16 value)
{
  PowerPC::PowerPCState& ppc_state = gp->system->GetPPCState();
  value = common_swap16(value);
  memcpy(ppc_state.gather_pipe_ptr, &value, sizeof(u16));
  ppc_state.gather_pipe_ptr += sizeof(u16);
}

static void gp_fifo_fast_write32(gp_fifo_t* gp, u32 value)
{
  PowerPC::PowerPCState& ppc_state = gp->system->GetPPCState();
  value = common_swap32(value);
  memcpy(ppc_state.gather_pipe_ptr, &value, sizeof(u32));
  ppc_state.gather_pipe_ptr += sizeof(u32);
}

void gp_fifo_write8(gp_fifo_t* gp, u8 value)
{
  gp_fifo_fast_write8(gp, value);
  gp_fifo_check_gather_pipe(gp);
}

void gp_fifo_write16(gp_fifo_t* gp, u16 value)
{
  gp_fifo_fast_write16(gp, value);
  gp_fifo_check_gather_pipe(gp);
}

void gp_fifo_write32(gp_fifo_t* gp, u32 value)
{
  gp_fifo_fast_write32(gp, value);
  gp_fifo_check_gather_pipe(gp);
}
