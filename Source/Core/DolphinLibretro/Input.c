/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DolphinLibretro/Input.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/CommonPaths.h"
#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/IniData.h"
#include "Common/Logging/LogC.h"
#include "Common/PathList.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/WiimoteSettings.h"
#include "Core/ConfigManager.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/EXI/EXI_Device.h"
#include "Core/HW/EXI/EXI_DeviceMic.h"
#include "Core/HW/GBAPad.h"
#include "Core/HW/GCKeyboard.h"
#include "Core/HW/GCPad.h"
#include "Core/HW/SI/SI_Device.h"
#include "Core/HW/Wiimote.h"
#include "Core/HW/WiimoteEmu/Extension/Classic.h"
#include "Core/HW/WiimoteEmu/Extension/Nunchuk.h"
#include "Core/HW/WiimoteEmu/WiimoteEmu.h"
#include "Core/IOS/USB/Bluetooth/BluetoothReal.h"
#include "Core/IOS/USB/Emulated/UsbMicrophone.h"
#include "Core/SystemC.h"
#include "DolphinLibretro/Common/GlobalsC.h"
#include "DolphinLibretro/Common/OptionsC.h"
#include "DolphinLibretro/GBPlayerHLE.h"
#include "DolphinLibretro/VR.h"
#include "InputCommon/ControllerInterface/ControllerInterface.h"
#include "InputCommon/GCAdapter.h"
#include "InputCommon/InputConfig.h"
#include "InputCommon/InputProfile.h"

#define LOG_WARNING COMMON_LOG_LWARNING, COMMON_LOG_BOOT, __FILE__, __LINE__
#define LOG_INFO    COMMON_LOG_LINFO, COMMON_LOG_BOOT, __FILE__, __LINE__

/* Room for a device's name as a mapping's expression has it, "Libretro/<port>/<device>", and for
 * an expression */
#define DEVICE_NAME_SIZE 64
#define EXPRESSION_SIZE  512

/* Of the core's four Wii Remotes, or GameCube controllers */
#define CONTROLLERS 4

/* What of a port's mappings the options change, one bit each */
enum
{
   MAP_IR_MODE        = 1 << 0,
   MAP_IR_OFFSET      = 1 << 1,
   MAP_IR_YAW         = 1 << 2,
   MAP_IR_PITCH       = 1 << 3,
   MAP_IR_DEADZONE    = 1 << 4,
   MAP_IR_MODIFIER    = 1 << 5,
   MAP_IR_PASSTHROUGH = 1 << 6,
   MAP_SWING_MODIFIER = 1 << 7,
   MAP_SWING_ANGLE    = 1 << 8,
   MAP_SIDEWAYS       = 1 << 9,
   MAP_UPRIGHT        = 1 << 10,
   MAP_RUMBLE         = 1 << 11,
   MAP_GC_MIC         = 1 << 12
};

/* The settings of the remote's groups that are set here, by their places */
enum
{
   POINT_DEADZONE = 0,
   POINT_VERTICAL_OFFSET,
   POINT_YAW,
   POINT_PITCH,
   POINT_RELATIVE,
   POINT_AUTO_HIDE
};
enum
{
   OPTION_SPEAKER_PAN = 0,
   OPTION_BATTERY,
   OPTION_UPRIGHT,
   OPTION_SIDEWAYS
};

enum
{
   SENSOR_ACCELEROMETER = 0,
   SENSOR_GYRO,
   SENSOR_COUNT
};

retro_input_state_t libretro_input_state_cb;
struct retro_rumble_interface libretro_input_rumble;
static retro_input_poll_t s_poll_cb;
static struct retro_sensor_interface s_sensors;

/* Each port's device: what the frontend set, and that after the Wii Remote device option */
static unsigned s_frontend_types[LIBRETRO_INPUT_PORTS];
static unsigned s_types[LIBRETRO_INPUT_PORTS];
/* The controllers are there from init to shutdown; a port set outside of that is set up by
 * libretro_input_init_ports */
static bool s_are_ports_ready;
static bool s_is_port_pending[LIBRETRO_INPUT_PORTS];
/* The ports in use: 4, or 8 with the GameCube controllers on ports 5 to 8 of a Wii */
static unsigned s_port_max;
static bool s_is_initialized;
/* Until the first retro_run */
static bool s_is_sensor_init_pending;
static bool s_is_sensor_enabled[LIBRETRO_INPUT_SENSOR_PORTS][SENSOR_COUNT];
/* The port's device for them is listed */
static bool s_has_sensor_device[LIBRETRO_INPUT_SENSOR_PORTS];
/* Player 1's Wii Remote is driven by the right VR controller (VR was on at boot) */
static bool s_vr_motion;

double libretro_input_accel_pos[LIBRETRO_INPUT_SENSOR_PORTS][3];
double libretro_input_accel_neg[LIBRETRO_INPUT_SENSOR_PORTS][3];
double libretro_input_gyro_pos[LIBRETRO_INPUT_SENSOR_PORTS][3];
double libretro_input_gyro_neg[LIBRETRO_INPUT_SENSOR_PORTS][3];
double libretro_input_point[LIBRETRO_INPUT_SENSOR_PORTS][4];

static const struct retro_input_descriptor descGC[] = {
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "Left"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "Up"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "Down"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Right"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "B"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "A"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, "X"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y, "Y"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2, "L"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2, "R"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3, "L-Analog"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3, "R-Analog"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R, "Z"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L, "Triforce - Test"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "Triforce - Coin"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "Start"},
      {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X,
       "Control Stick X"},
      {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y,
       "Control Stick Y"},
      {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X,
       "C Buttons X"},
      {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y,
       "C Buttons Y"},
      {0},
};

static const struct retro_input_descriptor descGBA[] = {
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "Left"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "Up"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "Down"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Right"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "B"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "A"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L, "L"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R, "R"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "Select"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "Start"},
      {0},
};

static const struct retro_input_descriptor descWiimoteCC[] = {
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "Left"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "Up"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "Down"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Right"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "B"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "A"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, "X"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y, "Y"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2, "L"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2, "R"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L, "ZL"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R, "ZR"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3, "Home"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "+"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "-"},
      {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X,
       "Left Stick X"},
      {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y,
       "Left Stick Y"},
      {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X,
       "Right Stick X"},
      {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y,
       "Right Stick Y"},
      {0},
};

static const struct retro_input_descriptor descWiimoteCCPro[] = {
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "Left"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "Up"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "Down"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Right"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "B"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "A"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, "X"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y, "Y"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2, "ZL"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2, "ZR"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L, "L"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R, "R"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3, "Home"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "+"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "-"},
      {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X,
       "Left Stick X"},
      {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y,
       "Left Stick Y"},
      {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X,
       "Right Stick X"},
      {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y,
       "Right Stick Y"},
      {0},
};

static const struct retro_input_descriptor descWiimote[] = {
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "Left"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "Up"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "Down"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Right"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "B"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "A"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, "1"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y, "2"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2, "Shake Wiimote"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "+"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "-"},
      /* {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3, "Sideways Toggle"}, // see:
         HOTKEY_SIDEWAYS_TOGGLE */
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3, "Home"},
      {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X,
       "Tilt Left/Right"},
      {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y,
       "Tilt Forward/Backward"},
      {0},
};

static const struct retro_input_descriptor descWiimoteSideways[] = {
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "Left"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "Up"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "Down"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Right"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "1"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "2"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, "A"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y, "B"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2, "Shake Wiimote"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "+"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "-"},
      /* {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3, "Sideways Toggle"}, // see:
         HOTKEY_SIDEWAYS_TOGGLE */
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3, "Home"},
      {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X,
       "Tilt Left/Right"},
      {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y,
       "Tilt Forward/Backward"},
      {0},
};

