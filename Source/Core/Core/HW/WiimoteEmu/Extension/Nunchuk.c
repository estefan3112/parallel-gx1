/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/WiimoteEmu/Extension/Nunchuk.h"

#include <stdlib.h>
#include <string.h>

#include "Core/HW/WiimoteEmu/Dynamics.h"
#include "Core/HW/WiimoteEmu/Extension/DesiredExtensionState.h"

/* Typical values pulled from physical Nunchuk. */
#define ACCEL_ZERO_G 0x80
#define ACCEL_ONE_G 0xB3
#define STICK_GATE_RADIUS 0x60
#define STICK_CENTER 0x80
#define STICK_RADIUS 0x7F
#define STICK_RANGE 0xFF

/* The Wii Remote's update rate, as ::Wiimote::UPDATE_FREQ has it */
#define UPDATE_FREQ 200

typedef struct wm_nunchuk
{
   wm_encrypted_extension_t base;
   cemu_group_t *tilt;
   cemu_group_t *swing;
   cemu_group_t *shake;
   cemu_group_t *buttons;
   cemu_group_t *stick;
   cemu_group_t *imu_accelerometer;

   /* Dynamics: */
   wm_motion_state_t swing_state;
   wm_rotational_state_t tilt_state;
   wm_positional_state_t shake_state;
} wm_nunchuk_t;

static const uint8_t nunchuk_id[6] = {0x00, 0x00, 0xa4, 0x20, 0x00, 0x00};

static const uint8_t nunchuk_button_bitmasks[2] = {
      WM_NUNCHUK_BUTTON_C,
      WM_NUNCHUK_BUTTON_Z,
};

static void nunchuk_build_desired_state(wm_extension_t *extension,
                                        wm_desired_extension_state_t *target)
{
   wm_nunchuk_t *const nc = (wm_nunchuk_t *)extension;
   const uint8_t button_mask = WM_NUNCHUK_BUTTON_C | WM_NUNCHUK_BUTTON_Z;
   const float time_elapsed = 1.f / UPDATE_FREQ;
   wm_nunchuk_data_t nc_data;
   common_dvec2_t stick_state;
   uint8_t buttons = 0;
   common_mat33_t swing;
   common_mat33_t transformation;
   common_vec3_t imu_accel;
   common_vec3_t accel;
   common_vec3_u16_t acc;
   uint8_t bt;

   memset(&nc_data, 0, sizeof(nc_data));

   /* stick */
   stick_state = cemu_reshape_state(nc->stick, true);
   nc_data.bytes[0] = (uint8_t)wm_map_float(stick_state.x, STICK_CENTER, 0, STICK_RANGE);
   nc_data.bytes[1] = (uint8_t)wm_map_float(stick_state.y, STICK_CENTER, 0, STICK_RANGE);

   /* buttons, 0 == pressed */
   cemu_buttons_get_state_u8(nc->buttons, &buttons, nunchuk_button_bitmasks);
   bt = button_mask;
   bt ^= buttons & button_mask;

   /* Acceleration data: */
   wm_emulate_swing(&nc->swing_state, nc->swing, time_elapsed);
   wm_emulate_tilt(&nc->tilt_state, nc->tilt, time_elapsed);
   wm_emulate_shake(&nc->shake_state, nc->shake, time_elapsed);

   swing = wm_rotational_matrix(common_vec3_neg(nc->swing_state.angle));
   transformation = wm_rotational_matrix(common_vec3_neg(nc->tilt_state.angle));
   common_mat33_mul(&transformation, &swing, &transformation);

   imu_accel = common_vec3_make(0, 0, (float)WM_GRAVITY_ACCELERATION);
   cemu_imu_accelerometer_get_state(nc->imu_accelerometer, &imu_accel);
   accel = common_vec3_add(nc->swing_state.acceleration, imu_accel);
   common_mat33_mul_vec3(&transformation, &accel, &accel);

   /* shake */
   accel = common_vec3_add(accel, nc->shake_state.acceleration);

   /* Calibration values are 8-bit but we want 10-bit precision, so << 2.
    * The 8 MSBs go in their bytes, the 2 LSBs above the buttons. */
   acc = wm_convert_accel_data(accel, ACCEL_ZERO_G << 2, ACCEL_ONE_G << 2);
   nc_data.bytes[2] = (uint8_t)(acc.x >> 2);
   nc_data.bytes[3] = (uint8_t)(acc.y >> 2);
   nc_data.bytes[4] = (uint8_t)(acc.z >> 2);
   bt = (uint8_t)((bt & 0x03) | (acc.x & 3) << 2 | (acc.y & 3) << 4 | (acc.z & 3) << 6);
   nc_data.bytes[5] = bt;

   target->type = WM_EXTENSION_NUNCHUK;
   target->data.nunchuk = nc_data;
}

