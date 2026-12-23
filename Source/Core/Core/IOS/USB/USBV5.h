// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>

#include "Common/CommonTypes.h"
#include "Core/IOS/Device.h"
#include "Core/IOS/IOS.h"
#include "Core/IOS/USB/Common.h"
#include "Core/IOS/USB/Host.h"

struct pointer_wrap;

// Used by late USB interfaces for /dev/usb/ven and /dev/usb/hid (since IOS57 which
// reorganised the USB modules in IOS).

namespace IOS::HLE
{
struct IOCtlRequest;

namespace USB
{
enum V5Requests
{
  IOCTL_USBV5_GETVERSION = 0,
  IOCTL_USBV5_GETDEVICECHANGE = 1,
  IOCTL_USBV5_SHUTDOWN = 2,
  IOCTL_USBV5_GETDEVPARAMS = 3,
  IOCTL_USBV5_ATTACHFINISH = 6,
  IOCTL_USBV5_SETALTERNATE = 7,
  IOCTL_USBV5_SUSPEND_RESUME = 16,
  IOCTL_USBV5_CANCELENDPOINT = 17,
  IOCTLV_USBV5_CTRLMSG = 18,
  IOCTLV_USBV5_INTRMSG = 19,
  IOCTLV_USBV5_ISOMSG = 20,
  IOCTLV_USBV5_BULKMSG = 21
};

struct V5CtrlMessage final : CtrlMessage
{
  V5CtrlMessage(EmulationKernel& ios, const IOCtlVRequest& ioctlv);
};

struct V5BulkMessage final : BulkMessage
{
  V5BulkMessage(EmulationKernel& ios, const IOCtlVRequest& ioctlv);
};

struct V5IntrMessage final : IntrMessage
{
  V5IntrMessage(EmulationKernel& ios, const IOCtlVRequest& ioctlv);
};

struct V5IsoMessage final : IsoMessage
{
  V5IsoMessage(EmulationKernel& ios, const IOCtlVRequest& cmd_buffer);
};
}  // namespace USB

class USBV5ResourceManager : public USBHost
{
public:
  using USBHost::USBHost;

  IPCReply IOCtl(const IOCtlRequest& request) override = 0;
  IPCReply IOCtlV(const IOCtlVRequest& request) override = 0;

  void DoState(struct pointer_wrap* p) override;

protected:
  struct USBV5Device;
  USBV5Device* GetUSBV5Device(u32 in_buffer);

  IPCReply GetDeviceChange(const IOCtlRequest& request);
  IPCReply SetAlternateSetting(USBV5Device& device, const IOCtlRequest& request);
  IPCReply Shutdown(const IOCtlRequest& request);
  IPCReply SuspendResume(USBV5Device& device, const IOCtlRequest& request);

  // The device a device ioctl names; nullptr when the request is malformed or names none
  USBV5Device* GetIOCtlDevice(const IOCtlRequest& request);
  IPCReply GetUSBVersion(const IOCtlRequest& request) const;

  void OnDeviceChange(ChangeEvent event, USB::Device* device) override;
  void OnDeviceChangeEnd() override;
  void TriggerDeviceChangeReply();
  virtual bool HasInterfaceNumberInIDs() const = 0;

  bool m_has_pending_changes = true;
  // The pending device change request's address, 0 for none
  u32 m_devicechange_hook_address = 0;

  // Each interface of a USB device is internally considered as a unique device.
  // USBv5 resource managers can handle up to 32 devices/interfaces.
  struct USBV5Device
  {
    bool in_use = false;
    u8 interface_number = 0;
    u16 number = 0;
    u64 host_id = 0;
  };
  USBV5Device m_usbv5_devices[32]{};
  u16 m_current_device_number = 0x21;
};
}  // namespace IOS::HLE