static const struct retro_input_descriptor descWiimoteNunchuk[] = {
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "Left"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "Up"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "Down"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Right"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "B"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "A"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, "C"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y, "Z"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L, "-"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R, "+"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2, "Shake Wiimote"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2, "Shake Nunchuk"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "1"},
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "2"},
      /* {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3, "Sideways Toggle"}, */
      {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3, "Home"},
      {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X,
       "Nunchuk Stick X"},
      {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y,
       "Nunchuk Stick Y"},
      {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X,
       "Tilt Left/Right"},
      {0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y,
       "Tilt Forward/Backward"},
      {0},
};

/* The directions of the frontend's two sticks and its pointer: up, down, left, right */
static const char *const s_left_stick[4]  = { "Y0-", "Y0+", "X0-", "X0+" };
static const char *const s_right_stick[4] = { "Y1-", "Y1+", "X1-", "X1+" };

/* The same remote with the dongle taken off, so everything downstream stays written against
 * the five original ids. */
static unsigned wiimote_base_device(unsigned device)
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
static bool wiimote_has_motion_plus(unsigned device)
{
   return wiimote_base_device(device) != device;
}

void retro_set_input_poll(retro_input_poll_t cb)
{
   s_poll_cb = cb;
   gbp_hle_set_input_poll(cb);
}

void retro_set_input_state(retro_input_state_t cb)
{
   libretro_input_state_cb = cb;
   gbp_hle_set_input_state(cb);
}

bool libretro_input_uses_vr_motion(unsigned port)
{
   return s_vr_motion && port == 0;
}

/* The part of a reading on one side of zero: 0 for the other side, and for NaN. */
static float input_positive_part(float x)
{
   return x > 0.0f ? x : 0.0f;
}

void libretro_input_set_vr_motion(unsigned port, const float accel[3], const float gyro[3],
                                  const float point[2])
{
   int i;
   for (i = 0; i < 3; i++)
   {
      libretro_input_accel_pos[port][i] = input_positive_part(accel[i]);
      libretro_input_accel_neg[port][i] = input_positive_part(-accel[i]);
      libretro_input_gyro_pos[port][i] = input_positive_part(gyro[i]);
      libretro_input_gyro_neg[port][i] = input_positive_part(-gyro[i]);
   }
   libretro_input_point[port][0] = input_positive_part(point[0]);
   libretro_input_point[port][1] = input_positive_part(-point[0]);
   libretro_input_point[port][2] = input_positive_part(-point[1]);
   libretro_input_point[port][3] = input_positive_part(point[1]);
}

static void update_accelerometer(unsigned port)
{
   const float G = 9.80665f;
   float ax;
   float ay;
   float az;
   if (!s_is_sensor_enabled[port][SENSOR_ACCELEROMETER] ||
       !s_sensors.get_sensor_input || libretro_input_uses_vr_motion(port))
      return;

   /* read raw sensor values */
   ax = s_sensors.get_sensor_input(port, RETRO_SENSOR_ACCELEROMETER_X) * G;
   ay = s_sensors.get_sensor_input(port, RETRO_SENSOR_ACCELEROMETER_Y) * G;
   az = s_sensors.get_sensor_input(port, RETRO_SENSOR_ACCELEROMETER_Z) * G;

   /* Collapsed, so a sideways remote with the dongle fitted still rotates. */
   if (wiimote_base_device(s_types[port]) == RETRO_DEVICE_WIIMOTE_SW)
   {
      const float rx = -ay; /* rotate 90 degrees clockwise */
      const float ry = ax;
      ax = rx;
      ay = ry;
   }

   /* write rotated values */
   libretro_input_accel_pos[port][0] = input_positive_part(ax);
   libretro_input_accel_neg[port][0] = input_positive_part(-ax);
   libretro_input_accel_pos[port][1] = input_positive_part(ay);
   libretro_input_accel_neg[port][1] = input_positive_part(-ay);
   libretro_input_accel_pos[port][2] = input_positive_part(az);
   libretro_input_accel_neg[port][2] = input_positive_part(-az);
}

static void update_gyro(unsigned port)
{
   float gx;
   float gy;
   float gz;
   if (!s_is_sensor_enabled[port][SENSOR_GYRO] ||
       !s_sensors.get_sensor_input || libretro_input_uses_vr_motion(port))
      return;

   /* rad/s about the remote's own axes: +X left, +Y back, +Z up. */
   gx = s_sensors.get_sensor_input(port, RETRO_SENSOR_GYROSCOPE_X);
   gy = s_sensors.get_sensor_input(port, RETRO_SENSOR_GYROSCOPE_Y);
   gz = s_sensors.get_sensor_input(port, RETRO_SENSOR_GYROSCOPE_Z);

   if (wiimote_base_device(s_types[port]) == RETRO_DEVICE_WIIMOTE_SW)
   {
      const float rx = -gy; /* rotate 90 degrees clockwise */
      const float ry = gx;
      gx = rx;
      gy = ry;
   }

   /* Split across a one-sided pair; the expression parser clamps negatives away. */
   libretro_input_gyro_pos[port][0] = input_positive_part(gx);
   libretro_input_gyro_neg[port][0] = input_positive_part(-gx);
   libretro_input_gyro_pos[port][1] = input_positive_part(gy);
   libretro_input_gyro_neg[port][1] = input_positive_part(-gy);
   libretro_input_gyro_pos[port][2] = input_positive_part(gz);
   libretro_input_gyro_neg[port][2] = input_positive_part(-gz);
}

/* The joypad button an option names, or -1 */
static int input_button_id(const char *name)
{
   static const struct
   {
      const char *name;
      int id;
   } buttons[] = {
         {"A", RETRO_DEVICE_ID_JOYPAD_A},         {"B", RETRO_DEVICE_ID_JOYPAD_B},
         {"X", RETRO_DEVICE_ID_JOYPAD_X},         {"Y", RETRO_DEVICE_ID_JOYPAD_Y},
         {"L1", RETRO_DEVICE_ID_JOYPAD_L},        {"R1", RETRO_DEVICE_ID_JOYPAD_R},
         {"L2", RETRO_DEVICE_ID_JOYPAD_L2},       {"R2", RETRO_DEVICE_ID_JOYPAD_R2},
         {"L3", RETRO_DEVICE_ID_JOYPAD_L3},       {"R3", RETRO_DEVICE_ID_JOYPAD_R3},
         {"Start", RETRO_DEVICE_ID_JOYPAD_START}, {"Select", RETRO_DEVICE_ID_JOYPAD_SELECT},
   };
   unsigned i;
   for (i = 0; i < sizeof(buttons) / sizeof(buttons[0]); i++)
   {
      if (!strcmp(name, buttons[i].name))
         return buttons[i].id;
   }
   return -1;
}

static void update_gc_mic_buttons(void)
{
   int button;
   int i;
   if (core_system_is_wii() || !libretro_has_microphone_support ||
       !libretro_options_get_cached_bool(libretro_option_sysconf_gc_enable_gamecube_mic, false))
      return;

   button = input_button_id(libretro_options_get_cached_string(
         libretro_option_sysconf_gc_hotkey_activate_microphone, ""));
   for (i = 0; i < 4; i++)
      libretro_gc_mic_button[i] =
            button >= 0 ? libretro_input_state_cb(i, RETRO_DEVICE_JOYPAD, 0, button) != 0 : false;
}

