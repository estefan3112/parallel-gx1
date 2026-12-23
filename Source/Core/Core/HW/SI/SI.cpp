// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/SI/SI.h"

#include <stdio.h>
#include <string.h>

#if defined(_DEBUG)

#include "Common/StringUtil.h"
#endif

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
#include "Core/CoreTiming.h"
#include "Core/HW/MMIO.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/SI/SI_DeviceGBA.h"
#include "Core/HW/SystemTimers.h"
#include "Core/System.h"

#include "InputCommon/ControllerInterface/ControllerInterface.h"

using SerialInterface::DataResponse;
using SerialInterface::ISIDevice;
using SerialInterface::SIDevices;
using SerialInterface::SIDEVICE_NONE;

/* the registers, from the interface's base */
enum
{
  SI_CHANNEL_0_OUT = 0x00,
  SI_CHANNEL_0_IN_HI = 0x04,
  SI_CHANNEL_0_IN_LO = 0x08,
  SI_CHANNEL_1_OUT = 0x0C,
  SI_CHANNEL_1_IN_HI = 0x10,
  SI_CHANNEL_1_IN_LO = 0x14,
  SI_CHANNEL_2_OUT = 0x18,
  SI_CHANNEL_2_IN_HI = 0x1C,
  SI_CHANNEL_2_IN_LO = 0x20,
  SI_CHANNEL_3_OUT = 0x24,
  SI_CHANNEL_3_IN_HI = 0x28,
  SI_CHANNEL_3_IN_LO = 0x2C,
  SI_POLL = 0x30,
  SI_COM_CSR = 0x34,
  SI_STATUS_REG = 0x38,
  SI_EXI_CLOCK_COUNT = 0x3C,
  SI_IO_BUFFER = 0x80,
};

#define SI_XFER_LENGTH_MASK 0x7Fu

/* [0,1,2,...,126,127] to [128,1,2,...,126,127] */
static s32 si_length_field(u32 field)
{
  return (s32)(((field - 1) & SI_XFER_LENGTH_MASK) + 1);
}

static u32 si_csr_channel(const serial_interface_t* si)
{
  return (si->com_csr >> SI_CSR_CHANNEL_SHIFT) & 3;
}

void si_construct(serial_interface_t* si, Core::System* system)
{
  int i;
  si->system = system;
  si->event_type_change_device = NULL;
  si->event_type_transfer_pending = NULL;
  for (i = 0; i < SI_MAX_CHANNELS; i++)
  {
    si->event_types_device[i] = NULL;
    si->channel[i].out = 0;
    si->channel[i].in_hi = 0;
    si->channel[i].in_lo = 0;
    si->channel[i].device = NULL;
    si->channel[i].has_recent_device_unplug = false;
  }
  si->poll = 0;
  si->com_csr = 0;
  si->status_reg = 0;
  si->exi_clock_count = 0;
  memset(si->si_buffer, 0, sizeof(si->si_buffer));
}

void si_destroy(serial_interface_t* si)
{
  int i;
  for (i = 0; i < SI_MAX_CHANNELS; i++)
    SerialInterface::SIDevice_Destroy(si->channel[i].device);
}

/* raises the no response error */
static void si_set_no_response(serial_interface_t* si, u32 channel)
{
  if (channel < SI_MAX_CHANNELS)
    si->status_reg |= SI_SR_NOREP << SI_SR_SHIFT(channel);
}

static void si_change_device_callback(Core::System& system, u64 user_data, s64 cycles_late)
{
  /* only lets the channel's device change again */
  system.GetSerialInterface().channel[user_data].has_recent_device_unplug = false;
}

static void si_update_interrupts(serial_interface_t* si)
{
  const u32 rdst = SI_SR_RDST << SI_SR_SHIFT(0) | SI_SR_RDST << SI_SR_SHIFT(1) |
                   SI_SR_RDST << SI_SR_SHIFT(2) | SI_SR_RDST << SI_SR_SHIFT(3);
  bool generate_interrupt;

  if (si->status_reg & rdst)
    si->com_csr |= SI_CSR_RDSTINT;
  else
    si->com_csr &= ~SI_CSR_RDSTINT;

  generate_interrupt =
      ((si->com_csr & SI_CSR_RDSTINT) && (si->com_csr & SI_CSR_RDSTINTMSK)) ||
      ((si->com_csr & SI_CSR_TCINT) && (si->com_csr & SI_CSR_TCINTMSK));

  pi_set_interrupt(&si->system->GetProcessorInterface(), PI_INT_CAUSE_SI, generate_interrupt);
}

