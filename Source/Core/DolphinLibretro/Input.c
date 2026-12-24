/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DolphinLibretro/InputC.h"

#include <string.h>

#include "Common/Logging/LogC.h"
#include "Core/SystemC.h"
#include "DolphinLibretro/Common/GlobalsC.h"
#include "DolphinLibretro/Common/OptionsC.h"
#include "DolphinLibretro/GBPlayerHLE.h"

retro_input_poll_t libretro_input_poll_cb;
retro_input_state_t libretro_input_state_cb;
struct retro_rumble_interface libretro_input_rumble;
struct retro_sensor_interface libretro_input_sensor_interface;
unsigned libretro_input_types[LIBRETRO_INPUT_PORTS];
unsigned libretro_input_frontend_types[LIBRETRO_INPUT_PORTS];
int libretro_input_port_max;
bool libretro_input_sensor_enabled[LIBRETRO_INPUT_PORTS][LIBRETRO_INPUT_SENSOR_COUNT];
bool libretro_input_vr_motion;
double libretro_input_accel_pos[LIBRETRO_INPUT_PORTS][3];
double libretro_input_accel_neg[LIBRETRO_INPUT_PORTS][3];
double libretro_input_gyro_pos[LIBRETRO_INPUT_PORTS][3];
double libretro_input_gyro_neg[LIBRETRO_INPUT_PORTS][3];
double libretro_input_point[LIBRETRO_INPUT_PORTS][4];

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

void retro_set_input_poll(retro_input_poll_t cb)
{
   libretro_input_poll_cb = cb;
   gbp_hle_set_input_poll(cb);
}

void retro_set_input_state(retro_input_state_t cb)
{
   libretro_input_state_cb = cb;
   gbp_hle_set_input_state(cb);
}

bool libretro_input_uses_vr_motion(unsigned port)
{
   return libretro_input_vr_motion && port == 0;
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

void libretro_input_update_accelerometer(unsigned port)
{
   const float G = 9.80665f;
   float ax;
   float ay;
   float az;
   if (!libretro_input_sensor_enabled[port][LIBRETRO_INPUT_ACCELEROMETER] ||
       !libretro_input_sensor_interface.get_sensor_input || libretro_input_uses_vr_motion(port))
      return;

   /* read raw sensor values */
   ax = libretro_input_sensor_interface.get_sensor_input(port, RETRO_SENSOR_ACCELEROMETER_X) * G;
   ay = libretro_input_sensor_interface.get_sensor_input(port, RETRO_SENSOR_ACCELEROMETER_Y) * G;
   az = libretro_input_sensor_interface.get_sensor_input(port, RETRO_SENSOR_ACCELEROMETER_Z) * G;

   /* Collapsed, so a sideways remote with the dongle fitted still rotates. */
   if (libretro_input_wiimote_base_device(libretro_input_types[port]) == RETRO_DEVICE_WIIMOTE_SW)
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

void libretro_input_update_gyro(unsigned port)
{
   float gx;
   float gy;
   float gz;
   if (!libretro_input_sensor_enabled[port][LIBRETRO_INPUT_GYRO] ||
       !libretro_input_sensor_interface.get_sensor_input || libretro_input_uses_vr_motion(port))
      return;

   /* rad/s about the remote's own axes: +X left, +Y back, +Z up. */
   gx = libretro_input_sensor_interface.get_sensor_input(port, RETRO_SENSOR_GYROSCOPE_X);
   gy = libretro_input_sensor_interface.get_sensor_input(port, RETRO_SENSOR_GYROSCOPE_Y);
   gz = libretro_input_sensor_interface.get_sensor_input(port, RETRO_SENSOR_GYROSCOPE_Z);

   if (libretro_input_wiimote_base_device(libretro_input_types[port]) == RETRO_DEVICE_WIIMOTE_SW)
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

void libretro_input_update_gc_mic_buttons(void)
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

unsigned libretro_input_wii_port_device(unsigned device, bool alt_gc_ports)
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

void libretro_input_update_descriptors(void)
{
   const bool is_wii = core_system_is_wii();
   const bool alt_gc_ports =
         libretro_options_get_cached_bool(libretro_option_sysconf_alt_gc_ports_on_wii, false);
   const int port_max = (is_wii && alt_gc_ports) ? 8 : 4;
   unsigned count = 0;
   int i;

   for (i = 0; i < port_max; i++)
   {
      const struct retro_input_descriptor *desc;
      int j;

      /* The dongle adds no buttons, so a MotionPlus id wants its twin's descriptors. */
      switch (libretro_input_wiimote_base_device(libretro_input_types[i]))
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
         s_all_descs[count].port = (unsigned)i;
         count++;
      }
   }

   memset(&s_all_descs[count], 0, sizeof(s_all_descs[count]));

   if (!libretro_environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, s_all_descs))
      common_log(COMMON_LOG_LWARNING, COMMON_LOG_COMMON, __FILE__, __LINE__,
                 "RetroArch does not support RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS.");
}
