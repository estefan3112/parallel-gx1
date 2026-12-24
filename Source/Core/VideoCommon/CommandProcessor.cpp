// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/CommandProcessor.h"

#include <stdio.h>

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Core/CoreTiming.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"
#include "VideoCommon/Fifo.h"

/* FIFO MMIO registers in [cc000020-cc00003e] have bits that always read as 0: of a _LO one only
 * 0xffe0 can be set, of a _HI one only 0x03ff on GCN and 0x1fff on Wii */
#define WMASK_LO_ALIGN_32BIT 0xffe0

static bool cp_on_thread(const Core::System* system)
{
  return system->IsDualCoreMode();
}

static bool cp_flag(const retro_atomic_int_t* flag)
{
  return retro_atomic_load_seq_cst_int(flag) != 0;
}

static void cp_set_flag(retro_atomic_int_t* flag, bool value)
{
  retro_atomic_exchange_int(flag, value ? 1 : 0);
}

/* A flag goes into the state as a bool, as common_flag_t does */
static void cp_do_flag(pointer_wrap_t* p, retro_atomic_int_t* flag)
{
  bool value = cp_flag(flag);
  pointer_wrap_do_bool(p, &value);
  if (pointer_wrap_is_read(p))
    cp_set_flag(flag, value);
}

static void cp_update_interrupts_event(Core::System& system, u64 userdata, s64 cycles_late)
{
  cp_update_interrupts(&system.GetCommandProcessor(), userdata);
}

static void cp_fifo_init(cp_fifo_t* fifo)
{
  cp_store_reg(&fifo->CPBase, 0);
  cp_store_reg(&fifo->CPEnd, 0);
  fifo->CPHiWatermark = 0;
  fifo->CPLoWatermark = 0;
  cp_store_reg(&fifo->CPReadWriteDistance, 0);
  cp_store_reg(&fifo->CPWritePointer, 0);
  cp_store_reg(&fifo->CPReadPointer, 0);
  cp_store_reg(&fifo->CPBreakpoint, 0);
  cp_store_reg(&fifo->SafeCPReadPointer, 0);

  cp_store_reg(&fifo->bFF_GPLinkEnable, 0);
  cp_store_reg(&fifo->bFF_GPReadEnable, 0);
  cp_store_reg(&fifo->bFF_BPEnable, 0);
  cp_store_reg(&fifo->bFF_BPInt, 0);

  cp_store_reg(&fifo->bFF_Breakpoint, 0);
  cp_store_reg(&fifo->bFF_HiWatermark, 0);
  cp_store_reg(&fifo->bFF_HiWatermarkInt, 0);
  cp_store_reg(&fifo->bFF_LoWatermark, 0);
  cp_store_reg(&fifo->bFF_LoWatermarkInt, 0);
}

static void cp_fifo_do_state(cp_fifo_t* fifo, pointer_wrap_t* p)
{
  pointer_wrap_do_atomic_int(p, &fifo->CPBase);
  pointer_wrap_do_atomic_int(p, &fifo->CPEnd);
  POINTER_WRAP_DO(p, fifo->CPHiWatermark);
  POINTER_WRAP_DO(p, fifo->CPLoWatermark);
  pointer_wrap_do_atomic_int(p, &fifo->CPReadWriteDistance);
  pointer_wrap_do_atomic_int(p, &fifo->CPWritePointer);
  pointer_wrap_do_atomic_int(p, &fifo->CPReadPointer);
  pointer_wrap_do_atomic_int(p, &fifo->CPBreakpoint);
  pointer_wrap_do_atomic_int(p, &fifo->SafeCPReadPointer);

  pointer_wrap_do_atomic_int(p, &fifo->bFF_GPLinkEnable);
  pointer_wrap_do_atomic_int(p, &fifo->bFF_GPReadEnable);
  pointer_wrap_do_atomic_int(p, &fifo->bFF_BPEnable);
  pointer_wrap_do_atomic_int(p, &fifo->bFF_BPInt);
  pointer_wrap_do_atomic_int(p, &fifo->bFF_Breakpoint);

  pointer_wrap_do_atomic_int(p, &fifo->bFF_LoWatermarkInt);
  pointer_wrap_do_atomic_int(p, &fifo->bFF_HiWatermarkInt);

  pointer_wrap_do_atomic_int(p, &fifo->bFF_LoWatermark);
  pointer_wrap_do_atomic_int(p, &fifo->bFF_HiWatermark);
}

void cp_do_state(command_processor_t* cp, pointer_wrap_t* p)
{
  POINTER_WRAP_DO(p, cp->cp_status_reg);
  POINTER_WRAP_DO(p, cp->cp_ctrl_reg);
  POINTER_WRAP_DO(p, cp->cp_clear_reg);
  POINTER_WRAP_DO(p, cp->perf_select);
  POINTER_WRAP_DO(p, cp->unk_0a_reg);
  cp_fifo_do_state(&cp->fifo, p);

  cp_do_flag(p, &cp->interrupt_set);
  cp_do_flag(p, &cp->interrupt_waiting);
}

