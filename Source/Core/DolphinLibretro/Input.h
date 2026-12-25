/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DOLPHIN_LIBRETRO_INPUT_H
#define DOLPHIN_LIBRETRO_INPUT_H

#include <boolean.h>
#include <libretro.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The core's controller ids, beside libretro's own */
#define RETRO_DEVICE_WIIMOTE RETRO_DEVICE_JOYPAD
#define RETRO_DEVICE_WIIMOTE_SW ((2 << 8) | RETRO_DEVICE_JOYPAD)
#define RETRO_DEVICE_WIIMOTE_NC ((3 << 8) | RETRO_DEVICE_JOYPAD)
#define RETRO_DEVICE_WIIMOTE_CC ((4 << 8) | RETRO_DEVICE_JOYPAD)
#define RETRO_DEVICE_WIIMOTE_CC_PRO ((5 << 8) | RETRO_DEVICE_JOYPAD)
#define RETRO_DEVICE_GC_ON_WII ((6 << 8) | RETRO_DEVICE_JOYPAD)
#define RETRO_DEVICE_REAL_WIIMOTE ((6 << 8) | RETRO_DEVICE_NONE)
#define RETRO_DEVICE_WIIMOTE_MP ((7 << 8) | RETRO_DEVICE_JOYPAD)
#define RETRO_DEVICE_WIIMOTE_MP_SW ((8 << 8) | RETRO_DEVICE_JOYPAD)
#define RETRO_DEVICE_WIIMOTE_MP_NC ((9 << 8) | RETRO_DEVICE_JOYPAD)
#define RETRO_DEVICE_WIIMOTE_MP_CC ((10 << 8) | RETRO_DEVICE_JOYPAD)
#define RETRO_DEVICE_WIIMOTE_MP_CC_PRO ((11 << 8) | RETRO_DEVICE_JOYPAD)
/* a Game Boy Advance on the link cable, on a GameCube port */
#define RETRO_DEVICE_GBA ((12 << 8) | RETRO_DEVICE_JOYPAD)

/* Ports 5 to 8 are GameCube controllers on a Wii. Only the first four have sensors. */
#define LIBRETRO_INPUT_PORTS 8
#define LIBRETRO_INPUT_SENSOR_PORTS 4

/* The frontend's input callback, and its rumble */
extern retro_input_state_t libretro_input_state_cb;
extern struct retro_rumble_interface libretro_input_rumble;

/* The sensors' readings as one-sided pairs, x, y and z, for the expression parser, which clamps
 * a control to 0 and above; where the VR controller points: right, left, down and up. */
extern double libretro_input_accel_pos[LIBRETRO_INPUT_SENSOR_PORTS][3];
extern double libretro_input_accel_neg[LIBRETRO_INPUT_SENSOR_PORTS][3];
extern double libretro_input_gyro_pos[LIBRETRO_INPUT_SENSOR_PORTS][3];
extern double libretro_input_gyro_neg[LIBRETRO_INPUT_SENSOR_PORTS][3];
extern double libretro_input_point[LIBRETRO_INPUT_SENSOR_PORTS][4];

/* Whether the port's Wiimote takes its motion and pointer from the VR controller */
bool libretro_input_uses_vr_motion(unsigned port);
/* The VR controller's motion for the port's Wiimote: acceleration in m/s^2 and rotation in rad/s
 * in the Wiimote's axes (+X left, +Y back, +Z up), and the pointer within -1 to 1 */
void libretro_input_set_vr_motion(unsigned port, const float accel[3], const float gyro[3],
                                  const float point[2]);
/* All of it on the frontend's thread. The core loads a game: its controllers, before the console is
 * known, and what goes by the console, once that is. */
void libretro_input_init(void);
void libretro_input_init_ports(void);
void libretro_input_shutdown(void);
/* The first retro_run: turns on the sensors, and sets up each port */
void libretro_input_init_sensors(void);
/* retro_run, before the frame: reads what the frontend has */
void libretro_input_update(void);
/* retro_run: the options for the controllers that changed; the others are let be */
void libretro_input_apply_options(void);
/* Sets every port up again */
void libretro_input_reset_ports(void);
/* retro_run, with the Bluetooth passthrough: F12 is the module's sync button */
void libretro_input_poll_sync_button(void);
/* retro_run, after the frame: records the field that was run, with so many of them a second */
void libretro_input_poll_microphones(double field_rate);

/* The backend the frontend's devices are listed under */
#define LIBRETRO_INPUT_SOURCE "Libretro"
/* The name a libretro device type is listed under */
const char *libretro_input_device_name(unsigned device);
/* Lists the port's joypad, analog sticks, mouse and pointer */
void libretro_input_add_port_devices(unsigned port);
void libretro_input_add_keyboard_device(void);
/* Lists the port's gyroscope, accelerometer and VR pointer */
void libretro_input_add_sensor_device(unsigned port);
/* retro_run, after poll_cb: reads every input of the frontend's devices */
void libretro_input_poll_devices(void);
/* retro_run: hands the frontend the rumble the emulation asked for */
void libretro_input_flush_devices(void);
/* The port's rumble off, whatever the emulation asked for before */
void libretro_input_stop_rumble(unsigned port);

RETRO_END_DECLS

#endif
