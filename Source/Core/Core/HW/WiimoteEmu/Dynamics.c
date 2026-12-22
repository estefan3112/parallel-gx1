/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/WiimoteEmu/Dynamics.h"

#include <math.h>
#include <string.h>

#define DYN_TAU 6.2831853071795865
#define DYN_PI (DYN_TAU / 2)

/* Given a velocity, acceleration, and maximum jerk value,
 * calculate change in position after a stop in the shortest possible time.
 * Used to smoothly adjust acceleration and come to complete stops at precise positions.
 * Based on equations for motion with constant jerk.
 * s = s0 + v0 t + a0 t^2 / 2 + j t^3 / 6 */
static double stop_distance_with_jerk(double velocity, double acceleration, double max_jerk)
{
   /* Math below expects velocity to be non-negative. */
   const int velocity_flip = (velocity < 0 ? -1 : 1);

   const double v_0 = velocity * velocity_flip;
   const double a_0 = acceleration * velocity_flip;
   const double j = max_jerk;

   /* Time to reach zero acceleration. */
   const double t_0 = a_0 / j;

   /* Distance to reach zero acceleration. */
   const double d_0 = pow(a_0, 3) / (3 * j * j) + (a_0 * v_0) / j;

   /* Velocity at zero acceleration. */
   const double v_1 = v_0 + a_0 * fabs(t_0) - copysign(j * t_0 * t_0 / 2, t_0);

   /* Distance to complete stop. */
   const double d_1 = copysign(pow(fabs(v_1), 3.0 / 2), v_1) / sqrt(j);

   return (d_0 + d_1) * velocity_flip;
}

static double stop_distance_with_accel(double velocity, double max_accel)
{
   return velocity * velocity / (2 * copysign(max_accel, velocity));
}

/* 1, 0 or -1 for each element */
static common_vec3_t sign_vec3(common_vec3_t v)
{
   return common_vec3_make((float)((0 < v.x) - (v.x < 0)), (float)((0 < v.y) - (v.y < 0)),
                           (float)((0 < v.z) - (v.z < 0)));
}

static int sign_float(float v)
{
   return (0 < v) - (v < 0);
}

/* As std::clamp is built: min(max(v, lo), hi), so hi wins when the bounds cross */
static float clamp_float(float v, float lo, float hi)
{
   const float at_least = v < lo ? lo : v;
   return hi < at_least ? hi : at_least;
}

static void approach_position_with_jerk(common_vec3_t *position, common_vec3_t *velocity,
                                        common_vec3_t *acceleration, common_vec3_t position_target,
                                        common_vec3_t max_jerk, float time_elapsed)
{
   const common_vec3_t stop_distance =
         common_vec3_make((float)stop_distance_with_jerk(velocity->x, acceleration->x, max_jerk.x),
                          (float)stop_distance_with_jerk(velocity->y, acceleration->y, max_jerk.y),
                          (float)stop_distance_with_jerk(velocity->z, acceleration->z, max_jerk.z));

   const common_vec3_t offset = common_vec3_sub(position_target, *position);
   const common_vec3_t stop_offset = common_vec3_sub(offset, stop_distance);
   const common_vec3_t jerk = common_vec3_mul(sign_vec3(stop_offset), max_jerk);

   /* jerk * t, * t^2 and * t^3 */
   const common_vec3_t jerk_t = common_vec3_scale(jerk, time_elapsed);
   const common_vec3_t jerk_t2 = common_vec3_scale(jerk_t, time_elapsed);
   const common_vec3_t jerk_t3 = common_vec3_scale(jerk_t2, time_elapsed);
   common_vec3_t change_in_position;
   size_t i;

   *acceleration = common_vec3_add(*acceleration, jerk_t);
   *velocity =
         common_vec3_add(*velocity, common_vec3_add(common_vec3_scale(*acceleration, time_elapsed),
                                                    common_vec3_div(jerk_t2, 2)));

   change_in_position = common_vec3_add(
         common_vec3_add(
               common_vec3_scale(*velocity, time_elapsed),
               common_vec3_div(common_vec3_scale(common_vec3_scale(*acceleration, time_elapsed),
                                                 time_elapsed),
                               2)),
         common_vec3_div(jerk_t3, 6));

   for (i = 0; i != 3; ++i)
   {
      /* If new velocity will overshoot assume we would have stopped right on target.
       * TODO: Improve check to see if less jerk would have caused undershoot. */
      if ((change_in_position.data[i] / offset.data[i]) > 1.0)
      {
         acceleration->data[i] = 0;
         velocity->data[i] = 0;
         position->data[i] = position_target.data[i];
      }
      else
      {
         position->data[i] += change_in_position.data[i];
      }
   }
}