static void nunchuk_update(wm_extension_t *extension, const wm_desired_extension_state_t *target)
{
   wm_nunchuk_t *const nc = (wm_nunchuk_t *)extension;
   wm_default_extension_update(&nc->base.reg,
                               target->type == WM_EXTENSION_NUNCHUK ? &target->data.nunchuk : NULL,
                               sizeof(wm_nunchuk_data_t));
}

static void nunchuk_reset(wm_extension_t *extension)
{
   wm_nunchuk_t *const nc = (wm_nunchuk_t *)extension;

   /* Build calibration data: */
   static const uint8_t calibration[16] = {
         /* Accel Zero X,Y,Z: */
         ACCEL_ZERO_G,
         ACCEL_ZERO_G,
         ACCEL_ZERO_G,
         /* Possibly LSBs of zero values: */
         0x00,
         /* Accel 1G X,Y,Z: */
         ACCEL_ONE_G,
         ACCEL_ONE_G,
         ACCEL_ONE_G,
         /* Possibly LSBs of 1G values: */
         0x00,
         /* Stick X max,min,center: */
         STICK_CENTER + STICK_GATE_RADIUS,
         STICK_CENTER - STICK_GATE_RADIUS,
         STICK_CENTER,
         /* Stick Y max,min,center: */
         STICK_CENTER + STICK_GATE_RADIUS,
         STICK_CENTER - STICK_GATE_RADIUS,
         STICK_CENTER,
         /* 2 checksum bytes calculated below: */
         0x00,
         0x00,
   };

   wm_encrypted_extension_reset(extension);

   memcpy(nc->base.reg.identifier, nunchuk_id, sizeof(nunchuk_id));

   memset(&nc->swing_state, 0, sizeof(nc->swing_state));
   memset(&nc->tilt_state, 0, sizeof(nc->tilt_state));

   memcpy(nc->base.reg.calibration, calibration, sizeof(calibration));
   wm_update_calibration_checksum(nc->base.reg.calibration, sizeof(nc->base.reg.calibration),
                                  WM_EXTENSION_CALIBRATION_CHECKSUM_BYTES);
}

static void nunchuk_do_state(wm_extension_t *extension, pointer_wrap_t *p)
{
   wm_nunchuk_t *const nc = (wm_nunchuk_t *)extension;

   wm_encrypted_extension_do_state(extension, p);

   pointer_wrap_do(p, &nc->swing_state, sizeof(nc->swing_state));
   pointer_wrap_do(p, &nc->tilt_state, sizeof(nc->tilt_state));
   pointer_wrap_do(p, &nc->shake_state, sizeof(nc->shake_state));
}

static const wm_extension_ops_t nunchuk_ops = {
      wm_encrypted_extension_read_device_detect_pin,
      nunchuk_reset,
      nunchuk_do_state,
      nunchuk_build_desired_state,
      nunchuk_update,
      wm_encrypted_extension_destroy,
};

