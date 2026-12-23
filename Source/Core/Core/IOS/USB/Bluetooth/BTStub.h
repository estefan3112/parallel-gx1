// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>

#include "Common/CommonTypes.h"
#include "Core/IOS/IOS.h"
#include "Core/IOS/USB/Bluetooth/BTBase.h"

struct pointer_wrap;

namespace IOS::HLE
{
class BluetoothStubDevice final : public BluetoothBaseDevice
{
public:
  using BluetoothBaseDevice::BluetoothBaseDevice;
  IPCReply Open(const OpenRequest& request) override;
  void DoState(struct pointer_wrap* p) override;
};
}  // namespace IOS::HLE
