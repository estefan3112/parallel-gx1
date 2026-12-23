// Copyright 2015 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Core/HW/SI/SI_Device.h"

struct pointer_wrap;
struct KeyboardStatus;

namespace SerialInterface
{
class CSIDevice_Keyboard final : public ISIDevice
{
public:
  // Constructor
  CSIDevice_Keyboard(Core::System& system, si_device_kind_t device, int device_number);

  // Run the SI Buffer
  int RunBuffer(u8* buffer, int request_length);

  DataResponse GetData(u32& hi, u32& low);

  KeyboardStatus GetKeyboardStatus() const;

  // Send a command directly
  void SendCommand(u32 command, u8 poll);

  // Savestate support
  void DoState(struct pointer_wrap* p);

private:
  // Writes the three held key codes, zero for none.
  void MapKeys(const KeyboardStatus& key_status, u8* key) const;

  // Internal counter synchronizing GC and keyboard
  u8 m_counter = 0;
};
}  // namespace SerialInterface