static void si_run_buffer(serial_interface_t* si, s64 cycles_late)
{
  if (si->com_csr & SI_CSR_TSTART)
  {
    const s32 request_length =
        si_length_field((si->com_csr >> SI_CSR_OUTLNGTH_SHIFT) & SI_XFER_LENGTH_MASK);
    const s32 expected_response_length =
        si_length_field((si->com_csr >> SI_CSR_INLNGTH_SHIFT) & SI_XFER_LENGTH_MASK);
    ISIDevice* const device = si->channel[si_csr_channel(si)].device;
    s32 actual_response_length;

#if defined(_DEBUG)
    u8 request_copy[SI_BUFFER_SIZE];
    memcpy(request_copy, si->si_buffer, request_length);
#endif

    actual_response_length = device->RunBuffer(si->si_buffer, request_length);

    DEBUG_LOG(SERIALINTERFACE,
              "RunSIBuffer  chan: %u  request_length: %d  expected_response_length: %d  "
              "actual_response_length: %d",
              si_csr_channel(si), request_length, expected_response_length,
              actual_response_length);
    if (actual_response_length > 0 && expected_response_length != actual_response_length)
    {
#if defined(_DEBUG)
      WARN_LOG(
          SERIALINTERFACE,
          "RunSIBuffer: expected_response_length(%d) != actual_response_length(%d): request: %s",
          (int)expected_response_length, (int)actual_response_length,
          common_bytes_to_hex_string(request_copy, request_length).str);
#else
      WARN_LOG(SERIALINTERFACE,
               "RunSIBuffer: expected_response_length(%d) != actual_response_length(%d)",
               expected_response_length, actual_response_length);
#endif
    }

    // TODO:
    // 1) Wait a reasonable amount of time for the result to be available:
    //    request is N bytes, ends with a stop bit
    //    response in M bytes, ends with a stop bit
    //    processing controller-side takes K us (investigate?)
    //    each bit takes 4us ([3us low/1us high] for a 0, [1us low/3us high] for a 1)
    //    time until response is available is at least: K + ((N*8 + 1) + (M*8 + 1)) * 4 us
    // 2) Investigate the timeout period for NOREP0
    if (actual_response_length != 0)
    {
      si->com_csr &= ~(SI_CSR_TSTART | SI_CSR_COMERR);
      if (actual_response_length < 0)
      {
        si->com_csr |= SI_CSR_COMERR;
        si_set_no_response(si, si_csr_channel(si));
      }
      si->com_csr |= SI_CSR_TCINT;
      si_update_interrupts(si);
    }
    else
    {
      ct_schedule_event(&si->system->GetCoreTiming(), device->TransferInterval() - cycles_late,
                        si->event_type_transfer_pending, 0, CT_FROM_CPU);
    }
  }
}

static void si_transfer_pending_callback(Core::System& system, u64 user_data, s64 cycles_late)
{
  si_run_buffer(&system.GetSerialInterface(), cycles_late);
}

/* The new device made, then the old one gone */
static void si_set_device(serial_interface_t* si, SIDevices device, int device_number)
{
  ISIDevice* const new_device =
      SerialInterface::SIDevice_Create(*si->system, device, device_number);
  SerialInterface::SIDevice_Destroy(si->channel[device_number].device);
  si->channel[device_number].device = new_device;
}

void si_do_state(serial_interface_t* si, pointer_wrap_t* p)
{
  int i;
  for (i = 0; i < SI_MAX_CHANNELS; i++)
  {
    SIDevices type;
    POINTER_WRAP_DO(p, si->channel[i].in_hi);
    POINTER_WRAP_DO(p, si->channel[i].in_lo);
    POINTER_WRAP_DO(p, si->channel[i].out);
    pointer_wrap_do_bool(p, &si->channel[i].has_recent_device_unplug);

    type = si->channel[i].device->GetDeviceType();
    POINTER_WRAP_DO(p, type);

    if (type != si->channel[i].device->GetDeviceType())
      si_set_device(si, type, i);

    si->channel[i].device->DoState(p);
  }

  POINTER_WRAP_DO(p, si->poll);
  POINTER_WRAP_DO(p, si->com_csr);
  POINTER_WRAP_DO(p, si->status_reg);
  POINTER_WRAP_DO(p, si->exi_clock_count);
  POINTER_WRAP_DO(p, si->si_buffer);
}