static void approach_angle_with_accel(common_vec3_t *angle, common_vec3_t *angular_velocity,
                                      common_vec3_t angle_target, float max_accel,
                                      float time_elapsed)
{
   const common_vec3_t stop_distance =
         common_vec3_make((float)stop_distance_with_accel(angular_velocity->x, max_accel),
                          (float)stop_distance_with_accel(angular_velocity->y, max_accel),
                          (float)stop_distance_with_accel(angular_velocity->z, max_accel));

   const common_vec3_t offset = common_vec3_sub(angle_target, *angle);
   const common_vec3_t stop_offset = common_vec3_sub(offset, stop_distance);
   const common_vec3_t accel = common_vec3_scale(sign_vec3(stop_offset), max_accel);
   common_vec3_t change_in_angle;
   size_t i;

   *angular_velocity = common_vec3_add(*angular_velocity, common_vec3_scale(accel, time_elapsed));

   change_in_angle = common_vec3_add(
         common_vec3_scale(*angular_velocity, time_elapsed),
         common_vec3_div(common_vec3_scale(common_vec3_scale(accel, time_elapsed), time_elapsed),
                         2));

   for (i = 0; i != 3; ++i)
   {
      /* If new angle will overshoot stop right on target. */
      if (fabsf(offset.data[i]) < 0.0001 || (change_in_angle.data[i] / offset.data[i] > 1.0))
      {
         angular_velocity->data[i] = (angle_target.data[i] - angle->data[i]) / time_elapsed;
         angle->data[i] = angle_target.data[i];
      }
      else
      {
         angle->data[i] += change_in_angle.data[i];
      }
   }
}

static common_quat_t complementary_filter(common_quat_t gyroscope, common_vec3_t accelerometer,
                                          float accel_weight)
{
   const common_vec3_t accelerometer_normal = common_vec3_make(0, 0, 1);
   const common_vec3_t gyro_vec = common_quat_rotate_vec3(&gyroscope, &accelerometer_normal);
   const common_vec3_t normalized_accel = common_vec3_normalized(accelerometer);

   const float cos_angle = common_vec3_dot(normalized_accel, gyro_vec);

   /* If gyro to accel angle difference is between 0 and 180 degrees we make an adjustment. */
   const float abs_cos_angle = fabsf(cos_angle);
   if (abs_cos_angle > 0 && abs_cos_angle < 1)
   {
      const common_vec3_t axis =
            common_vec3_normalized(common_vec3_cross(gyro_vec, normalized_accel));
      const common_quat_t adjustment = common_quat_rotate(acosf(cos_angle) * accel_weight, &axis);
      return common_quat_mul(&adjustment, &gyroscope);
   }

   return gyroscope;
}

static common_quat_t rotation_from_gyroscope(common_vec3_t gyro)
{
   const float length = common_vec3_length(gyro);
   if (length != 0)
   {
      const common_vec3_t axis = common_vec3_div(gyro, length);
      return common_quat_rotate(length, &axis);
   }
   return common_quat_identity();
}

static float pitch_of(common_quat_t world_rotation)
{
   const common_vec3_t up = common_vec3_make(0, 0, 1);
   const common_vec3_t vec = common_quat_rotate_vec3(&world_rotation, &up);
   return atan2f(vec.y, common_vec2_length(common_vec2_make(vec.x, vec.z)));
}

static float yaw_of(common_quat_t world_rotation)
{
   const common_vec3_t forward = common_vec3_make(0, 1, 0);
   const common_quat_t inverted = common_quat_inverted(&world_rotation);
   const common_vec3_t vec = common_quat_rotate_vec3(&inverted, &forward);
   return atan2f(vec.x, vec.y);
}