static void cp_write_high(retro_atomic_int_t* reg, u16 highbits)
{
  cp_store_reg(reg, (cp_load_reg(reg) & 0x0000FFFF) | ((u32)highbits << 16));
}

/* Dual core, before the CPU reads where the GPU reads or how far behind it is. The CP fetches
 * ahead of what it runs, so a last block left in the FIFO is in by the time the CPU looks; the
 * GPU thread takes a block only as it runs it, so it runs that block first. Else a game that
 * flushes, reads the pointers to save its FIFO and later puts them back has the block run again,
 * from inside a command, and the GPU reads garbage. */
static void cp_fetch_last_block(Core::System& system)
{
  const cp_fifo_t* const fifo = &system.GetCommandProcessor().fifo;
  const u32 distance = cp_load_reg(&fifo->CPReadWriteDistance);
  if (distance && distance <= GATHER_PIPE_SIZE &&
      cp_load_reg(&fifo->bFF_GPReadEnable) && !fifo_at_breakpoint(fifo))
  {
    fifo_wait_for_gpu_to_take_fifo(&system.GetFifo());
  }
}

void cp_construct(command_processor_t* cp, Core::System* system)
{
  cp->system = system;
  cp_fifo_init(&cp->fifo);
  cp->event_type_update_interrupts = NULL;
  cp->cp_status_reg.Hex = 0;
  cp->cp_ctrl_reg.Hex = 0;
  cp->cp_clear_reg.Hex = 0;
  cp->perf_select = 0;
  cp->unk_0a_reg = 0;
  retro_atomic_int_init(&cp->interrupt_set, 0);
  retro_atomic_int_init(&cp->interrupt_waiting, 0);
  cp->is_fifo_error_seen = false;
}

void cp_init(command_processor_t* cp)
{
  cp->cp_status_reg.Hex = 0;
  cp->cp_status_reg.CommandIdle = 1;
  cp->cp_status_reg.ReadIdle = 1;

  cp->cp_ctrl_reg.Hex = 0;

  cp->cp_clear_reg.Hex = 0;

  cp_fifo_init(&cp->fifo);

  cp->is_fifo_error_seen = false;

  cp_set_flag(&cp->interrupt_set, false);
  cp_set_flag(&cp->interrupt_waiting, false);

  cp->event_type_update_interrupts =
      ct_register_event(&cp->system->GetCoreTiming(), "CPInterrupt", cp_update_interrupts_event);
}

static u16 cp_status_read(Core::System* system, uintptr_t ctx, u32 addr)
{
  command_processor_t* const cp = &system->GetCommandProcessor();
  fifo_sync_gpu_for_register_access(&system->GetFifo());
  cp_set_status_register(cp);
  return cp->cp_status_reg.Hex;
}

static void cp_ctrl_write(Core::System* system, uintptr_t ctx, u32 addr, u16 val)
{
  command_processor_t* const cp = &system->GetCommandProcessor();
  cp->cp_ctrl_reg.Hex = val & 0x3F;
  cp_set_control_register(cp);
  fifo_run_gpu(&system->GetFifo());
}

/* Not emulated: GP timing is not either, so it would only slow emulation down */
static void cp_clear_write(Core::System* system, uintptr_t ctx, u32 addr, u16 val)
{
  command_processor_t* const cp = &system->GetCommandProcessor();
  cp->cp_clear_reg.Hex = val;
  fifo_run_gpu(&system->GetFifo());
}

/* Dual core: the distance as the CPU sees it */
static u32 cp_distance_on_thread(const cp_fifo_t* fifo)
{
  if (cp_load_reg(&fifo->CPWritePointer) >= cp_load_reg(&fifo->SafeCPReadPointer))
    return cp_load_reg(&fifo->CPWritePointer) - cp_load_reg(&fifo->SafeCPReadPointer);
  return cp_load_reg(&fifo->CPEnd) - cp_load_reg(&fifo->SafeCPReadPointer) +
         cp_load_reg(&fifo->CPWritePointer) - cp_load_reg(&fifo->CPBase) + 32;
}

static u16 cp_distance_lo_read_on_thread(Core::System* system, uintptr_t ctx, u32 addr)
{
  cp_fetch_last_block(*system);
  return (u16)cp_distance_on_thread(&system->GetCommandProcessor().fifo);
}

static u16 cp_distance_hi_read_on_thread(Core::System* system, uintptr_t ctx, u32 addr)
{
  fifo_sync_gpu_for_register_access(&system->GetFifo());
  cp_fetch_last_block(*system);
  return (u16)(cp_distance_on_thread(&system->GetCommandProcessor().fifo) >> 16);
}

