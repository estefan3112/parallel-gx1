// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"
#include "Core/IOS/Device.h"
#include "Core/IOS/IOS.h"

struct pointer_wrap;
typedef struct sysconf_file sysconf_t;

namespace IOS::HLE
{
void BackUpBTInfoSection(const sysconf_t* conf);
void RestoreBTInfoSection(sysconf_t* conf);

class BluetoothBaseDevice : public EmulationDevice
{
public:
  using EmulationDevice::EmulationDevice;
  virtual void TriggerSyncButtonPressedEvent() {}

  // the most an ACL packet holds, which the emulated device's queue keeps whole
  static constexpr int ACL_PKT_SIZE = 339;

protected:
  static constexpr int ACL_PKT_NUM = 10;
  static constexpr int SCO_PKT_SIZE = 64;
  static constexpr int SCO_PKT_NUM = 0;

  enum USBEndpoint
  {
    HCI_CTRL = 0x00,
    HCI_EVENT = 0x81,
    ACL_DATA_IN = 0x82,
    ACL_DATA_OUT = 0x02
  };
};
}  // namespace IOS::HLE