static unsigned wii_port_device(unsigned device, bool alt_gc_ports)
{
   static const struct
   {
      const char *name;
      unsigned id;
   } devices[] = {
         {"upright", RETRO_DEVICE_WIIMOTE},
         {"sideways", RETRO_DEVICE_WIIMOTE_SW},
         {"nunchuk", RETRO_DEVICE_WIIMOTE_NC},
         {"classic", RETRO_DEVICE_WIIMOTE_CC},
         {"classic_pro", RETRO_DEVICE_WIIMOTE_CC_PRO},
         {"motionplus", RETRO_DEVICE_WIIMOTE_MP},
         {"motionplus_sideways", RETRO_DEVICE_WIIMOTE_MP_SW},
         {"motionplus_nunchuk", RETRO_DEVICE_WIIMOTE_MP_NC},
         {"motionplus_classic", RETRO_DEVICE_WIIMOTE_MP_CC},
         {"motionplus_classic_pro", RETRO_DEVICE_WIIMOTE_MP_CC_PRO},
         {"real", RETRO_DEVICE_REAL_WIIMOTE},
         {"gamecube", RETRO_DEVICE_GC_ON_WII},
   };
   const char *choice =
         libretro_options_get_cached_string(libretro_option_wiimote_default_device, "");
   unsigned i;

   for (i = 0; i < sizeof(devices) / sizeof(devices[0]); i++)
   {
      /* With the alternative GC ports, GameCube controllers have ports 5-8 to themselves. */
      if (!strcmp(choice, devices[i].name) &&
          !(devices[i].id == RETRO_DEVICE_GC_ON_WII && alt_gc_ports))
         return devices[i].id;
   }
   return device;
}

/* Every port's descriptors and the terminator: eight ports, none with more than 32. */
#define ALL_DESCS_MAX (8 * 32 + 1)
static struct retro_input_descriptor s_all_descs[ALL_DESCS_MAX];

static void update_descriptors(void)
{
   const bool is_wii = core_system_is_wii();
   unsigned count = 0;
   unsigned i;

   for (i = 0; i < s_port_max; i++)
   {
      const struct retro_input_descriptor *desc;
      int j;

      /* The dongle adds no buttons, so a MotionPlus id wants its twin's descriptors. */
      switch (wiimote_base_device(s_types[i]))
      {
         case RETRO_DEVICE_WIIMOTE_SW:
            desc = descWiimoteSideways;
            break;
         case RETRO_DEVICE_WIIMOTE_NC:
            desc = descWiimoteNunchuk;
            break;
         case RETRO_DEVICE_WIIMOTE_CC:
            desc = descWiimoteCC;
            break;
         case RETRO_DEVICE_WIIMOTE_CC_PRO:
            desc = descWiimoteCCPro;
            break;
         case RETRO_DEVICE_REAL_WIIMOTE:
         case RETRO_DEVICE_NONE:
            continue;
         case RETRO_DEVICE_GC_ON_WII:
            desc = descGC;
            break;
         case RETRO_DEVICE_GBA:
            desc = descGBA;
            break;
         default:
            desc = (!is_wii || i > 3) ? descGC : descWiimote;
            break;
      }

      for (j = 0; desc[j].description != NULL && count < ALL_DESCS_MAX - 1; j++)
      {
         s_all_descs[count] = desc[j];
         s_all_descs[count].port = i;
         count++;
      }
   }

   memset(&s_all_descs[count], 0, sizeof(s_all_descs[count]));

   if (!libretro_environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, s_all_descs))
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_COMMON, __FILE__, __LINE__,
                 "RetroArch does not support RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS.");
}

/* ---- The mappings */

static bool option_bool(const char *key)
{
   return libretro_options_get_cached_bool(key, false);
}

static int option_int(const char *key)
{
   return libretro_options_get_cached_int(key, 0);
}

static const char *option_text(const char *key)
{
   return libretro_options_get_cached_string(key, "");
}

/* A hotkey option as an expression: none where it is off */
static const char *option_hotkey(const char *key)
{
   const char *const text = option_text(key);
   return strcmp(text, MODIFIER_DISABLED_CONTROL) ? text : "";
}

static bool has_alt_gc_ports(void)
{
   return core_system_is_wii() && option_bool(libretro_option_sysconf_alt_gc_ports_on_wii);
}

static void qualified_name(char *out, unsigned port, unsigned device)
{
   snprintf(out, DEVICE_NAME_SIZE, "%s/%u/%s", LIBRETRO_INPUT_SOURCE, port,
         libretro_input_device_name(device));
}

/* Sets the group's control to the expression format makes */
static void bind(cemu_group_t *group, int index, const char *format, ...)
#if defined(__GNUC__) && !defined(__MINGW32__)
   __attribute__((format(printf, 3, 4)))
#endif
   ;
static void bind(cemu_group_t *group, int index, const char *format, ...)
{
   char expression[EXPRESSION_SIZE];
   va_list args;
   va_start(args, format);
   vsnprintf(expression, sizeof(expression), format, args);
   va_end(args);
   cemu_group_set_control_expression(group, index, expression);
}

/* The first controls of the group, each to its expression */
static void bind_all(cemu_group_t *group, const char *const *expressions, int count)
{
   int i;
   for (i = 0; i < count; i++)
      cemu_group_set_control_expression(group, i, expressions[i]);
}

static void unbind_all(cemu_group_t *group, int count)
{
   int i;
   for (i = 0; i < count; i++)
      cemu_group_set_control_expression(group, i, "");
}

/* The same, to inputs of a device */
static void bind_device(cemu_group_t *group, const char *device, const char *const *inputs,
      int count)
{
   int i;
   for (i = 0; i < count; i++)
      bind(group, i, "`%s:%s`", device, inputs[i]);
}

/* "<modifier> & <expression>", or the expression alone without one: only while it is held */
static void add_modifier(char *out, const char *modifier, const char *expression)
{
   if (!*modifier || !strcmp(modifier, MODIFIER_NO_MODIFIER))
      snprintf(out, EXPRESSION_SIZE, "%s", expression);
   else
      snprintf(out, EXPRESSION_SIZE, "%s & %s", modifier, expression);
}

/* The RetroPad's button, or with the default mouse bindings on, that or the mouse's */
static void bind_mouse(cemu_group_t *group, int index, const char *button, const char *mouse,
      const char *mouse_button)
{
   if (libretro_options_get_cached_bool(
            libretro_option_retroarch_core_enable_default_mouse_bindings, true))
      bind(group, index, "%s | `%s:%s`", button, mouse, mouse_button);
   else
      cemu_group_set_control_expression(group, index, button);
}

static cemu_container_t *get_wiimote(unsigned port)
{
   return input_config_controller(wiimotes_config(), (int)port);
}

static void set_default_device(cemu_container_t *container, unsigned port)
{
   char name[DEVICE_NAME_SIZE];
   ciface_device_qualifier_t qualifier;
   qualified_name(name, port, RETRO_DEVICE_JOYPAD);
   ciface_qualifier_from_string(&qualifier, name, strlen(name));
   cemu_controller_set_default_device(input_config_controller_state(container), &qualifier);
}

/* Every mapping taken away, and the port's RetroPad as the default device */
static void clear_controller(cemu_container_t *container, unsigned port)
{
   struct ini_section empty;
   ini_section_init(&empty);
   cemu_controller_load(input_config_controller_state(container), container, &empty);
   ini_section_clear(&empty);
   set_default_device(container, port);
}

static void update_references(cemu_container_t *container)
{
   cemu_controller_update_references(input_config_controller_state(container), container);
}

/* The config's file is written unless it is what the user has set up */
static void save_mappings(input_config_t *config)
{
   if (!option_bool(libretro_option_retroarch_core_save_load_settings))
      input_config_save(config);
}

static bool is_gc_port(unsigned port)
{
   return !core_system_is_wii() || port >= CONTROLLERS || s_types[port] == RETRO_DEVICE_GC_ON_WII;
}

/* The group that rumbles for the port, NULL for none */
static cemu_group_t *get_rumble_group(unsigned port)
{
   if (s_types[port] == RETRO_DEVICE_GBA)
      return NULL;
   if (is_gc_port(port))
      return pad_get_group((int)(port % CONTROLLERS), GC_PAD_GROUP_RUMBLE);
   return wiimote_emu_get_group(get_wiimote(port), WIIMOTE_EMU_GROUP_RUMBLE);
}

static void map_rumble(unsigned port)
{
   cemu_group_t *const group = get_rumble_group(port);
   if (group)
      cemu_group_set_control_expression(group, 0,
            option_bool(libretro_option_sysconf_enable_rumble) ? "Rumble" : "");
}