static u16 cp_distance_hi_read(Core::System* system, uintptr_t ctx, u32 addr)
{
  fifo_sync_gpu_for_register_access(&system->GetFifo());
  return (u16)(cp_load_reg(&system->GetCommandProcessor().fifo.CPReadWriteDistance) >> 16);
}

static void cp_distance_hi_write(Core::System* system, uintptr_t ctx, u32 addr, u16 val)
{
  const u16 mask_hi = (u16)ctx;
  fifo_sync_gpu_for_register_access(&system->GetFifo());
  cp_write_high(&system->GetCommandProcessor().fifo.CPReadWriteDistance, val & mask_hi);
  fifo_run_gpu(&system->GetFifo());
}

static u16 cp_read_pointer_lo_read_on_thread(Core::System* system, uintptr_t ctx, u32 addr)
{
  cp_fetch_last_block(*system);
  return (u16)cp_load_reg(&system->GetCommandProcessor().fifo.SafeCPReadPointer);
}

static u16 cp_read_pointer_hi_read_on_thread(Core::System* system, uintptr_t ctx, u32 addr)
{
  fifo_sync_gpu_for_register_access(&system->GetFifo());
  cp_fetch_last_block(*system);
  return (u16)(cp_load_reg(&system->GetCommandProcessor().fifo.SafeCPReadPointer) >> 16);
}

static void cp_read_pointer_hi_write_on_thread(Core::System* system, uintptr_t ctx, u32 addr,
                                               u16 val)
{
  const u16 mask_hi = (u16)ctx;
  cp_fifo_t* const fifo = &system->GetCommandProcessor().fifo;
  fifo_sync_gpu_for_register_access(&system->GetFifo());
  cp_write_high(&fifo->CPReadPointer, val & mask_hi);
  cp_store_reg(&fifo->SafeCPReadPointer, cp_load_reg(&fifo->CPReadPointer));
}

static u16 cp_read_pointer_hi_read(Core::System* system, uintptr_t ctx, u32 addr)
{
  fifo_sync_gpu_for_register_access(&system->GetFifo());
  return (u16)(cp_load_reg(&system->GetCommandProcessor().fifo.CPReadPointer) >> 16);
}

static void cp_read_pointer_hi_write(Core::System* system, uintptr_t ctx, u32 addr, u16 val)
{
  const u16 mask_hi = (u16)ctx;
  fifo_sync_gpu_for_register_access(&system->GetFifo());
  cp_write_high(&system->GetCommandProcessor().fifo.CPReadPointer, val & mask_hi);
}

