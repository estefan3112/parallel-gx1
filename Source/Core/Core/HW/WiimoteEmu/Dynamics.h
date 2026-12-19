// Copyright 2019 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/MathUtil.h"
#include "Common/Matrix.h"
#include "Core/HW/WiimoteCommon/WiimoteReport.h"
#include "InputCommon/ControllerEmu/ControlGroup/Cursor.h"
#include "InputCommon/ControllerEmu/ControlGroup/Force.h"
#include "InputCommon/ControllerEmu/ControlGroup/IMUAccelerometer.h"
#include "InputCommon/ControllerEmu/ControlGroup/IMUCursor.h"
#include "InputCommon/ControllerEmu/ControlGroup/IMUGyroscope.h"
#include "InputCommon/ControllerEmu/ControlGroup/Tilt.h"

namespace WiimoteEmu
{
using MathUtil::GRAVITY_ACCELERATION;

struct PositionalState
{
  // meters
  common_vec3_t position{};
  // meters/second
  common_vec3_t velocity{};
  // meters/second^2
  common_vec3_t acceleration{};
};

struct RotationalState
{
  // radians
  common_vec3_t angle{};
  // radians/second
  common_vec3_t angular_velocity{};
};

struct IMUCursorState
{
  // Rotation of world around device.
  // The identity: x, y, z and w
  common_quat_t rotation = {{{0.0f, 0.0f, 0.0f, 1.0f}}};

  float recentered_pitch = {};
};

// Contains both positional and rotational state.
struct MotionState : PositionalState, RotationalState
{
  MotionState() = default;
};

// Note that 'gyroscope' is rotation of world around device.
// Alternative accelerometer_normal can be supplied to correct from non-accelerometer data.
// e.g. Used for yaw/pitch correction with IR data.
common_quat_t ComplementaryFilter(const common_quat_t& gyroscope,
                                  const common_vec3_t& accelerometer, float accel_weight,
                                  const common_vec3_t& accelerometer_normal = {{0, 0, 1}});

// Get a quaternion from current gyro data.
common_quat_t GetRotationFromGyroscope(const common_vec3_t& gyro);

// Build a rotational matrix from euler angles.
common_mat33_t GetRotationalMatrix(const common_vec3_t& angle);

float GetPitch(const common_quat_t& world_rotation);
float GetRoll(const common_quat_t& world_rotation);
float GetYaw(const common_quat_t& world_rotation);

void ApproachPositionWithJerk(PositionalState* state, const common_vec3_t& target,
                              const common_vec3_t& max_jerk, float time_elapsed);

void ApproachAngleWithAccel(RotationalState* state, const common_vec3_t& target, float max_accel,
                            float time_elapsed);

void EmulateShake(PositionalState* state, ControllerEmu::Shake* shake_group, float time_elapsed);
void EmulateTilt(RotationalState* state, ControllerEmu::Tilt* tilt_group, float time_elapsed);
void EmulateSwing(MotionState* state, ControllerEmu::Force* swing_group, float time_elapsed);
void EmulatePoint(MotionState* state, ControllerEmu::Cursor* ir_group, float time_elapsed);
void EmulateIMUCursor(IMUCursorState* state, ControllerEmu::IMUCursor* imu_ir_group,
                      ControllerEmu::IMUAccelerometer* imu_accelerometer_group,
                      ControllerEmu::IMUGyroscope* imu_gyroscope_group, float time_elapsed);

// Convert m/s/s acceleration data to the format used by Wiimote/Nunchuk (10-bit unsigned integers).
WiimoteCommon::AccelData ConvertAccelData(const common_vec3_t& accel, u16 zero_g, u16 one_g);

}  // namespace WiimoteEmu