/* A direction of the pointer, and with a sensor device, the VR controller's too */
static void bind_aim(cemu_group_t *group, int index, const char *expression, const char *sensor)
{
   static const char *const directions[4] = { "PointUp", "PointDown", "PointLeft", "PointRight" };
   if (sensor)
      bind(group, index, "(%s) | `%s:%s`", expression, sensor, directions[index]);
   else
      cemu_group_set_control_expression(group, index, expression);
}

/* What moves the pointer, and what of that swings the remote */
static void map_pointer(cemu_container_t *wm, unsigned port, unsigned device, unsigned maps)
{
   cemu_group_t *const point = wiimote_emu_get_group(wm, WIIMOTE_EMU_GROUP_POINT);
   const int mode            = option_int(libretro_option_wiimote_ir_mode);
   const bool is_stick       = mode == 0 || mode == 1; /* the right one; else the mouse */
   const bool vr_aim         = libretro_input_uses_vr_motion(port) && mode != 0;
   char sensor[DEVICE_NAME_SIZE], analog[DEVICE_NAME_SIZE], pointer[DEVICE_NAME_SIZE];
   char axis[DEVICE_NAME_SIZE * 2];
   char expression[EXPRESSION_SIZE];
   int i;

   snprintf(sensor, sizeof(sensor), "%s/%u/Sensor", LIBRETRO_INPUT_SOURCE, port);
   qualified_name(analog, port, RETRO_DEVICE_ANALOG);
   qualified_name(pointer, port, RETRO_DEVICE_POINTER);

   if (is_stick)
   {
      cemu_group_t *const swing  = wiimote_emu_get_group(wm, WIIMOTE_EMU_GROUP_SWING);
      const char *const modifier = option_text(libretro_option_wiimote_ir_modifier);
      const char *swing_modifier = option_text(libretro_option_wiimote_swing_modifier);
      char not_pointing[DEVICE_NAME_SIZE];

      for (i = 0; i < 4; i++)
      {
         snprintf(axis, sizeof(axis), "`%s:%s`", analog, s_right_stick[i]);
         add_modifier(expression, modifier, axis);
         bind_aim(point, i, expression, vr_aim ? sensor : NULL);
      }

      if (!strcmp(swing_modifier, MODIFIER_DISABLED_CONTROL))
         unbind_all(swing, 4);
      else
      {
         /* Without a modifier of its own it does not swing while the stick points */
         if (       !strcmp(swing_modifier, MODIFIER_NO_MODIFIER)
               && strcmp(modifier, swing_modifier))
         {
            snprintf(not_pointing, sizeof(not_pointing), "!%s", modifier);
            swing_modifier = not_pointing;
         }
         for (i = 0; i < 4; i++)
         {
            snprintf(axis, sizeof(axis), "`%s:%s`", analog, s_right_stick[i]);
            add_modifier(expression, swing_modifier, axis);
            cemu_group_set_control_expression(swing, i, expression);
         }
      }
   }
   else
   {
      for (i = 0; i < 4; i++)
      {
         snprintf(axis, sizeof(axis), "`%s:%s`", pointer, s_left_stick[i]);
         bind_aim(point, i, axis, vr_aim ? sensor : NULL);
      }
      /* The right stick is free, and the left one is the Nunchuk's */
      if ((maps & MAP_IR_MODE) && device == RETRO_DEVICE_WIIMOTE_NC)
         bind_device(wiimote_emu_get_group(wm, WIIMOTE_EMU_GROUP_TILT), analog, s_right_stick, 4);
   }
   cemu_numeric_setting_set_value(point->numeric_settings[POINT_RELATIVE], mode == 0);
   cemu_numeric_setting_set_value(point->numeric_settings[POINT_AUTO_HIDE], is_stick && !vr_aim);
}

/* The frontend has the camera's view: objects on the pointer's indices 0 to 3, with X and Y over
 * its field, pressed for one that is seen. Titles look at the size only to tell noise. */
static void map_passthrough(cemu_container_t *wm, unsigned port)
{
   cemu_group_t *const group = wiimote_emu_get_group(wm, WIIMOTE_EMU_GROUP_IR_PASSTHROUGH);
   const bool is_on          = option_bool(libretro_option_wiimote_ir_passthrough);
   char pointer[DEVICE_NAME_SIZE];
   int i;

   cemu_numeric_setting_set_value(group->enabled_setting, is_on);
   if (!is_on)
   {
      /* It is used where it is on and has anything bound */
      unbind_all(group, 12);
      return;
   }
   qualified_name(pointer, port, RETRO_DEVICE_POINTER);
   for (i = 0; i < 4; i++)
   {
      bind(group, i * 3 + 0, "`%s:X%d+`", pointer, i);
      bind(group, i * 3 + 1, "`%s:Y%d+`", pointer, i);
      bind(group, i * 3 + 2, "`%s:Pressed%d` * 0.2", pointer, i);
   }
}

/* Of an emulated remote only what the options in maps set. device is without a MotionPlus. The
 * references are the caller's to update. */
static void map_wiimote(unsigned port, unsigned device, unsigned maps)
{
   static const struct
   {
      unsigned map;
      int setting;
      const char *option;
   } point_settings[] = {
      { MAP_IR_OFFSET, POINT_VERTICAL_OFFSET, libretro_option_wiimote_ir_offset },
      { MAP_IR_YAW, POINT_YAW, libretro_option_wiimote_ir_yaw },
      { MAP_IR_PITCH, POINT_PITCH, libretro_option_wiimote_ir_pitch },
      { MAP_IR_DEADZONE, POINT_DEADZONE, libretro_option_wiimote_ir_deadzone }
   };
   cemu_container_t *const wm = get_wiimote(port);
   cemu_group_t *group;
   unsigned i;

   if (maps & MAP_RUMBLE)
      map_rumble(port);
   /* With a Classic Controller the remote is not held, and a real one has its own controls */
   if (       device == RETRO_DEVICE_WIIMOTE_CC || device == RETRO_DEVICE_WIIMOTE_CC_PRO
         || device == RETRO_DEVICE_REAL_WIIMOTE)
      return;

   group = wiimote_emu_get_group(wm, WIIMOTE_EMU_GROUP_POINT);
   for (i = 0; i < sizeof(point_settings) / sizeof(point_settings[0]); i++)
   {
      if (maps & point_settings[i].map)
         cemu_numeric_setting_set_value(group->numeric_settings[point_settings[i].setting],
               option_int(point_settings[i].option));
   }
   if (maps & (MAP_IR_MODE | MAP_IR_MODIFIER | MAP_SWING_MODIFIER))
      map_pointer(wm, port, device, maps);
   if (maps & MAP_IR_PASSTHROUGH)
      map_passthrough(wm, port);
   if (maps & MAP_SWING_ANGLE)
      cemu_numeric_setting_set_value(
            wiimote_emu_get_group(wm, WIIMOTE_EMU_GROUP_SWING)->numeric_settings[0],
            option_int(libretro_option_wiimote_swing_angle));

   group = wiimote_emu_get_group(wm, WIIMOTE_EMU_GROUP_HOTKEYS);
   if (maps & MAP_SIDEWAYS)
      cemu_group_set_control_expression(group, 0,
            option_hotkey(libretro_option_wiimote_hotkey_sideways_toggle));
   if (maps & MAP_UPRIGHT)
      cemu_group_set_control_expression(group, 1,
            option_hotkey(libretro_option_wiimote_hotkey_upright_toggle));
}

static void map_gc_mic(unsigned pad)
{
   const char *const button = option_text(libretro_option_sysconf_gc_hotkey_activate_microphone);
   if (libretro_has_microphone_support && !core_system_is_wii() && *button)
      cemu_group_set_control_expression(pad_get_group((int)pad, GC_PAD_GROUP_MIC), 0, button);
}