/* each channel's device's own event */
static void si_channel_event(Core::System& system, u32 channel, u64 user_data, s64 cycles_late)
{
  system.GetSerialInterface().channel[channel].device->OnEvent(user_data, cycles_late);
}
static void si_channel_event_0(Core::System& system, u64 user_data, s64 cycles_late)
{
  si_channel_event(system, 0, user_data, cycles_late);
}
static void si_channel_event_1(Core::System& system, u64 user_data, s64 cycles_late)
{
  si_channel_event(system, 1, user_data, cycles_late);
}
static void si_channel_event_2(Core::System& system, u64 user_data, s64 cycles_late)
{
  si_channel_event(system, 2, user_data, cycles_late);
}
static void si_channel_event_3(Core::System& system, u64 user_data, s64 cycles_late)
{
  si_channel_event(system, 3, user_data, cycles_late);
}

static void si_register_events(serial_interface_t* si)
{
  static const ct_callback_t channel_events[SI_MAX_CHANNELS] = {
      si_channel_event_0, si_channel_event_1, si_channel_event_2, si_channel_event_3};
  core_timing_t& core_timing = si->system->GetCoreTiming();
  u32 i;

  si->event_type_change_device =
      ct_register_event(&core_timing, "ChangeSIDevice", si_change_device_callback);
  si->event_type_transfer_pending =
      ct_register_event(&core_timing, "SITransferPending", si_transfer_pending_callback);

  for (i = 0; i != SI_MAX_CHANNELS; ++i)
  {
    char name[32];
    snprintf(name, sizeof(name), "SIEventChannel%u", i);
    si->event_types_device[i] = ct_register_event(&core_timing, name, channel_events[i]);
  }
}

void si_schedule_event(serial_interface_t* si, int device_number, s64 cycles_into_future,
                       u64 userdata)
{
  ct_schedule_event(&si->system->GetCoreTiming(), cycles_into_future,
                    si->event_types_device[device_number], userdata, CT_FROM_CPU);
}

void si_remove_event(serial_interface_t* si, int device_number)
{
  ct_remove_event(&si->system->GetCoreTiming(), si->event_types_device[device_number]);
}

void si_init(serial_interface_t* si)
{
  int i;
  si_register_events(si);

  for (i = 0; i < SI_MAX_CHANNELS; i++)
  {
    si->channel[i].out = 0;
    si->channel[i].in_hi = 0;
    si->channel[i].in_lo = 0;
    si->channel[i].has_recent_device_unplug = false;

    si_set_device(
        si, static_cast<SerialInterface::SIDevices>(config_get_int(Config::GetInfoForSIDevice(i))),
        i);
  }

  si->poll = 492u << SI_POLL_X_SHIFT;
  si->com_csr = 0;
  si->status_reg = 0;
  /* Supposedly the clock lock is set on reset, but logs from real Wii don't look like it is */
  si->exi_clock_count = 0;

  memset(si->si_buffer, 0, sizeof(si->si_buffer));
}

void si_shutdown(serial_interface_t* si)
{
  int i;
  for (i = 0; i < SI_MAX_CHANNELS; i++)
  {
    SerialInterface::SIDevice_Destroy(si->channel[i].device);
    si->channel[i].device = NULL;
  }
  SerialInterface::GBAConnectionWaiter_Shutdown();
}

static u32 si_buffer_read32(Core::System* system, uintptr_t ctx, u32 addr)
{
  u32 val;
  memcpy(&val, &system->GetSerialInterface().si_buffer[ctx], sizeof(val));
  return common_swap32(val);
}

static void si_buffer_write32(Core::System* system, uintptr_t ctx, u32 addr, u32 val)
{
  val = common_swap32(val);
  memcpy(&system->GetSerialInterface().si_buffer[ctx], &val, sizeof(val));
}

static u16 si_buffer_read16(Core::System* system, uintptr_t ctx, u32 addr)
{
  u16 val;
  memcpy(&val, &system->GetSerialInterface().si_buffer[ctx], sizeof(val));
  return common_swap16(val);
}

