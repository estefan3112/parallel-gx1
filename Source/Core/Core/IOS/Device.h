// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"
#include "Core/IOS/IosKernel.h"
#include "Core/IOS/ReturnCodes.h"

// What the devices that are C++ still have of IosKernel.h

namespace IOS::HLE
{
using ReturnCode = ios_return_code_t;

using Request = ios_request_t;
using OpenRequest = ios_open_request_t;
using ReadWriteRequest = ios_transfer_request_t;
using SeekRequest = ios_seek_request_t;
using IOCtlRequest = ios_ioctl_request_t;
using IOCtlVRequest = ios_ioctlv_request_t;

struct IPCReply : ios_reply_t
{
  IPCReply(ios_reply_t reply) : ios_reply_t(reply) {}
  // In an average time, when it is not known
  explicit IPCReply(s32 value) : ios_reply_t(ios_reply(value)) {}
  explicit IPCReply(s32 value, u64 ticks) : ios_reply_t(ios_reply_after(value, ticks)) {}
  // The device replies later, with ios_kernel_reply
  static IPCReply None() { return ios_reply_none(); }
};

// Those derived from it have the functions they need in place of these. None of them is virtual:
// MakeDevice has the kernel call the ones of the class it is given.
class Device : public ios_device_t
{
public:
  Device(ios_kernel_t* ios, const char* device_name, u32 device_type = IOS_DEVICE_STATIC)
  {
    ios_device_init(this, nullptr, ios, device_name, device_type);
  }
  Device(const Device&) = delete;
  Device& operator=(const Device&) = delete;

  void DoState(pointer_wrap_t* p) { ios_device_do_state(this, p); }
  IPCReply Open(const OpenRequest&) { return ios_device_open(this); }
  IPCReply Close(u32) { return ios_device_close(this); }
  IPCReply Read(const ReadWriteRequest&) { return ios_device_unsupported(this, IPC_CMD_READ); }
  IPCReply Write(const ReadWriteRequest&) { return ios_device_unsupported(this, IPC_CMD_WRITE); }
  IPCReply Seek(const SeekRequest&) { return ios_device_unsupported(this, IPC_CMD_SEEK); }
  IPCReply IOCtl(const IOCtlRequest&) { return ios_device_unsupported(this, IPC_CMD_IOCTL); }
  IPCReply IOCtlV(const IOCtlVRequest&) { return ios_device_unsupported(this, IPC_CMD_IOCTLV); }
  void Update() {}
  static constexpr bool ALWAYS_UPDATE = false;

  core_system_t& GetSystem() const { return *kernel->system; }
};

template <class T> struct DeviceOps
{
  static T* From(ios_device_t* device) { return static_cast<T*>(device); }

  static constexpr ios_device_ops_t OPS = {
      [](ios_device_t* device) { delete From(device); },
      [](ios_device_t* device, struct pointer_wrap* p) { From(device)->DoState(p); },
      [](ios_device_t* device, const ios_open_request_t* request) -> ios_reply_t {
        return From(device)->Open(*request);
      },
      [](ios_device_t* device, u32 fd) -> ios_reply_t { return From(device)->Close(fd); },
      [](ios_device_t* device, const ios_transfer_request_t* request) -> ios_reply_t {
        return From(device)->Read(*request);
      },
      [](ios_device_t* device, const ios_transfer_request_t* request) -> ios_reply_t {
        return From(device)->Write(*request);
      },
      [](ios_device_t* device, const ios_seek_request_t* request) -> ios_reply_t {
        return From(device)->Seek(*request);
      },
      [](ios_device_t* device, const ios_ioctl_request_t* request) -> ios_reply_t {
        return From(device)->IOCtl(*request);
      },
      [](ios_device_t* device, const ios_ioctlv_request_t* request) -> ios_reply_t {
        return From(device)->IOCtlV(*request);
      },
      [](ios_device_t* device) { From(device)->Update(); },
      T::ALWAYS_UPDATE,
  };
};

// For the kernel, which takes it: device is of the class it was made as
template <class T> T* MakeDevice(T* device)
{
  device->ops = &DeviceOps<T>::OPS;
  return device;
}
}  // namespace IOS::HLE
