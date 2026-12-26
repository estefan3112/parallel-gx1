/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "VideoCommon/CommandProcessor.h"

#include "Common/CommonFuncs.h"
#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Core/CoreTiming.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/PowerPC/PowerPC.h"
#include "VideoCommon/Fifo.h"

#define CP_LOG(level) level, COMMON_LOG_COMMANDPROCESSOR, __FILE__, __LINE__
#define CP_ALERT false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__

/* FIFO MMIO registers in [cc000020-cc00003e] have bits that always read as 0: of a _LO one only
 * 0xffe0 can be set, of a _HI one only 0x03ff on GCN and 0x1fff on Wii */
#define WMASK_LO_ALIGN_32BIT 0xffe0

/* The flags are 0 or 1 */
#define CP_FLAG(flag) (retro_atomic_load_seq_cst_int(&(flag)) != 0)
#define CP_SET_FLAG(flag, value) ((void)retro_atomic_exchange_int(&(flag), (value)))

#define CP_YES_NO(value) ((value) ? "yes" : "no")

/* A flag goes into the state as a bool, as common_flag_t does */
static void cp_do_flag(pointer_wrap_t *p, retro_atomic_int_t *flag)
{
   bool value = CP_FLAG(*flag);
   pointer_wrap_do_bool(p, &value);
   if (pointer_wrap_is_read(p))
      CP_SET_FLAG(*flag, value ? 1 : 0);
}

