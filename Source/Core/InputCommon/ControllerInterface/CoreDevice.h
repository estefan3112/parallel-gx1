// Copyright 2013 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"
#include "InputCommon/ControllerInterface/CoreDeviceC.h"

namespace ciface
{
inline quiesce_t* InputQuiesce()
{
  return ciface_input_quiesce();
}

// Marks the calling thread as reading input for its lifetime. Nests.
class InputReadScope final
{
public:
  InputReadScope() { quiesce_enter(ciface_input_quiesce()); }
  ~InputReadScope() { quiesce_exit(ciface_input_quiesce()); }
  InputReadScope(const InputReadScope&) = delete;
  InputReadScope& operator=(const InputReadScope&) = delete;
};

constexpr ControlState BATTERY_INPUT_MAX_VALUE = CIFACE_BATTERY_INPUT_MAX_VALUE;
}  // namespace ciface
