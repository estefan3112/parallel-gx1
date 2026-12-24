/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DOLPHIN_LIBRETRO_INPUT_C_H
#define DOLPHIN_LIBRETRO_INPUT_C_H

#include <boolean.h>
#include <libretro.h>
#include <retro_common_api.h>
#include <retro_inline.h>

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

/* The same remote with the dongle taken off, so everything downstream stays written against
 * the five original ids. */
static INLINE unsigned libretro_input_wiimote_base_device(unsigned device)
{
   switch (device)
   {
      case RETRO_DEVICE_WIIMOTE_MP:
         return RETRO_DEVICE_WIIMOTE;
      case RETRO_DEVICE_WIIMOTE_MP_SW:
         return RETRO_DEVICE_WIIMOTE_SW;
      case RETRO_DEVICE_WIIMOTE_MP_NC:
         return RETRO_DEVICE_WIIMOTE_NC;
      case RETRO_DEVICE_WIIMOTE_MP_CC:
         return RETRO_DEVICE_WIIMOTE_CC;
      case RETRO_DEVICE_WIIMOTE_MP_CC_PRO:
         return RETRO_DEVICE_WIIMOTE_CC_PRO;
      default:
         return device;
   }
}

/* Whether this device id carries a MotionPlus dongle */
static INLINE bool libretro_input_wiimote_has_motion_plus(unsigned device)
{
   return libretro_input_wiimote_base_device(device) != device;
}

/* Only 4 ports have sensors, but there are up to 8 with GameCube controllers on a Wii */
#define LIBRETRO_INPUT_PORTS 8

enum libretro_input_sensor
{
   LIBRETRO_INPUT_ACCELEROMETER = 0,
   LIBRETRO_INPUT_GYRO,
   LIBRETRO_INPUT_SENSOR_COUNT
};

/* The frontend's input callbacks and interfaces */
extern retro_input_poll_t libretro_input_poll_cb;
extern retro_input_state_t libretro_input_state_cb;
extern struct retro_rumble_interface libretro_input_rumble;
extern struct retro_sensor_interface libretro_input_sensor_interface;

/* Each port's device, after the Wiimote device option, and what the frontend set */
extern unsigned libretro_input_types[LIBRETRO_INPUT_PORTS];
extern unsigned libretro_input_frontend_types[LIBRETRO_INPUT_PORTS];
/* The ports in use: 4, or 8 with the GameCube controllers on ports 5-8 of a Wii */
extern int libretro_input_port_max;
extern bool libretro_input_sensor_enabled[LIBRETRO_INPUT_PORTS][LIBRETRO_INPUT_SENSOR_COUNT];
/* Player 1's Wiimote is driven by the right VR controller (VR mode on at boot). */
extern bool libretro_input_vr_motion;

/* The sensors' readings as one-sided pairs, x, y and z, for the expression parser, which clamps
 * a control to 0 and above; where the VR controller points: right, left, down and up. */
extern double libretro_input_accel_pos[LIBRETRO_INPUT_PORTS][3];
extern double libretro_input_accel_neg[LIBRETRO_INPUT_PORTS][3];
extern double libretro_input_gyro_pos[LIBRETRO_INPUT_PORTS][3];
extern double libretro_input_gyro_neg[LIBRETRO_INPUT_PORTS][3];
extern double libretro_input_point[LIBRETRO_INPUT_PORTS][4];

/* Whether the port's Wiimote takes its motion and pointer from the VR controller */
bool libretro_input_uses_vr_motion(unsigned port);
/* The VR controller's motion for the port's Wiimote: acceleration in m/s^2 and rotation in rad/s
 * in the Wiimote's axes (+X left, +Y back, +Z up), and the pointer within -1 to 1 */
void libretro_input_set_vr_motion(unsigned port, const float accel[3], const float gyro[3],
                                  const float point[2]);
/* Reads the port's accelerometer and gyroscope from the frontend */
void libretro_input_update_accelerometer(unsigned port);
void libretro_input_update_gyro(unsigned port);
/* The GameCube microphone's hotkey, read for each GameCube port */
void libretro_input_update_gc_mic_buttons(void);

/* The device the Wiimote device option puts on a Wii port, or the frontend's choice when the
 * option leaves it to each port */
unsigned libretro_input_wii_port_device(unsigned device, bool alt_gc_ports);
/* Tells the frontend every port's buttons */
void libretro_input_update_descriptors(void);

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

RETRO_END_DECLS

#endif
