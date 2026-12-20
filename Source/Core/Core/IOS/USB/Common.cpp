// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/USB/Common.h"

#include <algorithm>

#include <cstdio>
#include <cstring>

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/StringUtil.h"
#include "Common/Swap.h"
#include "Core/HW/Memmap.h"
#include "Core/System.h"

namespace IOS::HLE::USB
{
size_t CopyDescriptors(void* out, size_t max, const void* src, size_t count, size_t size)
{
  if (count > max)
    count = max;
  if (count)
    std::memcpy(out, src, count * size);
  return count;
}

EmulationKernel& TransferCommand::GetEmulationKernel() const
{
  return m_ios;
}

u8* TransferCommand::MakeBuffer(const size_t size) const
{
  ASSERT_MSG(IOS_USB, data_address != 0, "Invalid data_address");
  u8* const buffer = static_cast<u8*>(std::malloc(size ? size : 1));
  auto& system = m_ios.GetSystem();
  auto& memory = system.GetMemory();
  mem_copy_from_emu(&memory, buffer, data_address, size);
  return buffer;
}

void TransferCommand::FillBuffer(const u8* src, const size_t size) const
{
  ASSERT_MSG(IOS_USB, size == 0 || data_address != 0, "Invalid data_address");
  auto& system = m_ios.GetSystem();
  auto& memory = system.GetMemory();
  mem_copy_to_emu(&memory, data_address, src, size);
}

void TransferCommand::OnTransferComplete(s32 return_value) const
{
  m_ios.EnqueueIPCReply(ios_request, return_value, 0, CT_FROM_NON_CPU);
}

void TransferCommand::ScheduleTransferCompletion(s32 return_value, u32 expected_time_us) const
{
  auto ticks = st_ticks_per_second(&m_ios.GetSystem().GetSystemTimers());
  s64 cycles_in_future = static_cast<s64>((static_cast<u64>(ticks) * expected_time_us) / 1'000'000);
  m_ios.EnqueueIPCReply(ios_request, return_value, cycles_in_future, CT_FROM_ANY);
}

void IsoMessage::SetPacketReturnValue(const size_t packet_num, const u16 return_value) const
{
  auto& system = m_ios.GetSystem();
  auto& memory = system.GetMemory();
  SetPacketReturnValue(packet_num, return_value, memory);
}

inline void IsoMessage::SetPacketReturnValue(const size_t packet_num, const u16 return_value,
                                             memory_manager_t& memory) const
{
  mem_write_u16(&memory, return_value,
                static_cast<u32>(packet_sizes_addr + packet_num * sizeof(u16)));
}

u16 IsoMessage::SetPacketsReturnValueFromSize(u16 data_size) const
{
  auto& system = m_ios.GetSystem();
  auto& memory = system.GetMemory();
  for (std::size_t i = 0; i < num_packets; i++)
  {
    const u16 packet_size = std::min(data_size, packet_sizes[i]);
    SetPacketReturnValue(i, packet_size, memory);
    data_size -= packet_size;
  }
  return data_size;
}

Device::~Device() = default;

void Device::AddRef()
{
  retro_atomic_fetch_add_int(&m_refs, 1);
}

void Device::Release()
{
  if (retro_atomic_fetch_sub_int(&m_refs, 1) == 1)
    delete this;
}

u64 Device::GetId() const
{
  return m_id;
}

u16 Device::GetVid() const
{
  return GetDeviceDescriptor().idVendor;
}

u16 Device::GetPid() const
{
  return GetDeviceDescriptor().idProduct;
}

bool Device::HasClass(const u8 device_class) const
{
  if (GetDeviceDescriptor().bDeviceClass == device_class)
    return true;
  InterfaceDescriptor interfaces[MAX_INTERFACES];
  const size_t count = GetInterfaces(0, interfaces, MAX_INTERFACES);
  for (size_t i = 0; i < count; i++)
  {
    if (interfaces[i].bInterfaceClass == device_class)
      return true;
  }
  return false;
}

void DeviceDescriptor::Swap()
{
  bcdUSB = Common::swap16(bcdUSB);
  idVendor = Common::swap16(idVendor);
  idProduct = Common::swap16(idProduct);
  bcdDevice = Common::swap16(bcdDevice);
}

void ConfigDescriptor::Swap()
{
  wTotalLength = Common::swap16(wTotalLength);
}

void InterfaceDescriptor::Swap()
{
}

void EndpointDescriptor::Swap()
{
  wMaxPacketSize = Common::swap16(wMaxPacketSize);
}

std::string Device::GetErrorName(const int error_code) const
{
  char text[64];
  snprintf(text, sizeof(text), "unknown error %d", error_code);
  return text;
}
}  // namespace IOS::HLE::USB
