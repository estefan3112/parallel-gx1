// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/ProcessorInterface.h"

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/HW/DVD/DVDInterface.h"
#include "Core/HW/GPFifo.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/SystemTimers.h"
#include "Core/IOS/IOS.h"
#include "Core/IOS/STM/STM.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"
#include "Core/SystemC.h"
#include "VideoCommon/AsyncRequests.h"
#include "VideoCommon/CommandProcessor.h"
#include "VideoCommon/Fifo.h"

/* revisions A and B were 0x046500B0 and 0x146500B1 */
#define FLIPPER_REV_C 0x246500B1

#define PI_FIFO_ADDRESS_MASK(system) (cp_physical_address_mask((system).IsWii()) & 0xFFFFFFE0)

static void pi_toggle_reset_button_event(Core::System& system, u64 userdata, s64 cycles_late);
static void pi_ios_notify_reset_button_event(Core::System& system, u64 userdata, s64 cycles_late);
static void pi_ios_notify_power_button_event(Core::System& system, u64 userdata, s64 cycles_late);

void pi_construct(processor_interface_t* pi, Core::System* system)
{
  pi->system = system;
  pi->interrupt_cause = 0;
  pi->interrupt_mask = 0;
  pi->fifo_cpu_base = 0;
  pi->fifo_cpu_end = 0;
  pi->fifo_cpu_write_pointer = 0;
  pi->error_cause = 0;
  pi->error_address = 0;
  pi->unknown = 0x000001FF;
  pi->flipper_bus_strength = 0x02492492;
  pi->reset_code = 0;
  pi->event_type_toggle_reset_button = NULL;
  pi->event_type_ios_notify_reset_button = NULL;
  pi->event_type_ios_notify_power_button = NULL;
}

void pi_do_state(processor_interface_t* pi, pointer_wrap_t* p)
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

void pi_init(processor_interface_t* pi)
{
  core_timing_t& core_timing = pi->system->GetCoreTiming();

  pi->interrupt_mask = 0;
  pi->interrupt_cause = PI_INT_CAUSE_RST_BUTTON | PI_INT_CAUSE_VI;

  pi->fifo_cpu_base = 0;
  pi->fifo_cpu_end = 0;
  pi->fifo_cpu_write_pointer = 0;

  pi->error_cause = 0;
  pi->error_address = 0;
  pi->reset_code = 0; /* cold reset */
  pi->unknown = 0x000001FF;
  pi->flipper_bus_strength = 0x02492492;

  pi->event_type_toggle_reset_button =
      ct_register_event(&core_timing, "ToggleResetButton", pi_toggle_reset_button_event);
  pi->event_type_ios_notify_reset_button =
      ct_register_event(&core_timing, "IOSNotifyResetButton", pi_ios_notify_reset_button_event);
  pi->event_type_ios_notify_power_button =
      ct_register_event(&core_timing, "IOSNotifyPowerButton", pi_ios_notify_power_button_event);
}

/* The PPC told of an external exception set or cleared */
static void pi_update_exception(processor_interface_t* pi)
{
  PowerPC::PowerPCState& ppc_state = pi->system->GetPPCState();
  if ((pi->interrupt_cause & pi->interrupt_mask) != 0)
    ppc_state.Exceptions |= EXCEPTION_EXTERNAL_INT;
  else
    ppc_state.Exceptions &= ~EXCEPTION_EXTERNAL_INT;
}

static void pi_reset_video_buffer_on_gpu(void* data)
{
  fifo_reset_video_buffer(&Core::System::GetInstance().GetFifo());
}

static void pi_interrupt_cause_write(Core::System* system, uintptr_t ctx, u32 addr, u32 val)
{
  processor_interface_t* const pi = &system->GetProcessorInterface();
  pi->interrupt_cause &= ~val;
  pi_update_exception(pi);
}

static void pi_interrupt_mask_write(Core::System* system, uintptr_t ctx, u32 addr, u32 val)
{
  processor_interface_t* const pi = &system->GetProcessorInterface();
  pi->interrupt_mask = val;
  pi_update_exception(pi);
}

static void pi_fifo_base_write(Core::System* system, uintptr_t ctx, u32 addr, u32 val)
{
  system->GetProcessorInterface().fifo_cpu_base = val & PI_FIFO_ADDRESS_MASK(*system);
}

static void pi_fifo_end_write(Core::System* system, uintptr_t ctx, u32 addr, u32 val)
{
  system->GetProcessorInterface().fifo_cpu_end = val & PI_FIFO_ADDRESS_MASK(*system);
}

