/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/ProcessorInterface.h"

#include "Common/Logging/LogC.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Core/CoreTiming.h"
#include "Core/HW/DVD/DVDInterfaceC.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/SystemTimers.h"
#include "Core/IOS/STM/IosStm.h"
#include "Core/PowerPC/PowerPCC.h"
#include "VideoCommon/AsyncRequests.h"
#include "VideoCommon/CommandProcessor.h"
#include "VideoCommon/Fifo.h"

#define PI_LOG(level) level, COMMON_LOG_PROCESSORINTERFACE, __FILE__, __LINE__

/* revisions A and B were 0x046500B0 and 0x146500B1 */
#define FLIPPER_REV_C 0x246500B1

#define PI_UNKNOWN_DEFAULT 0x000001FF
#define PI_FLIPPER_BUS_STRENGTH_DEFAULT 0x02492492

/* The CPU told of an external exception set or cleared */
static void pi_update_exception(processor_interface_t *pi)
{
   if (pi->interrupt_cause & pi->interrupt_mask)
      *pi->exceptions |= EXCEPTION_EXTERNAL_INT;
   else
      *pi->exceptions &= ~(u32)EXCEPTION_EXTERNAL_INT;
}

#if COMMON_LOG_HAS_DEBUG
static const char *pi_interrupt_name(u32 cause)
{
   switch (cause)
   {
      case PI_INT_CAUSE_PI:
         return "PI";
      case PI_INT_CAUSE_RSW:
         return "RSW";
      case PI_INT_CAUSE_DI:
         return "DI";
      case PI_INT_CAUSE_SI:
         return "SI";
      case PI_INT_CAUSE_EXI:
         return "EXI";
      case PI_INT_CAUSE_AI:
         return "AI";
      case PI_INT_CAUSE_DSP:
         return "DSP";
      case PI_INT_CAUSE_MEMORY:
         return "MEMORY";
      case PI_INT_CAUSE_VI:
         return "VI";
      case PI_INT_CAUSE_PE_TOKEN:
         return "PE_TOKEN";
      case PI_INT_CAUSE_PE_FINISH:
         return "PE_FINISH";
      case PI_INT_CAUSE_CP:
         return "CP";
      case PI_INT_CAUSE_DEBUG:
         return "DEBUG";
      case PI_INT_CAUSE_HSP:
         return "HSP";
      case PI_INT_CAUSE_WII_IPC:
         return "WII_IPC";
      case PI_INT_CAUSE_RST_BUTTON:
         return "RST_BUTTON";
      default:
         return "unknown";
   }
}
#endif

void pi_set_interrupt(processor_interface_t *pi, u32 cause_mask, bool set)
{
#if COMMON_LOG_HAS_DEBUG
   if (!core_is_cpu_thread())
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_POWERPC, __FILE__, __LINE__,
            "SetInterrupt from wrong thread");
   if (set != ((pi->interrupt_cause & cause_mask) != 0))
      common_log(PI_LOG(COMMON_LOG_LDEBUG), "Interrupt %s %s", pi_interrupt_name(cause_mask),
            set ? "set" : "cleared");
#endif

   /* the hardware clears a cause in the PI once it is gone, not software */
   if (set)
      pi->interrupt_cause |= cause_mask;
   else
      pi->interrupt_cause &= ~cause_mask;
   pi_update_exception(pi);
}

/* The reset and power buttons */

static void pi_toggle_reset_button(core_system_t *system, u64 is_pressed, s64 cycles_late)
{
   (void)cycles_late;
   /* the cause bit is set while the button is up */
   pi_set_interrupt(core_system_processor_interface(system), PI_INT_CAUSE_RST_BUTTON,
         !is_pressed);
}

static void pi_ios_notify_reset_button(core_system_t *system, u64 userdata, s64 cycles_late)
{
   struct ios_kernel *const ios = core_system_ios(system);
   (void)userdata;
   (void)cycles_late;
   if (ios)
      ios_stm_trigger(ios, STM_EVENT_RESET);
}

static void pi_ios_notify_power_button(core_system_t *system, u64 userdata, s64 cycles_late)
{
   struct ios_kernel *const ios = core_system_ios(system);
   (void)userdata;
   (void)cycles_late;
   if (ios)
      ios_stm_trigger(ios, STM_EVENT_POWER);
}

