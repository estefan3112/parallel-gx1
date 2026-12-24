/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_WIIMOTEEMU_MOTIONPLUS_H
#define CORE_HW_WIIMOTEEMU_MOTIONPLUS_H

#include <stdint.h>

#include <retro_common_api.h>

#include "Common/Matrix.h"
#include "Core/HW/WiimoteEmu/Extension/Extension.h"
#include "Core/HW/WiimoteEmu/ExtensionPort.h"
#include "Core/HW/WiimoteEmu/I2CBus.h"

RETRO_BEGIN_DECLS

/* Note: Disabled is an M+ enabled with no passthrough. Maybe there is a better name. */
#define WM_MP_PASSTHROUGH_DISABLED 0x04
#define WM_MP_PASSTHROUGH_NUNCHUK 0x05
#define WM_MP_PASSTHROUGH_CLASSIC 0x07

/* The challenge's progress at 0xF7 */
/* Note: This is not a value seen on a real M+.
 * Used to emulate activation state during which the M+ is not responsive. */
#define WM_MP_CHALLENGE_ACTIVATING 0x00
#define WM_MP_CHALLENGE_PREPARING_X 0x02
#define WM_MP_CHALLENGE_PARAMETER_X_READY 0x0e
#define WM_MP_CHALLENGE_PREPARING_Y 0x14
#define WM_MP_CHALLENGE_PARAMETER_Y_READY 0x1a

/* The gyroscope's 14-bit pitch, roll and yaw, and whether each uses slow calibration */
typedef struct wm_motion_plus_data
{
   common_vec3_u16_t gyro;
   common_vec3_bool_t is_slow;
} wm_motion_plus_data_t;

typedef struct wm_motion_plus_register
{
   uint8_t controller_data[21];
   uint8_t unknown_0x15[11];

   /* address 0x20 */
   uint8_t calibration_data[0x20];

   /* address 0x40
    * Data is read from the extension on the passthrough port. */
   uint8_t passthrough_ext_calib[0x10];

   /* address 0x50 */
   uint8_t challenge_data[0x40];

   uint8_t unknown_0x90[0x60];

   /* address 0xF0
    * Writes initialize the M+ to it's default (non-activated) state.
    * Used to deactivate the M+ and activate an attached extension. */
   uint8_t init_trigger;

   /* address 0xF1
    * Value is either 0 or 1. */
   uint8_t challenge_type;

   /* address 0xF2
    * Games write 0x00 here to start and stop calibration. */
   uint8_t calibration_trigger;

   /* address 0xF3 */
   uint8_t unknown_0xf3[3];

   /* address 0xF6
    * Value is taken from the extension on the passthrough port. */
   uint8_t passthrough_ext_id_4;

   /* address 0xF7
    * Games read this value to know when the data at 0x50 is ready.
    * Value is 0x02 upon activation. (via a write to 0xfe)
    * Real M+ changes this value to 0x4, 0x8, 0xc, and finally 0xe.
    * Games then trigger a 2nd stage via a write to 0xf1.
    * Real M+ changes this value to 0x14, 0x18, and finally 0x1a.
    * Note: We don't progress like this. We jump to the final value as soon as possible. */
   uint8_t challenge_state;

   /* address 0xF8
    * Values are taken from the extension on the passthrough port. */
   uint8_t passthrough_ext_id_0;
   uint8_t passthrough_ext_id_5;

   /* address 0xFA */
   uint8_t ext_identifier[6];
} wm_motion_plus_register_t;

/* The MotionPlus between the Wii Remote and its extension */
typedef struct wm_motion_plus
{
   wm_extension_t base;
   wm_motion_plus_register_t reg;
   /* Used for timing of activation, deactivation, and preparation of challenge values. */
   uint8_t progress_timer;
   /* The port on the end of the motion plus: */
   wm_i2c_bus_t i2c_bus;
   wm_extension_port_t extension_port;
} wm_motion_plus_t;

/* In the Wii Remote's own storage */
void wm_motion_plus_init(wm_motion_plus_t *mp);
void wm_motion_plus_deinit(wm_motion_plus_t *mp);

/* The vector is interpreted as radians/s about the x,y,z axes following the "right-hand rule". */
wm_motion_plus_data_t wm_motion_plus_gyroscope_data(common_vec3_t angular_velocity);
wm_motion_plus_data_t wm_motion_plus_default_gyroscope_data(void);

void wm_motion_plus_prepare_input(wm_motion_plus_t *mp,
                                  const wm_motion_plus_data_t *gyroscope_data);

RETRO_END_DECLS

#endif