void wm_imu_cursor_state_init(wm_imu_cursor_state_t *state)
{
   /* The identity: x, y, z and w */
   state->rotation = common_quat_identity();
   state->recentered_pitch = 0;
}

common_mat33_t wm_rotational_matrix(common_vec3_t angle)
{
   const common_mat33_t rotate_y = common_mat33_rotate_y(angle.y);
   const common_mat33_t rotate_x = common_mat33_rotate_x(angle.x);
   common_mat33_t result = common_mat33_rotate_z(angle.z);
   common_mat33_mul(&result, &rotate_y, &result);
   common_mat33_mul(&result, &rotate_x, &result);
   return result;
}

void wm_emulate_shake(wm_positional_state_t *state, cemu_group_t *shake_group, float time_elapsed)
{
   common_vec3_t target_position = common_vec3_scale(
         cemu_shake_get_state(shake_group, true), (float)(cemu_shake_intensity(shake_group) / 2));
   common_vec3_t jerk;
   double travel_time;
   size_t i;

   for (i = 0; i != 3; ++i)
   {
      if (state->velocity.data[i] * copysignf(1.f, target_position.data[i]) < 0 ||
          state->position.data[i] / target_position.data[i] > 0.5)
      {
         target_position.data[i] *= -1;
      }
   }

   /* Time from "top" to "bottom" of one shake. */
   travel_time = 1 / cemu_shake_frequency(shake_group) / 2;

   for (i = 0; i != 3; ++i)
   {
      const float target = fabsf(target_position.data[i]);
      const float current = fabsf(state->position.data[i]);
      const float half_distance = target < current ? current : target;

      jerk.data[i] = (float)(half_distance / pow(travel_time / 2, 3));
   }

   approach_position_with_jerk(&state->position, &state->velocity, &state->acceleration,
                               target_position, jerk, time_elapsed);
}

void wm_emulate_tilt(wm_rotational_state_t *state, cemu_group_t *tilt_group, float time_elapsed)
{
   const common_dvec2_t target = cemu_reshape_state(tilt_group, true);

   /* 180 degrees is currently the max tilt value. */
   const double roll = target.x * DYN_PI;
   const double pitch = target.y * DYN_PI;

   const common_vec3_t target_angle = common_vec3_make((float)pitch, (float)-roll, 0);
   double max_accel;
   size_t i;

   /* For each axis, wrap around current angle if target is farther than 180 degrees. */
   for (i = 0; i != 3; ++i)
   {
      float *const angle = &state->angle.data[i];
      if (fabsf(*angle - target_angle.data[i]) > (float)DYN_PI)
         *angle = (float)(*angle - copysign(DYN_TAU, *angle));
   }

   max_accel = pow(cemu_tilt_max_rotational_velocity(tilt_group), 2) / DYN_TAU;

   approach_angle_with_accel(&state->angle, &state->angular_velocity, target_angle,
                             (float)max_accel, time_elapsed);
}