static void cp_fifo_init(cp_fifo_t *fifo)
{
   cp_store_reg(&fifo->CPBase, 0);
   cp_store_reg(&fifo->CPEnd, 0);
   cp_store_reg(&fifo->CPHiWatermark, 0);
   cp_store_reg(&fifo->CPLoWatermark, 0);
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

static void cp_fifo_do_state(cp_fifo_t *fifo, pointer_wrap_t *p)
{
   pointer_wrap_do_atomic_int(p, &fifo->CPBase);
   pointer_wrap_do_atomic_int(p, &fifo->CPEnd);
   pointer_wrap_do_atomic_int(p, &fifo->CPHiWatermark);
   pointer_wrap_do_atomic_int(p, &fifo->CPLoWatermark);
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

void cp_do_state(command_processor_t *cp, pointer_wrap_t *p)
{
   POINTER_WRAP_DO(p, cp->cp_status_reg);
   POINTER_WRAP_DO(p, cp->cp_ctrl_reg);
   cp_store_reg(&cp->is_reading_asked, cp->cp_ctrl_reg.GPReadEnable);
   POINTER_WRAP_DO(p, cp->cp_clear_reg);
   POINTER_WRAP_DO(p, cp->perf_select);
   POINTER_WRAP_DO(p, cp->unk_0a_reg);
   cp_fifo_do_state(&cp->fifo, p);
   cp_do_flag(p, &cp->interrupt_set);
   cp_do_flag(p, &cp->interrupt_waiting);
}

void cp_construct(command_processor_t *cp, core_system_t *system, struct fifo_manager *gpu,
      struct processor_interface *pi, struct core_timing *timing)
{
   cp->system = system;
   cp->gpu    = gpu;
   cp->pi     = pi;
   cp->timing = timing;
   cp_fifo_init(&cp->fifo);
   cp->event_type_update_interrupts = NULL;
   cp->cp_status_reg.Hex            = 0;
   cp->cp_ctrl_reg.Hex              = 0;
   cp->cp_clear_reg.Hex             = 0;
   cp->perf_select                  = 0;
   cp->unk_0a_reg                   = 0;
   cp->is_fifo_error_seen           = false;
   retro_atomic_int_init(&cp->is_reading_asked, 0);
   retro_atomic_int_init(&cp->interrupt_set, 0);
   retro_atomic_int_init(&cp->interrupt_waiting, 0);
}

static void cp_update_interrupts_event(core_system_t *system, u64 userdata, s64 cycles_late)
{
   (void)cycles_late;
   cp_update_interrupts(core_system_command_processor(system), userdata != 0);
}

void cp_init(command_processor_t *cp)
{
   cp->cp_status_reg.Hex         = 0;
   cp->cp_status_reg.CommandIdle = 1;
   cp->cp_status_reg.ReadIdle    = 1;
   cp->cp_ctrl_reg.Hex           = 0;
   cp_store_reg(&cp->is_reading_asked, 0);
   cp->cp_clear_reg.Hex          = 0;
   cp->is_fifo_error_seen        = false;
   cp_fifo_init(&cp->fifo);
   CP_SET_FLAG(cp->interrupt_set, 0);
   CP_SET_FLAG(cp->interrupt_waiting, 0);
   cp->event_type_update_interrupts = ct_register_event(cp->timing, "CPInterrupt",
         cp_update_interrupts_event);
}

/* The interrupt */

void cp_update_interrupts(command_processor_t *cp, bool set)
{
   CP_SET_FLAG(cp->interrupt_set, set ? 1 : 0);
   pi_set_interrupt(cp->pi, PI_INT_CAUSE_CP, set);
   ct_force_exception_check(cp->timing, 0);
   CP_SET_FLAG(cp->interrupt_waiting, 0);
   fifo_run_gpu(cp->gpu);
}

/* The watermarks from the distance, and whether the interrupt is to be raised */
static bool cp_check_watermarks(command_processor_t *cp)
{
   cp_fifo_t *const fifo = &cp->fifo;
   const u32 distance  = cp_load_reg(&fifo->CPReadWriteDistance);
   const bool is_above = distance > cp_load_reg(&fifo->CPHiWatermark);
   const bool is_below = distance < cp_load_reg(&fifo->CPLoWatermark);
   cp_store_reg(&fifo->bFF_HiWatermark, is_above);
   cp_store_reg(&fifo->bFF_LoWatermark, is_below);
   return cp_load_reg(&cp->is_reading_asked)
      && ((cp_load_reg(&fifo->bFF_Breakpoint) && cp_load_reg(&fifo->bFF_BPInt))
            || (is_above && cp_load_reg(&fifo->bFF_HiWatermarkInt))
            || (is_below && cp_load_reg(&fifo->bFF_LoWatermarkInt)));
}

void cp_set_status_from_gpu(command_processor_t *cp)
{
   cp_fifo_t *const fifo = &cp->fifo;
   const u32 breakpoint  = fifo_at_breakpoint(fifo);
   bool interrupt;

   if (breakpoint != cp_load_reg(&fifo->bFF_Breakpoint))
      cp_store_reg(&fifo->bFF_Breakpoint, breakpoint);

   interrupt = cp_check_watermarks(cp);
   if (interrupt == CP_FLAG(cp->interrupt_set) || CP_FLAG(cp->interrupt_waiting))
      return;
   if (!cp->gpu->is_dual_core)
   {
      cp_update_interrupts(cp, interrupt);
      return;
   }
   /* raised from the CPU thread */
   CP_SET_FLAG(cp->interrupt_waiting, 1);
   if (!cp->gpu->use_deterministic_gpu_thread)
      ct_schedule_event(cp->timing, 0, cp->event_type_update_interrupts, interrupt,
            CT_FROM_NON_CPU);
}

void cp_set_status_from_cpu(command_processor_t *cp)
{
   const bool interrupt = cp_check_watermarks(cp);
   if (interrupt == CP_FLAG(cp->interrupt_set) || CP_FLAG(cp->interrupt_waiting))
      return;
   if (!cp->gpu->is_dual_core)
   {
      cp_update_interrupts(cp, interrupt);
      return;
   }
   CP_SET_FLAG(cp->interrupt_set, interrupt ? 1 : 0);
   pi_set_interrupt(cp->pi, PI_INT_CAUSE_CP, interrupt);
}

/* A block of the gather pipe's */

/* The FIFO is linked, but holds more than fits, or is not the CPU's: the user is asked whether
 * to go on, as at an assertion */
static void cp_report_linked_fifo(const command_processor_t *cp)
{
   const cp_fifo_t *const fifo = &cp->fifo;
   if (!common_msg_alert(true, COMMON_MSG_WARNING, COMMON_LOG_COMMANDPROCESSOR, __FILE__,
         __LINE__,
         "The linked FIFO overflowed or is out of sync: the CP's is %08x to %08x, written at "
         "%08x, with %x bytes in it, and the CPU's %08x to %08x, written at %08x.\n\n"
         "Ignore and continue?",
         (unsigned)cp_load_reg(&fifo->CPBase), (unsigned)cp_load_reg(&fifo->CPEnd),
         (unsigned)cp_load_reg(&fifo->CPWritePointer),
         (unsigned)cp_load_reg(&fifo->CPReadWriteDistance), (unsigned)cp->pi->fifo_cpu_base,
         (unsigned)cp->pi->fifo_cpu_end, (unsigned)cp->pi->fifo_cpu_write_pointer))
      Crash();
}

void cp_gather_pipe_bursted(command_processor_t *cp)
{
   cp_fifo_t *const fifo           = &cp->fifo;
   fifo_manager_t *const gpu       = cp->gpu;
   processor_interface_t *const pi = cp->pi;
   u32 base, end, write_pointer;

   cp_set_status_from_cpu(cp);

   base = cp_load_reg(&fifo->CPBase);
   end  = cp_load_reg(&fifo->CPEnd);

   /* not linked: the gather pipe's data is not ours */
   if (!cp->cp_ctrl_reg.GPLinkEnable)
   {
      /* In multibuffer mode the FIFO attached to the GPU cannot be written to. Dual core needs
       * this for one game. */
      if (gpu->is_dual_core && !gpu->use_deterministic_gpu_thread && pi->fifo_cpu_end == end
            && pi->fifo_cpu_base == base && cp_load_reg(&fifo->CPReadWriteDistance) > 0)
         fifo_flush_gpu(gpu);
      fifo_run_gpu(gpu);
      return;
   }

   /* the write pointer moves on: the CPU thread's */
   write_pointer = cp_load_reg(&fifo->CPWritePointer);
   write_pointer = write_pointer == end ? base : write_pointer + GATHER_PIPE_SIZE;
   cp_store_reg(&fifo->CPWritePointer, write_pointer);

   if (cp->cp_ctrl_reg.GPReadEnable)
   {
      pi->fifo_cpu_write_pointer = write_pointer;
      pi->fifo_cpu_base          = base;
      pi->fifo_cpu_end           = end;
   }

   /* close to overflowing: exceptions checked more often */
   if (cp_load_reg(&fifo->bFF_HiWatermark))
      ct_force_exception_check(cp->timing, 0);

   retro_atomic_fetch_add_seq_cst_int(&fifo->CPReadWriteDistance, GATHER_PIPE_SIZE);
   fifo_run_gpu_burst(gpu);

   if (cp_load_reg(&fifo->CPReadWriteDistance) > end - base
         || write_pointer != pi->fifo_cpu_write_pointer || base != pi->fifo_cpu_base
         || end != pi->fifo_cpu_end)
      cp_report_linked_fifo(cp);
}

/* The control and status registers */

void cp_set_status_register(command_processor_t *cp)
{
   const cp_fifo_t *const fifo = &cp->fifo;
   const bool is_empty         = !cp_load_reg(&fifo->CPReadWriteDistance);
   /* one FIFO is always attached to the GPU */
   cp->cp_status_reg.Breakpoint = cp_load_reg(&fifo->bFF_Breakpoint);
   cp->cp_status_reg.ReadIdle   = is_empty
      || cp_load_reg(&fifo->CPReadPointer) == cp_load_reg(&fifo->CPWritePointer);
   cp->cp_status_reg.CommandIdle = is_empty || fifo_at_breakpoint(fifo)
      || !cp_load_reg(&fifo->bFF_GPReadEnable);
   cp->cp_status_reg.UnderflowLoWatermark = cp_load_reg(&fifo->bFF_LoWatermark);
   cp->cp_status_reg.OverflowHiWatermark  = cp_load_reg(&fifo->bFF_HiWatermark);
#if COMMON_LOG_HAS_DEBUG
   common_log(CP_LOG(COMMON_LOG_LDEBUG), "Read from STATUS_REGISTER: %04x",
         (unsigned)cp->cp_status_reg.Hex);
#endif
}

void cp_set_control_register(command_processor_t *cp)
{
   cp_fifo_t *const fifo = &cp->fifo;
   cp_store_reg(&cp->is_reading_asked, cp->cp_ctrl_reg.GPReadEnable);
   /* the GPU catches up just before reads are turned off */
   if (cp_load_reg(&fifo->bFF_GPReadEnable) && !cp->cp_ctrl_reg.GPReadEnable)
      fifo_sync_gpu_for_register_access(cp->gpu);
   /* reads are turned off before the rest changes, and on after it: the GPU's thread may not run
    * past a breakpoint that is set, or cleared, along with them */
   if (!cp->cp_ctrl_reg.GPReadEnable)
      cp_store_reg(&fifo->bFF_GPReadEnable, 0);
   cp_store_reg(&fifo->bFF_BPInt, cp->cp_ctrl_reg.BPInt);
   cp_store_reg(&fifo->bFF_BPEnable, cp->cp_ctrl_reg.BPEnable);
   cp_store_reg(&fifo->bFF_HiWatermarkInt, cp->cp_ctrl_reg.FifoOverflowIntEnable);
   cp_store_reg(&fifo->bFF_LoWatermarkInt, cp->cp_ctrl_reg.FifoUnderflowIntEnable);
   cp_store_reg(&fifo->bFF_GPLinkEnable, cp->cp_ctrl_reg.GPLinkEnable);
   if (cp->cp_ctrl_reg.GPReadEnable)
      cp_store_reg_release(&fifo->bFF_GPReadEnable, 1);
#if COMMON_LOG_HAS_DEBUG
   common_log(CP_LOG(COMMON_LOG_LDEBUG), "Control register: %04x",
         (unsigned)cp->cp_ctrl_reg.Hex);
#endif
}

void cp_reset_fifo(command_processor_t *cp)
{
   /* FIFOs linked, interrupts and reads off */
   cp->cp_ctrl_reg.Hex = 0x0010;
   cp_set_control_register(cp);
   cp->perf_select = 0;
   cp->unk_0a_reg  = 0;
   cp_store_reg(&cp->fifo.CPLoWatermark, 0);
   cp_store_reg(&cp->fifo.CPHiWatermark, cp_physical_address_mask(core_system_is_wii()) & ~31u);
   cp_set_status_register(cp);
}

static u16 cp_status_read(core_system_t *system, uintptr_t ctx, u32 addr)
{
   command_processor_t *const cp = (command_processor_t*)ctx;
   (void)system;
   (void)addr;
   fifo_sync_gpu_for_register_access(cp->gpu);
   cp_set_status_register(cp);
   return cp->cp_status_reg.Hex;
}

static void cp_ctrl_write(core_system_t *system, uintptr_t ctx, u32 addr, u16 val)
{
   command_processor_t *const cp = (command_processor_t*)ctx;
   (void)system;
   (void)addr;
   cp->cp_ctrl_reg.Hex = val & 0x3F;
   cp_set_control_register(cp);
   fifo_run_gpu(cp->gpu);
}

/* Not emulated: GP timing is not either, so it would only slow emulation down */
static void cp_clear_write(core_system_t *system, uintptr_t ctx, u32 addr, u16 val)
{
   command_processor_t *const cp = (command_processor_t*)ctx;
   (void)system;
   (void)addr;
   cp->cp_clear_reg.Hex = val;
   fifo_run_gpu(cp->gpu);
}

/* The distance and the read pointer, whose high halves are looked at first */

static void cp_write_high(retro_atomic_int_t *reg, u16 high)
{
   cp_store_reg_release(reg, (cp_load_reg(reg) & 0x0000FFFF) | ((u32)high << 16));
}

static u16 cp_high_mask(void)
{
   return (u16)(cp_physical_address_mask(core_system_is_wii()) >> 16);
}

/* Dual core, before the CPU reads where the GPU reads or how far behind it is. The CP fetches
 * ahead of what it runs, so a last block left in the FIFO is in by the time the CPU looks; the
 * GPU thread takes a block only as it runs it, so it runs that block first. Else a game that
 * flushes, reads the pointers to save its FIFO and later puts them back has the block run again,
 * from inside a command, and the GPU reads garbage. */
static void cp_fetch_last_block(command_processor_t *cp)
{
   const cp_fifo_t *const fifo = &cp->fifo;
   const u32 distance          = cp_load_reg(&fifo->CPReadWriteDistance);
   if (distance && distance <= GATHER_PIPE_SIZE && cp_load_reg(&fifo->bFF_GPReadEnable)
         && !fifo_at_breakpoint(fifo))
      fifo_wait_for_gpu_to_take_fifo(cp->gpu);
}

/* Dual core: the distance as the CPU sees it */
static u32 cp_distance_on_thread(const cp_fifo_t *fifo)
{
   const u32 write_pointer = cp_load_reg(&fifo->CPWritePointer);
   const u32 read_pointer  = cp_load_reg(&fifo->SafeCPReadPointer);
   if (write_pointer >= read_pointer)
      return write_pointer - read_pointer;
   return cp_load_reg(&fifo->CPEnd) - read_pointer + write_pointer - cp_load_reg(&fifo->CPBase)
      + GATHER_PIPE_SIZE;
}

static u16 cp_distance_lo_read_on_thread(core_system_t *system, uintptr_t ctx, u32 addr)
{
   command_processor_t *const cp = (command_processor_t*)ctx;
   (void)system;
   (void)addr;
   cp_fetch_last_block(cp);
   return (u16)cp_distance_on_thread(&cp->fifo);
}

static u16 cp_distance_hi_read_on_thread(core_system_t *system, uintptr_t ctx, u32 addr)
{
   command_processor_t *const cp = (command_processor_t*)ctx;
   (void)system;
   (void)addr;
   fifo_sync_gpu_for_register_access(cp->gpu);
   cp_fetch_last_block(cp);
   return (u16)(cp_distance_on_thread(&cp->fifo) >> 16);
}

static u16 cp_distance_hi_read(core_system_t *system, uintptr_t ctx, u32 addr)
{
   command_processor_t *const cp = (command_processor_t*)ctx;
   (void)system;
   (void)addr;
   fifo_sync_gpu_for_register_access(cp->gpu);
   return (u16)(cp_load_reg(&cp->fifo.CPReadWriteDistance) >> 16);
}

static void cp_distance_hi_write(core_system_t *system, uintptr_t ctx, u32 addr, u16 val)
{
   command_processor_t *const cp = (command_processor_t*)ctx;
   (void)system;
   (void)addr;
   fifo_sync_gpu_for_register_access(cp->gpu);
   cp_write_high(&cp->fifo.CPReadWriteDistance, val & cp_high_mask());
   fifo_run_gpu(cp->gpu);
}

static u16 cp_read_pointer_lo_read_on_thread(core_system_t *system, uintptr_t ctx, u32 addr)
{
   command_processor_t *const cp = (command_processor_t*)ctx;
   (void)system;
   (void)addr;
   cp_fetch_last_block(cp);
   return (u16)cp_load_reg(&cp->fifo.SafeCPReadPointer);
}

static u16 cp_read_pointer_hi_read_on_thread(core_system_t *system, uintptr_t ctx, u32 addr)
{
   command_processor_t *const cp = (command_processor_t*)ctx;
   (void)system;
   (void)addr;
   fifo_sync_gpu_for_register_access(cp->gpu);
   cp_fetch_last_block(cp);
   return (u16)(cp_load_reg(&cp->fifo.SafeCPReadPointer) >> 16);
}

static u16 cp_read_pointer_hi_read(core_system_t *system, uintptr_t ctx, u32 addr)
{
   command_processor_t *const cp = (command_processor_t*)ctx;
   (void)system;
   (void)addr;
   fifo_sync_gpu_for_register_access(cp->gpu);
   return (u16)(cp_load_reg(&cp->fifo.CPReadPointer) >> 16);
}

static void cp_read_pointer_hi_write(core_system_t *system, uintptr_t ctx, u32 addr, u16 val)
{
   command_processor_t *const cp = (command_processor_t*)ctx;
   cp_fifo_t *const fifo         = &cp->fifo;
   (void)system;
   (void)addr;
   fifo_sync_gpu_for_register_access(cp->gpu);
   cp_write_high(&fifo->CPReadPointer, val & cp_high_mask());
   if (cp->gpu->is_dual_core)
      cp_store_reg(&fifo->SafeCPReadPointer, cp_load_reg(&fifo->CPReadPointer));
}

/* A register that is only memory, over its two halves' addresses */
static void cp_register_direct(mmio_mapping_t *mmio, u32 addr, retro_atomic_int_t *reg)
{
   u16 *const low  = mmio_low_part(reg);
   u16 *const high = mmio_high_part(reg);
   mmio_register16(mmio, addr, mmio_direct_read16(low, 0xFFFFFFFF),
         mmio_direct_write16(low, WMASK_LO_ALIGN_32BIT));
   mmio_register16(mmio, addr + 2, mmio_direct_read16(high, 0xFFFFFFFF),
         mmio_direct_write16(high, cp_high_mask()));
}

void cp_register_mmio(command_processor_t *cp, mmio_mapping_t *mmio, u32 base)
{
   cp_fifo_t *const fifo   = &cp->fifo;
   const uintptr_t ctx     = (uintptr_t)cp;
   u16 *const distance     = mmio_low_part(&fifo->CPReadWriteDistance);
   u16 *const read_pointer = mmio_low_part(&fifo->CPReadPointer);
   /* some read differently on one core and on two */
   const bool is_on_thread = cp->gpu->is_dual_core;
   u32 i;

   cp_register_direct(mmio, base | CP_FIFO_BASE_LO, &fifo->CPBase);
   cp_register_direct(mmio, base | CP_FIFO_END_LO, &fifo->CPEnd);
   cp_register_direct(mmio, base | CP_FIFO_HI_WATERMARK_LO, &fifo->CPHiWatermark);
   cp_register_direct(mmio, base | CP_FIFO_LO_WATERMARK_LO, &fifo->CPLoWatermark);
   cp_register_direct(mmio, base | CP_FIFO_WRITE_POINTER_LO, &fifo->CPWritePointer);
   cp_register_direct(mmio, base | CP_FIFO_BP_LO, &fifo->CPBreakpoint);

   /* the timing and metrics registers read as fixed values */
   for (i = CP_XF_RASBUSY_L; i <= CP_VCACHE_METRIC_STALL_H; i += 2)
      mmio_register16(mmio, base | i, mmio_constant16(0), mmio_invalid_write16());
   mmio_register16(mmio, base | CP_CLKS_PER_VTX_OUT, mmio_constant16(4), mmio_invalid_write16());

   mmio_register16(mmio, base | CP_STATUS_REGISTER, mmio_complex_read16(cp_status_read, ctx),
         mmio_invalid_write16());
   mmio_register16(mmio, base | CP_CTRL_REGISTER,
         mmio_direct_read16(&cp->cp_ctrl_reg.Hex, 0xFFFFFFFF),
         mmio_complex_write16(cp_ctrl_write, ctx));
   mmio_register16(mmio, base | CP_CLEAR_REGISTER, mmio_constant16(0),
         mmio_complex_write16(cp_clear_write, ctx));
   /* written by GXSetGPMetric; what it does is not known */
   mmio_register16(mmio, base | CP_PERF_SELECT, mmio_direct_read16(&cp->perf_select, 0xFFFFFFFF),
         mmio_direct_write16(&cp->perf_select, 0x0007));
   /* not known */
   mmio_register16(mmio, base | CP_UNK_0A_REGISTER,
         mmio_direct_read16(&cp->unk_0a_reg, 0xFFFFFFFF),
         mmio_direct_write16(&cp->unk_0a_reg, 0x00FF));

   mmio_register16(mmio, base | CP_FIFO_RW_DISTANCE_LO,
         is_on_thread ? mmio_complex_read16(cp_distance_lo_read_on_thread, ctx)
            : mmio_direct_read16(distance, 0xFFFFFFFF),
         mmio_direct_write16(distance, WMASK_LO_ALIGN_32BIT));
   mmio_register16(mmio, base | CP_FIFO_RW_DISTANCE_HI,
         mmio_complex_read16(is_on_thread ? cp_distance_hi_read_on_thread : cp_distance_hi_read,
               ctx),
         mmio_complex_write16(cp_distance_hi_write, ctx));
   mmio_register16(mmio, base | CP_FIFO_READ_POINTER_LO,
         is_on_thread ? mmio_complex_read16(cp_read_pointer_lo_read_on_thread, ctx)
            : mmio_direct_read16(read_pointer, 0xFFFFFFFF),
         mmio_direct_write16(read_pointer, WMASK_LO_ALIGN_32BIT));
   mmio_register16(mmio, base | CP_FIFO_READ_POINTER_HI,
         mmio_complex_read16(is_on_thread ? cp_read_pointer_hi_read_on_thread
               : cp_read_pointer_hi_read, ctx),
         mmio_complex_write16(cp_read_pointer_hi_write, ctx));
}

/* What the GPU cannot decode */

/* What to tell the user, as their settings are */
static const char *cp_unknown_opcode_advice(const command_processor_t *cp)
{
   if (!cp->gpu->is_dual_core || cp->gpu->use_deterministic_gpu_thread)
      return "This error is usually caused by the emulated GPU desyncing with the emulated CPU, "
         "but your current settings make this unlikely to happen. The error may also be caused by "
         "a game bug.";
   if (ct_sync_on_skip_idle(cp->timing) || fifo_use_sync_gpu(cp->gpu))
      return "This error is usually caused by the emulated GPU desyncing with the emulated CPU. "
         "Turn off the \"Dual Core\" setting to avoid this.";
   return "Please change the \"SyncOnSkipIdle\" setting to \"True\"! "
      "It's currently disabled, which makes this problem very likely to happen.";
}

void cp_handle_unknown_opcode(command_processor_t *cp, u8 cmd_byte, const u8 *buffer,
      bool preprocess)
{
   const cp_fifo_t *const fifo     = &cp->fifo;
   const struct power_pc *const pc = core_system_ppc(cp->system);
   /* Datel software uses 0x01 during startup, and Mario Party 5's Wiggler capsule accidentally
    * uses 0x01-0x03 due to sending 4 more vertices than intended (see https://dolp.in/i8104).
    * Prince of Persia: Rival Swords sends 0x3f if the home menu is opened during the intro
    * cutscene due to a game bug resulting in an incorrect vertex desc that results in the float
    * value 1.0, encoded as 0x3f800000, being parsed as an opcode (see https://dolp.in/i9203).
    *
    * Hardware testing indicates that these opcodes do nothing, so to avoid annoying the user with
    * spurious popups, we don't create a panic alert in those cases. Other unknown opcodes (such
    * as 0x18) seem to result in actual hangs on real hardware, so the alert still is important to
    * keep around for unexpected cases. */
   const bool is_harmless = cmd_byte <= 0x7 || cmd_byte == 0x3f;

   /* We always generate this log message, though we only generate the panic alerts once.
    *
    * PC and LR are generally inaccurate in dual-core and are still misleading in single-core due
    * to the gather pipe queueing data. Changing GATHER_PIPE_SIZE to 1 and GATHER_PIPE_EXTRA_SIZE
    * to 16 * 32 in GPFifo.h, and using the cached interpreter CPU emulation engine, can result in
    * more accurate information (though it is still a bit delayed). PC and LR are meaningless when
    * using the fifoplayer, and will generally not be helpful if the unknown opcode is inside of a
    * display list. Also note that the changes in GPFifo.h are not accurate and may introduce
    * timing issues. */
   common_log(is_harmless ? COMMON_LOG_LWARNING : COMMON_LOG_LERROR, COMMON_LOG_VIDEO, __FILE__,
         __LINE__,
         "FIFO: Unknown Opcode %#04x @ %p, preprocessing = %s, CPBase: %#010x, CPEnd: %#010x, "
         "CPHiWatermark: %#010x, CPLoWatermark: %#010x, CPReadWriteDistance: %#010x, "
         "CPWritePointer: %#010x, CPReadPointer: %#010x, CPBreakpoint: %#010x, "
         "bFF_GPReadEnable: %s, bFF_BPEnable: %s, bFF_BPInt: %s, bFF_Breakpoint: %s, "
         "bFF_GPLinkEnable: %s, bFF_HiWatermarkInt: %s, bFF_LoWatermarkInt: %s, "
         "approximate PC: %08x, approximate LR: %08x",
         (unsigned)cmd_byte, (const void*)buffer, CP_YES_NO(preprocess),
         (unsigned)cp_load_reg(&fifo->CPBase), (unsigned)cp_load_reg(&fifo->CPEnd),
         (unsigned)cp_load_reg(&fifo->CPHiWatermark), (unsigned)cp_load_reg(&fifo->CPLoWatermark),
         (unsigned)cp_load_reg(&fifo->CPReadWriteDistance),
         (unsigned)cp_load_reg(&fifo->CPWritePointer),
         (unsigned)cp_load_reg(&fifo->CPReadPointer), (unsigned)cp_load_reg(&fifo->CPBreakpoint),
         CP_YES_NO(cp_load_reg(&fifo->bFF_GPReadEnable)),
         CP_YES_NO(cp_load_reg(&fifo->bFF_BPEnable)), CP_YES_NO(cp_load_reg(&fifo->bFF_BPInt)),
         CP_YES_NO(cp_load_reg(&fifo->bFF_Breakpoint)),
         CP_YES_NO(cp_load_reg(&fifo->bFF_GPLinkEnable)),
         CP_YES_NO(cp_load_reg(&fifo->bFF_HiWatermarkInt)),
         CP_YES_NO(cp_load_reg(&fifo->bFF_LoWatermarkInt)), (unsigned)pc->ppc_state.pc,
         (unsigned)LR(pc->ppc_state));

   if (cp->is_fifo_error_seen || is_harmless)
      return;
   cp->is_fifo_error_seen = true;
   common_msg_alert(CP_ALERT,
         "GFX FIFO: Unknown Opcode (%#04x @ %p, preprocess=%s).\n"
         "\n"
         "%s\n"
         "\n"
         "Further errors will be sent to the Video Backend log and "
         "Dolphin will now likely crash or hang.",
         (unsigned)cmd_byte, (const void*)buffer, CP_YES_NO(preprocess),
         cp_unknown_opcode_advice(cp));
}
