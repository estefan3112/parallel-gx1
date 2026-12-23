// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/PixelEngine.h"

#include <retro_miscellaneous.h>

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"

#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/System.h"

#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/Fifo.h"
#include "VideoCommon/PerfQueryBase.h"
#include "VideoCommon/VideoBackendBase.h"

#define PE_PENDING_TOKEN_INT (1 << 16)
#define PE_PENDING_FINISH_INT (1 << 17)
#define PE_PENDING_EVENT_RAISED (1 << 18)

static void pe_set_token_finish_event(Core::System& system, u64 userdata, s64 cycles_late);

void pe_construct(pixel_engine_t* pe, Core::System* system)
{
  pe->system = system;
  pe->z_conf = 0;
  pe->alpha_conf = 0;
  pe->dst_alpha_conf = 0;
  pe->alpha_mode_conf = 0;
  pe->alpha_read = 0;
  pe->control = 0;
  retro_atomic_int_init(&pe->pending, 0);
  pe->token = 0;
  pe->signal_token_interrupt = false;
  pe->signal_finish_interrupt = false;
  pe->event_type_set_token_finish = NULL;
}

void pe_do_state(pixel_engine_t* pe, pointer_wrap_t* p)
{
  int pending;
  u16 token_pending;
  bool token_interrupt_pending, finish_interrupt_pending, event_raised;

  POINTER_WRAP_DO(p, pe->z_conf);
  POINTER_WRAP_DO(p, pe->alpha_conf);
  POINTER_WRAP_DO(p, pe->dst_alpha_conf);
  POINTER_WRAP_DO(p, pe->alpha_mode_conf);
  POINTER_WRAP_DO(p, pe->alpha_read);
  POINTER_WRAP_DO(p, pe->control);

  POINTER_WRAP_DO(p, pe->token);
  /* saved as the separate fields it once was, so states stay compatible */
  pending = retro_atomic_load_acquire_int(&pe->pending);
  token_pending = (u16)pending;
  token_interrupt_pending = (pending & PE_PENDING_TOKEN_INT) != 0;
  finish_interrupt_pending = (pending & PE_PENDING_FINISH_INT) != 0;
  event_raised = (pending & PE_PENDING_EVENT_RAISED) != 0;
  POINTER_WRAP_DO(p, token_pending);
  pointer_wrap_do_bool(p, &token_interrupt_pending);
  pointer_wrap_do_bool(p, &finish_interrupt_pending);
  pointer_wrap_do_bool(p, &event_raised);
  if (pointer_wrap_is_read(p))
  {
    retro_atomic_store_release_int(
        &pe->pending, token_pending | (token_interrupt_pending ? PE_PENDING_TOKEN_INT : 0) |
                          (finish_interrupt_pending ? PE_PENDING_FINISH_INT : 0) |
                          (event_raised ? PE_PENDING_EVENT_RAISED : 0));
  }

  pointer_wrap_do_bool(p, &pe->signal_token_interrupt);
  pointer_wrap_do_bool(p, &pe->signal_finish_interrupt);
}

void pe_init(pixel_engine_t* pe)
{
  pe->control = 0;
  pe->z_conf = 0;
  pe->alpha_conf = 0;
  pe->dst_alpha_conf = 0;
  pe->alpha_mode_conf = 0;
  pe->alpha_read = 0;

  pe->token = 0;
  retro_atomic_store_release_int(&pe->pending, 0);

  pe->signal_token_interrupt = false;
  pe->signal_finish_interrupt = false;

  pe->event_type_set_token_finish =
      ct_register_event(&pe->system->GetCoreTiming(), "SetTokenFinish", pe_set_token_finish_event);
}

static void pe_update_interrupts(pixel_engine_t* pe)
{
  processor_interface_t* const processor_interface = &pe->system->GetProcessorInterface();

  pi_set_interrupt(processor_interface, PI_INT_CAUSE_PE_TOKEN,
                   pe->signal_token_interrupt && (pe->control & PE_CTRL_TOKEN_ENABLE));
  pi_set_interrupt(processor_interface, PI_INT_CAUSE_PE_FINISH,
                   pe->signal_finish_interrupt && (pe->control & PE_CTRL_FINISH_ENABLE));
}