void cp_register_mmio(command_processor_t* cp, mmio_mapping_t* mmio, u32 base)
{
  const u16 wmask_hi_restrict = cp_physical_address_mask(cp->system->IsWii()) >> 16;
  cp_fifo_t* const fifo = &cp->fifo;
  /* the timing and metrics registers read as fixed values */
  static const struct
  {
    u32 addr;
    u16 value;
  } metrics_mmios[] = {
      {CP_XF_RASBUSY_L, 0},
      {CP_XF_RASBUSY_H, 0},
      {CP_XF_CLKS_L, 0},
      {CP_XF_CLKS_H, 0},
      {CP_XF_WAIT_IN_L, 0},
      {CP_XF_WAIT_IN_H, 0},
      {CP_XF_WAIT_OUT_L, 0},
      {CP_XF_WAIT_OUT_H, 0},
      {CP_VCACHE_METRIC_CHECK_L, 0},
      {CP_VCACHE_METRIC_CHECK_H, 0},
      {CP_VCACHE_METRIC_MISS_L, 0},
      {CP_VCACHE_METRIC_MISS_H, 0},
      {CP_VCACHE_METRIC_STALL_L, 0},
      {CP_VCACHE_METRIC_STALL_H, 0},
      {CP_CLKS_PER_VTX_OUT, 4},
  };
  /* some read differently on one core and on two */
  const bool is_on_thread = cp_on_thread(cp->system);
  struct
  {
    u32 addr;
    u16* ptr;
    u16 wmask;
  } directly_mapped_vars[12];
  size_t i;

  directly_mapped_vars[0].addr = CP_FIFO_BASE_LO;
  directly_mapped_vars[0].ptr = mmio_low_part(&fifo->CPBase);
  directly_mapped_vars[0].wmask = WMASK_LO_ALIGN_32BIT;
  directly_mapped_vars[1].addr = CP_FIFO_BASE_HI;
  directly_mapped_vars[1].ptr = mmio_high_part(&fifo->CPBase);
  directly_mapped_vars[1].wmask = wmask_hi_restrict;
  directly_mapped_vars[2].addr = CP_FIFO_END_LO;
  directly_mapped_vars[2].ptr = mmio_low_part(&fifo->CPEnd);
  directly_mapped_vars[2].wmask = WMASK_LO_ALIGN_32BIT;
  directly_mapped_vars[3].addr = CP_FIFO_END_HI;
  directly_mapped_vars[3].ptr = mmio_high_part(&fifo->CPEnd);
  directly_mapped_vars[3].wmask = wmask_hi_restrict;
  directly_mapped_vars[4].addr = CP_FIFO_HI_WATERMARK_LO;
  directly_mapped_vars[4].ptr = mmio_low_part(&fifo->CPHiWatermark);
  directly_mapped_vars[4].wmask = WMASK_LO_ALIGN_32BIT;
  directly_mapped_vars[5].addr = CP_FIFO_HI_WATERMARK_HI;
  directly_mapped_vars[5].ptr = mmio_high_part(&fifo->CPHiWatermark);
  directly_mapped_vars[5].wmask = wmask_hi_restrict;
  directly_mapped_vars[6].addr = CP_FIFO_LO_WATERMARK_LO;
  directly_mapped_vars[6].ptr = mmio_low_part(&fifo->CPLoWatermark);
  directly_mapped_vars[6].wmask = WMASK_LO_ALIGN_32BIT;
  directly_mapped_vars[7].addr = CP_FIFO_LO_WATERMARK_HI;
  directly_mapped_vars[7].ptr = mmio_high_part(&fifo->CPLoWatermark);
  directly_mapped_vars[7].wmask = wmask_hi_restrict;
  /* the distance and the read pointer read differently on one core and on two: below */
  directly_mapped_vars[8].addr = CP_FIFO_WRITE_POINTER_LO;
  directly_mapped_vars[8].ptr = mmio_low_part(&fifo->CPWritePointer);
  directly_mapped_vars[8].wmask = WMASK_LO_ALIGN_32BIT;
  directly_mapped_vars[9].addr = CP_FIFO_WRITE_POINTER_HI;
  directly_mapped_vars[9].ptr = mmio_high_part(&fifo->CPWritePointer);
  directly_mapped_vars[9].wmask = wmask_hi_restrict;
  directly_mapped_vars[10].addr = CP_FIFO_BP_LO;
  directly_mapped_vars[10].ptr = mmio_low_part(&fifo->CPBreakpoint);
  directly_mapped_vars[10].wmask = WMASK_LO_ALIGN_32BIT;
  directly_mapped_vars[11].addr = CP_FIFO_BP_HI;
  directly_mapped_vars[11].ptr = mmio_high_part(&fifo->CPBreakpoint);
  directly_mapped_vars[11].wmask = wmask_hi_restrict;

  for (i = 0; i < sizeof(directly_mapped_vars) / sizeof(directly_mapped_vars[0]); i++)
  {
    mmio_register16(
        mmio, base | directly_mapped_vars[i].addr,
        mmio_direct_read16(directly_mapped_vars[i].ptr, 0xFFFFFFFF),
        mmio_direct_write16(directly_mapped_vars[i].ptr, directly_mapped_vars[i].wmask));
  }

  for (i = 0; i < sizeof(metrics_mmios) / sizeof(metrics_mmios[0]); i++)
  {
    mmio_register16(mmio, base | metrics_mmios[i].addr, mmio_constant16(metrics_mmios[i].value),
                    mmio_invalid_write16());
  }

  mmio_register16(mmio, base | CP_STATUS_REGISTER, mmio_complex_read16(cp_status_read, 0),
                  mmio_invalid_write16());

  mmio_register16(mmio, base | CP_CTRL_REGISTER,
                  mmio_direct_read16(&cp->cp_ctrl_reg.Hex, 0xFFFFFFFF),
                  mmio_complex_write16(cp_ctrl_write, 0));

  mmio_register16(mmio, base | CP_CLEAR_REGISTER, mmio_constant16(0),
                  mmio_complex_write16(cp_clear_write, 0));

  /* written by GXSetGPMetric; what it does is not known */
  mmio_register16(mmio, base | CP_PERF_SELECT, mmio_direct_read16(&cp->perf_select, 0xFFFFFFFF),
                  mmio_direct_write16(&cp->perf_select, 0x0007));

  /* not known */
  mmio_register16(mmio, base | CP_UNK_0A_REGISTER, mmio_direct_read16(&cp->unk_0a_reg, 0xFFFFFFFF),
                  mmio_direct_write16(&cp->unk_0a_reg, 0x00FF));

  mmio_register16(
      mmio, base | CP_FIFO_RW_DISTANCE_LO,
      is_on_thread ? mmio_complex_read16(cp_distance_lo_read_on_thread, 0) :
                     mmio_direct_read16(mmio_low_part(&fifo->CPReadWriteDistance), 0xFFFFFFFF),
      mmio_direct_write16(mmio_low_part(&fifo->CPReadWriteDistance), WMASK_LO_ALIGN_32BIT));

  mmio_register16(
      mmio, base | CP_FIFO_RW_DISTANCE_HI,
      mmio_complex_read16(is_on_thread ? cp_distance_hi_read_on_thread : cp_distance_hi_read, 0),
      mmio_complex_write16(cp_distance_hi_write, wmask_hi_restrict));

  mmio_register16(mmio, base | CP_FIFO_READ_POINTER_LO,
                  is_on_thread ?
                      mmio_complex_read16(cp_read_pointer_lo_read_on_thread, 0) :
                      mmio_direct_read16(mmio_low_part(&fifo->CPReadPointer), 0xFFFFFFFF),
                  mmio_direct_write16(mmio_low_part(&fifo->CPReadPointer), WMASK_LO_ALIGN_32BIT));

  mmio_register16(mmio, base | CP_FIFO_READ_POINTER_HI,
                  mmio_complex_read16(is_on_thread ? cp_read_pointer_hi_read_on_thread :
                                                     cp_read_pointer_hi_read,
                                      0),
                  mmio_complex_write16(is_on_thread ? cp_read_pointer_hi_write_on_thread :
                                                      cp_read_pointer_hi_write,
                                       wmask_hi_restrict));
}

