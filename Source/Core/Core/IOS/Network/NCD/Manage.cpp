// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/Network/NCD/Manage.h"

#include <string>

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/Network.h"

#include "Core/HW/Memmap.h"
#include "Core/IOS/Network/MACUtils.h"
#include "Core/System.h"

namespace IOS::HLE
{
NetNCDManageDevice::NetNCDManageDevice(ios_kernel_t* ios, const char* device_name)
    : Device(ios, device_name)
{
  config.ReadConfig(ios->nand);
}

void NetNCDManageDevice::DoState(pointer_wrap_t* p)
{
  Device::DoState(p);
  POINTER_WRAP_DO(p, m_ipc_fd);
}

IPCReply NetNCDManageDevice::IOCtlV(const IOCtlVRequest& request)
{
  s32 return_value = IPC_SUCCESS;
  u32 common_result = 0;
  u32 common_vector = 0;

  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  switch (request.request)
  {
  case IOCTLV_NCD_LOCKWIRELESSDRIVER:
    if (!ios_ioctlv_has(&request, 0, 1))
      return IPCReply(IPC_EINVAL);

    if (request.io_vectors[0].size < 2 * sizeof(u32))
      return IPCReply(IPC_EINVAL);

    if (m_ipc_fd != 0)
    {
      // It is an error to lock the driver again when it is already locked.
      common_result = IPC_EINVAL;
    }
    else
    {
      // NCD writes the internal address of the request's file descriptor.
      // We will just write the value of the file descriptor.
      // The value will be positive so this will work fine.
      m_ipc_fd = request.base.fd;
      mem_write_u32(&memory, request.base.fd, request.io_vectors[0].address + 4);
    }
    break;

  case IOCTLV_NCD_UNLOCKWIRELESSDRIVER:
  {
    if (!ios_ioctlv_has(&request, 1, 1))
      return IPCReply(IPC_EINVAL);

    if (request.in_vectors[0].size < sizeof(u32))
      return IPCReply(IPC_EINVAL);

    if (request.io_vectors[0].size < sizeof(u32))
      return IPCReply(IPC_EINVAL);

    const u32 request_handle = mem_read_u32(&memory, request.in_vectors[0].address);
    if (m_ipc_fd == request_handle)
    {
      m_ipc_fd = 0;
      common_result = 0;
    }
    else
    {
      common_result = -3;
    }

    break;
  }

  case IOCTLV_NCD_GETCONFIG:
    INFO_LOG(IOS_NET, "NET_NCD_MANAGE: IOCTLV_NCD_GETCONFIG");
    config.WriteToMem(memory, ios_io_vector(&request, 0)->address);
    common_vector = 1;
    break;

  case IOCTLV_NCD_SETCONFIG:
    INFO_LOG(IOS_NET, "NET_NCD_MANAGE: IOCTLV_NCD_SETCONFIG");
    config.ReadFromMem(memory, ios_in_vector(&request, 0)->address);
    break;

  case IOCTLV_NCD_READCONFIG:
    INFO_LOG(IOS_NET, "NET_NCD_MANAGE: IOCTLV_NCD_READCONFIG");
    config.ReadConfig(kernel->nand);
    config.WriteToMem(memory, ios_io_vector(&request, 0)->address);
    break;

  case IOCTLV_NCD_WRITECONFIG:
    INFO_LOG(IOS_NET, "NET_NCD_MANAGE: IOCTLV_NCD_WRITECONFIG");
    config.ReadFromMem(memory, ios_in_vector(&request, 0)->address);
    config.WriteConfig(kernel->nand);
    break;

  case IOCTLV_NCD_GETLINKSTATUS:
    INFO_LOG(IOS_NET, "NET_NCD_MANAGE: IOCTLV_NCD_GETLINKSTATUS");
    // Always connected
    mem_write_u32(&memory, Net::ConnectionSettings::LINK_WIRED,
                  ios_io_vector(&request, 0)->address + 4);
    break;

  case IOCTLV_NCD_GETWIRELESSMACADDRESS:
  {
    INFO_LOG(IOS_NET, "NET_NCD_MANAGE: IOCTLV_NCD_GETWIRELESSMACADDRESS");

    const common_mac_address_t address = IOS::Net::GetMACAddress();
    mem_copy_to_emu(&memory, ios_io_vector(&request, 1)->address, address.bytes,
                    sizeof(address.bytes));
    break;
  }

  default:
    INFO_LOG(IOS_NET, "NET_NCD_MANAGE IOCtlV: %#x", request.request);
    break;
  }

  mem_write_u32(&memory, common_result, ios_io_vector(&request, common_vector)->address);
  if (common_vector == 1)
  {
    mem_write_u32(&memory, common_result, ios_io_vector(&request, common_vector)->address + 4);
  }
  return IPCReply(return_value);
}
}  // namespace IOS::HLE
