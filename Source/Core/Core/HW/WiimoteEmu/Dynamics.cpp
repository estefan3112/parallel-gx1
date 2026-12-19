// Copyright 2019 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/WiimoteEmu/Dynamics.h"

#include <algorithm>
#include <cmath>
#include <retro_miscellaneous.h>

#include "Common/MathUtil.h"
#include "Core/Config/SYSCONFSettings.h"
#include "Core/HW/WiimoteEmu/WiimoteEmu.h"
#include "InputCommon/ControllerEmu/ControlGroup/Cursor.h"
#include "InputCommon/ControllerEmu/ControlGroup/Force.h"
#include "InputCommon/ControllerEmu/ControlGroup/IMUAccelerometer.h"
#include "InputCommon/ControllerEmu/ControlGroup/IMUCursor.h"
#include "InputCommon/ControllerEmu/ControlGroup/IMUGyroscope.h"
#include "InputCommon/ControllerEmu/ControlGroup/Tilt.h"

namespace
{
// Given a velocity, acceleration, and maximum jerk value,
// calculate change in position after a stop in the shortest possible time.
// Used to smoothly adjust acceleration and come to complete stops at precise positions.
// Based on equations for motion with constant jerk.
// s = s0 + v0 t + a0 t^2 / 2 + j t^3 / 6
double CalculateStopDistance(double velocity, double acceleration, double max_jerk)
{
  // Math below expects velocity to be non-negative.
  const auto velocity_flip = (velocity < 0 ? -1 : 1);

  const auto v_0 = velocity * velocity_flip;
  const auto a_0 = acceleration * velocity_flip;
  const auto j = max_jerk;

  // Time to reach zero acceleration.
  const auto t_0 = a_0 / j;

  // Distance to reach zero acceleration.
  const auto d_0 = std::pow(a_0, 3) / (3 * j * j) + (a_0 * v_0) / j;

  // Velocity at zero acceleration.
  const auto v_1 = v_0 + a_0 * std::abs(t_0) - std::copysign(j * t_0 * t_0 / 2, t_0);

  // Distance to complete stop.
  const auto d_1 = std::copysign(std::pow(std::abs(v_1), 3.0 / 2), v_1) / std::sqrt(j);

  return (d_0 + d_1) * velocity_flip;
}

double CalculateStopDistance(double velocity, double max_accel)
{
  return velocity * velocity / (2 * std::copysign(max_accel, velocity));
}

// 1, 0 or -1 for each element
common_vec3_t SignVec3(common_vec3_t v)
{
  return common_vec3_make(float((0 < v.x) - (v.x < 0)), float((0 < v.y) - (v.y < 0)),
                          float((0 < v.z) - (v.z < 0)));
}

}  // namespace

