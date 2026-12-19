// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>

#include "Common/Matrix.h"
#include "InputCommon/ControllerEmu/StickGate.h"

namespace ControllerEmu
{
class Force : public ReshapableInput
{
  // the base branches to its reshaping calls, private ones included
  friend class ReshapableInput;

public:
  using StateData = common_vec3_t;

  explicit Force(const char* name);

  ReshapeData GetReshapableState(bool adjusted) const;
  ControlState GetGateRadiusAtAngle(double ang) const;

  ControlState GetDefaultInputRadiusAtAngle(double angle) const;

  StateData GetState(bool adjusted = true) const;

  // Velocities returned in m/s.
  ControlState GetSpeed() const;
  ControlState GetReturnSpeed() const;

  // Return twist angle in radians.
  ControlState GetTwistAngle() const;

  // Return swing distance in meters.
  ControlState GetMaxDistance() const;

private:
  SettingValue<double> m_distance_setting;
  SettingValue<double> m_speed_setting;
  SettingValue<double> m_return_speed_setting;
  SettingValue<double> m_angle_setting;
};

class Shake : public ControlGroup
{
public:
  using StateData = common_vec3_t;

  explicit Shake(const char* name, ControlState default_intensity_scale = 1);

  StateData GetState(bool adjusted = true) const;

  ControlState GetDeadzone() const;

  // Return total travel distance in meters.
  ControlState GetIntensity() const;

  // Return frequency in Hz.
  ControlState GetFrequency() const;

private:
  SettingValue<double> m_deadzone_setting;
  SettingValue<double> m_intensity_setting;
  SettingValue<double> m_frequency_setting;
};

}  // namespace ControllerEmu