static void si_buffer_write16(Core::System* system, uintptr_t ctx, u32 addr, u16 val)
{
  val = common_swap16(val);
  memcpy(&system->GetSerialInterface().si_buffer[ctx], &val, sizeof(val));
}

/* a channel's input read: its new data taken */
static u32 si_in_hi_read(Core::System* system, uintptr_t ctx, u32 addr)
{
  serial_interface_t* const si = &system->GetSerialInterface();
  si->status_reg &= ~(SI_SR_RDST << SI_SR_SHIFT(ctx));
  si_update_interrupts(si);
  return si->channel[ctx].in_hi;
}

static u32 si_in_lo_read(Core::System* system, uintptr_t ctx, u32 addr)
{
  serial_interface_t* const si = &system->GetSerialInterface();
  si->status_reg &= ~(SI_SR_RDST << SI_SR_SHIFT(ctx));
  si_update_interrupts(si);
  return si->channel[ctx].in_lo;
}

static void si_com_csr_write(Core::System* system, uintptr_t ctx, u32 addr, u32 val)
{
  /* what a write sets: the channel, the lengths and the interrupt masks */
  const u32 written = 3u << SI_CSR_CHANNEL_SHIFT | SI_XFER_LENGTH_MASK << SI_CSR_INLNGTH_SHIFT |
                      SI_XFER_LENGTH_MASK << SI_CSR_OUTLNGTH_SHIFT | SI_CSR_RDSTINTMSK |
                      SI_CSR_TCINTMSK;
  serial_interface_t* const si = &system->GetSerialInterface();

  si->com_csr = (si->com_csr & ~written) | (val & written);

  /* the interrupts written 1 cleared */
  si->com_csr &= ~(val & (SI_CSR_RDSTINT | SI_CSR_TCINT));

  // be careful: run si-buffer after updating the INT flags
  if (val & SI_CSR_TSTART)
  {
    if (si->com_csr & SI_CSR_TSTART)
      ct_remove_event(&system->GetCoreTiming(), si->event_type_transfer_pending);
    si->com_csr |= SI_CSR_TSTART;
    si_run_buffer(si, 0);
  }

  if (!(si->com_csr & SI_CSR_TSTART))
    si_update_interrupts(si);
}

static void si_status_write(Core::System* system, uintptr_t ctx, u32 addr, u32 val)
{
  /* each channel's errors */
  const u32 errors = (SI_SR_UNRUN | SI_SR_OVRUN | SI_SR_COLL | SI_SR_NOREP) * 0x01010101u;
  serial_interface_t* const si = &system->GetSerialInterface();
  u32 i;

  /* the errors written 1 cleared */
  si->status_reg &= ~(val & errors);

  /* the commands sent to the devices */
  if (val & SI_SR_WR)
  {
    for (i = 0; i < SI_MAX_CHANNELS; i++)
    {
      si->channel[i].device->SendCommand(si->channel[i].out,
                                         (si->poll & SI_POLL_EN(i)) ? 1 : 0);
    }

    si->status_reg &= ~(SI_SR_WR | (SI_SR_WRST * 0x01010101u));
  }
}