static void pi_fifo_write_pointer_write(Core::System* system, uintptr_t ctx, u32 addr, u32 val)
{
  system->GetProcessorInterface().fifo_cpu_write_pointer = val & PI_FIFO_ADDRESS_MASK(*system);
}

/* used by GXAbortFrame */
static void pi_fifo_reset_write(Core::System* system, uintptr_t ctx, u32 addr, u32 val)
{
  INFO_LOG(PROCESSORINTERFACE, "Wrote PI_FIFO_RESET: %08x", val);
  if ((val & 1) == 0)
    return;
  /* CPU state only: reset here. Still needed now that the CP's registers are reset? */
  gp_fifo_reset_gather_pipe(&system->GetGPFifo());
  /* some of the CP's registers; may run the GPU for a slice */
  cp_reset_fifo(&system->GetCommandProcessor());
  /* The video buffer's pointers are the video thread's, so it resets them. On one core the
   * requests run where they are made, on the CPU thread. */
  async_requests_push(pi_reset_video_buffer_on_gpu, NULL, 0);
}

static u32 pi_reset_code_read(Core::System* system, uintptr_t ctx, u32 addr)
{
  const processor_interface_t* const pi = &system->GetProcessorInterface();
  DEBUG_LOG(PROCESSORINTERFACE, "Read PI_RESET_CODE: %08x", pi->reset_code);
  return pi->reset_code;
}

static void pi_reset_code_write(Core::System* system, uintptr_t ctx, u32 addr, u32 val)
{
  processor_interface_t* const pi = &system->GetProcessorInterface();
  pi->reset_code = val;
  INFO_LOG(PROCESSORINTERFACE, "Wrote PI_RESET_CODE: %08x", pi->reset_code);
  if (!system->IsWii() && (~pi->reset_code & 0x4))
    dvdi_reset_drive(&system->GetDVDInterface(), true);
}

