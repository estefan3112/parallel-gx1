// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/USB/Bluetooth/BTStub.h"

#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Core/Core.h"

namespace IOS::HLE
{
IPCReply BluetoothStubDevice::Open(const OpenRequest& request)
{
  PanicAlert("Bluetooth passthrough mode is enabled, but Dolphin was built without libusb."
             " Passthrough mode cannot be used.");
  return IPCReply(IPC_ENOENT);
}

void BluetoothStubDevice::DoState(pointer_wrap_t* p)
{
  Core::DisplayMessage("The current IPC_HLE_Device_usb is a stub. Aborting load.");
  p->mode = POINTER_WRAP_VERIFY;
}
}  // namespace IOS::HLE