void pi_reset_button_tap(processor_interface_t *pi)
{
   core_timing_t *const timing = core_system_timing(pi->system);
   if (!core_is_running(pi->system))
      return;
   ct_schedule_event(timing, 0, pi->event_type_toggle_reset_button, 1, CT_FROM_ANY);
   ct_schedule_event(timing, 0, pi->event_type_ios_notify_reset_button, 0, CT_FROM_ANY);
   ct_schedule_event(timing, st_ticks_per_second(core_system_timers(pi->system)) / 2,
         pi->event_type_toggle_reset_button, 0, CT_FROM_ANY);
}

void pi_power_button_tap(processor_interface_t *pi)
{
   if (core_is_running(pi->system))
      ct_schedule_event(core_system_timing(pi->system), 0,
            pi->event_type_ios_notify_power_button, 0, CT_FROM_ANY);
}

/* Made, set up and saved */

static void pi_reset_registers(processor_interface_t *pi)
{
   pi->interrupt_cause        = 0;
   pi->interrupt_mask         = 0;
   pi->fifo_cpu_base          = 0;
   pi->fifo_cpu_end           = 0;
   pi->fifo_cpu_write_pointer = 0;
   pi->error_cause            = 0;
   pi->error_address          = 0;
   pi->unknown                = PI_UNKNOWN_DEFAULT;
   pi->flipper_bus_strength   = PI_FLIPPER_BUS_STRENGTH_DEFAULT;
   pi->reset_code             = 0; /* cold reset */
}

void pi_construct(processor_interface_t *pi, core_system_t *system, u32 *exceptions)
{
   pi->system     = system;
   pi->exceptions = exceptions;
   pi_reset_registers(pi);
   pi->event_type_toggle_reset_button     = NULL;
   pi->event_type_ios_notify_reset_button = NULL;
   pi->event_type_ios_notify_power_button = NULL;
}

void pi_init(processor_interface_t *pi)
{
   core_timing_t *const timing = core_system_timing(pi->system);

   pi_reset_registers(pi);
   pi->interrupt_cause = PI_INT_CAUSE_RST_BUTTON | PI_INT_CAUSE_VI;

   pi->event_type_toggle_reset_button     = ct_register_event(timing, "ToggleResetButton",
         pi_toggle_reset_button);
   pi->event_type_ios_notify_reset_button = ct_register_event(timing, "IOSNotifyResetButton",
         pi_ios_notify_reset_button);
   pi->event_type_ios_notify_power_button = ct_register_event(timing, "IOSNotifyPowerButton",
         pi_ios_notify_power_button);
}

void pi_do_state(processor_interface_t *pi, pointer_wrap_t *p)
{
   POINTER_WRAP_DO(p, pi->interrupt_mask);
   POINTER_WRAP_DO(p, pi->interrupt_cause);
   POINTER_WRAP_DO(p, pi->fifo_cpu_base);
   POINTER_WRAP_DO(p, pi->fifo_cpu_end);
   POINTER_WRAP_DO(p, pi->fifo_cpu_write_pointer);
   POINTER_WRAP_DO(p, pi->error_cause);
   POINTER_WRAP_DO(p, pi->error_address);
   POINTER_WRAP_DO(p, pi->reset_code);
   POINTER_WRAP_DO(p, pi->unknown);
   POINTER_WRAP_DO(p, pi->flipper_bus_strength);
}

/* The registers: ctx is the interface, or the one of the FIFO's registers */

static void pi_interrupt_cause_write(core_system_t *system, uintptr_t ctx, u32 addr, u32 val)
{
   processor_interface_t *const pi = (processor_interface_t*)ctx;
   (void)system;
   (void)addr;
   pi->interrupt_cause &= ~val;
   pi_update_exception(pi);
}

static void pi_interrupt_mask_write(core_system_t *system, uintptr_t ctx, u32 addr, u32 val)
{
   processor_interface_t *const pi = (processor_interface_t*)ctx;
   (void)system;
   (void)addr;
   pi->interrupt_mask = val;
   pi_update_exception(pi);
}

static void pi_fifo_address_write(core_system_t *system, uintptr_t ctx, u32 addr, u32 val)
{
   (void)system;
   (void)addr;
   *(u32*)ctx = val & cp_physical_address_mask(core_system_is_wii()) & 0xFFFFFFE0;
}

/* fifo points to the FIFO's */
static void pi_reset_video_buffer(void *fifo)
{
   fifo_reset_video_buffer(*(fifo_manager_t**)fifo);
}

