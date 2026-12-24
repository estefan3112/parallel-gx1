// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/USB/USBV5.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <ranges>
#include <retro_miscellaneous.h>

#include "Common/Assert.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/CoreTiming.h"
#include "Core/HW/Memmap.h"
#include "Core/System.h"

namespace IOS::HLE
{
namespace USB
{
V5CtrlMessage::V5CtrlMessage(ios_kernel_t* ios, const IOCtlVRequest& ioctlv)
    : CtrlMessage(ios, ioctlv.base, ios_any_vector(&ioctlv, 1)->address)
{
  auto& system = *ios->system;
  auto& memory = system.GetMemory();
  request_type = mem_read_u8(&memory, ioctlv.in_vectors[0].address + 8);
  request = mem_read_u8(&memory, ioctlv.in_vectors[0].address + 9);
  value = mem_read_u16(&memory, ioctlv.in_vectors[0].address + 10);
  index = mem_read_u16(&memory, ioctlv.in_vectors[0].address + 12);
  length = static_cast<u16>(ios_any_vector(&ioctlv, 1)->size);
}

V5BulkMessage::V5BulkMessage(ios_kernel_t* ios, const IOCtlVRequest& ioctlv)
    : BulkMessage(ios, ioctlv.base, ios_any_vector(&ioctlv, 1)->address)
{
  auto& system = *ios->system;
  auto& memory = system.GetMemory();
  length = ios_any_vector(&ioctlv, 1)->size;
  endpoint = mem_read_u8(&memory, ioctlv.in_vectors[0].address + 18);
}

V5IntrMessage::V5IntrMessage(ios_kernel_t* ios, const IOCtlVRequest& ioctlv)
    : IntrMessage(ios, ioctlv.base, ios_any_vector(&ioctlv, 1)->address)
{
  auto& system = *ios->system;
  auto& memory = system.GetMemory();
  length = ios_any_vector(&ioctlv, 1)->size;
  endpoint = mem_read_u8(&memory, ioctlv.in_vectors[0].address + 14);
}

V5IsoMessage::V5IsoMessage(ios_kernel_t* ios, const IOCtlVRequest& ioctlv)
    : IsoMessage(ios, ioctlv.base, ios_any_vector(&ioctlv, 2)->address)
{
  auto& system = *ios->system;
  auto& memory = system.GetMemory();
  num_packets = mem_read_u8(&memory, ioctlv.in_vectors[0].address + 16);
  endpoint = mem_read_u8(&memory, ioctlv.in_vectors[0].address + 17);
  packet_sizes_addr = ios_any_vector(&ioctlv, 1)->address;
  u32 total_packet_size = 0;
  for (size_t i = 0; i < num_packets; ++i)
  {
    const u32 packet_size =
        mem_read_u16(&memory, static_cast<u32>(packet_sizes_addr + i * sizeof(u16)));
    packet_sizes[i] = static_cast<u16>(packet_size);
    total_packet_size += packet_size;
  }
  length = ios_any_vector(&ioctlv, 2)->size;
  ASSERT_MSG(IOS_USB, length == total_packet_size, "Wrong buffer size (%#x != %#x)", length,
             total_packet_size);
}
}  // namespace USB

namespace
{
#pragma pack(push, 1)
struct DeviceID
{
  u8 reserved;
  u8 index;
  u16 number;
};

struct DeviceEntry
{
  DeviceID id;
  u16 vid;
  u16 pid;
  u16 number;
  u8 interface_number;
  u8 num_altsettings;
};
#pragma pack(pop)
}  // namespace

void USBV5ResourceManager::DoState(pointer_wrap_t* p)
{
  pointer_wrap_do_bool(p, &m_has_pending_changes);
  POINTER_WRAP_DO(p, m_devicechange_hook_address);

  POINTER_WRAP_DO(p, m_usbv5_devices);
  USBHost::DoState(p);
}

USBV5ResourceManager::USBV5Device* USBV5ResourceManager::GetUSBV5Device(u32 in_buffer)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  const u8 index = mem_read_u8(&memory, in_buffer + offsetof(DeviceID, index));
  const u16 number = mem_read_u16(&memory, in_buffer + offsetof(DeviceID, number));

  if (index >= ARRAY_SIZE(m_usbv5_devices))
    return nullptr;

  USBV5Device* usbv5_device = &m_usbv5_devices[index];
  if (!usbv5_device->in_use || usbv5_device->number != number)
    return nullptr;

  return usbv5_device;
}

IPCReply USBV5ResourceManager::GetDeviceChange(const IOCtlRequest& request)
{
  if (request.buffer_out_size != 0x180 || m_devicechange_hook_address)
    return IPCReply(IPC_EINVAL);
  m_devicechange_hook_address = request.base.address;
  // If there are pending changes, the reply is sent immediately (instead of on device
  // insertion/removal).
  if (m_has_pending_changes)
  {
    TriggerDeviceChangeReply();
    m_has_pending_changes = false;
  }
  return IPCReply::None();
}

IPCReply USBV5ResourceManager::SetAlternateSetting(USBV5Device& device, const IOCtlRequest& request)
{
  const auto host_device = GetDeviceById(device.host_id);
  if (!host_device->AttachAndChangeInterface(device.interface_number))
    return IPCReply(-1);

  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  const u8 alt_setting = mem_read_u8(&memory, request.buffer_in + 2 * sizeof(s32));

  const bool success = host_device->SetAltSetting(alt_setting) == 0;
  return IPCReply(success ? IPC_SUCCESS : IPC_EINVAL);
}