namespace WiimoteEmu
{
common_quat_t ComplementaryFilter(const common_quat_t& gyroscope,
                                  const common_vec3_t& accelerometer, float accel_weight,
                                  const common_vec3_t& accelerometer_normal)
{
  const common_vec3_t gyro_vec = common_quat_rotate_vec3(&gyroscope, &accelerometer_normal);
  const common_vec3_t normalized_accel = common_vec3_normalized(accelerometer);

  const float cos_angle = common_vec3_dot(normalized_accel, gyro_vec);

  // If gyro to accel angle difference is between 0 and 180 degrees we make an adjustment.
  const auto abs_cos_angle = std::abs(cos_angle);
  if (abs_cos_angle > 0 && abs_cos_angle < 1)
  {
    const common_vec3_t axis =
        common_vec3_normalized(common_vec3_cross(gyro_vec, normalized_accel));
    const common_quat_t adjustment =
        common_quat_rotate(std::acos(cos_angle) * accel_weight, &axis);
    return common_quat_mul(&adjustment, &gyroscope);
  }
  else
  {
    return gyroscope;
  }
}

void EmulateShake(PositionalState* state, ControllerEmu::Shake* const shake_group,
                  float time_elapsed)
{
  auto target_position =
      common_vec3_scale(shake_group->GetState(), float(shake_group->GetIntensity() / 2));
  for (std::size_t i = 0; i != ARRAY_SIZE(target_position.data); ++i)
  {
    if (state->velocity.data[i] * std::copysign(1.f, target_position.data[i]) < 0 ||
        state->position.data[i] / target_position.data[i] > 0.5)
    {
      target_position.data[i] *= -1;
    }
  }

  // Time from "top" to "bottom" of one shake.
  const auto travel_time = 1 / shake_group->GetFrequency() / 2;

  common_vec3_t jerk = {};
  for (std::size_t i = 0; i != ARRAY_SIZE(target_position.data); ++i)
  {
    const auto half_distance =
        std::max(std::abs(target_position.data[i]), std::abs(state->position.data[i]));

    jerk.data[i] = half_distance / std::pow(travel_time / 2, 3);
  }

  ApproachPositionWithJerk(state, target_position, jerk, time_elapsed);
}

void EmulateTilt(RotationalState* state, ControllerEmu::Tilt* const tilt_group, float time_elapsed)
{
  const auto target = tilt_group->GetState();

  // 180 degrees is currently the max tilt value.
  const ControlState roll = target.x * MathUtil::PI;
  const ControlState pitch = target.y * MathUtil::PI;

  const common_vec3_t target_angle = common_vec3_make(float(pitch), float(-roll), 0);

  // For each axis, wrap around current angle if target is farther than 180 degrees.
  for (std::size_t i = 0; i != ARRAY_SIZE(target_angle.data); ++i)
  {
    auto& angle = state->angle.data[i];
    if (std::abs(angle - target_angle.data[i]) > float(MathUtil::PI))
      angle -= std::copysign(MathUtil::TAU, angle);
  }

  const auto max_accel = std::pow(tilt_group->GetMaxRotationalVelocity(), 2) / MathUtil::TAU;

  ApproachAngleWithAccel(state, target_angle, max_accel, time_elapsed);
}

void EmulateSwing(MotionState* state, ControllerEmu::Force* swing_group, float time_elapsed)
{
  const auto input_state = swing_group->GetState();
  const float max_distance = swing_group->GetMaxDistance();
  const float max_angle = swing_group->GetTwistAngle();

  // Note: Y/Z swapped because X/Y axis to the swing_group is X/Z to the wiimote.
  // X is negated because Wiimote X+ is to the left.
  const auto target_position = common_vec3_t{-input_state.x, -input_state.z, input_state.y};

  // Jerk is scaled based on input distance from center.
  // X and Z scale is connected for sane movement about the circle.
  const float xz_target_dist =
      common_vec2_length(common_vec2_make(target_position.x, target_position.z));
  const auto y_target_dist = std::abs(target_position.y);
  const common_vec3_t target_dist =
      common_vec3_make(xz_target_dist, y_target_dist, xz_target_dist);
  const common_vec3_t ones = common_vec3_make(1, 1, 1);
  const common_vec3_t return_speed =
      common_vec3_scale(ones, float(swing_group->GetReturnSpeed()));
  const common_vec3_t full_speed = common_vec3_scale(ones, float(swing_group->GetSpeed()));
  // From the return speed at the center to the full speed at the edge
  const common_vec3_t speed = common_vec3_add(
      return_speed, common_vec3_mul(common_vec3_sub(full_speed, return_speed),
                                    common_vec3_div(target_dist, max_distance)));

  // Convert our m/s "speed" to the jerk required to reach this speed when traveling 1 meter.
  const common_vec3_t max_jerk =
      common_vec3_scale(common_vec3_mul(common_vec3_mul(speed, speed), speed), 4);

  // Rotational acceleration to approximately match the completion time of our swing.
  const auto max_accel = max_angle * speed.x * speed.x;

  // Apply rotation based on amount of swing.
  const common_vec3_t target_angle = common_vec3_scale(
      common_vec3_div(common_vec3_make(-target_position.z, 0, target_position.x), max_distance),
      max_angle);

  // Angular acceleration * 2 seems to reduce "spurious stabs" in ZSS.
  // TODO: Fix properly.
  ApproachAngleWithAccel(state, target_angle, max_accel * 2, time_elapsed);

  // Clamp X and Z rotation.
  for (const int c : {0, 2})
  {
    if (std::abs(state->angle.data[c] / max_angle) > 1 &&
        MathUtil::Sign(state->angular_velocity.data[c]) == MathUtil::Sign(state->angle.data[c]))
    {
      state->angular_velocity.data[c] = 0;
    }
  }

  // Adjust target position backwards based on swing progress and max angle
  // to simulate a swing with an outstretched arm.
  const auto backwards_angle = std::max(std::abs(state->angle.x), std::abs(state->angle.z));
  const auto backwards_movement = (1 - std::cos(backwards_angle)) * max_distance;

  // TODO: Backswing jerk should be based on x/z speed.

  ApproachPositionWithJerk(
      state, common_vec3_add(target_position, common_vec3_make(0, backwards_movement, 0)),
      max_jerk, time_elapsed);

  // Clamp Left/Right/Up/Down movement within the configured circle.
  const float xz_progress =
      common_vec2_length(common_vec2_make(state->position.x, state->position.z)) / max_distance;
  if (xz_progress > 1)
  {
    state->position.x /= xz_progress;
    state->position.z /= xz_progress;

    state->acceleration.x = state->acceleration.z = 0;
    state->velocity.x = state->velocity.z = 0;
  }

  // Clamp Forward/Backward movement within the configured distance.
  // We allow additional backwards movement for the back swing.
  const auto y_progress = state->position.y / max_distance;
  const auto max_y_progress = 2 - std::cos(max_angle);
  if (y_progress > max_y_progress || y_progress < -1)
  {
    state->position.y =
        std::clamp(state->position.y, -1.f * max_distance, max_y_progress * max_distance);
    state->velocity.y = 0;
    state->acceleration.y = 0;
  }
}

WiimoteCommon::AccelData ConvertAccelData(const common_vec3_t& accel, u16 zero_g, u16 one_g)
{
  const common_vec3_t scaled_accel = common_vec3_div(
      common_vec3_scale(accel, float(one_g - zero_g)), float(GRAVITY_ACCELERATION));
  common_vec3_u16_t value;

  // 10-bit integers.
  constexpr long MAX_VALUE = (1 << 10) - 1;

  value.x = u16(std::clamp(std::lround(scaled_accel.x + zero_g), 0l, MAX_VALUE));
  value.y = u16(std::clamp(std::lround(scaled_accel.y + zero_g), 0l, MAX_VALUE));
  value.z = u16(std::clamp(std::lround(scaled_accel.z + zero_g), 0l, MAX_VALUE));
  return WiimoteCommon::AccelData(value);
}

void EmulatePoint(MotionState* state, ControllerEmu::Cursor* ir_group, float time_elapsed)
{
  const auto cursor = ir_group->GetState(true);

  if (!cursor.IsVisible())
  {
    // Move the wiimote a kilometer forward so the sensor bar is always behind it.
    *state = {};
    state->position = common_vec3_make(0, -1000, 0);
    return;
  }

  // Nintendo recommends a distance of 1-3 meters.
  constexpr float NEUTRAL_DISTANCE = 2.f;

  // When the sensor bar position is on bottom, apply the "offset" setting negatively.
  // This is kinda odd but it does seem to maintain consistent cursor behavior.
  const bool sensor_bar_on_top = Config::Get(Config::SYSCONF_SENSOR_BAR_POSITION) != 0;

  const float height = ir_group->GetVerticalOffset() * (sensor_bar_on_top ? 1 : -1);

  const float yaw_scale = ir_group->GetTotalYaw() / 2;
  const float pitch_scale = ir_group->GetTotalPitch() / 2;

  // Just jump to the target position.
  state->position = common_vec3_make(0, NEUTRAL_DISTANCE, -height);
  state->velocity = {};
  state->acceleration = {};

  const common_vec3_t target_angle =
      common_vec3_make(float(pitch_scale * -cursor.y), 0, float(yaw_scale * -cursor.x));

  // If cursor was hidden, jump to the target angle immediately.
  if (state->position.y < 0)
  {
    state->angle = target_angle;
    state->angular_velocity = {};

    return;
  }

  // Higher values will be more responsive but increase rate of M+ "desync".
  // I'd rather not expose this value in the UI if not needed.
  // At this value, sync is very good and responsiveness still appears instant.
  constexpr auto MAX_ACCEL = float(MathUtil::TAU * 8);

  ApproachAngleWithAccel(state, target_angle, MAX_ACCEL, time_elapsed);
}

void ApproachAngleWithAccel(RotationalState* state, const common_vec3_t& angle_target,
                            float max_accel, float time_elapsed)
{
  const common_vec3_t stop_distance =
      common_vec3_make(float(CalculateStopDistance(state->angular_velocity.x, max_accel)),
                       float(CalculateStopDistance(state->angular_velocity.y, max_accel)),
                       float(CalculateStopDistance(state->angular_velocity.z, max_accel)));

  const common_vec3_t offset = common_vec3_sub(angle_target, state->angle);
  const common_vec3_t stop_offset = common_vec3_sub(offset, stop_distance);
  const common_vec3_t accel = common_vec3_scale(SignVec3(stop_offset), max_accel);

  state->angular_velocity =
      common_vec3_add(state->angular_velocity, common_vec3_scale(accel, time_elapsed));

  const common_vec3_t change_in_angle = common_vec3_add(
      common_vec3_scale(state->angular_velocity, time_elapsed),
      common_vec3_div(common_vec3_scale(common_vec3_scale(accel, time_elapsed), time_elapsed),
                      2));

  for (std::size_t i = 0; i != ARRAY_SIZE(offset.data); ++i)
  {
    // If new angle will overshoot stop right on target.
    if (std::abs(offset.data[i]) < 0.0001 || (change_in_angle.data[i] / offset.data[i] > 1.0))
    {
      state->angular_velocity.data[i] =
          (angle_target.data[i] - state->angle.data[i]) / time_elapsed;
      state->angle.data[i] = angle_target.data[i];
    }
    else
    {
      state->angle.data[i] += change_in_angle.data[i];
    }
  }
}

void EmulateIMUCursor(IMUCursorState* state, ControllerEmu::IMUCursor* imu_ir_group,
                      ControllerEmu::IMUAccelerometer* imu_accelerometer_group,
                      ControllerEmu::IMUGyroscope* imu_gyroscope_group, float time_elapsed)
{
  common_vec3_t ang_vel = {};
  const bool has_ang_vel = imu_gyroscope_group->GetState(&ang_vel);

  // Reset if pointing is disabled or we have no gyro data.
  if (!imu_ir_group->enabled.GetValue() || !has_ang_vel)
  {
    *state = {};
    return;
  }

  // Apply rotation from gyro data.
  const common_quat_t gyro_rotation = GetRotationFromGyroscope(
      common_vec3_scale(common_vec3_scale(ang_vel, -1), time_elapsed));
  state->rotation = common_quat_mul(&gyro_rotation, &state->rotation);

  // If we have some non-zero accel data use it to adjust gyro drift.
  const auto accel_weight = imu_ir_group->GetAccelWeight();
  common_vec3_t accel{};
  imu_accelerometer_group->GetState(&accel);
  if (common_vec3_length_squared(accel))
    state->rotation = ComplementaryFilter(state->rotation, accel, accel_weight);

  // Clamp yaw within configured bounds.
  const auto yaw = GetYaw(state->rotation);
  const auto max_yaw = float(imu_ir_group->GetTotalYaw() / 2);
  auto target_yaw = std::clamp(yaw, -max_yaw, max_yaw);

  // Handle the "Recenter" button being pressed.
  if (imu_ir_group->controls[0]->GetState<bool>())
  {
    state->recentered_pitch = GetPitch(state->rotation);
    target_yaw = 0;
  }

  // Adjust yaw as needed.
  if (yaw != target_yaw)
  {
    const common_quat_t yaw_adjustment = common_quat_rotate_z(target_yaw - yaw);
    state->rotation = common_quat_mul(&state->rotation, &yaw_adjustment);
  }

  // Normalize for floating point inaccuracies.
  state->rotation = common_quat_normalized(&state->rotation);
}

void ApproachPositionWithJerk(PositionalState* state, const common_vec3_t& position_target,
                              const common_vec3_t& max_jerk, float time_elapsed)
{
  const common_vec3_t stop_distance = common_vec3_make(
      float(CalculateStopDistance(state->velocity.x, state->acceleration.x, max_jerk.x)),
      float(CalculateStopDistance(state->velocity.y, state->acceleration.y, max_jerk.y)),
      float(CalculateStopDistance(state->velocity.z, state->acceleration.z, max_jerk.z)));

  const common_vec3_t offset = common_vec3_sub(position_target, state->position);
  const common_vec3_t stop_offset = common_vec3_sub(offset, stop_distance);
  const common_vec3_t jerk = common_vec3_mul(SignVec3(stop_offset), max_jerk);
  // jerk * t, * t^2 and * t^3
  const common_vec3_t jerk_t = common_vec3_scale(jerk, time_elapsed);
  const common_vec3_t jerk_t2 = common_vec3_scale(jerk_t, time_elapsed);
  const common_vec3_t jerk_t3 = common_vec3_scale(jerk_t2, time_elapsed);

  state->acceleration = common_vec3_add(state->acceleration, jerk_t);

  state->velocity = common_vec3_add(
      state->velocity, common_vec3_add(common_vec3_scale(state->acceleration, time_elapsed),
                                       common_vec3_div(jerk_t2, 2)));

  const common_vec3_t change_in_position = common_vec3_add(
      common_vec3_add(
          common_vec3_scale(state->velocity, time_elapsed),
          common_vec3_div(
              common_vec3_scale(common_vec3_scale(state->acceleration, time_elapsed), time_elapsed),
              2)),
      common_vec3_div(jerk_t3, 6));

  for (std::size_t i = 0; i != ARRAY_SIZE(offset.data); ++i)
  {
    // If new velocity will overshoot assume we would have stopped right on target.
    // TODO: Improve check to see if less jerk would have caused undershoot.
    if ((change_in_position.data[i] / offset.data[i]) > 1.0)
    {
      state->acceleration.data[i] = 0;
      state->velocity.data[i] = 0;
      state->position.data[i] = position_target.data[i];
    }
    else
    {
      state->position.data[i] += change_in_position.data[i];
    }
  }
}

common_quat_t GetRotationFromGyroscope(const common_vec3_t& gyro)
{
  const float length = common_vec3_length(gyro);
  if (length != 0)
  {
    const common_vec3_t axis = common_vec3_div(gyro, length);
    return common_quat_rotate(length, &axis);
  }
  return common_quat_identity();
}

common_mat33_t GetRotationalMatrix(const common_vec3_t& angle)
{
  const common_mat33_t rotate_y = common_mat33_rotate_y(angle.y);
  const common_mat33_t rotate_x = common_mat33_rotate_x(angle.x);
  common_mat33_t result = common_mat33_rotate_z(angle.z);
  common_mat33_mul(&result, &rotate_y, &result);
  common_mat33_mul(&result, &rotate_x, &result);
  return result;
}

float GetPitch(const common_quat_t& world_rotation)
{
  const common_vec3_t up = common_vec3_make(0, 0, 1);
  const common_vec3_t vec = common_quat_rotate_vec3(&world_rotation, &up);
  return std::atan2(vec.y, common_vec2_length(common_vec2_make(vec.x, vec.z)));
}

float GetRoll(const common_quat_t& world_rotation)
{
  const common_vec3_t up = common_vec3_make(0, 0, 1);
  const common_vec3_t vec = common_quat_rotate_vec3(&world_rotation, &up);
  return std::atan2(vec.x, vec.z);
}

float GetYaw(const common_quat_t& world_rotation)
{
  const common_vec3_t forward = common_vec3_make(0, 1, 0);
  const common_quat_t inverted = common_quat_inverted(&world_rotation);
  const common_vec3_t vec = common_quat_rotate_vec3(&inverted, &forward);
  return std::atan2(vec.x, vec.y);
}

}  // namespace WiimoteEmu