void wm_emulate_swing(wm_motion_state_t *state, cemu_group_t *swing_group, float time_elapsed)
{
   static const int clamped_axes[2] = {0, 2};
   const common_vec3_t input_state = cemu_force_get_state(swing_group, true);
   const float max_distance = (float)cemu_force_max_distance(swing_group);
   const float max_angle = (float)cemu_force_twist_angle(swing_group);

   /* Note: Y/Z swapped because X/Y axis to the swing_group is X/Z to the wiimote.
    * X is negated because Wiimote X+ is to the left. */
   const common_vec3_t target_position =
         common_vec3_make(-input_state.x, -input_state.z, input_state.y);

   /* Jerk is scaled based on input distance from center.
    * X and Z scale is connected for sane movement about the circle. */
   const float xz_target_dist =
         common_vec2_length(common_vec2_make(target_position.x, target_position.z));
   const float y_target_dist = fabsf(target_position.y);
   const common_vec3_t target_dist =
         common_vec3_make(xz_target_dist, y_target_dist, xz_target_dist);
   const common_vec3_t ones = common_vec3_make(1, 1, 1);
   const common_vec3_t return_speed =
         common_vec3_scale(ones, (float)cemu_force_return_speed(swing_group));
   const common_vec3_t full_speed = common_vec3_scale(ones, (float)cemu_force_speed(swing_group));

   /* From the return speed at the center to the full speed at the edge */
   const common_vec3_t speed =
         common_vec3_add(return_speed, common_vec3_mul(common_vec3_sub(full_speed, return_speed),
                                                       common_vec3_div(target_dist, max_distance)));

   /* Convert our m/s "speed" to the jerk required to reach this speed when traveling 1 meter. */
   const common_vec3_t max_jerk =
         common_vec3_scale(common_vec3_mul(common_vec3_mul(speed, speed), speed), 4);

   /* Rotational acceleration to approximately match the completion time of our swing. */
   const float max_accel = max_angle * speed.x * speed.x;

   /* Apply rotation based on amount of swing. */
   const common_vec3_t target_angle = common_vec3_scale(
         common_vec3_div(common_vec3_make(-target_position.z, 0, target_position.x), max_distance),
         max_angle);
   float backwards_angle;
   float backwards_movement;
   float xz_progress;
   float y_progress;
   float max_y_progress;
   int c;

   /* Angular acceleration * 2 seems to reduce "spurious stabs" in ZSS.
    * TODO: Fix properly. */
   approach_angle_with_accel(&state->angle, &state->angular_velocity, target_angle, max_accel * 2,
                             time_elapsed);

   /* Clamp X and Z rotation. */
   for (c = 0; c < 2; ++c)
   {
      const int axis = clamped_axes[c];
      if (fabsf(state->angle.data[axis] / max_angle) > 1 &&
          sign_float(state->angular_velocity.data[axis]) == sign_float(state->angle.data[axis]))
      {
         state->angular_velocity.data[axis] = 0;
      }
   }

   /* Adjust target position backwards based on swing progress and max angle
    * to simulate a swing with an outstretched arm. */
   backwards_angle = fabsf(state->angle.x) < fabsf(state->angle.z) ? fabsf(state->angle.z)
                                                                   : fabsf(state->angle.x);
   backwards_movement = (1 - cosf(backwards_angle)) * max_distance;

   /* TODO: Backswing jerk should be based on x/z speed. */

   approach_position_with_jerk(
         &state->position, &state->velocity, &state->acceleration,
         common_vec3_add(target_position, common_vec3_make(0, backwards_movement, 0)), max_jerk,
         time_elapsed);

   /* Clamp Left/Right/Up/Down movement within the configured circle. */
   xz_progress =
         common_vec2_length(common_vec2_make(state->position.x, state->position.z)) / max_distance;
   if (xz_progress > 1)
   {
      state->position.x /= xz_progress;
      state->position.z /= xz_progress;

      state->acceleration.x = state->acceleration.z = 0;
      state->velocity.x = state->velocity.z = 0;
   }

   /* Clamp Forward/Backward movement within the configured distance.
    * We allow additional backwards movement for the back swing. */
   y_progress = state->position.y / max_distance;
   max_y_progress = 2 - cosf(max_angle);
   if (y_progress > max_y_progress || y_progress < -1)
   {
      state->position.y =
            clamp_float(state->position.y, -1.f * max_distance, max_y_progress * max_distance);
      state->velocity.y = 0;
      state->acceleration.y = 0;
   }
}

common_vec3_u16_t wm_convert_accel_data(common_vec3_t accel, uint16_t zero_g, uint16_t one_g)
{
   const common_vec3_t scaled_accel = common_vec3_div(
         common_vec3_scale(accel, (float)(one_g - zero_g)), (float)WM_GRAVITY_ACCELERATION);
   /* 10-bit integers. */
   const long max_value = (1 << 10) - 1;
   common_vec3_u16_t value;
   size_t i;

   for (i = 0; i != 3; ++i)
   {
      const long v = lroundf(scaled_accel.data[i] + zero_g);
      value.data[i] = (uint16_t)(v < 0 ? 0 : (max_value < v ? max_value : v));
   }

   return value;
}