void libretro_input_apply_options(void)
{
   static const struct
   {
      const char *option;
      unsigned map;
   } options[] = {
      { libretro_option_sysconf_enable_rumble, MAP_RUMBLE },
      { libretro_option_sysconf_gc_hotkey_activate_microphone, MAP_GC_MIC },
      /* a Wii's from here on */
      { libretro_option_wiimote_ir_mode, MAP_IR_MODE },
      { libretro_option_wiimote_ir_offset, MAP_IR_OFFSET },
      { libretro_option_wiimote_ir_yaw, MAP_IR_YAW },
      { libretro_option_wiimote_ir_pitch, MAP_IR_PITCH },
      { libretro_option_wiimote_ir_deadzone, MAP_IR_DEADZONE },
      { libretro_option_wiimote_ir_modifier, MAP_IR_MODIFIER },
      { libretro_option_wiimote_ir_passthrough, MAP_IR_PASSTHROUGH },
      { libretro_option_wiimote_swing_modifier, MAP_SWING_MODIFIER },
      { libretro_option_wiimote_swing_angle, MAP_SWING_ANGLE },
      { libretro_option_wiimote_hotkey_sideways_toggle, MAP_SIDEWAYS },
      { libretro_option_wiimote_hotkey_upright_toggle, MAP_UPRIGHT }
   };
   const bool is_wii    = core_system_is_wii();
   const unsigned count = is_wii ? sizeof(options) / sizeof(options[0]) : 2;
   unsigned maps        = 0;
   bool pads            = false;
   bool wiimotes        = false;
   unsigned i;

   for (i = 0; i < count; i++)
   {
      if (libretro_options_is_updated(options[i].option))
         maps |= options[i].map;
   }
   if (!maps)
      return;

   for (i = 0; i < s_port_max; i++)
   {
      const unsigned device = wiimote_base_device(s_types[i]);

      if (device == RETRO_DEVICE_NONE || device == RETRO_DEVICE_REAL_WIIMOTE
            || device == RETRO_DEVICE_GBA)
         continue;
      if (is_gc_port(i))
      {
         const unsigned pad = i % CONTROLLERS;
         if (!(maps & (MAP_RUMBLE | MAP_GC_MIC)))
            continue;
         if (maps & MAP_RUMBLE)
            map_rumble(i);
         if (maps & MAP_GC_MIC)
            map_gc_mic(pad);
         update_references(input_config_controller(pad_get_config(), (int)pad));
         pads = true;
      }
      else
      {
         map_wiimote(i, device, maps);
         update_references(get_wiimote(i));
         wiimotes = true;
      }
      /* It could be going, with nothing left to turn it off */
      if ((maps & MAP_RUMBLE) && !option_bool(libretro_option_sysconf_enable_rumble))
         libretro_input_stop_rumble(i);
   }
   if (pads)
      save_mappings(pad_get_config());
   if (wiimotes)
      save_mappings(wiimotes_config());
}

/* ---- The ports */

static void set_si_device(unsigned pad, int device)
{
   config_set_int(config_base_or_current(&MAIN_SI_DEVICE[pad].at), &MAIN_SI_DEVICE[pad],
         device);
}

static void set_wiimote_source(unsigned port, wiimote_source_t source)
{
   config_set_int(config_base_or_current(&WIIMOTE_SOURCES[port].at), &WIIMOTE_SOURCES[port],
         (int)source);
   wiimote_set_source(port, source);
}

static void set_up_gc_pad(unsigned port)
{
   static const char *const buttons[]  = { "A", "B", "X", "Y", "R", "Start" };
   static const char *const dpad[]     = { "Up", "Down", "Left", "Right" };
   static const char *const triforce[] = { "L", "L3&R3", "Select" }; /* test, service, coin */
   const unsigned pad                  = port % CONTROLLERS;
   cemu_container_t *const container   = input_config_controller(pad_get_config(), (int)pad);
   cemu_group_t *const triggers        = pad_get_group((int)pad, GC_PAD_GROUP_TRIGGERS);
   char analog[DEVICE_NAME_SIZE];

   qualified_name(analog, port, RETRO_DEVICE_ANALOG);
   if (core_system_is_wii() && port < CONTROLLERS)
      wiimote_set_source(port, WIIMOTE_SOURCE_NONE); /* it is in its place */
   set_si_device(pad, core_system_is_triforce() ? SIDEVICE_AM_BASEBOARD : SIDEVICE_GC_CONTROLLER);

   clear_controller(container, port);
   map_gc_mic(pad);
   bind_all(pad_get_group((int)pad, GC_PAD_GROUP_BUTTONS), buttons, 6);
   bind_all(pad_get_group((int)pad, GC_PAD_GROUP_DPAD), dpad, 4);
   bind_all(pad_get_group((int)pad, GC_PAD_GROUP_TRIFORCE), triforce, 3);
   bind_device(pad_get_group((int)pad, GC_PAD_GROUP_MAIN_STICK), analog, s_left_stick, 4);
   bind_device(pad_get_group((int)pad, GC_PAD_GROUP_C_STICK), analog, s_right_stick, 4);
   /* Pressed all the way, and partly */
   bind(triggers, 0, "`%s:Trigger0+`|(L2&!`%s:Trigger0+`)", analog, analog);
   bind(triggers, 1, "`%s:Trigger1+`|(R2&!`%s:Trigger1+`)", analog, analog);
   bind(triggers, 2, "`%s:Trigger0+`|L3", analog);
   bind(triggers, 3, "`%s:Trigger1+`|R3", analog);
   map_rumble(port);
   /* Always connected */
   cemu_numeric_setting_set_value(
         pad_get_group((int)pad, GC_PAD_GROUP_OPTIONS)->numeric_settings[0], 1);

   update_references(container);
   save_mappings(pad_get_config());
}

/* The emulated GBA on the link cable. The SI puts it on the port on the CPU thread, as it polls. */
static void set_up_gba(unsigned port)
{
   /* L and R are the RetroPad's L2 and R2 */
   static const char *const buttons[] = { "B", "A", "L2", "R2", "Select", "Start" };
   static const char *const dpad[]    = { "Up", "Down", "Left", "Right" };
   cemu_container_t *const container  = input_config_controller(pad_get_gba_config(), (int)port);

   set_si_device(port, SIDEVICE_GC_GBA_EMULATED);
   clear_controller(container, port);
   bind_all(pad_get_gba_group((int)port, GBA_PAD_GROUP_BUTTONS), buttons, 6);
   bind_all(pad_get_gba_group((int)port, GBA_PAD_GROUP_DPAD), dpad, 4);
   update_references(container);
}

/* The section of the file loaded into the remote; false where there is no such file or section */
static bool load_wiimote_from(cemu_container_t *wm, const char *path, const char *name, bool make)
{
   struct ini_data ini;
   struct ini_section *section = NULL;

   ini_data_init(&ini);
   if (ini_data_load(&ini, path, false))
      section = make ? ini_data_section_make_named(&ini, name) : ini_data_section_named(&ini, name);
   if (section)
      cemu_controller_load(input_config_controller_state(wm), wm, section);
   ini_data_free(&ini);
   return section != NULL;
}

/* The first profile the game's ini has for the remote, "WiimoteProfile<n>" in [Controls] */
static bool load_game_profile(cemu_container_t *wm, unsigned port)
{
   struct ini_data game_ini;
   const struct ini_section *controls;
   const char *setting = NULL;
   path_list_t profiles;
   char key[64];
   bool loaded = false;

   snprintf(key, sizeof(key), "%sProfile%u", wiimotes_config()->profile_key, port + 1);
   path_list_init(&profiles);
   ini_data_init(&game_ini);
   core_config_load_game_ini(&game_ini);
   controls = ini_data_section_named(&game_ini, "Controls");
   if (controls)
      setting = ini_section_get(controls, key, strlen(key));
   if (setting)
   {
      char *const directory = input_config_user_profile_directory_path(wiimotes_config());
      input_profile_list_from_setting(setting, directory, &profiles);
      free(directory);
   }
   ini_data_free(&game_ini);
   if (profiles.count)
      loaded = load_wiimote_from(wm, path_list_get(&profiles, 0), "Profile", true);
   path_list_free(&profiles);
   return loaded;
}

