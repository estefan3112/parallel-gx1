// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/USB/OH0/OH0Device.h"

#include <cstdlib>

#include "Common/PointerWrap.h"
#include "Common/StringUtil.h"
#include "Core/IOS/IosKernel.h"
#include "Core/IOS/USB/OH0/OH0.h"

namespace IOS::HLE
{
// From "/dev/usb/oh0/<vid>/<pid>", its five non-empty '/'-separated parts; left alone otherwise
static void GetVidPidFromDevicePath(const char* device_path, u16& vid, u16& pid)
{
  const char* parts[5];
  u32 count = 0;
  const char* c = device_path;
  while (*c)
  {
    if (*c == '/')
    {
      c++;
      continue;
    }
    if (count == 5)
      return;
    parts[count++] = c;
    while (*c && *c != '/')
      c++;
  }

  if (count != 5)
    return;

  vid = static_cast<u16>(strtoul(parts[3], nullptr, 16));
  pid = static_cast<u16>(strtoul(parts[4], nullptr, 16));
}

OH0Device::OH0Device(ios_kernel_t* ios, const char* path) : Device(ios, path, IOS_DEVICE_OH0)
{
  if (*path)
    GetVidPidFromDevicePath(path, m_vid, m_pid);
}

void OH0Device::DoState(pointer_wrap_t* p)
{
  m_oh0 = static_cast<OH0*>(ios_kernel_find_device(kernel, "/dev/usb/oh0"));
  Device::DoState(p);
  POINTER_WRAP_DO(p, m_vid);
  POINTER_WRAP_DO(p, m_pid);
  POINTER_WRAP_DO(p, m_device_id);
}

IPCReply OH0Device::Open(const OpenRequest& request)
{
  if (m_vid == 0 && m_pid == 0)
    return IPCReply(IPC_ENOENT);

  m_oh0 = static_cast<OH0*>(ios_kernel_find_device(kernel, "/dev/usb/oh0"));

  return IPCReply(m_oh0->DeviceOpen(m_vid, m_pid, &m_device_id));
}

IPCReply OH0Device::Close(u32 fd)
{
  m_oh0->DeviceClose(m_device_id);
  return Device::Close(fd);
}

IPCReply OH0Device::IOCtl(const IOCtlRequest& request)
{
  return m_oh0->DeviceIOCtl(m_device_id, request);
}

IPCReply OH0Device::IOCtlV(const IOCtlVRequest& request)
{
  return m_oh0->DeviceIOCtlV(m_device_id, request);
}
}  // namespace IOS::HLE

ios_device_t* ios_oh0_device_new(ios_kernel_t* ios, const char* path)
{
  return IOS::HLE::MakeDevice(new IOS::HLE::OH0Device(ios, path ? path : ""));
}
