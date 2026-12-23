// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>

#include <retro_atomic.h>
#include "Common/CommonTypes.h"
#include "Core/IOS/Device.h"
#include "Core/IOS/IOS.h"
#include "Core/IOS/USB/Common.h"
#include "Core/IOS/USB/USBScanner.h"

struct pointer_wrap;

namespace IOS::HLE
{
// Common base class for USB host devices (such as /dev/usb/oh0 and /dev/usb/ven).
class USBHost : public EmulationDevice
{
public:
  USBHost(EmulationKernel& ios, const char* device_name);
  ~USBHost() override;

  IPCReply Open(const OpenRequest& request) override;

  void DoState(struct pointer_wrap* p) override;

  void OnDevicesChanged(const USBDeviceList* new_devices);

protected:
  enum class ChangeEvent
  {
    Inserted,
    Removed,
  };
  // Borrowed from m_devices: valid until the device list next changes
  USB::Device* GetDeviceById(u64 device_id) const;
  virtual void OnDeviceChange(ChangeEvent event, USB::Device* changed_device);
  virtual void OnDeviceChangeEnd();
  virtual bool ShouldAddDevice(const USB::Device& device) const;

  // The reply to a transfer submitted to device, from what submitting it returned
  IPCReply TransferReply(const USB::Device& device, u32 request, s32 ret) const;

  // Emulation thread only. Device lists from the scan thread wait in m_pending_devices until
  // Update takes them, so this and everything derived from it in the subclasses stay on one
  // thread.
  USBDeviceList m_devices{};

private:
  void Update() override;
  void OnDevicesChangedInternal(const USBDeviceList* new_devices);
  void UpdateFromScanner();

  bool m_has_initialised = false;
  retro_atomic_ptr_t m_pending_devices{};  // USBDeviceList*
};
}  // namespace IOS::HLE