void cp_gather_pipe_bursted(command_processor_t* cp)
{
  cp_fifo_t* const fifo = &cp->fifo;
  processor_interface_t& processor_interface = cp->system->GetProcessorInterface();

  cp_set_status_from_cpu(cp);

  /* not linked: the gather pipe's data is not ours */
  if (!cp->cp_ctrl_reg.GPLinkEnable)
  {
    if (cp_on_thread(cp->system) && !fifo_use_deterministic_gpu_thread(&cp->system->GetFifo()))
    {
      /* In multibuffer mode the FIFO attached to the GPU cannot be written to. Dual core needs
       * this for one game. */
      if ((processor_interface.fifo_cpu_end == cp_load_reg(&fifo->CPEnd)) &&
          (processor_interface.fifo_cpu_base == cp_load_reg(&fifo->CPBase)) &&
          cp_load_reg(&fifo->CPReadWriteDistance) > 0)
      {
        fifo_flush_gpu(&cp->system->GetFifo());
      }
    }
    fifo_run_gpu(&cp->system->GetFifo());
    return;
  }

  /* the write pointer moves on */
  if (cp_load_reg(&fifo->CPWritePointer) == cp_load_reg(&fifo->CPEnd))
    cp_store_reg(&fifo->CPWritePointer, cp_load_reg(&fifo->CPBase));
  else
    retro_atomic_fetch_add_int(&fifo->CPWritePointer, GATHER_PIPE_SIZE);

  if (cp->cp_ctrl_reg.GPReadEnable && cp->cp_ctrl_reg.GPLinkEnable)
  {
    processor_interface.fifo_cpu_write_pointer = cp_load_reg(&fifo->CPWritePointer);
    processor_interface.fifo_cpu_base = cp_load_reg(&fifo->CPBase);
    processor_interface.fifo_cpu_end = cp_load_reg(&fifo->CPEnd);
  }

  /* close to overflowing: exceptions checked more often */
  if (cp_load_reg(&fifo->bFF_HiWatermark) != 0)
    ct_force_exception_check(&cp->system->GetCoreTiming(), 0);

  retro_atomic_fetch_add_seq_cst_int(&fifo->CPReadWriteDistance, GATHER_PIPE_SIZE);

  fifo_run_gpu_burst(&cp->system->GetFifo());

  ASSERT_MSG(COMMANDPROCESSOR,
             cp_load_reg(&fifo->CPReadWriteDistance) <=
                 cp_load_reg(&fifo->CPEnd) - cp_load_reg(&fifo->CPBase),
             "FIFO is overflowed by GatherPipe !\nCPU thread is too fast!");

  /* in sync */
  ASSERT_MSG(COMMANDPROCESSOR,
             cp_load_reg(&fifo->CPWritePointer) == processor_interface.fifo_cpu_write_pointer,
             "FIFOs linked but out of sync");
  ASSERT_MSG(COMMANDPROCESSOR,
             cp_load_reg(&fifo->CPBase) == processor_interface.fifo_cpu_base,
             "FIFOs linked but out of sync");
  ASSERT_MSG(COMMANDPROCESSOR, cp_load_reg(&fifo->CPEnd) == processor_interface.fifo_cpu_end,
             "FIFOs linked but out of sync");
}

void cp_update_interrupts(command_processor_t* cp, u64 userdata)
{
  if (userdata)
  {
    cp_set_flag(&cp->interrupt_set, true);
    DEBUG_LOG(COMMANDPROCESSOR, "Interrupt set");
    pi_set_interrupt(&cp->system->GetProcessorInterface(), PI_INT_CAUSE_CP, true);
  }
  else
  {
    cp_set_flag(&cp->interrupt_set, false);
    DEBUG_LOG(COMMANDPROCESSOR, "Interrupt cleared");
    pi_set_interrupt(&cp->system->GetProcessorInterface(), PI_INT_CAUSE_CP, false);
  }
  ct_force_exception_check(&cp->system->GetCoreTiming(), 0);
  cp_set_flag(&cp->interrupt_waiting, false);
  fifo_run_gpu(&cp->system->GetFifo());
}