/* With the option to keep the user's own mappings on, those: the game's profile, or what the
 * config's file has for the remote. False where there are none. */
static bool load_saved_wiimote(cemu_container_t *wm, unsigned port, unsigned device)
{
   if (!option_bool(libretro_option_retroarch_core_save_load_settings))
      return false;
   if (!load_game_profile(wm, port))
   {
      char path[2048];
      snprintf(path, sizeof(path), "%s%s.ini", common_file_user_path(D_CONFIG_IDX),
            WIIMOTE_INI_NAME);
      if (!load_wiimote_from(wm, path, wm->ops->name(wm), false))
         return false;
   }
   /* Profiles without a device are for the port's */
   set_default_device(wm, port);
   map_wiimote(port, device, MAP_IR_MODE | MAP_IR_OFFSET | MAP_IR_YAW | MAP_IR_PITCH
         | MAP_IR_DEADZONE | MAP_IR_MODIFIER | MAP_SWING_MODIFIER | MAP_SWING_ANGLE | MAP_SIDEWAYS
         | MAP_UPRIGHT | MAP_RUMBLE);
   update_references(wm);
   input_config_save(wiimotes_config());
   return true;
}

static void map_classic(cemu_container_t *wm, unsigned port, bool is_pro)
{
   /* A, B, X, Y, ZL, ZR, -, +, Home. The Pro's L and R are where the other's ZL and ZR are, and
    * no analog ones. */
   static const char *const buttons[2][9] = {
      { "A", "B", "X", "Y", "L", "R", "Select", "Start", "R3" },
      { "A", "B", "X", "Y", "L2", "R2", "Select", "Start", "R3" }
   };
   static const char *const dpad[]         = { "Up", "Down", "Left", "Right" };
   static const char *const triggers[]     = { "Trigger0+", "Trigger1+", "Trigger0+", "Trigger1+" };
   static const char *const pro_triggers[] = { "L", "R" };
   wm_extension_t *const classic = wiimote_emu_get_extension(wm, WM_EXTENSION_CLASSIC);
   cemu_group_t *const group     = wm_classic_get_group(classic, WM_CLASSIC_GROUP_TRIGGERS);
   char analog[DEVICE_NAME_SIZE];

   qualified_name(analog, port, RETRO_DEVICE_ANALOG);
   bind_all(wm_classic_get_group(classic, WM_CLASSIC_GROUP_BUTTONS), buttons[is_pro], 9);
   bind_all(wm_classic_get_group(classic, WM_CLASSIC_GROUP_DPAD), dpad, 4);
   if (is_pro)
      bind_all(group, pro_triggers, 2);
   else
      bind_device(group, analog, triggers, 4);
   bind_device(wm_classic_get_group(classic, WM_CLASSIC_GROUP_LEFT_STICK), analog, s_left_stick,
         4);
   bind_device(wm_classic_get_group(classic, WM_CLASSIC_GROUP_RIGHT_STICK), analog, s_right_stick,
         4);
}

/* The motion of a remote that is held alone: the frontend's sensors, or the left stick tilts it */
static void map_motion(cemu_container_t *wm, unsigned port, const char *analog)
{
   /* Up, down, left, right, forward, backward */
   static const char *const accelerometer[] = { "AccelZ+", "AccelZ-", "AccelX+", "AccelX-",
      "AccelY-", "AccelY+" };
   /* Pitch up and down, roll left and right, yaw left and right. By the right-hand rule about +X
    * to the left, +Y back and +Z up, +X pitches down, +Y rolls the top to the left and +Z swings
    * the front to the left. */
   static const char *const gyroscope[] = { "GyroX-", "GyroX+", "GyroY+", "GyroY-", "GyroZ+",
      "GyroZ-" };
   const bool *const enabled = s_is_sensor_enabled[port];
   char sensor[DEVICE_NAME_SIZE];

   snprintf(sensor, sizeof(sensor), "%s/%u/Sensor", LIBRETRO_INPUT_SOURCE, port);
   if (enabled[SENSOR_ACCELEROMETER])
      bind_device(wiimote_emu_get_group(wm, WIIMOTE_EMU_GROUP_IMU_ACCELEROMETER), sensor,
            accelerometer, 6);
   if (enabled[SENSOR_GYRO])
      bind_device(wiimote_emu_get_group(wm, WIIMOTE_EMU_GROUP_IMU_GYROSCOPE), sensor, gyroscope,
            6);
   if (!enabled[SENSOR_ACCELEROMETER] && !enabled[SENSOR_GYRO])
      bind_device(wiimote_emu_get_group(wm, WIIMOTE_EMU_GROUP_TILT), analog, s_left_stick, 4);
}

static void map_nunchuk(cemu_container_t *wm, const char *analog, const char *mouse)
{
   wm_extension_t *const nunchuk = wiimote_emu_get_extension(wm, WM_EXTENSION_NUNCHUK);
   cemu_group_t *const buttons   = wm_nunchuk_get_group(nunchuk, WM_NUNCHUK_GROUP_BUTTONS);
   cemu_group_t *const shake     = wm_nunchuk_get_group(nunchuk, WM_NUNCHUK_GROUP_SHAKE);
   int i;

   cemu_group_set_control_expression(buttons, 0, "X"); /* C */
   cemu_group_set_control_expression(buttons, 1, "Y"); /* Z */
   bind_device(wm_nunchuk_get_group(nunchuk, WM_NUNCHUK_GROUP_STICK), analog, s_left_stick, 4);
   for (i = 0; i < 3; i++)
      bind_mouse(shake, i, "L2", mouse, "Middle");
}

/* A remote that is held, alone or with a Nunchuk */
static void map_held(cemu_container_t *wm, unsigned port, unsigned device)
{
   /* A, B, 1, 2, -, +, Home */
   static const char *const upright[]  = { "A", "B", "X", "Y", "Select", "Start", "R3" };
   static const char *const sideways[] = { "X", "Y", "B", "A", "Select", "Start", "R3" };
   static const char *const nunchuk[]  = { "A", "B", "Start", "Select", "L", "R", "R3" };
   static const char *const dpad[]     = { "Up", "Down", "Left", "Right" };
   cemu_group_t *const buttons         = wiimote_emu_get_group(wm, WIIMOTE_EMU_GROUP_BUTTONS);
   cemu_group_t *const shake           = wiimote_emu_get_group(wm, WIIMOTE_EMU_GROUP_SHAKE);
   unsigned maps = MAP_IR_OFFSET | MAP_IR_YAW | MAP_IR_PITCH | MAP_IR_DEADZONE | MAP_IR_MODIFIER
      | MAP_IR_PASSTHROUGH | MAP_SWING_MODIFIER | MAP_SWING_ANGLE | MAP_SIDEWAYS | MAP_UPRIGHT;
   char analog[DEVICE_NAME_SIZE], mouse[DEVICE_NAME_SIZE];
   int i;

   qualified_name(analog, port, RETRO_DEVICE_ANALOG);
   qualified_name(mouse, port, RETRO_DEVICE_MOUSE);

   bind_all(buttons, device == RETRO_DEVICE_WIIMOTE_NC ? nunchuk
         : device == RETRO_DEVICE_WIIMOTE ? upright : sideways, 7);
   bind_all(wiimote_emu_get_group(wm, WIIMOTE_EMU_GROUP_DPAD), dpad, 4);
   if (device == RETRO_DEVICE_WIIMOTE_NC || device == RETRO_DEVICE_WIIMOTE)
   {
      bind_mouse(buttons, 0, "A", mouse, "Left");
      bind_mouse(buttons, 1, "B", mouse, "Right");
   }
   if (device == RETRO_DEVICE_WIIMOTE_NC)
   {
      map_nunchuk(wm, analog, mouse);
      maps |= MAP_IR_MODE;
   }
   else
      map_motion(wm, port, analog);
   map_wiimote(port, device, maps);
   for (i = 0; i < 3; i++)
      bind_mouse(shake, i, "R2", mouse, "Middle");
}

