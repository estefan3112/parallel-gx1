/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/GPFifo.h"

#include <string.h>

#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/HW/MemmapC.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/PowerPC/JitInterface.h"
#include "VideoCommon/CommandProcessor.h"

/* Ways it could go faster: not linked to the FIFO, written to memory a word at a time; linked,
 * through a fast wrapping buffer, not written to memory. Which is decided as it runs, so the
 * same block would need both: two versions of each such block compiled. */

/* How much has gathered */
#define GP_FIFO_COUNT(gp) ((size_t)(*(gp)->write_ptr - (gp)->gather_pipe))

void gp_fifo_construct(gp_fifo_t *gp, u8 **write_ptr, u8 **base_ptr,
      struct processor_interface *pi, struct memory_manager *memory,
      struct command_processor *cp, struct jit_interface *jit)
{
   memset(gp->gather_pipe, 0, sizeof(gp->gather_pipe));
   gp->write_ptr = write_ptr;
   gp->base_ptr  = base_ptr;
   gp->pi        = pi;
   gp->memory    = memory;
   gp->cp        = cp;
   gp->jit       = jit;
}

void gp_fifo_do_state(gp_fifo_t *gp, pointer_wrap_t *p)
{
   u32 count;
   POINTER_WRAP_DO(p, gp->gather_pipe);
   count = (u32)GP_FIFO_COUNT(gp);
   POINTER_WRAP_DO(p, count);
   /* Whatever the state held, it stays in the pipe. */
   *gp->write_ptr = gp->gather_pipe + count % GATHER_PIPE_EXTRA_SIZE;
}

void gp_fifo_init(gp_fifo_t *gp)
{
   gp_fifo_reset_gather_pipe(gp);
   *gp->base_ptr = gp->gather_pipe;
   memset(gp->gather_pipe, 0, sizeof(gp->gather_pipe));
}

void gp_fifo_reset_gather_pipe(gp_fifo_t *gp)
{
   *gp->write_ptr = gp->gather_pipe;
}

void gp_fifo_update_gather_pipe(gp_fifo_t *gp)
{
   processor_interface_t *const pi = gp->pi;
   size_t count                    = GP_FIFO_COUNT(gp);
   const u8 *block                 = gp->gather_pipe;

   for (; count >= GATHER_PIPE_SIZE; block += GATHER_PIPE_SIZE)
   {
      mem_copy_to_emu(gp->memory, pi->fifo_cpu_write_pointer, block, GATHER_PIPE_SIZE);
      count -= GATHER_PIPE_SIZE;

      /* the CPU's write pointer moves on */
      if (pi->fifo_cpu_write_pointer == pi->fifo_cpu_end)
         pi->fifo_cpu_write_pointer = pi->fifo_cpu_base;
      else
         pi->fifo_cpu_write_pointer += GATHER_PIPE_SIZE;

      cp_gather_pipe_bursted(gp->cp);
   }

   /* the bytes past the last block back to the start */
   if (count)
      memmove(gp->gather_pipe, block, count);
   *gp->write_ptr = gp->gather_pipe + count;
}

void gp_fifo_fast_check_gather_pipe(gp_fifo_t *gp)
{
   if (GP_FIFO_COUNT(gp) >= GATHER_PIPE_SIZE)
      gp_fifo_update_gather_pipe(gp);
}

static void gp_fifo_check_gather_pipe(gp_fifo_t *gp)
{
   if (GP_FIFO_COUNT(gp) >= GATHER_PIPE_SIZE)
   {
      gp_fifo_update_gather_pipe(gp);
      /* where slow FIFO writes are, for the JIT to check after them */
      jiti_compile_exception_check(gp->jit, JITI_EXCEPTION_FIFO_WRITE);
   }
}

void gp_fifo_write8(gp_fifo_t *gp, u8 value)
{
   **gp->write_ptr  = value;
   *gp->write_ptr  += sizeof(value);
   gp_fifo_check_gather_pipe(gp);
}

void gp_fifo_write16(gp_fifo_t *gp, u16 value)
{
   value = common_swap16(value);
   memcpy(*gp->write_ptr, &value, sizeof(value));
   *gp->write_ptr += sizeof(value);
   gp_fifo_check_gather_pipe(gp);
}

void gp_fifo_write32(gp_fifo_t *gp, u32 value)
{
   value = common_swap32(value);
   memcpy(*gp->write_ptr, &value, sizeof(value));
   *gp->write_ptr += sizeof(value);
   gp_fifo_check_gather_pipe(gp);
}