IPCReply USBV5ResourceManager::Shutdown(const IOCtlRequest& request)
{
  if (request.buffer_in != 0 || request.buffer_in_size != 0 || request.buffer_out != 0 ||
      request.buffer_out_size != 0)
  {
    return IPCReply(IPC_EINVAL);
  }
  if (m_devicechange_hook_address)
  {
    ios_kernel_reply_at(kernel, m_devicechange_hook_address, IPC_SUCCESS, CT_FROM_CPU);
    m_devicechange_hook_address = 0;
  }
  return IPCReply(IPC_SUCCESS);
}

IPCReply USBV5ResourceManager::SuspendResume(USBV5Device& device, const IOCtlRequest& request)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  const auto host_device = GetDeviceById(device.host_id);
  const s32 resumed = mem_read_u32(&memory, request.buffer_in + 8);

  // Note: this is unimplemented because there's no easy way to do this in a
  // platform-independant way (libusb does not support power management).
  INFO_LOG(IOS_USB, "[%04x:%04x %u] Received %s command", (unsigned)host_device->GetVid(),
           (unsigned)host_device->GetPid(), (unsigned)device.interface_number,
           resumed == 0 ? "suspend" : "resume");
  return IPCReply(IPC_SUCCESS);
}

USBV5ResourceManager::USBV5Device* USBV5ResourceManager::GetIOCtlDevice(const IOCtlRequest& request)
{
  if (request.buffer_in == 0 || request.buffer_in_size != 0x20)
    return nullptr;
  return GetUSBV5Device(request.buffer_in);
}

IPCReply USBV5ResourceManager::GetUSBVersion(const IOCtlRequest& request) const
{
  static constexpr u32 VERSION = 0x50001;

  if (request.buffer_in != 0 || request.buffer_in_size != 0 || request.buffer_out == 0 ||
      request.buffer_out_size != 0x20)
  {
    return IPCReply(IPC_EINVAL);
  }

  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  mem_write_u32(&memory, VERSION, request.buffer_out);
  return IPCReply(IPC_SUCCESS);
}

void USBV5ResourceManager::OnDeviceChange(const ChangeEvent event, USB::Device* device)
{
  const u64 host_device_id = device->GetId();
  if (event == ChangeEvent::Inserted)
  {
    USB::InterfaceDescriptor interfaces[USB::MAX_INTERFACES];
    const size_t interface_count = device->GetInterfaces(0, interfaces, USB::MAX_INTERFACES);
    for (size_t n = 0; n < interface_count; n++)
    {
      const USB::InterfaceDescriptor& interface = interfaces[n];
      if (interface.bAlternateSetting != 0)
        continue;

      /* the free slot nearest the end */
      USBV5Device* it = nullptr;
      for (size_t i = ARRAY_SIZE(m_usbv5_devices); i-- > 0;)
      {
        if (!m_usbv5_devices[i].in_use)
        {
          it = &m_usbv5_devices[i];
          break;
        }
      }
      if (!it)
        return;

      it->in_use = true;
      it->interface_number = interface.bInterfaceNumber;
      it->number = m_current_device_number;
      it->host_id = host_device_id;
    }
  }
  else if (event == ChangeEvent::Removed)
  {
    for (USBV5Device& entry : m_usbv5_devices)
    {
      if (entry.host_id == host_device_id)
        entry.in_use = false;
    }
  }
}

void USBV5ResourceManager::OnDeviceChangeEnd()
{
  TriggerDeviceChangeReply();
  ++m_current_device_number;
}

// Emulation thread only, like the rest of the host state.
void USBV5ResourceManager::TriggerDeviceChangeReply()
{
  if (!m_devicechange_hook_address)
  {
    m_has_pending_changes = true;
    return;
  }

  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  const IOCtlRequest hook = ios_ioctl_request_at(kernel->memory, m_devicechange_hook_address);
  u8 num_devices = 0;
  for (size_t index = ARRAY_SIZE(m_usbv5_devices); index-- > 0;)
  {
    const USBV5Device& usbv5_device = m_usbv5_devices[index];
    if (!usbv5_device.in_use)
      continue;

    const auto device = GetDeviceById(usbv5_device.host_id);
    if (!device)
      continue;

    DeviceEntry entry;
    if (HasInterfaceNumberInIDs())
    {
      entry.id.reserved = usbv5_device.interface_number;
    }
    else
    {
      // The actual value is static_cast<u8>(hook_internal_ipc_request >> 8).
      // Since we don't actually emulate the IOS kernel and internal IPC,
      // just pretend the value is 0xe7 (most common value according to hwtests).
      entry.id.reserved = 0xe7;
    }
    entry.id.index = static_cast<u8>(index);
    entry.id.number = common_swap16(usbv5_device.number);
    entry.vid = common_swap16(device->GetVid());
    entry.pid = common_swap16(device->GetPid());
    entry.number = common_swap16(usbv5_device.number);
    entry.interface_number = usbv5_device.interface_number;
    entry.num_altsettings = device->GetNumberOfAltSettings(entry.interface_number);

    mem_copy_to_emu(&memory, hook.buffer_out + sizeof(entry) * num_devices, &entry, sizeof(entry));
    ++num_devices;
  }

  ios_kernel_reply_in(kernel, &hook.base, num_devices, 0, CT_FROM_ANY);
  m_devicechange_hook_address = 0;
  INFO_LOG(IOS_USB, "%u USBv5 device(s), including interfaces", (unsigned)num_devices);
}
}  // namespace IOS::HLE