/* used by GXAbortFrame */
static void pi_fifo_reset_write(core_system_t *system, uintptr_t ctx, u32 addr, u32 val)
{
   fifo_manager_t *fifo;
   (void)ctx;
   (void)addr;
   common_log(PI_LOG(COMMON_LOG_LINFO), "Wrote PI_FIFO_RESET: %08x", (unsigned)val);
   if (!(val & 1))
      return;
   /* CPU state only: reset here. Still needed now that the CP's registers are reset? */
   gp_fifo_reset_gather_pipe(core_system_gp_fifo(system));
   /* some of the CP's registers; may run the GPU for a slice */
   cp_reset_fifo(core_system_command_processor(system));
   /* The video buffer's pointers are the video thread's, so it resets them. On one core the
    * requests run where they are made, on the CPU thread. */
   fifo = core_system_fifo(system);
   async_requests_push(pi_reset_video_buffer, &fifo, sizeof(fifo));
}

static void pi_reset_code_write(core_system_t *system, uintptr_t ctx, u32 addr, u32 val)
{
   processor_interface_t *const pi = (processor_interface_t*)ctx;
   (void)addr;
   pi->reset_code = val;
   common_log(PI_LOG(COMMON_LOG_LINFO), "Wrote PI_RESET_CODE: %08x", (unsigned)val);
   if (!core_system_is_wii() && !(val & 0x4))
      dvdi_reset_drive(core_system_dvd_interface(system), true);
}

void pi_register_mmio(processor_interface_t *pi, mmio_mapping_t *mmio, u32 base)
{
   const uintptr_t ctx = (uintptr_t)pi;
   u32 i;

   mmio_register32(mmio, base | PI_INTERRUPT_CAUSE,
         mmio_direct_read32(&pi->interrupt_cause, 0xFFFFFFFF),
         mmio_complex_write32(pi_interrupt_cause_write, ctx));
   mmio_register32(mmio, base | PI_INTERRUPT_MASK,
         mmio_direct_read32(&pi->interrupt_mask, 0xFFFFFFFF),
         mmio_complex_write32(pi_interrupt_mask_write, ctx));
   mmio_register32(mmio, base | PI_FIFO_BASE,
         mmio_direct_read32(&pi->fifo_cpu_base, 0xFFFFFFFF),
         mmio_complex_write32(pi_fifo_address_write, (uintptr_t)&pi->fifo_cpu_base));
   mmio_register32(mmio, base | PI_FIFO_END,
         mmio_direct_read32(&pi->fifo_cpu_end, 0xFFFFFFFF),
         mmio_complex_write32(pi_fifo_address_write, (uintptr_t)&pi->fifo_cpu_end));
   mmio_register32(mmio, base | PI_FIFO_WPTR,
         mmio_direct_read32(&pi->fifo_cpu_write_pointer, 0xFFFFFFFF),
         mmio_complex_write32(pi_fifo_address_write, (uintptr_t)&pi->fifo_cpu_write_pointer));
   mmio_register32(mmio, base | PI_FIFO_RESET, mmio_invalid_read32(),
         mmio_complex_write32(pi_fifo_reset_write, 0));
   mmio_register32(mmio, base | PI_ERROR_CAUSE,
         mmio_direct_read32(&pi->error_cause, 0xFFFFFFFF),
         mmio_direct_write32(&pi->error_cause, 0x00000007));
   mmio_register32(mmio, base | PI_ERROR_ADDRESS,
         mmio_direct_read32(&pi->error_address, 0xFFFFFFFF), mmio_invalid_write32());
   mmio_register32(mmio, base | PI_RESET_CODE,
         mmio_direct_read32(&pi->reset_code, 0xFFFFFFFF),
         mmio_complex_write32(pi_reset_code_write, ctx));
   mmio_register32(mmio, base | PI_UNKNOWN,
         mmio_direct_read32(&pi->unknown, 0xFFFFFFFF),
         mmio_direct_write32(&pi->unknown, 0x000003FF));
   mmio_register32(mmio, base | PI_FLIPPER_REV, mmio_constant32(FLIPPER_REV_C),
         mmio_invalid_write32());
   mmio_register32(mmio, base | PI_FLIPPER_BUS_STRENGTH,
         mmio_direct_read32(&pi->flipper_bus_strength, 0xFFFFFFFF),
         mmio_direct_write32(&pi->flipper_bus_strength, 0x07FFFFFF));

   /* 16-bit reads are the 32-bit ones' halves */
   for (i = 0; i < 0x1000; i += 4)
   {
      mmio_register16(mmio, base | i, mmio_read_to_larger16(mmio, base | i, 16),
            mmio_invalid_write16());
      mmio_register16(mmio, base | (i + 2), mmio_read_to_larger16(mmio, base | i, 0),
            mmio_invalid_write16());
   }
}
