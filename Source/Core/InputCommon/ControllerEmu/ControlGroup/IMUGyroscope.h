// Copyright 2019 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>

#include "Common/MathUtil.h"
#include "Common/Matrix.h"
#include "InputCommon/ControllerEmu/ControlGroup/ControlGroup.h"
#include "InputCommon/ControllerEmu/Setting/NumericSetting.h"

namespace ControllerEmu
{
class IMUGyroscope : public ControlGroup
{
public:
  using StateData = common_vec3_t;

  IMUGyroscope(const char* name, const char* ui_name);

  StateData GetRawState() const;
  // Also updates the state by default
  // Returns false, leaving state as it was, when no input is bound.
  bool GetState(StateData* state, bool update = true);

  // Value is in rad/s.
  ControlState GetDeadzone() const;

private:

  bool AreInputsBound() const;
  bool CanCalibrate() const;
  void RestartCalibration();
  void UpdateCalibration(const StateData&);

  SettingValue<double> m_deadzone_setting;
  SettingValue<double> m_calibration_period_setting;

  StateData m_calibration = {};
  // The mean of the m_running_calibration_count states pushed since the last restart
  StateData m_running_calibration = {};
  size_t m_running_calibration_count = 0;
  TimePoint m_calibration_period_start = Clock::now();
};
}  // namespace ControllerEmu