/* The performance counters, read only, from the video backend: ctx the counter */
static u16 pe_perf_lo_read(Core::System* system, uintptr_t ctx, u32 addr)
{
  return g_video_backend->Video_GetQueryResult((PerfQueryType)ctx) & 0xFFFF;
}

static u16 pe_perf_hi_read(Core::System* system, uintptr_t ctx, u32 addr)
{
  return g_video_backend->Video_GetQueryResult((PerfQueryType)ctx) >> 16;
}

static void pe_ctrl_write(Core::System* system, uintptr_t ctx, u32 addr, u16 val)
{
  pixel_engine_t* const pe = &system->GetPixelEngine();

  if (val & PE_CTRL_TOKEN)
    pe->signal_token_interrupt = false;
  if (val & PE_CTRL_FINISH)
    pe->signal_finish_interrupt = false;

  /* the token and finish bits are write only */
  pe->control = (pe->control & ~(PE_CTRL_TOKEN_ENABLE | PE_CTRL_FINISH_ENABLE | PE_CTRL_TOKEN |
                                 PE_CTRL_FINISH)) |
                (val & (PE_CTRL_TOKEN_ENABLE | PE_CTRL_FINISH_ENABLE));

  DEBUG_LOG(PIXELENGINE, "(w16) CTRL_REGISTER: %#06x", (unsigned)val);
  pe_update_interrupts(pe);
}

/* The bounding box, read only: reading it turns it off. ctx is which side. */
static u16 pe_bbox_read(Core::System* system, uintptr_t ctx, u32 addr)
{
  g_bounding_box->Disable(system->GetPixelShaderManager());
  return g_video_backend->Video_GetBoundingBox((int)ctx);
}

void pe_register_mmio(pixel_engine_t* pe, mmio_mapping_t* mmio, u32 base)
{
  static const struct
  {
    u32 addr;
    PerfQueryType pqtype;
  } pq_regs[] = {
      {PE_PERF_ZCOMP_INPUT_ZCOMPLOC_L, PQ_ZCOMP_INPUT_ZCOMPLOC},
      {PE_PERF_ZCOMP_OUTPUT_ZCOMPLOC_L, PQ_ZCOMP_OUTPUT_ZCOMPLOC},
      {PE_PERF_ZCOMP_INPUT_L, PQ_ZCOMP_INPUT},
      {PE_PERF_ZCOMP_OUTPUT_L, PQ_ZCOMP_OUTPUT},
      {PE_PERF_BLEND_INPUT_L, PQ_BLEND_INPUT},
      {PE_PERF_EFB_COPY_CLOCKS_L, PQ_EFB_COPY_CLOCKS},
  };
  struct
  {
    u32 addr;
    u16* ptr;
  } directly_mapped_vars[5];
  size_t i;

  directly_mapped_vars[0].addr = PE_ZCONF;
  directly_mapped_vars[0].ptr = &pe->z_conf;
  directly_mapped_vars[1].addr = PE_ALPHACONF;
  directly_mapped_vars[1].ptr = &pe->alpha_conf;
  directly_mapped_vars[2].addr = PE_DSTALPHACONF;
  directly_mapped_vars[2].ptr = &pe->dst_alpha_conf;
  directly_mapped_vars[3].addr = PE_ALPHAMODE;
  directly_mapped_vars[3].ptr = &pe->alpha_mode_conf;
  directly_mapped_vars[4].addr = PE_ALPHAREAD;
  directly_mapped_vars[4].ptr = &pe->alpha_read;
  for (i = 0; i < sizeof(directly_mapped_vars) / sizeof(directly_mapped_vars[0]); i++)
  {
    mmio_register16(mmio, base | directly_mapped_vars[i].addr,
                    mmio_direct_read16(directly_mapped_vars[i].ptr, 0xFFFFFFFF),
                    mmio_direct_write16(directly_mapped_vars[i].ptr, 0xFFFFFFFF));
  }

  for (i = 0; i < sizeof(pq_regs) / sizeof(pq_regs[0]); i++)
  {
    mmio_register16(mmio, base | pq_regs[i].addr,
                    mmio_complex_read16(pe_perf_lo_read, (uintptr_t)pq_regs[i].pqtype),
                    mmio_invalid_write16());
    mmio_register16(mmio, base | (pq_regs[i].addr + 2),
                    mmio_complex_read16(pe_perf_hi_read, (uintptr_t)pq_regs[i].pqtype),
                    mmio_invalid_write16());
  }

  mmio_register16(mmio, base | PE_CTRL_REGISTER, mmio_direct_read16(&pe->control, 0xFFFFFFFF),
                  mmio_complex_write16(pe_ctrl_write, 0));

  /* read only */
  mmio_register16(mmio, base | PE_TOKEN_REG, mmio_direct_read16(&pe->token, 0xFFFFFFFF),
                  mmio_invalid_write16());

  for (i = 0; i < 4; i++)
  {
    mmio_register16(mmio, base | (PE_BBOX_LEFT + 2 * i), mmio_complex_read16(pe_bbox_read, i),
                    mmio_invalid_write16());
  }
}

