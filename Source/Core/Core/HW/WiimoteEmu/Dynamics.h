/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_WIIMOTEEMU_DYNAMICS_H
#define CORE_HW_WIIMOTEEMU_DYNAMICS_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/Matrix.h"
#include "InputCommon/ControllerEmu/ControllerEmuC.h"

RETRO_BEGIN_DECLS

/* m/s^2 */
#define WM_GRAVITY_ACCELERATION 9.80665

typedef struct wm_positional_state
{
   /* meters */
   common_vec3_t position;
   /* meters/second */
   common_vec3_t velocity;
   /* meters/second^2 */
   common_vec3_t acceleration;
} wm_positional_state_t;

typedef struct wm_rotational_state
{
   /* radians */
   common_vec3_t angle;
   /* radians/second */
   common_vec3_t angular_velocity;
} wm_rotational_state_t;

/* Both, in that order */
typedef struct wm_motion_state
{
   common_vec3_t position;
   common_vec3_t velocity;
   common_vec3_t acceleration;
   common_vec3_t angle;
   common_vec3_t angular_velocity;
} wm_motion_state_t;

typedef struct wm_imu_cursor_state
{
   /* Rotation of world around device. */
   common_quat_t rotation;
   float recentered_pitch;
} wm_imu_cursor_state_t;

/* The identity rotation, recentered nowhere */
void wm_imu_cursor_state_init(wm_imu_cursor_state_t *state);

common_mat33_t wm_rotational_matrix(common_vec3_t angle);

void wm_emulate_shake(wm_positional_state_t *state, cemu_group_t *shake_group, float time_elapsed);
void wm_emulate_tilt(wm_rotational_state_t *state, cemu_group_t *tilt_group, float time_elapsed);
void wm_emulate_swing(wm_motion_state_t *state, cemu_group_t *swing_group, float time_elapsed);
/* The sensor bar's place decides which way the cursor's vertical offset goes */
void wm_emulate_point(wm_motion_state_t *state, cemu_group_t *ir_group, float time_elapsed,
                      bool sensor_bar_on_top);
void wm_emulate_imu_cursor(wm_imu_cursor_state_t *state, cemu_group_t *imu_ir_group,
                           cemu_group_t *imu_accelerometer_group, cemu_group_t *imu_gyroscope_group,
                           float time_elapsed);

/* Acceleration in m/s^2 as the 10-bit values of a sensor with those calibration points */
common_vec3_u16_t wm_convert_accel_data(common_vec3_t accel, uint16_t zero_g, uint16_t one_g);

RETRO_END_DECLS

#endif