wm_extension_t *wm_nunchuk_new(void)
{
   wm_nunchuk_t *const nc = (wm_nunchuk_t *)calloc(1, sizeof(*nc));
   wm_extension_t *extension;
   cemu_group_t *group;

   if (!nc)
      abort();
   extension = &nc->base.base;
   wm_encrypted_extension_init(&nc->base, &nunchuk_ops, "Nunchuk", false);

   /* buttons */
   nc->buttons = wm_extension_add_buttons(extension, "Buttons");
   cemu_group_add_input(nc->buttons, CEMU_DO_NOT_TRANSLATE, "C", "C");
   cemu_group_add_input(nc->buttons, CEMU_DO_NOT_TRANSLATE, "Z", "Z");

   /* stick */
   group = cemu_group_alloc();
   cemu_octagon_analog_stick_init(group, "Stick", "Stick",
                                  (ControlState)STICK_GATE_RADIUS / STICK_RADIUS);
   nc->stick = wm_extension_add_group(extension, group);

   /* Shake
    * Inverse the default intensity so shake is opposite that of wiimote.
    * This is needed by Donkey Kong Country Returns for proper shake action detection. */
   group = cemu_group_alloc();
   cemu_shake_init(group, "Shake", -1);
   nc->shake = wm_extension_add_group(extension, group);

   /* tilt */
   group = cemu_group_alloc();
   cemu_tilt_init(group, "Tilt");
   nc->tilt = wm_extension_add_group(extension, group);

   /* swing */
   group = cemu_group_alloc();
   cemu_force_init(group, "Swing");
   nc->swing = wm_extension_add_group(extension, group);

   /* accelerometer */
   group = cemu_group_alloc();
   cemu_imu_accelerometer_init(group, "IMUAccelerometer", "Accelerometer");
   nc->imu_accelerometer = wm_extension_add_group(extension, group);

   return extension;
}

cemu_group_t *wm_nunchuk_get_group(wm_extension_t *extension, enum wm_nunchuk_group group)
{
   wm_nunchuk_t *const nc = (wm_nunchuk_t *)extension;
   switch (group)
   {
      case WM_NUNCHUK_GROUP_BUTTONS:
         return nc->buttons;
      case WM_NUNCHUK_GROUP_STICK:
         return nc->stick;
      case WM_NUNCHUK_GROUP_TILT:
         return nc->tilt;
      case WM_NUNCHUK_GROUP_SWING:
         return nc->swing;
      case WM_NUNCHUK_GROUP_SHAKE:
         return nc->shake;
      case WM_NUNCHUK_GROUP_IMU_ACCELEROMETER:
         return nc->imu_accelerometer;
      default:
         return NULL;
   }
}

void wm_nunchuk_load_defaults(wm_extension_t *extension)
{
#ifndef ANDROID
   wm_nunchuk_t *const nc = (wm_nunchuk_t *)extension;
   static const cemu_stick_gate_t square_gate = {CEMU_GATE_SQUARE, 1.0};
   int i;

   /* Stick */
   cemu_group_set_control_expression(nc->stick, 0, "W"); /* up */
   cemu_group_set_control_expression(nc->stick, 1, "S"); /* down */
   cemu_group_set_control_expression(nc->stick, 2, "A"); /* left */
   cemu_group_set_control_expression(nc->stick, 3, "D"); /* right */

   /* Because our defaults use keyboard input, set calibration shape to a square. */
   cemu_reshape_set_calibration_from_gate(nc->stick, &square_gate);

   /* Buttons */
#ifdef _WIN32
   cemu_group_set_control_expression(nc->buttons, 0, "LCONTROL"); /* C */
   cemu_group_set_control_expression(nc->buttons, 1, "LSHIFT");   /* Z */
#elif __APPLE__
   cemu_group_set_control_expression(nc->buttons, 0, "`Left Control`"); /* C */
   cemu_group_set_control_expression(nc->buttons, 1, "`Left Shift`");   /* Z */
#else
   cemu_group_set_control_expression(nc->buttons, 0, "Control_L"); /* C */
   cemu_group_set_control_expression(nc->buttons, 1, "Shift_L");   /* Z */
#endif

   /* Shake */
   for (i = 0; i < 3; ++i)
   {
#ifdef __APPLE__
      cemu_group_set_control_expression(nc->shake, i, "`Middle Click`");
#else
      cemu_group_set_control_expression(nc->shake, i, "`Click 2`");
#endif
   }
#else
   (void)extension;
#endif
}