/* The CPU thread: what the video thread raised */
static void pe_set_token_finish_event(Core::System& system, u64 userdata, s64 cycles_late)
{
  pixel_engine_t* const pe = &system.GetPixelEngine();
  /* the flags taken, the token left: the next event reads it again */
  int pending = retro_atomic_load_acquire_int(&pe->pending);
  while (!retro_atomic_cas_int(&pe->pending, pending, pending & 0xFFFF))
    pending = retro_atomic_load_acquire_int(&pe->pending);

  pe->token = (u16)pending;

  if (pending & PE_PENDING_TOKEN_INT)
  {
    pe->signal_token_interrupt = true;
    pe_update_interrupts(pe);
  }

  if (pending & PE_PENDING_FINISH_INT)
  {
    pe->signal_finish_interrupt = true;
    pe_update_interrupts(pe);
  }
}

/* The video thread: the event above raised on the CPU thread, once until it runs */
static void pe_raise_event(pixel_engine_t* pe, int set, int keep, int cycles_into_future)
{
  ct_from_t from = CT_FROM_NON_CPU;
  /* timings do not matter on two cores */
  s64 cycles = 0;
  int pending = retro_atomic_load_acquire_int(&pe->pending);
  while (!retro_atomic_cas_int(&pe->pending, pending,
                               (pending & keep) | set | PE_PENDING_EVENT_RAISED))
    pending = retro_atomic_load_acquire_int(&pe->pending);
  if (pending & PE_PENDING_EVENT_RAISED)
    return;

  if (!pe->system->IsDualCoreMode() || fifo_use_deterministic_gpu_thread(&pe->system->GetFifo()))
  {
    from = CT_FROM_CPU;
    /* The single-core GPU timings are far too fast: a minimum delay gives games time to set up
     * their interrupt state. */
    cycles = MAX(500, cycles_into_future);
  }
  ct_schedule_event(&pe->system->GetCoreTiming(), cycles, pe->event_type_set_token_finish, 0, from);
}

void pe_set_token(pixel_engine_t* pe, u16 token, bool interrupt, int cycles_into_future)
{
  DEBUG_LOG(PIXELENGINE, "VIDEO Backend raises INT_CAUSE_PE_TOKEN (btw, token: %04x)",
            (unsigned)token);
  pe_raise_event(pe, token | (interrupt ? PE_PENDING_TOKEN_INT : 0), ~0xFFFF,
                 cycles_into_future);
}

/* From BP, when a frame has been drawn */
void pe_set_finish(pixel_engine_t* pe, int cycles_into_future)
{
  DEBUG_LOG(PIXELENGINE, "VIDEO Set Finish");
  pe_raise_event(pe, PE_PENDING_FINISH_INT, ~0, cycles_into_future);
}
