// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>

#include "Common/CommonTypes.h"
#include "Core/IOS/IosKernel.h"
#include "Core/IOS/USB/Bluetooth/BTBase.h"

struct pointer_wrap;

namespace IOS::HLE
{
class BluetoothStubDevice final : public BluetoothBaseDevice
{
public:
  using BluetoothBaseDevice::BluetoothBaseDevice;
  IPCReply Open(const OpenRequest& request);
  void DoState(struct pointer_wrap* p);
};
}  // namespace IOS::HLE
