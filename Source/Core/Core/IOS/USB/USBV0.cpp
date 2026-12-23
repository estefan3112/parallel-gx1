// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/USB/USBV0.h"

#include "Common/CommonTypes.h"
#include "Common/Swap.h"
#include "Core/HW/Memmap.h"
#include "Core/IOS/Device.h"
#include "Core/System.h"

namespace IOS::HLE::USB
{
V0CtrlMessage::V0CtrlMessage(EmulationKernel& ios, const IOCtlVRequest& ioctlv)
    : CtrlMessage(ios, ioctlv, ioctlv.io_vectors[0].address)
{
  auto& system = ios.GetSystem();
  auto& memory = system.GetMemory();
  request_type = mem_read_u8(&memory, ioctlv.in_vectors[0].address);
  request = mem_read_u8(&memory, ioctlv.in_vectors[1].address);
  value = common_swap16(mem_read_u16(&memory, ioctlv.in_vectors[2].address));
  index = common_swap16(mem_read_u16(&memory, ioctlv.in_vectors[3].address));
  length = common_swap16(mem_read_u16(&memory, ioctlv.in_vectors[4].address));
}

V0BulkMessage::V0BulkMessage(EmulationKernel& ios, const IOCtlVRequest& ioctlv, bool long_length)
    : BulkMessage(ios, ioctlv, ioctlv.io_vectors[0].address)
{
  auto& system = ios.GetSystem();
  auto& memory = system.GetMemory();
  endpoint = mem_read_u8(&memory, ioctlv.in_vectors[0].address);
  if (long_length)
    length = mem_read_u32(&memory, ioctlv.in_vectors[1].address);
  else
    length = mem_read_u16(&memory, ioctlv.in_vectors[1].address);
}

V0IntrMessage::V0IntrMessage(EmulationKernel& ios, const IOCtlVRequest& ioctlv)
    : IntrMessage(ios, ioctlv, ioctlv.io_vectors[0].address)
{
  auto& system = ios.GetSystem();
  auto& memory = system.GetMemory();
  endpoint = mem_read_u8(&memory, ioctlv.in_vectors[0].address);
  length = mem_read_u16(&memory, ioctlv.in_vectors[1].address);
}

V0IsoMessage::V0IsoMessage(EmulationKernel& ios, const IOCtlVRequest& ioctlv)
    : IsoMessage(ios, ioctlv, ioctlv.io_vectors[1].address)
{
  auto& system = ios.GetSystem();
  auto& memory = system.GetMemory();
  endpoint = mem_read_u8(&memory, ioctlv.in_vectors[0].address);
  length = mem_read_u16(&memory, ioctlv.in_vectors[1].address);
  num_packets = mem_read_u8(&memory, ioctlv.in_vectors[2].address);
  packet_sizes_addr = ioctlv.io_vectors[0].address;
  for (size_t i = 0; i < num_packets; ++i)
    packet_sizes[i] =
        (mem_read_u16(&memory, static_cast<u32>(packet_sizes_addr + i * sizeof(u16))));
}
}  // namespace IOS::HLE::USB