void si_register_mmio(serial_interface_t* si, mmio_mapping_t* mmio, u32 base)
{
  const u32 io_buffer_base = base | SI_IO_BUFFER;
  u32 i;

  /* the buffer, read and written directly */
  for (i = 0; i < sizeof(si->si_buffer); i += sizeof(u32))
  {
    mmio_register32(mmio, base | (io_buffer_base + i), mmio_complex_read32(si_buffer_read32, i),
                    mmio_complex_write32(si_buffer_write32, i));
  }
  for (i = 0; i < sizeof(si->si_buffer); i += sizeof(u16))
  {
    mmio_register16(mmio, base | (io_buffer_base + i), mmio_complex_read16(si_buffer_read16, i),
                    mmio_complex_write16(si_buffer_write16, i));
  }

  // In and out for the 4 SI channels.
  for (i = 0; i < SI_MAX_CHANNELS; ++i)
  {
    mmio_register32(mmio, base | (SI_CHANNEL_0_OUT + 0xC * i),
                    mmio_direct_read32(&si->channel[i].out, 0xFFFFFFFF),
                    mmio_direct_write32(&si->channel[i].out, 0xFFFFFFFF));
    mmio_register32(mmio, base | (SI_CHANNEL_0_IN_HI + 0xC * i),
                    mmio_complex_read32(si_in_hi_read, i),
                    mmio_direct_write32(&si->channel[i].in_hi, 0xFFFFFFFF));
    mmio_register32(mmio, base | (SI_CHANNEL_0_IN_LO + 0xC * i),
                    mmio_complex_read32(si_in_lo_read, i),
                    mmio_direct_write32(&si->channel[i].in_lo, 0xFFFFFFFF));
  }

  mmio_register32(mmio, base | SI_POLL, mmio_direct_read32(&si->poll, 0xFFFFFFFF),
                  mmio_direct_write32(&si->poll, 0xFFFFFFFF));

  mmio_register32(mmio, base | SI_COM_CSR, mmio_direct_read32(&si->com_csr, 0xFFFFFFFF),
                  mmio_complex_write32(si_com_csr_write, 0));

  mmio_register32(mmio, base | SI_STATUS_REG, mmio_direct_read32(&si->status_reg, 0xFFFFFFFF),
                  mmio_complex_write32(si_status_write, 0));

  mmio_register32(mmio, base | SI_EXI_CLOCK_COUNT,
                  mmio_direct_read32(&si->exi_clock_count, 0xFFFFFFFF),
                  mmio_direct_write32(&si->exi_clock_count, 0xFFFFFFFF));
}

static void si_change_device_deterministic(serial_interface_t* si, SIDevices device, int channel)
{
  if (channel < 0 || channel >= SI_MAX_CHANNELS)
    return;
  if (si->channel[channel].has_recent_device_unplug)
    return;

  if (si_device_type(si, channel) != SIDEVICE_NONE)
  {
    // Detach the current device before switching to the new one.
    device = SIDEVICE_NONE;
  }

  // TODO: Resetting this state may not be necessary or accurate.
  si->channel[channel].out = 0;
  si->channel[channel].in_hi = 0;
  si->channel[channel].in_lo = 0;

  si_set_device(si, device, channel);

  if (device == SIDEVICE_NONE)
  {
    // Prevent additional device changes on this channel for one second.
    si->channel[channel].has_recent_device_unplug = true;
    ct_schedule_event(&si->system->GetCoreTiming(),
                      st_ticks_per_second(&si->system->GetSystemTimers()),
                      si->event_type_change_device, channel, CT_FROM_CPU);
  }
}

void si_update_devices(serial_interface_t* si)
{
  int i;

  // Check for device change requests:
  for (i = 0; i != SI_MAX_CHANNELS; ++i)
  {
    const SIDevices current_type = si_device_type(si, i);
    const SIDevices desired_type =
        static_cast<SerialInterface::SIDevices>(config_get_int(Config::GetInfoForSIDevice(i)));

    if (current_type != desired_type)
      si_change_device_deterministic(si, desired_type, i);
  }

  // Update inputs at the rate of SI
  // Typically 120hz but is variable
  ciface_update_input();

  // Update channels and set the status bit if there's new data
  for (i = 0; i != SI_MAX_CHANNELS; ++i)
  {
    si_channel_t* const channel = &si->channel[i];
    // ERRLATCH bit is maintained.
    u32 errlatch = channel->in_hi & SI_IN_HI_ERRLATCH;
    switch (channel->device->GetData(channel->in_hi, channel->in_lo))
    {
    case DataResponse::Success:
      si->status_reg |= SI_SR_RDST << SI_SR_SHIFT(i);
      break;
    case DataResponse::ErrorNoResponse:
      si_set_no_response(si, i);
      /* fall through */
    case DataResponse::NoData:
      errlatch = SI_IN_HI_ERRLATCH;
      channel->in_hi |= SI_IN_HI_ERRSTAT;
      break;
    }

    channel->in_hi = (channel->in_hi & ~SI_IN_HI_ERRLATCH) | errlatch;
  }

  si_update_interrupts(si);
}

SIDevices si_device_type(const serial_interface_t* si, int channel)
{
  if (channel < 0 || channel >= SI_MAX_CHANNELS || !si->channel[channel].device)
    return SIDEVICE_NONE;

  return si->channel[channel].device->GetDeviceType();
}