static void cp_update_interrupts_from_video_backend(command_processor_t* cp, u64 userdata)
{
  if (!fifo_use_deterministic_gpu_thread(&cp->system->GetFifo()))
  {
    ct_schedule_event(&cp->system->GetCoreTiming(), 0, cp->event_type_update_interrupts, userdata,
                      CT_FROM_NON_CPU);
  }
}

/* The watermarks from the distance, and whether the interrupt is to be raised */
static bool cp_check_watermarks(command_processor_t* cp, bool* bp_int, bool* ovf_int,
                                bool* undf_int)
{
  cp_fifo_t* const fifo = &cp->fifo;
  cp_store_reg(&fifo->bFF_HiWatermark,
               cp_load_reg(&fifo->CPReadWriteDistance) > fifo->CPHiWatermark);
  cp_store_reg(&fifo->bFF_LoWatermark,
               cp_load_reg(&fifo->CPReadWriteDistance) < fifo->CPLoWatermark);

  *bp_int = cp_load_reg(&fifo->bFF_Breakpoint) && cp_load_reg(&fifo->bFF_BPInt);
  *ovf_int = cp_load_reg(&fifo->bFF_HiWatermark) && cp_load_reg(&fifo->bFF_HiWatermarkInt);
  *undf_int = cp_load_reg(&fifo->bFF_LoWatermark) && cp_load_reg(&fifo->bFF_LoWatermarkInt);

  return (*bp_int || *ovf_int || *undf_int) && cp->cp_ctrl_reg.GPReadEnable;
}

void cp_set_status_from_gpu(command_processor_t* cp)
{
  cp_fifo_t* const fifo = &cp->fifo;
  const bool breakpoint = cp_load_reg(&fifo->bFF_Breakpoint);
  bool bp_int, ovf_int, undf_int, interrupt;

  if (cp_load_reg(&fifo->bFF_BPEnable) != 0 &&
      cp_load_reg(&fifo->CPBreakpoint) == cp_load_reg(&fifo->CPReadPointer))
  {
    if (!breakpoint)
    {
      DEBUG_LOG(COMMANDPROCESSOR, "Hit breakpoint at %u", cp_load_reg(&fifo->CPReadPointer));
      cp_store_reg(&fifo->bFF_Breakpoint, 1);
    }
  }
  else if (breakpoint)
  {
    DEBUG_LOG(COMMANDPROCESSOR, "Cleared breakpoint at %u", cp_load_reg(&fifo->CPReadPointer));
    cp_store_reg(&fifo->bFF_Breakpoint, 0);
  }

  interrupt = cp_check_watermarks(cp, &bp_int, &ovf_int, &undf_int);

  if (interrupt != cp_flag(&cp->interrupt_set) && !cp_flag(&cp->interrupt_waiting))
  {
    const u64 userdata = interrupt ? 1 : 0;
    if (cp_on_thread(cp->system))
    {
      if (!interrupt || bp_int || undf_int || ovf_int)
      {
        /* raised from the CPU thread */
        cp_set_flag(&cp->interrupt_waiting, true);
        cp_update_interrupts_from_video_backend(cp, userdata);
      }
    }
    else
    {
      cp_update_interrupts(cp, userdata);
    }
  }
}

void cp_set_status_from_cpu(command_processor_t* cp)
{
  bool bp_int, ovf_int, undf_int;
  const bool interrupt = cp_check_watermarks(cp, &bp_int, &ovf_int, &undf_int);

  if (interrupt != cp_flag(&cp->interrupt_set) && !cp_flag(&cp->interrupt_waiting))
  {
    const u64 userdata = interrupt ? 1 : 0;
    if (cp_on_thread(cp->system))
    {
      if (!interrupt || bp_int || undf_int || ovf_int)
      {
        cp_set_flag(&cp->interrupt_set, interrupt);
        DEBUG_LOG(COMMANDPROCESSOR, "Interrupt set");
        pi_set_interrupt(&cp->system->GetProcessorInterface(), PI_INT_CAUSE_CP, interrupt);
      }
    }
    else
    {
      cp_update_interrupts(cp, userdata);
    }
  }
}