void wm_emulate_point(wm_motion_state_t *state, cemu_group_t *ir_group, float time_elapsed,
                      bool sensor_bar_on_top)
{
   /* Nintendo recommends a distance of 1-3 meters. */
   const float neutral_distance = 2.f;
   /* Higher values will be more responsive but increase rate of M+ "desync".
    * I'd rather not expose this value in the UI if not needed.
    * At this value, sync is very good and responsiveness still appears instant. */
   const float max_accel = (float)(DYN_TAU * 8);
   const cemu_cursor_state_t cursor = cemu_cursor_get_state(ir_group, true);
   float height;
   float yaw_scale;
   float pitch_scale;
   common_vec3_t target_angle;

   if (isnan(cursor.x))
   {
      /* Move the wiimote a kilometer forward so the sensor bar is always behind it. */
      memset(state, 0, sizeof(*state));
      state->position = common_vec3_make(0, -1000, 0);
      return;
   }

   /* When the sensor bar position is on bottom, apply the "offset" setting negatively.
    * This is kinda odd but it does seem to maintain consistent cursor behavior. */
   height = (float)(cemu_cursor_vertical_offset(ir_group) * (sensor_bar_on_top ? 1 : -1));

   yaw_scale = (float)(cemu_cursor_total_yaw(ir_group) / 2);
   pitch_scale = (float)(cemu_cursor_total_pitch(ir_group) / 2);

   /* Just jump to the target position. */
   state->position = common_vec3_make(0, neutral_distance, -height);
   memset(&state->velocity, 0, sizeof(state->velocity));
   memset(&state->acceleration, 0, sizeof(state->acceleration));

   target_angle =
         common_vec3_make((float)(pitch_scale * -cursor.y), 0, (float)(yaw_scale * -cursor.x));

   /* If cursor was hidden, jump to the target angle immediately. */
   if (state->position.y < 0)
   {
      state->angle = target_angle;
      memset(&state->angular_velocity, 0, sizeof(state->angular_velocity));
      return;
   }

   approach_angle_with_accel(&state->angle, &state->angular_velocity, target_angle, max_accel,
                             time_elapsed);
}

void wm_emulate_imu_cursor(wm_imu_cursor_state_t *state, cemu_group_t *imu_ir_group,
                           cemu_group_t *imu_accelerometer_group, cemu_group_t *imu_gyroscope_group,
                           float time_elapsed)
{
   common_vec3_t ang_vel = {{0, 0, 0}};
   const bool has_ang_vel = cemu_imu_gyroscope_get_state(imu_gyroscope_group, &ang_vel, true);
   common_quat_t gyro_rotation;
   float accel_weight;
   common_vec3_t accel = {{0, 0, 0}};
   float yaw;
   float max_yaw;
   float target_yaw;

   /* Reset if pointing is disabled or we have no gyro data. */
   if (!cemu_setting_get_bool(&imu_ir_group->enabled) || !has_ang_vel)
   {
      wm_imu_cursor_state_init(state);
      return;
   }

   /* Apply rotation from gyro data. */
   gyro_rotation =
         rotation_from_gyroscope(common_vec3_scale(common_vec3_scale(ang_vel, -1), time_elapsed));
   state->rotation = common_quat_mul(&gyro_rotation, &state->rotation);

   /* If we have some non-zero accel data use it to adjust gyro drift. */
   accel_weight = (float)cemu_imu_cursor_accel_weight(imu_ir_group);
   cemu_imu_accelerometer_get_state(imu_accelerometer_group, &accel);
   if (common_vec3_length_squared(accel))
      state->rotation = complementary_filter(state->rotation, accel, accel_weight);

   /* Clamp yaw within configured bounds. */
   yaw = yaw_of(state->rotation);
   max_yaw = (float)(cemu_imu_cursor_total_yaw(imu_ir_group) / 2);
   target_yaw = clamp_float(yaw, -max_yaw, max_yaw);

   /* Handle the "Recenter" button being pressed. */
   if (cemu_control_pressed(imu_ir_group->controls[0]))
   {
      state->recentered_pitch = pitch_of(state->rotation);
      target_yaw = 0;
   }

   /* Adjust yaw as needed. */
   if (yaw != target_yaw)
   {
      const common_quat_t yaw_adjustment = common_quat_rotate_z(target_yaw - yaw);
      state->rotation = common_quat_mul(&state->rotation, &yaw_adjustment);
   }

   /* Normalize for floating point inaccuracies. */
   state->rotation = common_quat_normalized(&state->rotation);
}
