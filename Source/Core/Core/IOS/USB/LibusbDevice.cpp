// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/USB/LibusbDevice.h"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <utility>

#include <libusb.h>

#include "Common/Assert.h"
#include "Common/Config/Config.h"
#include "Common/Logging/Log.h"
#include "Core/Config/MainSettings.h"
#include "Core/HW/Memmap.h"
#include "Core/IOS/Device.h"
#include "Core/IOS/IOS.h"
#include "Core/System.h"

namespace IOS::HLE::USB
{
LibusbDevice::LibusbDevice(libusb_device* device, const libusb_device_descriptor& descriptor)
    : m_device(device)
{
  libusb_ref_device(m_device);
  m_vid = m_spoofed_vid = descriptor.idVendor;
  m_pid = m_spoofed_pid = descriptor.idProduct;
  m_id = (static_cast<u64>(m_vid) << 32 | static_cast<u64>(m_pid) << 16 |
          static_cast<u64>(libusb_get_bus_number(device)) << 8 |
          static_cast<u64>(libusb_get_device_address(device)));

  m_config_descriptors = static_cast<libusb_config_descriptor**>(
      std::calloc(descriptor.bNumConfigurations ? descriptor.bNumConfigurations : 1,
                  sizeof(*m_config_descriptors)));
  if (m_config_descriptors)
    m_config_count = descriptor.bNumConfigurations;
  for (u8 i = 0; i < m_config_count; ++i)
  {
    libusb_config_descriptor* config_descriptor = nullptr;
    const int ret = libusb_get_config_descriptor(m_device, i, &config_descriptor);
    if (ret != LIBUSB_SUCCESS || !config_descriptor)
    {
      WARN_LOG(IOS_USB, "Failed to make config descriptor %u for %04x:%04x: %s (%d: %s)",
               (unsigned)i, (unsigned)m_vid, (unsigned)m_pid,
               LibusbUtils::ErrorWrap(ret).GetStrError(), LibusbUtils::ErrorWrap(ret).m_error,
               LibusbUtils::ErrorWrap(ret).GetName());
    }
    m_config_descriptors[i] = ret == LIBUSB_SUCCESS ? config_descriptor : nullptr;
  }

  if (config_get_bool(&Config::MAIN_USB_PASSTHROUGH_DISGUISE_PLAYSTATION_AS_WII))
    DisguisePlayStationDevice();
}

LibusbDevice::~LibusbDevice()
{
  if (m_handle != nullptr)
  {
    ReleaseAllInterfacesForCurrentConfig();
    libusb_close(m_handle);
  }
  libusb_unref_device(m_device);
  for (u8 i = 0; i < m_config_count; ++i)
  {
    if (m_config_descriptors[i])
      libusb_free_config_descriptor(m_config_descriptors[i]);
  }
  std::free(m_config_descriptors);
}

DeviceDescriptor LibusbDevice::GetDeviceDescriptor() const
{
  libusb_device_descriptor device_descriptor;
  libusb_get_device_descriptor(m_device, &device_descriptor);
  DeviceDescriptor descriptor;
  // The libusb_device_descriptor struct is the same as the IOS one, and it's not going to change.
  std::memcpy(&descriptor, &device_descriptor, sizeof(descriptor));
  descriptor.idVendor = m_spoofed_vid;
  descriptor.idProduct = m_spoofed_pid;
  return descriptor;
}

size_t LibusbDevice::GetConfigurations(ConfigDescriptor* out, size_t max) const
{
  size_t count = 0;
  for (u8 i = 0; i < m_config_count && count < max; ++i)
  {
    const libusb_config_descriptor* const config_descriptor = m_config_descriptors[i];
    if (!config_descriptor)
    {
      ERROR_LOG(IOS_USB, "Ignoring invalid config descriptor for %04x:%04x", (unsigned)m_vid,
                (unsigned)m_pid);
      continue;
    }
    std::memcpy(&out[count++], config_descriptor, sizeof(ConfigDescriptor));
  }
  return count;
}

size_t LibusbDevice::GetInterfaces(const u8 config, InterfaceDescriptor* out, size_t max) const
{
  size_t count = 0;
  if (config >= m_config_count || !m_config_descriptors[config])
  {
    ERROR_LOG(IOS_USB, "Invalid config descriptor %u for %04x:%04x", (unsigned)config,
              (unsigned)m_vid, (unsigned)m_pid);
    return 0;
  }
  for (u8 i = 0; i < m_config_descriptors[config]->bNumInterfaces; ++i)
  {
    const libusb_interface& interface = m_config_descriptors[config]->interface[i];
    for (u8 a = 0; a < interface.num_altsetting && count < max; ++a)
      std::memcpy(&out[count++], &interface.altsetting[a], sizeof(InterfaceDescriptor));
  }
  return count;
}

size_t LibusbDevice::GetEndpoints(const u8 config, const u8 interface_number, const u8 alt_setting,
                                  EndpointDescriptor* out, size_t max) const
{
  size_t count = 0;
  if (config >= m_config_count || !m_config_descriptors[config])
  {
    ERROR_LOG(IOS_USB, "Invalid config descriptor %u for %04x:%04x", (unsigned)config,
              (unsigned)m_vid, (unsigned)m_pid);
    return 0;
  }
  ASSERT(interface_number < m_config_descriptors[config]->bNumInterfaces);
  const auto& interface = m_config_descriptors[config]->interface[interface_number];
  ASSERT(alt_setting < interface.num_altsetting);
  const libusb_interface_descriptor& interface_descriptor = interface.altsetting[alt_setting];
  for (u8 i = 0; i < interface_descriptor.bNumEndpoints && count < max; ++i)
    std::memcpy(&out[count++], &interface_descriptor.endpoint[i], sizeof(EndpointDescriptor));
  return count;
}

std::string LibusbDevice::GetErrorName(const int error_code) const
{
  return libusb_error_name(error_code);
}

bool LibusbDevice::Attach()
{
  if (m_device_attached)
    return true;

  if (!m_handle)
  {
    NOTICE_LOG(IOS_USB, "[%04x:%04x] Opening device", (unsigned)m_vid, (unsigned)m_pid);
    const int ret = libusb_open(m_device, &m_handle);
    if (ret != LIBUSB_SUCCESS)
    {
      ERROR_LOG(IOS_USB, "[%04x:%04x] Failed to open: %s (%d: %s)", (unsigned)m_vid,
                (unsigned)m_pid, LibusbUtils::ErrorWrap(ret).GetStrError(),
                LibusbUtils::ErrorWrap(ret).m_error, LibusbUtils::ErrorWrap(ret).GetName());
      m_handle = nullptr;
      return false;
    }
  }
  if (ClaimAllInterfaces(DEFAULT_CONFIG_NUM) < LIBUSB_SUCCESS)
    return false;
  m_device_attached = true;
  return true;
}

bool LibusbDevice::AttachAndChangeInterface(const u8 iface)
{
  if (!Attach())
    return false;

  if (iface != m_active_interface)
    return ChangeInterface(iface) == LIBUSB_SUCCESS;

  return true;
}

int LibusbDevice::CancelTransfer(const u8 endpoint)
{
  INFO_LOG(IOS_USB, "[%04x:%04x %u] Cancelling transfers (endpoint %#x)", (unsigned)m_vid,
           (unsigned)m_pid, (unsigned)m_active_interface, (unsigned)endpoint);
  if (!m_transfer_endpoints[endpoint].IsUsed())
    return IPC_ENOENT;
  m_transfer_endpoints[endpoint].CancelTransfers();
  return IPC_SUCCESS;
}

int LibusbDevice::ChangeInterface(const u8 iface)
{
  INFO_LOG(IOS_USB, "[%04x:%04x %u] Changing interface to %u", (unsigned)m_vid, (unsigned)m_pid,
           (unsigned)m_active_interface, (unsigned)iface);
  m_active_interface = iface;
  return LIBUSB_SUCCESS;
}

int LibusbDevice::SetAltSetting(const u8 alt_setting)
{
  if (!m_device_attached)
    return LIBUSB_ERROR_NOT_FOUND;

  INFO_LOG(IOS_USB, "[%04x:%04x %u] Setting alt setting %u", (unsigned)m_vid, (unsigned)m_pid,
           (unsigned)m_active_interface, (unsigned)alt_setting);
  return libusb_set_interface_alt_setting(m_handle, m_active_interface, alt_setting);
}

void LibusbDevice::DisguisePlayStationDevice()
{
  // PS3 and Wii Rock Band controllers are very similar to each other, but the VIDs and PIDs differ.
  // By reporting PS3 Rock Band controllers as having Wii VIDs and PIDs, we can get PS3 controllers
  // working with Wii games.
  //
  // Microphones are already cross-platform and therefore work without us doing anything here.
  //
  // The PS3 versions of the controllers that are new for Rock Band 3 - keyboards and pro guitars -
  // have a feature that isn't present on Wii equivalents. By default, the controller won't send any
  // data for the keys or frets & strings respectively, presumably to avoid them triggering
  // unintended actions in the XMB (PS3 system menu). The PS3 version of Rock Band 3 sends a control
  // transfer to enable these inputs. Because Wii controllers always have these inputs enabled, the
  // Wii version of Rock Band 3 doesn't send the necessary control transfer, so we have to send it
  // ourselves. Whether we should do this is controlled by
  // m_needs_playstation_rock_band_3_instrument_control_transfer.

  if (m_vid != 0x12ba)  // Sony Computer Entertainment America
    return;

  switch (m_pid)
  {
  case 0x0200:  // Rock Band guitar
    // Unlike the Wii, the PS3 uses the same PID (0x0200) for Rock Band 1 and Rock Band 2 guitars.
    // The Wii VID here is set to the Rock Band 2 device (0x3010) rather than the Rock Band 1 device
    // (0x0004) because the Rock Band 2 device has more functionality (automatic latency
    // calibration).
    m_spoofed_pid = 0x3010;
    break;
  case 0x0210:  // Rock Band drums
    // Unlike the Wii, the PS3 uses the same PID (0x0210) for Rock Band 1 and Rock Band 2 drums.
    // The Wii VID here is set to the Rock Band 2 device (0x3110) rather than the Rock Band 1 device
    // (0x0005) because the Rock Band 2 device has more functionality (cymbals).
    m_spoofed_pid = 0x3110;
    break;
  case 0x0218:  // Rock Band 3 MIDI Pro Adapter with drums
    m_spoofed_pid = 0x3138;
    break;
  case 0x2330:  // Rock Band 3 keyboard
    m_spoofed_pid = 0x3330;
    m_needs_playstation_rock_band_3_instrument_control_transfer = true;
    break;
  case 0x2338:  // Rock Band 3 MIDI Pro Adapter with keyboard
    m_spoofed_pid = 0x3338;
    m_needs_playstation_rock_band_3_instrument_control_transfer = true;
    break;
  case 0x2430:  // Rock Band 3 Mustang pro guitar
    m_spoofed_pid = 0x3430;
    m_needs_playstation_rock_band_3_instrument_control_transfer = true;
    break;
  case 0x2438:  // Rock Band 3 MIDI Pro Adapter with Mustang pro guitar
    m_spoofed_pid = 0x3438;
    m_needs_playstation_rock_band_3_instrument_control_transfer = true;
    break;
  case 0x2530:  // Rock Band 3 Squier pro guitar (doesn't exist in reality, but game supports it)
    m_spoofed_pid = 0x3530;
    m_needs_playstation_rock_band_3_instrument_control_transfer = true;
    break;
  case 0x2538:  // Rock Band 3 MIDI Pro Adapter with Squier pro guitar
    m_spoofed_pid = 0x3538;
    m_needs_playstation_rock_band_3_instrument_control_transfer = true;
    break;
  default:
    return;
  }

  m_spoofed_vid = 0x1bad;
}

int LibusbDevice::SubmitPlayStationRockBand3InstrumentControlTransfer()
{
  constexpr size_t length = 40;
  constexpr u8 enable_instrument_inputs[length] = {
      0xe9, 0x00, 0x89, 0x1b, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x89, 0x00,
      0x00, 0x00, 0x00, 0x00, 0xe9, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
  const size_t size = length + LIBUSB_CONTROL_SETUP_SIZE;
  u8* const buffer = static_cast<u8*>(std::malloc(size));
  if (!buffer)
    return LIBUSB_ERROR_NO_MEM;
  memcpy(buffer + LIBUSB_CONTROL_SETUP_SIZE, enable_instrument_inputs, length);

  libusb_fill_control_setup(buffer, 0x21, 0x09, 0x0300, 0x00, length);

  libusb_transfer* transfer = libusb_alloc_transfer(0);
  transfer->flags |= LIBUSB_TRANSFER_FREE_TRANSFER | LIBUSB_TRANSFER_FREE_BUFFER;
  libusb_fill_control_transfer(transfer, m_handle, buffer, nullptr, this, 0);
  return libusb_submit_transfer(transfer);
}

static bool IsRockBand3LEDControlTransfer(const CtrlMessage& cmd)
{
  return cmd.request_type == 0x21 && cmd.request == 0x9 && cmd.length == 8;
}

int LibusbDevice::SubmitTransfer(CtrlMessage* cmd)
{
  if (!m_device_attached)
  {
    delete cmd;
    return LIBUSB_ERROR_NOT_FOUND;
  }

  DEBUG_LOG(IOS_USB,
            "[%04x:%04x %u] Control: bRequestType=%02x bRequest=%02x wValue=%04x"
            " wIndex=%04x wLength=%04x",
            (unsigned)m_vid, (unsigned)m_pid, (unsigned)m_active_interface,
            (unsigned)cmd->request_type, (unsigned)cmd->request, (unsigned)cmd->value,
            (unsigned)cmd->index, (unsigned)cmd->length);

  switch ((cmd->request_type << 8) | cmd->request)
  {
  // The following requests have to go through libusb and cannot be directly sent to the device.
  case USBHDR(DIR_HOST2DEVICE, TYPE_STANDARD, REC_INTERFACE, REQUEST_SET_INTERFACE):
  {
    INFO_LOG(IOS_USB, "[%04x:%04x %u] REQUEST_SET_INTERFACE index=%04x value=%04x", (unsigned)m_vid,
             (unsigned)m_pid, (unsigned)m_active_interface, (unsigned)cmd->index,
             (unsigned)cmd->value);
    if (static_cast<u8>(cmd->index) != m_active_interface)
    {
      const int ret = ChangeInterface(static_cast<u8>(cmd->index));
      if (ret < LIBUSB_SUCCESS)
      {
        ERROR_LOG(IOS_USB, "[%04x:%04x %u] Failed to change interface to %u: %s (%d: %s)",
                  (unsigned)m_vid, (unsigned)m_pid, (unsigned)m_active_interface,
                  (unsigned)cmd->index, LibusbUtils::ErrorWrap(ret).GetStrError(),
                  LibusbUtils::ErrorWrap(ret).m_error, LibusbUtils::ErrorWrap(ret).GetName());
        delete cmd;
        return ret;
      }
    }
    const int ret = SetAltSetting(static_cast<u8>(cmd->value));
    if (ret == LIBUSB_SUCCESS)
      cmd->GetEmulationKernel().EnqueueIPCReply(cmd->ios_request, cmd->length);
    delete cmd;
    return ret;
  }
  case USBHDR(DIR_HOST2DEVICE, TYPE_STANDARD, REC_DEVICE, REQUEST_SET_CONFIGURATION):
  {
    INFO_LOG(IOS_USB, "[%04x:%04x %u] REQUEST_SET_CONFIGURATION index=%04x value=%04x",
             (unsigned)m_vid, (unsigned)m_pid, (unsigned)m_active_interface, (unsigned)cmd->index,
             (unsigned)cmd->value);
    ReleaseAllInterfacesForCurrentConfig();
    const int ret = libusb_set_configuration(m_handle, cmd->value);
    if (ret == LIBUSB_SUCCESS)
    {
      ClaimAllInterfaces(cmd->value);
      cmd->GetEmulationKernel().EnqueueIPCReply(cmd->ios_request, cmd->length);
    }
    delete cmd;
    return ret;
  }
  }

  const size_t size = cmd->length + LIBUSB_CONTROL_SETUP_SIZE;
  u8* const buffer = static_cast<u8*>(std::malloc(size));
  if (!buffer)
  {
    delete cmd;
    return LIBUSB_ERROR_NO_MEM;
  }
  libusb_fill_control_setup(buffer, cmd->request_type, cmd->request, cmd->value, cmd->index,
                            cmd->length);

  auto& system = cmd->GetEmulationKernel().GetSystem();
  auto& memory = system.GetMemory();
  mem_copy_from_emu(&memory, buffer + LIBUSB_CONTROL_SETUP_SIZE, cmd->data_address, cmd->length);

  // If the game is telling a Rock Band 3 device what player LEDs to turn on, take the opportunity
  // to also tell the device to enable instrument inputs if necessary
  const bool submit_rock_band_3_instrument_control_transfer =
      m_needs_playstation_rock_band_3_instrument_control_transfer &&
      IsRockBand3LEDControlTransfer(*cmd);

  libusb_transfer* transfer = libusb_alloc_transfer(0);
  transfer->flags |= LIBUSB_TRANSFER_FREE_TRANSFER;
  libusb_fill_control_transfer(transfer, m_handle, buffer, CtrlTransferCallback, this, 0);
  m_transfer_endpoints[0].AddTransfer(cmd, transfer);
  int ret = libusb_submit_transfer(transfer);

  if (submit_rock_band_3_instrument_control_transfer)
    SubmitPlayStationRockBand3InstrumentControlTransfer();

  return ret;
}

int LibusbDevice::SubmitTransfer(BulkMessage* cmd)
{
  if (!m_device_attached)
  {
    delete cmd;
    return LIBUSB_ERROR_NOT_FOUND;
  }

  DEBUG_LOG(IOS_USB, "[%04x:%04x %u] Bulk: length=%04x endpoint=%02x", (unsigned)m_vid,
            (unsigned)m_pid, (unsigned)m_active_interface, cmd->length, (unsigned)cmd->endpoint);

  libusb_transfer* transfer = libusb_alloc_transfer(0);
  libusb_fill_bulk_transfer(transfer, m_handle, cmd->endpoint, cmd->MakeBuffer(cmd->length),
                            cmd->length, TransferCallback, this, 0);
  transfer->flags |= LIBUSB_TRANSFER_FREE_TRANSFER;
  m_transfer_endpoints[transfer->endpoint].AddTransfer(cmd, transfer);
  return libusb_submit_transfer(transfer);
}

int LibusbDevice::SubmitTransfer(IntrMessage* cmd)
{
  if (!m_device_attached)
  {
    delete cmd;
    return LIBUSB_ERROR_NOT_FOUND;
  }

  DEBUG_LOG(IOS_USB, "[%04x:%04x %u] Interrupt: length=%04x endpoint=%02x", (unsigned)m_vid,
            (unsigned)m_pid, (unsigned)m_active_interface, cmd->length, (unsigned)cmd->endpoint);

  libusb_transfer* transfer = libusb_alloc_transfer(0);
  libusb_fill_interrupt_transfer(transfer, m_handle, cmd->endpoint, cmd->MakeBuffer(cmd->length),
                                 cmd->length, TransferCallback, this, 0);
  transfer->flags |= LIBUSB_TRANSFER_FREE_TRANSFER;
  m_transfer_endpoints[transfer->endpoint].AddTransfer(cmd, transfer);
  return libusb_submit_transfer(transfer);
}

int LibusbDevice::SubmitTransfer(IsoMessage* cmd)
{
  if (!m_device_attached)
  {
    delete cmd;
    return LIBUSB_ERROR_NOT_FOUND;
  }

  DEBUG_LOG(IOS_USB, "[%04x:%04x %u] Isochronous: length=%04x endpoint=%02x num_packets=%02x",
            (unsigned)m_vid, (unsigned)m_pid, (unsigned)m_active_interface, cmd->length,
            (unsigned)cmd->endpoint, (unsigned)cmd->num_packets);

  libusb_transfer* transfer = libusb_alloc_transfer(cmd->num_packets);
  transfer->buffer = cmd->MakeBuffer(cmd->length);
  transfer->callback = TransferCallback;
  transfer->dev_handle = m_handle;
  transfer->endpoint = cmd->endpoint;
  transfer->flags |= LIBUSB_TRANSFER_FREE_TRANSFER;
  for (size_t i = 0; i < cmd->num_packets; ++i)
    transfer->iso_packet_desc[i].length = cmd->packet_sizes[i];
  transfer->length = cmd->length;
  transfer->num_iso_packets = cmd->num_packets;
  transfer->timeout = 0;
  transfer->type = LIBUSB_TRANSFER_TYPE_ISOCHRONOUS;
  transfer->user_data = this;
  m_transfer_endpoints[transfer->endpoint].AddTransfer(cmd, transfer);
  return libusb_submit_transfer(transfer);
}

void LibusbDevice::CtrlTransferCallback(libusb_transfer* transfer)
{
  auto* device = static_cast<LibusbDevice*>(transfer->user_data);
  device->m_transfer_endpoints[0].HandleTransfer(
      transfer, [](libusb_transfer* completed, const TransferCommand& cmd) -> s32 {
        cmd.FillBuffer(libusb_control_transfer_get_data(completed), completed->actual_length);
        // The return code is the total transfer length -- *including* the setup packet.
        return completed->length;
      });
}

void LibusbDevice::TransferCallback(libusb_transfer* transfer)
{
  auto* device = static_cast<LibusbDevice*>(transfer->user_data);
  device->m_transfer_endpoints[transfer->endpoint].HandleTransfer(
      transfer, [](libusb_transfer* completed, const TransferCommand& cmd) -> s32 {
        switch (completed->type)
        {
        case LIBUSB_TRANSFER_TYPE_ISOCHRONOUS:
        {
          auto& iso_msg = static_cast<const IsoMessage&>(cmd);
          cmd.FillBuffer(completed->buffer, iso_msg.length);
          for (size_t i = 0; i < iso_msg.num_packets; ++i)
            iso_msg.SetPacketReturnValue(i, completed->iso_packet_desc[i].actual_length);
          // Note: isochronous transfers *must* return 0 as the return value. Anything else
          // (such as the number of bytes transferred) is considered as a failure.
          return static_cast<s32>(IPC_SUCCESS);
        }
        default:
          cmd.FillBuffer(completed->buffer, completed->actual_length);
          return static_cast<s32>(completed->actual_length);
        }
      });
}

static const char* GetTransferTypeName(u8 type)
{
  switch (type)
  {
  case LIBUSB_TRANSFER_TYPE_CONTROL:
    return "Control";
  case LIBUSB_TRANSFER_TYPE_ISOCHRONOUS:
    return "Isochronous";
  case LIBUSB_TRANSFER_TYPE_BULK:
    return "Bulk";
  case LIBUSB_TRANSFER_TYPE_INTERRUPT:
    return "Interrupt";
  default:
    return "Unknown";
  }
}

void LibusbDevice::TransferEndpoint::AddTransfer(TransferCommand* command,
                                                 libusb_transfer* transfer)
{
  m_used = true;
  InFlight* const in_flight = new InFlight{transfer, command};
  for (auto& slot : m_in_flight)
  {
    if (!retro_atomic_load_acquire_ptr(&slot) && retro_atomic_cas_ptr(&slot, nullptr, in_flight))
      return;
  }
  // More than MAX_IN_FLIGHT outstanding on one endpoint: the reply goes out when it completes,
  // it just cannot be cancelled.
  ERROR_LOG(IOS_USB, "Too many transfers in flight on one endpoint");
  delete command;
  delete in_flight;
}

LibusbDevice::TransferEndpoint::~TransferEndpoint()
{
  for (auto& slot : m_in_flight)
  {
    InFlight* const in_flight = static_cast<InFlight*>(retro_atomic_exchange_ptr(&slot, nullptr));
    if (in_flight)
    {
      delete in_flight->command;
      delete in_flight;
    }
  }
}

void LibusbDevice::TransferEndpoint::HandleTransfer(libusb_transfer* transfer,
                                                    s32 (*fill)(libusb_transfer* transfer,
                                                                const TransferCommand& command))
{
  // libusb's event thread: completions never run concurrently with each other.
  InFlight* in_flight = nullptr;
  for (auto& slot : m_in_flight)
  {
    auto* candidate = static_cast<InFlight*>(retro_atomic_load_acquire_ptr(&slot));
    if (candidate && candidate->transfer == transfer)
    {
      in_flight = static_cast<InFlight*>(retro_atomic_exchange_ptr(&slot, nullptr));
      break;
    }
  }
  // A cancel loop that read the slot before it emptied may still be cancelling this
  // transfer; libusb frees it once this returns.
  call_gate_drain(&m_cancel_gate);
  if (!in_flight)
  {
    ERROR_LOG(IOS_USB, "No such transfer");
    std::free(transfer->buffer);
    transfer->buffer = nullptr;
    return;
  }

  const TransferCommand& cmd = *in_flight->command;
  const auto* device = static_cast<LibusbDevice*>(transfer->user_data);
  s32 return_value = LIBUSB_SUCCESS;
  switch (transfer->status)
  {
  case LIBUSB_TRANSFER_COMPLETED:
    return_value = fill(transfer, cmd);
    break;
  case LIBUSB_TRANSFER_ERROR:
  case LIBUSB_TRANSFER_CANCELLED:
  case LIBUSB_TRANSFER_TIMED_OUT:
  case LIBUSB_TRANSFER_OVERFLOW:
  case LIBUSB_TRANSFER_STALL:
    ERROR_LOG(IOS_USB, "[%04x:%04x %u] %s transfer (endpoint %#04x) failed: %s",
              (unsigned)device->m_vid, (unsigned)device->m_pid,
              (unsigned)device->m_active_interface, GetTransferTypeName(transfer->type),
              (unsigned)transfer->endpoint, libusb_error_name(transfer->status));
    return_value = transfer->status == LIBUSB_TRANSFER_STALL ? -7004 : -5;
    break;
  case LIBUSB_TRANSFER_NO_DEVICE:
    return_value = IPC_ENOENT;
    break;
  }
  cmd.OnTransferComplete(return_value);
  std::free(transfer->buffer);
  transfer->buffer = nullptr;
  delete in_flight->command;
  delete in_flight;
}

void LibusbDevice::TransferEndpoint::CancelTransfers()
{
  // Never shut: completions only wait for this loop to finish.
  call_gate_frame_t frame;
  call_gate_enter(&m_cancel_gate, &frame);
  for (auto& slot : m_in_flight)
  {
    if (const auto* in_flight = static_cast<const InFlight*>(retro_atomic_load_acquire_ptr(&slot)))
      libusb_cancel_transfer(in_flight->transfer);
  }
  call_gate_exit(&m_cancel_gate, &frame);
}

int LibusbDevice::GetNumberOfAltSettings(const u8 interface_number)
{
  return m_config_descriptors[0]->interface[interface_number].num_altsetting;
}

// Runs action on each interface of the configuration, stopping at the first error, which it
// returns; LIBUSB_ERROR_NOT_FOUND for a configuration with no descriptor or no interfaces.
static int DoForEachInterface(libusb_config_descriptor* const* configs, u8 config_count,
                              u8 config_num, int (*action)(const LibusbDevice* device, u8 i),
                              const LibusbDevice* device)
{
  int ret = LIBUSB_ERROR_NOT_FOUND;
  if (config_count <= config_num || !configs[config_num])
    return ret;
  for (u8 i = 0; i < configs[config_num]->bNumInterfaces; ++i)
  {
    ret = action(device, i);
    if (ret < LIBUSB_SUCCESS)
      break;
  }
  return ret;
}

int LibusbDevice::ClaimInterface(const LibusbDevice* device, u8 i)
{
  // On macos detaching would fail without root or entitlement.
  // We assume user is using GCAdapterDriver and therefore don't want to detach anything
#if !defined(__APPLE__)
  const int ret = libusb_detach_kernel_driver(device->m_handle, i);
  if (ret < LIBUSB_SUCCESS && ret != LIBUSB_ERROR_NOT_FOUND && ret != LIBUSB_ERROR_NOT_SUPPORTED)
  {
    ERROR_LOG(IOS_USB, "[%04x:%04x] Failed to detach kernel driver: %s (%d: %s)",
              (unsigned)device->m_vid, (unsigned)device->m_pid,
              LibusbUtils::ErrorWrap(ret).GetStrError(), LibusbUtils::ErrorWrap(ret).m_error,
              LibusbUtils::ErrorWrap(ret).GetName());
    return ret;
  }
#endif
  return libusb_claim_interface(device->m_handle, i);
}

int LibusbDevice::ReleaseInterface(const LibusbDevice* device, u8 i)
{
  return libusb_release_interface(device->m_handle, i);
}

int LibusbDevice::ClaimAllInterfaces(u8 config_num) const
{
  const int ret =
      DoForEachInterface(m_config_descriptors, m_config_count, config_num, ClaimInterface, this);
  if (ret < LIBUSB_SUCCESS)
  {
    ERROR_LOG(IOS_USB, "[%04x:%04x] Failed to claim all interfaces (configuration %u)",
              (unsigned)m_vid, (unsigned)m_pid, (unsigned)config_num);
  }
  return ret;
}

int LibusbDevice::ReleaseAllInterfaces(u8 config_num) const
{
  const int ret =
      DoForEachInterface(m_config_descriptors, m_config_count, config_num, ReleaseInterface, this);
  if (ret < LIBUSB_SUCCESS && ret != LIBUSB_ERROR_NO_DEVICE && ret != LIBUSB_ERROR_NOT_FOUND)
  {
    ERROR_LOG(IOS_USB, "[%04x:%04x] Failed to release all interfaces (configuration %u)",
              (unsigned)m_vid, (unsigned)m_pid, (unsigned)config_num);
  }
  return ret;
}

int LibusbDevice::ReleaseAllInterfacesForCurrentConfig() const
{
  int config_num;
  const int get_config_ret = libusb_get_configuration(m_handle, &config_num);
  if (get_config_ret < LIBUSB_SUCCESS)
    return get_config_ret;
  return ReleaseAllInterfaces(config_num);
}
}  // namespace IOS::HLE::USB