void cp_set_status_register(command_processor_t* cp)
{
  cp_fifo_t* const fifo = &cp->fifo;
  /* one FIFO is always attached to the GPU */
  cp->cp_status_reg.Breakpoint = cp_load_reg(&fifo->bFF_Breakpoint);
  cp->cp_status_reg.ReadIdle =
      !cp_load_reg(&fifo->CPReadWriteDistance) ||
      (cp_load_reg(&fifo->CPReadPointer) == cp_load_reg(&fifo->CPWritePointer));
  cp->cp_status_reg.CommandIdle = !cp_load_reg(&fifo->CPReadWriteDistance) ||
                                  fifo_at_breakpoint(fifo) ||
                                  !cp_load_reg(&fifo->bFF_GPReadEnable);
  cp->cp_status_reg.UnderflowLoWatermark = cp_load_reg(&fifo->bFF_LoWatermark);
  cp->cp_status_reg.OverflowHiWatermark = cp_load_reg(&fifo->bFF_HiWatermark);

  DEBUG_LOG(COMMANDPROCESSOR, "\t Read from STATUS_REGISTER : %04x",
            (unsigned)cp->cp_status_reg.Hex);
  DEBUG_LOG(COMMANDPROCESSOR,
            "(r) status: iBP %s | fReadIdle %s | fCmdIdle %s | iOvF %s | iUndF %s",
            cp->cp_status_reg.Breakpoint ? "ON" : "OFF",
            cp->cp_status_reg.ReadIdle ? "ON" : "OFF",
            cp->cp_status_reg.CommandIdle ? "ON" : "OFF",
            cp->cp_status_reg.OverflowHiWatermark ? "ON" : "OFF",
            cp->cp_status_reg.UnderflowLoWatermark ? "ON" : "OFF");
}

void cp_set_control_register(command_processor_t* cp)
{
  cp_fifo_t* const fifo = &cp->fifo;
  /* the GPU catches up just before reads are turned off */
  if (cp_load_reg(&fifo->bFF_GPReadEnable) && !cp->cp_ctrl_reg.GPReadEnable)
    fifo_sync_gpu_for_register_access(&cp->system->GetFifo());
  cp_store_reg(&fifo->bFF_GPReadEnable, cp->cp_ctrl_reg.GPReadEnable);
  cp_store_reg(&fifo->bFF_BPInt, cp->cp_ctrl_reg.BPInt);
  cp_store_reg(&fifo->bFF_BPEnable, cp->cp_ctrl_reg.BPEnable);
  cp_store_reg(&fifo->bFF_HiWatermarkInt, cp->cp_ctrl_reg.FifoOverflowIntEnable);
  cp_store_reg(&fifo->bFF_LoWatermarkInt, cp->cp_ctrl_reg.FifoUnderflowIntEnable);
  cp_store_reg(&fifo->bFF_GPLinkEnable, cp->cp_ctrl_reg.GPLinkEnable);

  DEBUG_LOG(COMMANDPROCESSOR, "\t GPREAD %s | BP %s | Int %s | OvF %s | UndF %s | LINK %s",
            cp_load_reg(&fifo->bFF_GPReadEnable) ? "ON" : "OFF",
            cp_load_reg(&fifo->bFF_BPEnable) ? "ON" : "OFF",
            cp_load_reg(&fifo->bFF_BPInt) ? "ON" : "OFF",
            cp->cp_ctrl_reg.FifoOverflowIntEnable ? "ON" : "OFF",
            cp->cp_ctrl_reg.FifoUnderflowIntEnable ? "ON" : "OFF",
            cp->cp_ctrl_reg.GPLinkEnable ? "ON" : "OFF");
}

void cp_reset_fifo(command_processor_t* cp)
{
  /* FIFOs linked, interrupts and reads off */
  cp->cp_ctrl_reg.Hex = 0x0010;
  cp_set_control_register(cp);
  cp->perf_select = 0;
  cp->unk_0a_reg = 0;
  cp->fifo.CPLoWatermark = 0;
  cp->fifo.CPHiWatermark = cp_physical_address_mask(cp->system->IsWii()) & ~31u;
  cp_set_status_register(cp);
}

