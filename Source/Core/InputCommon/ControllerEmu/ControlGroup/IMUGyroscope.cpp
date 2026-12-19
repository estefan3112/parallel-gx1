// Copyright 2019 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "InputCommon/ControllerEmu/ControlGroup/IMUGyroscope.h"

#include <algorithm>

#include "Common/Common.h"
#include "Common/MathUtil.h"

#include "InputCommon/ControlReference/ControlReference.h"
#include "InputCommon/ControllerEmu/Control/Control.h"

namespace ControllerEmu
{
// Maximum period for calculating an average stable value.
// Just to prevent failures due to timer overflow.
static constexpr DT MAXIMUM_CALIBRATION_DURATION = DTFromSeconds(60 * 60);

// If calibration updates do not happen at this rate, restart calibration period.
// This prevents calibration across periods of no regular updates. (e.g. between game sessions)
// This is made slightly lower than the UI update frequency of 30.
static constexpr auto WORST_ACCEPTABLE_CALIBRATION_UPDATE_FREQUENCY = 25;

IMUGyroscope::IMUGyroscope(const char* name_, const char* ui_name_)
    : ControlGroup(name_, ui_name_, GroupType::IMUGyroscope)
{
  AddInput(Translatability::Translate, _trans("Pitch Up"));
  AddInput(Translatability::Translate, _trans("Pitch Down"));
  AddInput(Translatability::Translate, _trans("Roll Left"));
  AddInput(Translatability::Translate, _trans("Roll Right"));
  AddInput(Translatability::Translate, _trans("Yaw Left"));
  AddInput(Translatability::Translate, _trans("Yaw Right"));

  AddSetting(&m_deadzone_setting,
             {_trans("Dead Zone"),
              // i18n: "°/s" is the symbol for degrees (angular measurement) divided by seconds.
              _trans("°/s"),
              // i18n: Refers to the dead-zone setting of gyroscope input.
              _trans("Angular velocity to ignore and remap.")},
             2, 0, 180);

  AddSetting(&m_calibration_period_setting,
             {_trans("Calibration Period"),
              // i18n: "s" is the symbol for seconds.
              _trans("s"),
              // i18n: Refers to the "Calibration" setting of gyroscope input.
              _trans("Time period of stable input to trigger calibration. (zero to disable)")},
             3, 0, 30);
}

// x into the running mean of *count values
static void PushRunningMean(common_vec3_t* mean, size_t* count, common_vec3_t x)
{
  ++*count;
  *mean = common_vec3_add(*mean, common_vec3_div(common_vec3_sub(x, *mean), float(*count)));
}

void IMUGyroscope::RestartCalibration()
{
  m_calibration_period_start = Clock::now();
  m_running_calibration = {};
  m_running_calibration_count = 0;
}

void IMUGyroscope::UpdateCalibration(const StateData& state)
{
  const auto now = Clock::now();
  const auto calibration_period = m_calibration_period_setting.GetValue();

  // If calibration time is zero. User is choosing to not calibrate.
  if (!calibration_period)
  {
    // Set calibration to zero.
    m_calibration = {};
    RestartCalibration();
    return;
  }

  // If there is no running calibration a new gyro was just mapped or calibration was just enabled,
  // apply the current state as calibration, it's often better than zeros.
  if (!m_running_calibration_count)
  {
    m_calibration = state;
  }
  else
  {
    const auto calibration_freq =
        m_running_calibration_count / DTToSeconds(now - m_calibration_period_start);

    const common_vec3_t current_difference = common_vec3_sub(state, m_running_calibration);
    const auto deadzone = GetDeadzone();

    // Check for required calibration update frequency
    // and if current data is within deadzone distance of mean stable value.
    if (calibration_freq < WORST_ACCEPTABLE_CALIBRATION_UPDATE_FREQUENCY ||
        std::ranges::any_of(current_difference.data,
                            [&](auto c) { return std::abs(c) > deadzone; }))
    {
      RestartCalibration();
    }
  }

  // Update running mean stable value.
  PushRunningMean(&m_running_calibration, &m_running_calibration_count, state);

  // Apply calibration after configured time.
  const auto calibration_duration = now - m_calibration_period_start;
  if (DTToSeconds(calibration_duration) >= calibration_period)
  {
    m_calibration = m_running_calibration;

    if (calibration_duration >= MAXIMUM_CALIBRATION_DURATION)
    {
      RestartCalibration();
      PushRunningMean(&m_running_calibration, &m_running_calibration_count, m_calibration);
    }
  }
}

auto IMUGyroscope::GetRawState() const -> StateData
{
  return common_vec3_make(float(controls[1]->GetState() - controls[0]->GetState()),
                          float(controls[2]->GetState() - controls[3]->GetState()),
                          float(controls[4]->GetState() - controls[5]->GetState()));
}

bool IMUGyroscope::AreInputsBound() const
{
  int i;
  for (i = 0; i < num_controls; i++)
  {
    if (controls[i]->control_ref->BoundCount() > 0)
      return true;
  }
  return false;
}

bool IMUGyroscope::CanCalibrate() const
{
  // If the input gate is disabled, miscalibration to zero values would occur.
  return ControlReference::GetInputGate();
}

bool IMUGyroscope::GetState(StateData* out, bool update)
{
  if (!AreInputsBound())
  {
    if (update)
    {
      // Set calibration to zero.
      m_calibration = {};
      RestartCalibration();
    }
    return false;
  }

  auto state = GetRawState();

  // Alternatively we could open the control gate around GetRawState() while calibrating,
  // but that would imply background input would temporarily be treated differently for our controls
  if (update && CanCalibrate())
    UpdateCalibration(state);

  state = common_vec3_sub(state, m_calibration);

  // Apply "deadzone".
  for (auto& c : state.data)
    c *= std::abs(c) > GetDeadzone();

  *out = state;
  return true;
}

ControlState IMUGyroscope::GetDeadzone() const
{
  return m_deadzone_setting.GetValue() / 360 * MathUtil::TAU;
}

}  // namespace ControllerEmu