void pi_register_mmio(processor_interface_t* pi, mmio_mapping_t* mmio, u32 base)
{
  u32 i;

  mmio_register32(mmio, base | PI_INTERRUPT_CAUSE,
                  mmio_direct_read32(&pi->interrupt_cause, 0xFFFFFFFF),
                  mmio_complex_write32(pi_interrupt_cause_write, 0));

  mmio_register32(mmio, base | PI_INTERRUPT_MASK,
                  mmio_direct_read32(&pi->interrupt_mask, 0xFFFFFFFF),
                  mmio_complex_write32(pi_interrupt_mask_write, 0));

  mmio_register32(mmio, base | PI_FIFO_BASE, mmio_direct_read32(&pi->fifo_cpu_base, 0xFFFFFFFF),
                  mmio_complex_write32(pi_fifo_base_write, 0));

  mmio_register32(mmio, base | PI_FIFO_END, mmio_direct_read32(&pi->fifo_cpu_end, 0xFFFFFFFF),
                  mmio_complex_write32(pi_fifo_end_write, 0));

  mmio_register32(mmio, base | PI_FIFO_WPTR,
                  mmio_direct_read32(&pi->fifo_cpu_write_pointer, 0xFFFFFFFF),
                  mmio_complex_write32(pi_fifo_write_pointer_write, 0));

  mmio_register32(mmio, base | PI_FIFO_RESET, mmio_invalid_read32(),
                  mmio_complex_write32(pi_fifo_reset_write, 0));

  mmio_register32(mmio, base | PI_ERROR_CAUSE, mmio_direct_read32(&pi->error_cause, 0xFFFFFFFF),
                  mmio_direct_write32(&pi->error_cause, 0x00000007));

  mmio_register32(mmio, base | PI_ERROR_ADDRESS, mmio_direct_read32(&pi->error_address, 0xFFFFFFFF),
                  mmio_invalid_write32());

  mmio_register32(mmio, base | PI_RESET_CODE, mmio_complex_read32(pi_reset_code_read, 0),
                  mmio_complex_write32(pi_reset_code_write, 0));

  mmio_register32(mmio, base | PI_UNKNOWN, mmio_direct_read32(&pi->unknown, 0xFFFFFFFF),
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

static const char* pi_interrupt_name(u32 cause_mask)
{
  switch (cause_mask)
  {
  case PI_INT_CAUSE_PI:
    return "INT_CAUSE_PI";
  case PI_INT_CAUSE_DI:
    return "INT_CAUSE_DI";
  case PI_INT_CAUSE_RSW:
    return "INT_CAUSE_RSW";
  case PI_INT_CAUSE_SI:
    return "INT_CAUSE_SI";
  case PI_INT_CAUSE_EXI:
    return "INT_CAUSE_EXI";
  case PI_INT_CAUSE_AI:
    return "INT_CAUSE_AI";
  case PI_INT_CAUSE_DSP:
    return "INT_CAUSE_DSP";
  case PI_INT_CAUSE_MEMORY:
    return "INT_CAUSE_MEMORY";
  case PI_INT_CAUSE_VI:
    return "INT_CAUSE_VI";
  case PI_INT_CAUSE_PE_TOKEN:
    return "INT_CAUSE_PE_TOKEN";
  case PI_INT_CAUSE_PE_FINISH:
    return "INT_CAUSE_PE_FINISH";
  case PI_INT_CAUSE_CP:
    return "INT_CAUSE_CP";
  case PI_INT_CAUSE_DEBUG:
    return "INT_CAUSE_DEBUG";
  case PI_INT_CAUSE_WII_IPC:
    return "INT_CAUSE_WII_IPC";
  case PI_INT_CAUSE_HSP:
    return "INT_CAUSE_HSP";
  case PI_INT_CAUSE_RST_BUTTON:
    return "INT_CAUSE_RST_BUTTON";
  default:
    return "!!! ERROR-unknown Interrupt !!!";
  }
}

void pi_set_interrupt(processor_interface_t* pi, u32 cause_mask, bool set)
{
  DEBUG_ASSERT_MSG(POWERPC, core_is_cpu_thread(), "SetInterrupt from wrong thread");

  if (set && !(pi->interrupt_cause & cause_mask))
    DEBUG_LOG(PROCESSORINTERFACE, "Setting Interrupt %s (set)", pi_interrupt_name(cause_mask));

  if (!set && (pi->interrupt_cause & cause_mask))
    DEBUG_LOG(PROCESSORINTERFACE, "Setting Interrupt %s (clear)", pi_interrupt_name(cause_mask));

  /* the hardware clears a cause in the PI once it is gone, not software */
  if (set)
    pi->interrupt_cause |= cause_mask;
  else
    pi->interrupt_cause &= ~cause_mask;
  pi_update_exception(pi);
}

static void pi_toggle_reset_button_event(Core::System& system, u64 userdata, s64 cycles_late)
{
  /* the cause bit is set while the button is up */
  pi_set_interrupt(&system.GetProcessorInterface(), PI_INT_CAUSE_RST_BUTTON, !userdata);
}

static IOS::HLE::STMEventHookDevice* pi_stm_event_hook(Core::System& system)
{
  IOS::HLE::EmulationKernel* const ios = system.GetIOS();
  if (!ios)
    return NULL;
  return static_cast<IOS::HLE::STMEventHookDevice*>(ios->GetDeviceByName("/dev/stm/eventhook"));
}

static void pi_ios_notify_reset_button_event(Core::System& system, u64 userdata, s64 cycles_late)
{
  IOS::HLE::STMEventHookDevice* const stm = pi_stm_event_hook(system);
  if (stm)
    stm->ResetButton();
}

static void pi_ios_notify_power_button_event(Core::System& system, u64 userdata, s64 cycles_late)
{
  IOS::HLE::STMEventHookDevice* const stm = pi_stm_event_hook(system);
  if (stm)
    stm->PowerButton();
}

void pi_reset_button_tap(processor_interface_t* pi)
{
  core_timing_t* core_timing;
  if (!Core::IsRunning(*pi->system))
    return;

  core_timing = &pi->system->GetCoreTiming();
  ct_schedule_event(core_timing, 0, pi->event_type_toggle_reset_button, true, CT_FROM_ANY);
  ct_schedule_event(core_timing, 0, pi->event_type_ios_notify_reset_button, 0, CT_FROM_ANY);
  ct_schedule_event(core_timing, st_ticks_per_second(&pi->system->GetSystemTimers()) / 2,
                    pi->event_type_toggle_reset_button, false, CT_FROM_ANY);
}

void pi_power_button_tap(processor_interface_t* pi)
{
  if (!Core::IsRunning(*pi->system))
    return;

  ct_schedule_event(&pi->system->GetCoreTiming(), 0, pi->event_type_ios_notify_power_button, 0,
                    CT_FROM_ANY);
}