void cp_handle_unknown_opcode(command_processor_t* cp, u8 cmd_byte, const u8* buffer,
                              bool preprocess)
{
  const cp_fifo_t* const fifo = &cp->fifo;
  // Datel software uses 0x01 during startup, and Mario Party 5's Wiggler capsule accidentally uses
  // 0x01-0x03 due to sending 4 more vertices than intended (see https://dolp.in/i8104).
  // Prince of Persia: Rival Swords sends 0x3f if the home menu is opened during the intro cutscene
  // due to a game bug resulting in an incorrect vertex desc that results in the float value 1.0,
  // encoded as 0x3f800000, being parsed as an opcode (see https://dolp.in/i9203).
  //
  // Hardware testing indicates that these opcodes do nothing, so to avoid annoying the user with
  // spurious popups, we don't create a panic alert in those cases.  Other unknown opcodes
  // (such as 0x18) seem to result in actual hangs on real hardware, so the alert still is important
  // to keep around for unexpected cases.
  const bool suppress_panic_alert = (cmd_byte <= 0x7) || (cmd_byte == 0x3f);

  const int log_level = suppress_panic_alert ? COMMON_LOG_LWARNING : COMMON_LOG_LERROR;

  // We always generate this log message, though we only generate the panic alerts once.
  //
  // PC and LR are generally inaccurate in dual-core and are still misleading in single-core
  // due to the gather pipe queueing data.  Changing GATHER_PIPE_SIZE to 1 and
  // GATHER_PIPE_EXTRA_SIZE to 16 * 32 in GPFifo.h, and using the cached interpreter CPU emulation
  // engine, can result in more accurate information (though it is still a bit delayed).
  // PC and LR are meaningless when using the fifoplayer, and will generally not be helpful if the
  // unknown opcode is inside of a display list.  Also note that the changes in GPFifo.h are not
  // accurate and may introduce timing issues.
  const PowerPC::PowerPCState& ppc_state = cp->system->GetPPCState();
  GENERIC_LOG(COMMON_LOG_VIDEO, log_level,
              "FIFO: Unknown Opcode %#04x @ %p, preprocessing = %s, CPBase: %#010x, CPEnd: "
              "%#010x, CPHiWatermark: %#010x, CPLoWatermark: %#010x, CPReadWriteDistance: "
              "%#010x, CPWritePointer: %#010x, CPReadPointer: %#010x, CPBreakpoint: "
              "%#010x, bFF_GPReadEnable: %s, bFF_BPEnable: %s, bFF_BPInt: %s, bFF_Breakpoint: "
              "%s, bFF_GPLinkEnable: %s, bFF_HiWatermarkInt: %s, bFF_LoWatermarkInt: %s, "
              "approximate PC: %08x, approximate LR: %08x",
              (unsigned)cmd_byte, (const void*)buffer, preprocess ? "yes" : "no",
              (unsigned)cp_load_reg(&fifo->CPBase), (unsigned)cp_load_reg(&fifo->CPEnd),
              (unsigned)(fifo->CPHiWatermark), (unsigned)(fifo->CPLoWatermark),
              (unsigned)(cp_load_reg(&fifo->CPReadWriteDistance)),
              (unsigned)(cp_load_reg(&fifo->CPWritePointer)),
              (unsigned)(cp_load_reg(&fifo->CPReadPointer)),
              (unsigned)(cp_load_reg(&fifo->CPBreakpoint)),
              cp_load_reg(&fifo->bFF_GPReadEnable) ? "true" : "false",
              cp_load_reg(&fifo->bFF_BPEnable) ? "true" : "false",
              cp_load_reg(&fifo->bFF_BPInt) ? "true" : "false",
              cp_load_reg(&fifo->bFF_Breakpoint) ? "true" : "false",
              cp_load_reg(&fifo->bFF_GPLinkEnable) ? "true" : "false",
              cp_load_reg(&fifo->bFF_HiWatermarkInt) ? "true" : "false",
              cp_load_reg(&fifo->bFF_LoWatermarkInt) ? "true" : "false", (unsigned)ppc_state.pc,
              (unsigned)LR(ppc_state));

  if (!cp->is_fifo_error_seen && !suppress_panic_alert)
  {
    cp->is_fifo_error_seen = true;

    // The panic alert contains an explanatory part that's worded differently depending on the
    // user's settings, so as to offer the most relevant advice to the user.
    const char* advice;
    if (cp_on_thread(cp->system) && !fifo_use_deterministic_gpu_thread(&cp->system->GetFifo()))
    {
      if (!ct_sync_on_skip_idle(&cp->system->GetCoreTiming()) &&
          !fifo_use_sync_gpu(&cp->system->GetFifo()))
      {
// The SyncOnSkipIdle setting is only in the Android GUI, so we use the INI name on other platforms.
//
// TODO: Mark the Android string as translatable once we have translations on Android. It's
// currently untranslatable so translators won't try to look up how they translated "Synchronize
// GPU Thread" and "On Idle Skipping" and then not find those strings and become confused.
#ifdef ANDROID
        advice = "Please change the \"Synchronize GPU Thread\" setting to \"On Idle Skipping\"! "
                 "It's currently set to \"Never\", which makes this problem very likely to happen.";
#else
        // i18n: Please leave SyncOnSkipIdle and True untranslated.
        // The user needs to enter these terms as-is in an INI file.
        advice = _trans("Please change the \"SyncOnSkipIdle\" setting to \"True\"! "
                        "It's currently disabled, which makes this problem very likely to happen.");
#endif
      }
      else
      {
        advice = _trans(
            "This error is usually caused by the emulated GPU desyncing with the emulated CPU. "
            "Turn off the \"Dual Core\" setting to avoid this.");
      }
    }
    else
    {
      advice = _trans(
          "This error is usually caused by the emulated GPU desyncing with the emulated CPU, "
          "but your current settings make this unlikely to happen. The error may also be caused by "
          "a game bug.");
    }

    PanicAlert("GFX FIFO: Unknown Opcode (%#04x @ %p, preprocess=%s).\n"
               "\n"
               "%s\n"
               "\n"
               "Further errors will be sent to the Video Backend log and "
               "Dolphin will now likely crash or hang.",
               (unsigned)cmd_byte, (const void*)buffer, preprocess ? "true" : "false", advice);
  }
}