/* Asks the frontend again whether the port has sensors, before its device is set up: it can turn
 * the motion on or off by setting the port again */
static void refresh_sensors(unsigned port)
{
   bool *const enabled = s_is_sensor_enabled[port];
   if (libretro_input_uses_vr_motion(port) || !s_sensors.set_sensor_state)
      return;
   enabled[SENSOR_ACCELEROMETER] =
      s_sensors.set_sensor_state(port, RETRO_SENSOR_ACCELEROMETER_ENABLE, 60);
   enabled[SENSOR_GYRO] = s_sensors.set_sensor_state(port, RETRO_SENSOR_GYROSCOPE_ENABLE, 60);
   if ((enabled[SENSOR_ACCELEROMETER] || enabled[SENSOR_GYRO]) && !s_has_sensor_device[port])
   {
      libretro_input_add_sensor_device(port);
      s_has_sensor_device[port] = true;
   }
}

static void set_up_wiimote(unsigned port, unsigned device)
{
   const bool has_motion_plus  = wiimote_has_motion_plus(device);
   cemu_container_t *wm;
   cemu_group_t *options, *attachments;
   uint32_t extension = WM_EXTENSION_NONE;

   device = wiimote_base_device(device);
   wm     = get_wiimote(port);
   if (!wm)
   {
      common_log(LOG_WARNING, "No controllers have been created yet");
      return;
   }
   if (!s_is_sensor_init_pending)
      refresh_sensors(port);
   if (!has_alt_gc_ports())
      set_si_device(port, SIDEVICE_NONE); /* it is in the place of a GameCube controller */

   if (!load_saved_wiimote(wm, port, device))
   {
      clear_controller(wm, port);
      if (device == RETRO_DEVICE_WIIMOTE_CC || device == RETRO_DEVICE_WIIMOTE_CC_PRO)
      {
         map_classic(wm, port, device == RETRO_DEVICE_WIIMOTE_CC_PRO);
         extension = WM_EXTENSION_CLASSIC;
      }
      else if (device != RETRO_DEVICE_REAL_WIIMOTE)
      {
         map_held(wm, port, device);
         if (device == RETRO_DEVICE_WIIMOTE_NC)
            extension = WM_EXTENSION_NUNCHUK;
      }
      map_rumble(port);

      options     = wiimote_emu_get_group(wm, WIIMOTE_EMU_GROUP_OPTIONS);
      attachments = wiimote_emu_get_group(wm, WIIMOTE_EMU_GROUP_ATTACHMENTS);
      /* Set either way: it is attached by default */
      cemu_numeric_setting_set_value(attachments->numeric_settings[0], has_motion_plus);
      cemu_attachments_set_selected(attachments, extension);
      cemu_numeric_setting_set_value(options->numeric_settings[OPTION_SPEAKER_PAN], 0);
      cemu_numeric_setting_set_value(options->numeric_settings[OPTION_BATTERY], 95);
      cemu_numeric_setting_set_value(options->numeric_settings[OPTION_UPRIGHT], 0);
      cemu_numeric_setting_set_value(options->numeric_settings[OPTION_SIDEWAYS],
            device == RETRO_DEVICE_WIIMOTE_SW);
      update_references(wm);
      save_mappings(wiimotes_config());
   }
   set_wiimote_source(port, device == RETRO_DEVICE_REAL_WIIMOTE ? WIIMOTE_SOURCE_REAL
         : WIIMOTE_SOURCE_EMULATED);
}

void retro_set_controller_port_device(unsigned port, unsigned device)
{
   const bool is_wii       = core_system_is_wii();
   const bool alt_gc_ports = has_alt_gc_ports();
   bool has_wiimote;

   if (port >= LIBRETRO_INPUT_PORTS)
      return;
   if (!s_are_ports_ready)
   {
      /* No game, and no controllers: for the next one */
      s_frontend_types[port]  = device;
      s_is_port_pending[port] = true;
      return;
   }
   if (port >= CONTROLLERS && !alt_gc_ports)
      return;

   /* The passthrough has the remotes itself */
   has_wiimote = is_wii && port < CONTROLLERS
      && !config_get_bool(&MAIN_BLUETOOTH_PASSTHROUGH_ENABLED);
   s_frontend_types[port] = device;
   if (has_wiimote && device != RETRO_DEVICE_NONE)
      device = wii_port_device(device, alt_gc_ports);
   s_types[port] = device;

   if (device == RETRO_DEVICE_NONE)
   {
      if (is_wii && port < CONTROLLERS)
         set_wiimote_source(port, WIIMOTE_SOURCE_NONE);
      if (!alt_gc_ports || port >= CONTROLLERS)
         set_si_device(port % CONTROLLERS, SIDEVICE_NONE);
   }
   else if (!is_wii && device == RETRO_DEVICE_GBA)
      set_up_gba(port);
   else if (is_gc_port(port))
      set_up_gc_pad(port);
   else if (has_wiimote)
      set_up_wiimote(port, device);
}

void libretro_input_reset_ports(void)
{
   unsigned port;
   for (port = 0; port < s_port_max; port++)
      retro_set_controller_port_device(port, s_frontend_types[port]);
   update_descriptors();
}

/* ---- The frontend's side */

void libretro_input_init(void)
{
   struct retro_microphone_interface microphone;
   unsigned port;

   if (!libretro_environ_cb(RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE, &libretro_input_rumble))
      common_log(LOG_WARNING,
            "RetroArch does not support RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE.");
   if (!libretro_environ_cb(RETRO_ENVIRONMENT_GET_SENSOR_INTERFACE, &s_sensors))
      common_log(LOG_WARNING,
            "RetroArch does not support RETRO_ENVIRONMENT_GET_SENSOR_INTERFACE.");

   /* As the frontend says now, not as it was for the last game */
   memset(&microphone, 0, sizeof(microphone));
   microphone.interface_version    = RETRO_MICROPHONE_INTERFACE_VERSION;
   libretro_has_microphone_support =
      libretro_environ_cb(RETRO_ENVIRONMENT_GET_MICROPHONE_INTERFACE, &microphone)
      && microphone.interface_version == RETRO_MICROPHONE_INTERFACE_VERSION;
   if (libretro_has_microphone_support)
      libretro_microphone_interface = microphone;
   else
      common_log(LOG_WARNING, "Microphone interface NOT available");

   ciface_initialize();
   libretro_input_add_keyboard_device();
   for (port = 0; port < CONTROLLERS; port++)
      libretro_input_add_port_devices(port);
   s_port_max = CONTROLLERS;

   gc_adapter_init();
   pad_initialize();
   pad_initialize_gba();
   keyboard_initialize();
   s_is_initialized         = true;
   s_is_sensor_init_pending = true;
   wiimotes_init();
}

void libretro_input_init_ports(void)
{
   static const struct retro_controller_description gc_devices[] = {
      { "GameCube Controller", RETRO_DEVICE_JOYPAD },
      { "Game Boy Advance", RETRO_DEVICE_GBA }
   };
   static const struct retro_controller_description wii_devices[] = {
      { "WiiMote (upright)", RETRO_DEVICE_WIIMOTE },
      { "WiiMote (sideways)", RETRO_DEVICE_WIIMOTE_SW },
      { "WiiMote + Nunchuk", RETRO_DEVICE_WIIMOTE_NC },
      { "WiiMote + Classic Controller", RETRO_DEVICE_WIIMOTE_CC },
      { "WiiMote + Classic Controller Pro", RETRO_DEVICE_WIIMOTE_CC_PRO },
      { "WiiMote + MotionPlus", RETRO_DEVICE_WIIMOTE_MP },
      { "WiiMote + MotionPlus (sideways)", RETRO_DEVICE_WIIMOTE_MP_SW },
      { "WiiMote + MotionPlus + Nunchuk", RETRO_DEVICE_WIIMOTE_MP_NC },
      { "WiiMote + MotionPlus + Classic Controller", RETRO_DEVICE_WIIMOTE_MP_CC },
      { "WiiMote + MotionPlus + Classic Controller Pro", RETRO_DEVICE_WIIMOTE_MP_CC_PRO },
      { "Real WiiMote", RETRO_DEVICE_REAL_WIIMOTE },
      /* not where these have ports of their own */
      { "GameCube Controller", RETRO_DEVICE_GC_ON_WII }
   };
#define WII_DEVICES (sizeof(wii_devices) / sizeof(wii_devices[0]))
   static const struct retro_controller_info gc_ports[] = {
      { gc_devices, 2 }, { gc_devices, 2 }, { gc_devices, 2 }, { gc_devices, 2 }, { NULL, 0 }
   };
   static const struct retro_controller_info wii_ports[] = {
      { wii_devices, WII_DEVICES }, { wii_devices, WII_DEVICES }, { wii_devices, WII_DEVICES },
      { wii_devices, WII_DEVICES }, { NULL, 0 }
   };
   static const struct retro_controller_info alt_ports[] = {
      { wii_devices, WII_DEVICES - 1 }, { wii_devices, WII_DEVICES - 1 },
      { wii_devices, WII_DEVICES - 1 }, { wii_devices, WII_DEVICES - 1 },
      { gc_devices, 1 }, { gc_devices, 1 }, { gc_devices, 1 }, { gc_devices, 1 }, { NULL, 0 }
   };
#undef WII_DEVICES
   const struct retro_controller_info *ports = gc_ports;
   unsigned port;

   if (has_alt_gc_ports())
   {
      for (port = CONTROLLERS; port < LIBRETRO_INPUT_PORTS; port++)
         libretro_input_add_port_devices(port);
      s_port_max = LIBRETRO_INPUT_PORTS;
   }
   if (core_system_is_wii() && !config_get_bool(&MAIN_BLUETOOTH_PASSTHROUGH_ENABLED))
      ports = s_port_max == LIBRETRO_INPUT_PORTS ? alt_ports : wii_ports;
   if (!libretro_environ_cb(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO, (void*)ports))
      common_log(LOG_WARNING, "RetroArch does not support RETRO_ENVIRONMENT_SET_CONTROLLER_INFO.");

   /* The slots are filled in the first retro_run */
   if (       libretro_has_microphone_support && !core_system_is_wii()
         && option_bool(libretro_option_sysconf_gc_enable_gamecube_mic))
      config_set_int(CONFIG_LAYER_CURRENT_RUN, &MAIN_EXI_DEVICE[EXI_SLOT_B],
            EXI_DEVICE_MICROPHONE);

   s_are_ports_ready = true;
   for (port = 0; port < LIBRETRO_INPUT_PORTS; port++)
   {
      if (s_is_port_pending[port])
      {
         s_is_port_pending[port] = false;
         retro_set_controller_port_device(port, s_frontend_types[port]);
      }
   }
}

void libretro_input_init_sensors(void)
{
   unsigned port;

   if (!s_is_sensor_init_pending)
      return;
   s_is_sensor_init_pending = false;
   if (config_get_bool(&MAIN_BLUETOOTH_PASSTHROUGH_ENABLED))
      return;

   if (core_system_is_wii())
   {
      s_vr_motion = libretro_vr_enabled();
      for (port = 0; port < LIBRETRO_INPUT_SENSOR_PORTS; port++)
      {
         if (libretro_input_uses_vr_motion(port))
         {
            s_is_sensor_enabled[port][SENSOR_ACCELEROMETER] = true;
            s_is_sensor_enabled[port][SENSOR_GYRO]          = true;
            /* At rest until the controller is seen */
            libretro_input_accel_pos[port][2] = 9.80665;
            libretro_input_add_sensor_device(port);
            s_has_sensor_device[port] = true;
         }
         else
            refresh_sensors(port);
         common_log(LOG_INFO, "Sensors of port %u: accelerometer %s, gyroscope %s", port,
               s_is_sensor_enabled[port][SENSOR_ACCELEROMETER] ? "on" : "off",
               s_is_sensor_enabled[port][SENSOR_GYRO] ? "on" : "off");
      }
   }
   libretro_input_reset_ports();
}

void libretro_input_shutdown(void)
{
   unsigned port;

   if (!s_is_initialized)
      return; /* no game was loaded */
   s_is_initialized = false;

   wiimotes_reset();
   wiimotes_shutdown();
#if defined(__LIBUSB__)
   gc_adapter_reset_rumble();
#endif
   for (port = 0; port < CONTROLLERS; port++)
      pad_reset_rumble((int)port);

   for (port = 0; port < LIBRETRO_INPUT_SENSOR_PORTS; port++)
   {
      /* The VR controller's are not the frontend's */
      if (!libretro_input_uses_vr_motion(port))
      {
         if (s_is_sensor_enabled[port][SENSOR_ACCELEROMETER])
            s_sensors.set_sensor_state(port, RETRO_SENSOR_ACCELEROMETER_DISABLE, 0);
         if (s_is_sensor_enabled[port][SENSOR_GYRO])
            s_sensors.set_sensor_state(port, RETRO_SENSOR_GYROSCOPE_DISABLE, 0);
      }
      s_is_sensor_enabled[port][SENSOR_ACCELEROMETER] = false;
      s_is_sensor_enabled[port][SENSOR_GYRO]          = false;
      s_has_sensor_device[port]                       = false;
   }
   s_vr_motion              = false;
   s_is_sensor_init_pending = false;
   s_are_ports_ready        = false;

   keyboard_shutdown();
   pad_shutdown_gba();
   pad_shutdown();
   ciface_shutdown();
   libretro_input_rumble.set_rumble_state = NULL;
}

void libretro_input_update(void)
{
   unsigned port;

   if (s_poll_cb)
      s_poll_cb();
   /* Everything the emulation may read in this frame: the frontend is only ever called from its
    * own thread, inside retro_run */
   if (libretro_input_state_cb)
   {
      libretro_input_poll_devices();
#ifdef __ANDROID__
      /* With late polling, it polls for this frame now and on this thread, as Android needs */
      libretro_input_state_cb(0, 0, 0, 0);
#endif
      update_gc_mic_buttons();
   }
   for (port = 0; port < LIBRETRO_INPUT_SENSOR_PORTS; port++)
   {
      update_accelerometer(port);
      update_gyro(port);
   }
}

void libretro_input_poll_sync_button(void)
{
   static bool was_pressed;
   const bool is_pressed = libretro_input_state_cb
      && libretro_input_state_cb(0, RETRO_DEVICE_KEYBOARD, 0, RETROK_F12);
   if (is_pressed && !was_pressed)
      bluetooth_real_press_sync(core_system_ios(core_system_instance()), false);
   was_pressed = is_pressed;
}

void libretro_input_poll_microphones(double field_rate)
{
   if (!libretro_has_microphone_support)
      return;
   if (core_system_is_wii())
   {
      /* Those of the emulated USB devices, which are there only when they are on */
      call_gate_frame_t frame;
      int i;
      if (!call_gate_enter(&libretro_microphone_poll_gate, &frame))
         return;
      for (i = 0; i < LIBRETRO_MAX_ACTIVE_MICROPHONES; i++)
      {
         void *const microphone = retro_atomic_load_acquire_ptr(&libretro_active_microphones[i]);
         if (microphone)
            usb_microphone_poll((usb_microphone_t*)microphone, field_rate);
      }
      call_gate_exit(&libretro_microphone_poll_gate, &frame);
   }
   else if (option_bool(libretro_option_sysconf_gc_enable_gamecube_mic))
      exi_mic_poll(exi_slot_device(core_system_exi(core_system_instance()), EXI_SLOT_B));
}
