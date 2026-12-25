/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/WiimoteEmu/WiimoteEmu.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>
#include <streams/file_stream.h>

#include "AudioCommon/FieldAudio.h"
#include "Common/CommonPaths.h"
#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/Logging/LogC.h"
#include "Common/MathUtil.h"
#include "Common/Matrix.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"
#include "Common/Swap.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/SYSCONFSettings.h"
#include "Core/HW/Wiimote.h"
#include "Core/HW/WiimoteCommon/DataReport.h"
#include "Core/HW/WiimoteCommon/HidSource.h"
#include "Core/HW/WiimoteCommon/WiimoteReport.h"
#include "Core/HW/WiimoteEmu/Dynamics.h"
#include "Core/HW/WiimoteEmu/Extension/DesiredExtensionState.h"
#include "Core/HW/WiimoteEmu/I2CBus.h"
#include "Core/HW/WiimoteEmu/MotionPlus.h"
#include "Core/IOS/USB/Bluetooth/WiimoteDevice.h"
#include "InputCommon/ControllerInterface/CoreDevice.h"

#define LOG_ERROR   COMMON_LOG_LERROR, COMMON_LOG_WIIMOTE, __FILE__, __LINE__
#define LOG_WARNING COMMON_LOG_LWARNING, COMMON_LOG_WIIMOTE, __FILE__, __LINE__
#define LOG_INFO    COMMON_LOG_LINFO, COMMON_LOG_WIIMOTE, __FILE__, __LINE__

#define PAD_LEFT     0x0001
#define PAD_RIGHT    0x0002
#define PAD_DOWN     0x0004
#define PAD_UP       0x0008
#define BUTTON_PLUS  0x0010
#define BUTTON_TWO   0x0100
#define BUTTON_ONE   0x0200
#define BUTTON_B     0x0400
#define BUTTON_A     0x0800
#define BUTTON_MINUS 0x1000
#define BUTTON_HOME  0x8000

/* The calibration in the EEPROM: the camera's, and the accelerometer's 8 high bits */
#define IR_LOW_X     0x7F
#define IR_LOW_Y     0x5D
#define IR_HIGH_X    0x380
#define IR_HIGH_Y    0x2A2
#define ACCEL_ZERO_G 0x80
#define ACCEL_ONE_G  0x9A

/* The EEPROM's own address on the bus, which is not to be used */
#define EEPROM_I2C_ADDR 0x50
/* What of its 16 KiB the reports can get at */
#define EEPROM_FREE_SIZE 0x1700

#define SPEAKER_I2C_ADDR     0x51
#define SPEAKER_DATA_OFFSET  0x00
#define SPEAKER_FORMAT_ADPCM 0x00
#define SPEAKER_FORMAT_PCM   0x40

#define CAMERA_I2C_ADDR   0x58
#define CAMERA_RES_X      1024
#define CAMERA_RES_Y      768
#define CAMERA_DATA_BYTES 36
/* A field of view of 42 degrees across at 4:3 */
#define CAMERA_FOV_X (42 * (float)COMMON_TAU / 360)
#define CAMERA_FOV_Y (CAMERA_FOV_X / (4.f / 3))
#define CAMERA_MODE_BASIC      1
#define CAMERA_MODE_EXTENDED   3
#define CAMERA_MODE_FULL       5
#define CAMERA_TRACKING_ENABLE 0x08
/* A real remote sees one for each end of the sensor bar; four can make some titles stutter */
#define CAMERA_POINTS 4
/* 2 to 4 is what is usual */
#define CAMERA_MAX_POINT_SIZE 15
/* Between the lights of an official sensor bar, in meters */
#define SENSOR_BAR_LED_SEPARATION 0.2f

/* The EEPROM as titles know it */
typedef struct eeprom
{
   uint8_t ir_calibration[2][11];
   uint8_t accel_calibration[2][10];
   uint8_t user_data[0x0FA0]; /* 0x002A */
   uint8_t mii_data[2][0x02F0]; /* 0x0FCA */
   uint8_t unknown_0x15aa[0x0126];
   uint8_t unknown_0x16d0[24];
   uint8_t unknown_0x16e8[24];
} eeprom_t;

typedef struct adpcm_state
{
   int32_t predictor;
   int32_t step;
} adpcm_state_t;

#pragma pack(push, 1)

typedef struct speaker_register
{
   uint8_t speaker_data; /* what is written here is played */
   uint8_t unknown_0x01;
   uint8_t format;       /* SPEAKER_FORMAT_* */
   uint16_t sample_rate; /* little endian */
   uint8_t volume;
   uint8_t unknown_0x06[0xFA];
} speaker_register_t;

/* TODO: some of it can only be written, and is to have the error 7 */
typedef struct camera_register
{
   uint8_t sensitivity_block1[9];
   uint8_t unknown_0x09[17];
   uint8_t sensitivity_block2[2]; /* 0x1A */
   uint8_t unknown_0x1c[20];
   uint8_t enable_object_tracking; /* 0x30 */
   uint8_t unknown_0x31[2];
   uint8_t mode; /* 0x33 */
   uint8_t unknown_0x34[3];
   uint8_t data[CAMERA_DATA_BYTES]; /* 0x37 */
   uint8_t unknown_0x5b[165];
} camera_register_t;

#pragma pack(pop)

/* What a title reads of the EEPROM or the bus, some at each update */
typedef struct read_request
{
   uint8_t space; /* WM_SPACE_* */
   uint8_t slave_address;
   uint16_t address;
   uint16_t size; /* 0 for none */
} read_request_t;

/* These are in savestates as they are */
typedef char register_size_check[sizeof(eeprom_t) == EEPROM_FREE_SIZE
      && sizeof(speaker_register_t) == WM_I2C_REGISTER_SIZE
      && sizeof(camera_register_t) == WM_I2C_REGISTER_SIZE && sizeof(read_request_t) == 6 ? 1
      : -1];

/* A light the camera sees; an x of 0xFFFF for none */
typedef struct camera_point
{
   uint16_t x;
   uint16_t y;
   uint8_t size;
} camera_point_t;

/* The controls, as they were read for an update */
typedef struct desired_state
{
   uint16_t buttons;
   common_vec3_u16_t acceleration;
   camera_point_t camera_points[CAMERA_POINTS];
   bool has_motion_plus;
   wm_motion_plus_data_t motion_plus; /* where it has one */
   wm_desired_extension_state_t extension;
} desired_state_t;

typedef struct wiimote_emu
{
   cemu_container_t container; /* first: the remote is its container */
   cemu_controller_t controller;
   hid_source_t source;

   cemu_group_t *groups[WIIMOTE_EMU_GROUP_COUNT];
   cemu_setting_value_t sideways;
   cemu_setting_value_t upright;
   cemu_setting_value_t battery;
   cemu_setting_value_t motion_plus_wanted;
   cemu_setting_value_t fov_x;
   cemu_setting_value_t fov_y;
   cemu_setting_value_t speaker_pan;

   wm_i2c_bus_t i2c_bus;
   wm_i2c_slave_t speaker_slave;
   wm_i2c_slave_t camera_slave;
   wm_motion_plus_t motion_plus;
   wm_extension_port_t extension_port;

   adpcm_state_t adpcm;
   speaker_register_t speaker;
   camera_register_t camera;

   wm_input_status_t status;
   read_request_t read_request;
   eeprom_t eeprom;
   bool eeprom_dirty;

   uint8_t reporting_mode; /* WM_INPUT_* */
   bool reporting_continuous;
   bool speaker_mute;
   bool camera_enabled; /* else it does not answer */
   bool motion_plus_attached;
   wm_extension_number_t active_extension;

   wm_motion_state_t swing_state;
   wm_rotational_state_t tilt_state;
   wm_motion_state_t point_state;
   wm_positional_state_t shake_state;
   wm_imu_cursor_state_t imu_cursor_state;

   /* From a prepare to the update that follows it */
   desired_state_t desired;

   uint8_t index;    /* WIIMOTE_CHAN_*, or WIIMOTE_BALANCE_BOARD */
   uint8_t bt_index; /* the emulated Bluetooth's slot */
   char name[16];    /* in config files */
} wiimote_emu_t;

/* Which way it is held, and where: point, swing and tilt */
typedef struct pose
{
   common_quat_t orientation;
   common_mat33_t tilt;
   common_mat33_t point;
   common_mat33_t swing;
   common_vec3_t shake_offset;
   common_vec3_t swing_offset;
} pose_t;

static const uint16_t s_button_bitmasks[] = { BUTTON_A, BUTTON_B, BUTTON_ONE, BUTTON_TWO,
   BUTTON_MINUS, BUTTON_PLUS, BUTTON_HOME };
static const uint16_t s_dpad_bitmasks[2][4] = {
   { PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT },
   { PAD_RIGHT, PAD_LEFT, PAD_UP, PAD_DOWN } /* sideways */
};

/* ---- The speaker. The decoder of Yamaha's ADPCM is from The ffmpeg Project (2001-2003). */

static int16_t adpcm_expand(adpcm_state_t *state, unsigned nibble)
{
   static const int differences[16] = { 1, 3, 5, 7, 9, 11, 13, 15, -1, -3, -5, -7, -9, -11, -13,
      -15 };
   static const int scales[16] = { 230, 230, 230, 230, 307, 409, 512, 614, 230, 230, 230, 230, 307,
      409, 512, 614 };
   const int32_t predictor = state->predictor + (state->step * differences[nibble]) / 8;
   const int32_t step      = (state->step * scales[nibble]) >> 8;

   state->predictor = predictor < -32768 ? -32768 : predictor > 32767 ? 32767 : predictor;
   state->step      = step < 127 ? 127 : step > 24576 ? 24576 : step;
   return (int16_t)state->predictor;
}

/* Each sample is mixed into the console's output as it is decoded, at the remote's rate
 * (wiibrew.org/wiki/Wiimote#Speaker) */
static void speaker_play(wiimote_emu_t *self, const uint8_t *data, int size)
{
   const speaker_register_t *const reg = &self->speaker;
   const enum field_audio_mix mix = (enum field_audio_mix)(FIELD_AUDIO_WIIMOTE0 + self->index);
   unsigned rate_dividend, volume_divisor, left, right;
   double volume;
   float pan;
   int i;

   if (       !reg->sample_rate || !size || self->index >= MAX_WIIMOTES
         || !config_get_bool(&MAIN_WIIMOTE_ENABLE_SPEAKER))
      return;

   if (reg->format == SPEAKER_FORMAT_PCM)
   {
      rate_dividend  = 12000000;
      volume_divisor = 0xff;
   }
   else if (reg->format == SPEAKER_FORMAT_ADPCM)
   {
      rate_dividend  = 6000000;
      volume_divisor = 0x7f;
   }
   else
   {
      common_log(COMMON_LOG_LERROR, COMMON_LOG_IOS_WIIMOTE, __FILE__, __LINE__,
            "Unknown speaker format %x", (unsigned)reg->format);
      return;
   }
   if (reg->volume > volume_divisor)
      volume_divisor = reg->volume;

   /* 0 to 256, the pan only ever turning one side down: at 0 the remote plays at its own level */
   volume = reg->volume * 256.0 / volume_divisor;
   pan    = (float)(cemu_setting_get_double(&self->speaker_pan) / 100);
   if (pan < -1.f)
      pan = -1.f;
   if (pan > 1.f)
      pan = 1.f;
   left  = (unsigned)((pan > 0.f ? 1.f - pan : 1.f) * volume + 0.5);
   right = (unsigned)((pan < 0.f ? 1.f + pan : 1.f) * volume + 0.5);
   field_audio_mix_set_gain_q8(mix, left, right);
   /* It is thought to be twice the register's */
   field_audio_mix_set_rate(mix,
         FIELD_AUDIO_RATE_DIVIDEND / (rate_dividend / reg->sample_rate * 2));

   if (reg->format == SPEAKER_FORMAT_PCM)
   {
      for (i = 0; i < size; i++)
      {
         const int16_t sample = (int16_t)((int8_t)data[i] * 0x100);
         field_audio_mix_frame(mix, sample, sample);
      }
      return;
   }
   for (i = 0; i < size; i++)
   {
      const int16_t high = adpcm_expand(&self->adpcm, data[i] >> 4);
      const int16_t low  = adpcm_expand(&self->adpcm, data[i] & 0xf);
      field_audio_mix_frame(mix, high, high);
      field_audio_mix_frame(mix, low, low);
   }
}

static wiimote_emu_t *from_speaker(wm_i2c_slave_t *slave)
{
   return (wiimote_emu_t*)((char*)slave - offsetof(wiimote_emu_t, speaker_slave));
}

static int speaker_read(wm_i2c_slave_t *slave, uint8_t slave_addr, uint8_t addr, int count,
      uint8_t *data)
{
   if (slave_addr != SPEAKER_I2C_ADDR)
      return 0;
   return wm_i2c_raw_read(&from_speaker(slave)->speaker, addr, count, data);
}

static int speaker_write(wm_i2c_slave_t *slave, uint8_t slave_addr, uint8_t addr, int count,
      const uint8_t *data)
{
   if (slave_addr != SPEAKER_I2C_ADDR)
      return 0;
   if (addr == SPEAKER_DATA_OFFSET)
   {
      speaker_play(from_speaker(slave), data, count);
      return count;
   }
   return wm_i2c_raw_write(&from_speaker(slave)->speaker, addr, count, data);
}

static const wm_i2c_slave_ops_t s_speaker_ops = { speaker_read, speaker_write };

/* ---- The camera */

static wiimote_emu_t *from_camera(wm_i2c_slave_t *slave)
{
   return (wiimote_emu_t*)((char*)slave - offsetof(wiimote_emu_t, camera_slave));
}

static int camera_read(wm_i2c_slave_t *slave, uint8_t slave_addr, uint8_t addr, int count,
      uint8_t *data)
{
   wiimote_emu_t *const self = from_camera(slave);
   if (slave_addr != CAMERA_I2C_ADDR || !self->camera_enabled)
      return 0;
   return wm_i2c_raw_read(&self->camera, addr, count, data);
}

static int camera_write(wm_i2c_slave_t *slave, uint8_t slave_addr, uint8_t addr, int count,
      const uint8_t *data)
{
   wiimote_emu_t *const self = from_camera(slave);
   if (slave_addr != CAMERA_I2C_ADDR || !self->camera_enabled)
      return 0;
   return wm_i2c_raw_write(&self->camera, addr, count, data);
}

static const wm_i2c_slave_ops_t s_camera_ops = { camera_read, camera_write };

static void clear_camera_points(camera_point_t *points)
{
   int i;
   for (i = 0; i < CAMERA_POINTS; i++)
   {
      points[i].x    = 0xffff;
      points[i].y    = 0xffff;
      points[i].size = 0xff;
   }
}

/* The sensor bar's lights as the camera sees them, the world around it transformed */
static void see_sensor_bar(const common_mat44_t *transform, float fov_x, float fov_y,
      camera_point_t *points)
{
   const common_mat33_t rotate_x = common_mat33_rotate_x((float)(COMMON_TAU / 4));
   const common_mat44_t rotation = common_mat44_from_mat33(&rotate_x);
   common_mat44_t view           = common_mat44_perspective(fov_y, fov_x / fov_y, 0.001f, 1000);
   int i;

   common_mat44_mul(&view, &rotation, &view);
   common_mat44_mul(&view, transform, &view);

   for (i = 0; i < 2; i++)
   {
      common_vec4_t point = common_vec4_make(
            i ? SENSOR_BAR_LED_SEPARATION / 2 : -SENSOR_BAR_LED_SEPARATION / 2, 0, 0, 1);
      float x, y, size;
      common_mat44_mul_vec4(&view, &point, &point);
      if (point.z < 0)
         continue; /* behind it */

      /* Truncated: the cursor's place seems more symmetrical than it is rounded */
      x = (1 - point.x / point.w) * CAMERA_RES_X / 2;
      y = (1 - point.y / point.w) * CAMERA_RES_Y / 2;
      if (!(x > -1 && y > -1 && x < CAMERA_RES_X && y < CAMERA_RES_Y))
         continue;

      /* A curve fit to an official remote's data at the sensitivity in the middle. The others'
       * differ by some 0.5. */
      size           = 2.37f * powf(point.z, -0.778f);
      points[i].x    = (uint16_t)(int)x;
      points[i].y    = (uint16_t)(int)y;
      points[i].size = (uint8_t)(size >= CAMERA_MAX_POINT_SIZE ? CAMERA_MAX_POINT_SIZE
            : size < 1 ? 1 : lround(size));
   }
}

/* What the frontend says the camera sees */
static void see_passthrough(cemu_group_t *group, camera_point_t *points)
{
   static const int maximums[3] = { CAMERA_RES_X - 1, CAMERA_RES_Y - 1, CAMERA_MAX_POINT_SIZE };
   size_t i;
   int j;

   for (i = 0; i < CAMERA_POINTS; i++)
   {
      ControlState values[3];
      uint16_t rounded[3];

      values[2] = cemu_ir_passthrough_size(group, i);
      if (!(values[2] > 0))
         continue;
      values[0] = cemu_ir_passthrough_x(group, i);
      values[1] = cemu_ir_passthrough_y(group, i);
      for (j = 0; j < 3; j++)
      {
         const double value = values[j] * maximums[j];
         rounded[j]         = (uint16_t)(!(value > 0) ? 0
               : value >= maximums[j] ? maximums[j] : (int)lround(value));
      }
      points[i].x    = rounded[0];
      points[i].y    = rounded[1];
      points[i].size = (uint8_t)rounded[2];
   }
}

/* The first three bytes of a point in the extended and the full mode */
static void write_point(uint8_t *out, const camera_point_t *point)
{
   out[0] = (uint8_t)point->x;
   out[1] = (uint8_t)point->y;
   out[2] = (uint8_t)((point->size & 0xf) | (point->x >> 8 & 3) << 4 | (point->y >> 8 & 3) << 6);
}

/* The points into the camera's register, in its mode */
static void camera_update(wiimote_emu_t *self, const camera_point_t *points)
{
   uint8_t *const data = self->camera.data;
   int i;

   memset(data, 0xff, CAMERA_DATA_BYTES);
   /* The Wii seems to write 1 before it changes the mode or the sensitivity */
   if (self->camera.enable_object_tracking != CAMERA_TRACKING_ENABLE)
      return;

   switch (self->camera.mode)
   {
      case CAMERA_MODE_BASIC:
         /* two points in 5 bytes */
         for (i = 0; i < CAMERA_POINTS / 2; i++)
         {
            const camera_point_t *const a = &points[i * 2];
            const camera_point_t *const b = a + 1;
            uint8_t *const out            = data + i * 5;
            out[0] = (uint8_t)a->x;
            out[1] = (uint8_t)a->y;
            out[2] = (uint8_t)((b->x >> 8 & 3) | (b->y >> 8 & 3) << 2 | (a->x >> 8 & 3) << 4
                  | (a->y >> 8 & 3) << 6);
            out[3] = (uint8_t)b->x;
            out[4] = (uint8_t)b->y;
         }
         break;
      case CAMERA_MODE_EXTENDED:
         for (i = 0; i < CAMERA_POINTS; i++)
         {
            if (points[i].x < CAMERA_RES_X)
               write_point(data + i * 3, &points[i]);
         }
         break;
      case CAMERA_MODE_FULL:
         for (i = 0; i < CAMERA_POINTS; i++)
         {
            const int x        = points[i].x;
            const int y        = points[i].y;
            const int size     = points[i].size;
            uint8_t *const out = data + i * 9;
            long intensity;

            if (x >= CAMERA_RES_X)
               continue;
            write_point(out, &points[i]);
            /* The box around it, 7 bits each. TODO: is the size to be scaled? */
            out[3] = (uint8_t)(MAX(x - size, 0) & 0x7f);
            out[4] = (uint8_t)(MAX(y - size, 0) & 0x7f);
            out[5] = (uint8_t)(MIN(x + size, CAMERA_RES_X) & 0x7f);
            out[6] = (uint8_t)(MIN(y + size, CAMERA_RES_Y) & 0x7f);
            out[7] = 0;
            /* It seems to be the pixels it has at 128x96: a circle, smaller at the edges */
            intensity = lround((out[5] - out[3]) * (out[6] - out[4]) / 8 / 8 * COMMON_TAU / 8);
            out[8]    = (uint8_t)MIN(intensity, 0xff);
         }
         break;
      default:
         /* Quite usual: a title asks for the data before it sets a mode */
         break;
   }
}

/* ---- The controls */

static wm_extension_t *get_extension(const wiimote_emu_t *self, unsigned number)
{
   return wm_extension_from_container(
         self->groups[WIIMOTE_EMU_GROUP_ATTACHMENTS]->u.attachments.items[number]);
}

/* A setting, which each of its two hotkeys turns the other way */
static bool is_turned(wiimote_emu_t *self, cemu_setting_value_t *setting, int hotkey)
{
   const cemu_group_t *const hotkeys = self->groups[WIIMOTE_EMU_GROUP_HOTKEYS];
   return cemu_setting_get_bool(setting) ^ hotkeys->u.modify.hotkeys[hotkey].active
      ^ hotkeys->u.modify.hotkeys[hotkey + 2].active;
}

static uint16_t read_buttons(wiimote_emu_t *self, bool sideways)
{
   uint16_t buttons = 0;
   cemu_buttons_get_state_u16(self->groups[WIIMOTE_EMU_GROUP_BUTTONS], &buttons,
         s_button_bitmasks);
   cemu_buttons_get_state_u16(self->groups[WIIMOTE_EMU_GROUP_DPAD], &buttons,
         s_dpad_bitmasks[sideways]);
   return buttons & WM_BUTTON_MASK;
}

static void set_rumble(wiimote_emu_t *self, bool on)
{
   control_ref_state(&self->groups[WIIMOTE_EMU_GROUP_RUMBLE]->controls[0]->ref, on);
}

static void step_dynamics(wiimote_emu_t *self)
{
   const float elapsed = 1.f / WIIMOTE_UPDATE_FREQ;
   wm_emulate_swing(&self->swing_state, self->groups[WIIMOTE_EMU_GROUP_SWING], elapsed);
   wm_emulate_tilt(&self->tilt_state, self->groups[WIIMOTE_EMU_GROUP_TILT], elapsed);
   wm_emulate_point(&self->point_state, self->groups[WIIMOTE_EMU_GROUP_POINT], elapsed,
         config_get_uint(&SYSCONF_SENSOR_BAR_POSITION) != 0);
   wm_emulate_shake(&self->shake_state, self->groups[WIIMOTE_EMU_GROUP_SHAKE], elapsed);
   wm_emulate_imu_cursor(&self->imu_cursor_state, self->groups[WIIMOTE_EMU_GROUP_IMU_POINT],
         self->groups[WIIMOTE_EMU_GROUP_IMU_ACCELEROMETER],
         self->groups[WIIMOTE_EMU_GROUP_IMU_GYROSCOPE], elapsed);
}

static void get_pose(const wiimote_emu_t *self, bool sideways, bool upright, pose_t *pose)
{
   const common_quat_t z = common_quat_rotate_z((float)(COMMON_TAU / -4 * sideways));
   const common_quat_t x = common_quat_rotate_x((float)(COMMON_TAU / 4 * upright));
   pose->orientation     = common_quat_mul(&z, &x);
   pose->tilt            = wm_rotational_matrix(common_vec3_neg(self->tilt_state.angle));
   pose->point           = wm_rotational_matrix(common_vec3_neg(self->point_state.angle));
   pose->swing           = wm_rotational_matrix(common_vec3_neg(self->swing_state.angle));
   pose->shake_offset    = common_vec3_neg(self->shake_state.position);
   pose->swing_offset    = common_vec3_sub(common_vec3_neg(self->swing_state.position),
         self->point_state.position);
}

/* The world around the remote, without how it is oriented.
 * TODO: have the Nunchuk's matrices in the same order */
static common_mat44_t pose_transform(const pose_t *pose, const common_mat33_t *extra_rotation)
{
   const common_mat44_t swing_translation = common_mat44_translate(&pose->swing_offset);
   common_mat44_t result                  = common_mat44_translate(&pose->shake_offset);
   common_mat33_t rotation;
   common_mat44_t rotation44;

   common_mat33_mul(extra_rotation, &pose->tilt, &rotation);
   common_mat33_mul(&rotation, &pose->point, &rotation);
   common_mat33_mul(&rotation, &pose->swing, &rotation);
   rotation44 = common_mat44_from_mat33(&rotation);
   common_mat44_mul(&result, &rotation44, &result);
   common_mat44_mul(&result, &swing_translation, &result);
   return result;
}

/* In m/s^2 */
static common_vec3_t get_acceleration(wiimote_emu_t *self, const pose_t *pose)
{
   const common_mat33_t identity  = common_mat33_identity();
   const common_mat44_t transform = pose_transform(pose, &identity);
   common_vec3_t accel            = common_vec3_make(0, 0, (float)WM_GRAVITY_ACCELERATION);

   cemu_imu_accelerometer_get_state(self->groups[WIIMOTE_EMU_GROUP_IMU_ACCELEROMETER], &accel);
   accel = common_vec3_add(self->swing_state.acceleration, accel);
   accel = common_mat44_transform(&transform, &accel, 0);
   accel = common_quat_rotate_vec3(&pose->orientation, &accel);
   /* The shake is the same however it is held */
   return common_vec3_add(accel, self->shake_state.acceleration);
}

/* In radians a second */
static common_vec3_t get_angular_velocity(wiimote_emu_t *self, const pose_t *pose)
{
   common_vec3_t velocity = common_vec3_make(0, 0, 0);
   common_vec3_t total    = common_vec3_add(self->tilt_state.angular_velocity,
         self->swing_state.angular_velocity);

   cemu_imu_gyroscope_get_state(self->groups[WIIMOTE_EMU_GROUP_IMU_GYROSCOPE], &velocity, true);
   total = common_vec3_add(total, self->point_state.angular_velocity);
   total = common_vec3_add(total, velocity);
   return common_quat_rotate_vec3(&pose->orientation, &total);
}

static void see_with_camera(wiimote_emu_t *self, const pose_t *pose, camera_point_t *points)
{
   const common_quat_t recentered = common_quat_rotate_x(self->imu_cursor_state.recentered_pitch);
   const common_quat_t rotation   = common_quat_mul(&self->imu_cursor_state.rotation, &recentered);
   const common_mat33_t rotation33 = common_mat33_from_quat(&rotation);
   const common_mat44_t transform  = pose_transform(pose, &rotation33);
   common_vec2_t fov = common_vec2_make((float)cemu_setting_get_double(&self->fov_x),
         (float)cemu_setting_get_double(&self->fov_y));

   fov = common_vec2_scale(common_vec2_div(fov, 360), (float)COMMON_TAU);
   see_sensor_bar(&transform, fov.x, fov.y, points);
}

static void read_controls(wiimote_emu_t *self, desired_state_t *desired, bool is_sensor_bar_on)
{
   cemu_group_t *const passthrough = self->groups[WIIMOTE_EMU_GROUP_IR_PASSTHROUGH];
   pose_t pose;
   bool sideways;

   /* The hotkeys turn the settings read next */
   cemu_modify_settings_update(self->groups[WIIMOTE_EMU_GROUP_HOTKEYS]);
   step_dynamics(self);
   sideways = is_turned(self, &self->sideways, 0);
   get_pose(self, sideways, is_turned(self, &self->upright, 1), &pose);

   memset(desired, 0, sizeof(*desired));
   desired->buttons      = read_buttons(self, sideways);
   desired->acceleration = wm_convert_accel_data(get_acceleration(self, &pose),
         ACCEL_ZERO_G << 2, ACCEL_ONE_G << 2);

   clear_camera_points(desired->camera_points);
   if (cemu_setting_get_bool(&passthrough->enabled) && cemu_group_inputs_bound(passthrough))
      see_passthrough(passthrough, desired->camera_points);
   else if (is_sensor_bar_on)
      see_with_camera(self, &pose, desired->camera_points);

   desired->has_motion_plus = cemu_setting_get_bool(&self->motion_plus_wanted);
   if (desired->has_motion_plus)
      desired->motion_plus = wm_motion_plus_gyroscope_data(get_angular_velocity(self, &pose));

   /* The extension selected, attached yet or not; the Nunchuk moves with this too */
   wm_extension_build_desired_state(get_extension(self,
            cemu_attachments_selected(self->groups[WIIMOTE_EMU_GROUP_ATTACHMENTS])),
         &desired->extension);
}

/* ---- What it sends */

static void send_report(wiimote_emu_t *self, const void *data, uint32_t size)
{
   wiimote_device_report(self->source.target, HID_HEADER(HID_TYPE_DATA, HID_PARAM_INPUT),
         (const uint8_t*)data, size);
}

/* One of size bytes to be written where the title gets it, or to scratch where it does not get
 * it; then end_report */
static uint8_t *begin_report(wiimote_emu_t *self, uint8_t *scratch, uint32_t size)
{
   uint8_t *const report = wiimote_device_new_report(self->source.target,
         HID_HEADER(HID_TYPE_DATA, HID_PARAM_INPUT), size);
   return report ? report : scratch;
}

static void end_report(wiimote_emu_t *self, const uint8_t *report, const uint8_t *scratch)
{
   if (report != scratch)
      wiimote_device_send_report(self->source.target);
}

static void send_ack(wiimote_emu_t *self, uint8_t report_id, uint8_t error_code)
{
   wm_input_ack_t ack;
   ack.report_id       = WM_INPUT_ACK;
   ack.buttons         = self->status.buttons;
   ack.acknowledged_id = report_id;
   ack.error_code      = error_code;
   send_report(self, &ack, sizeof(ack));
}

static void send_status(wiimote_emu_t *self)
{
   uint8_t report[1 + sizeof(self->status)];
   /* A linear fit of the middles of the levels that the home menu's charge bars stand for */
   const float charge = (float)(cemu_setting_get_double(&self->battery)
         / CIFACE_BATTERY_INPUT_MAX_VALUE);

   self->status.battery     = (uint8_t)lround((charge + 0.013f) / 2.46f * 0xff);
   self->status.battery_low = self->status.battery < 0x20;
   self->status.extension   = wm_extension_port_is_device_connected(&self->extension_port);

   report[0] = WM_INPUT_STATUS;
   memcpy(report + 1, &self->status, sizeof(self->status));
   send_report(self, report, sizeof(report));
}

/* Up to 16 bytes of the read request, or its error; false where there is none */
static bool send_read_data(wiimote_emu_t *self)
{
   read_request_t *const request = &self->read_request;
   const uint16_t size           = MIN(16, request->size);
   uint8_t scratch[sizeof(wm_input_read_data_reply_t)];
   uint8_t *report;
   wm_input_read_data_reply_t *reply;
   uint8_t error = WM_ERROR_NONE;

   if (!size)
      return false;

   report = begin_report(self, scratch, sizeof(*reply));
   reply  = (wm_input_read_data_reply_t*)report;
   memset(reply, 0, sizeof(*reply));
   reply->report_id = WM_INPUT_READ_DATA_REPLY;
   reply->buttons   = self->status.buttons;
   reply->address   = common_swap16(request->address);

   switch (request->space)
   {
      case WM_SPACE_EEPROM:
         /* An error even where it starts inside. Titles that read 0x1770 first want it: without,
          * they never read the calibration. */
         if (request->address + request->size > EEPROM_FREE_SIZE)
            error = WM_ERROR_INVALID_ADDRESS;
         else
            memcpy(reply->data, (const uint8_t*)&self->eeprom + request->address, size);
         break;
      case WM_SPACE_I2C:
      case WM_SPACE_I2C_ALT:
         if (request->slave_address == EEPROM_I2C_ADDR)
            error = WM_ERROR_INVALID_ADDRESS;
         /* The bus has no use for the address's high byte, but the reply has it */
         else if (wm_i2c_bus_read(&self->i2c_bus, request->slave_address,
                  (uint8_t)request->address, size, reply->data) != size)
            error = WM_ERROR_NACK;
         break;
      default:
         common_log(LOG_WARNING, "ReadData: invalid address space: %#x", (unsigned)request->space);
         error = WM_ERROR_INVALID_SPACE;
         break;
   }

   reply->error = error;
   if (error)
   {
      request->size         = 0;
      reply->size_minus_one = 0xf;
   }
   else
   {
      reply->size_minus_one = (uint8_t)(size - 1);
      request->address      = (uint16_t)(request->address + size);
      request->size         = (uint16_t)(request->size - size);
   }
   end_report(self, report, scratch);
   return true;
}

/* TODO: with the buttons only and not continuous, one is only to be sent for a change */
static void send_data(wiimote_emu_t *self, const desired_state_t *desired)
{
   const wm_data_layout_t *const layout = wm_data_layout_of(self->reporting_mode);
   uint8_t scratch[1 + WM_DATA_REPORT_MAX];
   uint8_t *report, *data;

   /* As it is after another extension, until the title sets a mode */
   if (self->reporting_mode == WM_INPUT_DISABLED)
      return;

   report    = begin_report(self, scratch, 1u + layout->size);
   data      = report + 1;
   report[0] = self->reporting_mode;
   memset(data, 0, layout->size);

   wm_data_set_buttons(layout, data, self->status.buttons);
   wm_data_set_accel(layout, data, &desired->acceleration);

   if (layout->ir_size)
   {
      uint8_t *const ir = data + layout->ir_offset;
      camera_update(self, desired->camera_points);
      /* It does not answer when it is off, as it is while its sensitivity is changed */
      if (wm_i2c_bus_read(&self->i2c_bus, CAMERA_I2C_ADDR,
               (uint8_t)(offsetof(camera_register_t, data) + layout->ir_format_offset),
               layout->ir_size, ir) != layout->ir_size)
         memset(ir, 0xff, layout->ir_size);
   }

   if (layout->ext_size)
   {
      uint8_t *const ext = data + layout->ext_offset;
      if (self->motion_plus_attached)
      {
         /* TODO: have the read on the bus do this */
         const wm_motion_plus_data_t gyroscope = desired->has_motion_plus ? desired->motion_plus
            : wm_motion_plus_default_gyroscope_data();
         wm_motion_plus_prepare_input(&self->motion_plus, &gyroscope);
      }
      if (wm_i2c_bus_read(&self->i2c_bus, WM_EXTENSION_REPORT_I2C_SLAVE,
               WM_EXTENSION_REPORT_I2C_ADDR, layout->ext_size, ext) != layout->ext_size)
         memset(ext, 0xff, layout->ext_size);
   }
   end_report(self, report, scratch);

   /* Each of these has a half, in turn */
   if (self->reporting_mode == WM_INPUT_INTERLEAVE1)
      self->reporting_mode = WM_INPUT_INTERLEAVE2;
   else if (self->reporting_mode == WM_INPUT_INTERLEAVE2)
      self->reporting_mode = WM_INPUT_INTERLEAVE1;
}

/* ---- What is attached */

/* One step a call towards what the controls want: something is detached before another thing is
 * attached */
static void swap_extension(wiimote_emu_t *self, wm_extension_number_t extension,
      bool wants_motion_plus)
{
   wm_extension_port_t *port;

   /* A Balance Board is its extension */
   if (self->index == WIIMOTE_BALANCE_BOARD)
      return;

   if (self->motion_plus_attached && !wants_motion_plus)
   {
      common_log(LOG_INFO, "Detaching Motion Plus (Wiimote %u in slot %u)", (unsigned)self->index,
            (unsigned)self->bt_index);
      wm_extension_port_attach(&self->extension_port, get_extension(self, WM_EXTENSION_NONE));
      self->motion_plus_attached = false;
      /* and what is attached to that */
      self->active_extension = WM_EXTENSION_NONE;
      wm_extension_port_attach(&self->motion_plus.extension_port,
            get_extension(self, WM_EXTENSION_NONE));
      return;
   }

   if (wants_motion_plus && !self->motion_plus_attached)
   {
      if (self->active_extension != WM_EXTENSION_NONE)
         extension = WM_EXTENSION_NONE; /* which is in its place */
      else
      {
         common_log(LOG_INFO, "Attaching Motion Plus (Wiimote %u in slot %u)",
               (unsigned)self->index, (unsigned)self->bt_index);
         self->motion_plus_attached = true;
         wm_extension_port_attach(&self->extension_port, &self->motion_plus.base);
         wm_extension_reset(&self->motion_plus.base);
      }
   }

   if (self->active_extension == extension)
      return;
   if (self->active_extension != WM_EXTENSION_NONE)
   {
      common_log(LOG_INFO, "Detaching Extension (Wiimote %u in slot %u)", (unsigned)self->index,
            (unsigned)self->bt_index);
      self->active_extension = WM_EXTENSION_NONE;
   }
   else
   {
      common_log(LOG_INFO, "Switching to Extension %u (Wiimote %u in slot %u)",
            (unsigned)extension, (unsigned)self->index, (unsigned)self->bt_index);
      self->active_extension = extension;
   }
   port = self->motion_plus_attached ? &self->motion_plus.extension_port : &self->extension_port;
   wm_extension_port_attach(port, get_extension(self, self->active_extension));
   wm_extension_reset(get_extension(self, self->active_extension));
}

/* ---- What it is sent */

static void write_data(wiimote_emu_t *self, const wm_output_write_data_t *wd)
{
   const uint16_t address = common_read_be16(wd->address);
   uint8_t error          = WM_ERROR_NONE;

   if (self->read_request.size)
      /* It now and then says that it is busy then, but most often it works, and titles may need
       * that */
      common_log(LOG_WARNING, "WriteData: write during active read request.");

   if (!wd->size || wd->size > sizeof(wd->data))
   {
      /* A real one says nothing */
      common_log(LOG_WARNING, "WriteData: invalid size: %u", (unsigned)wd->size);
      return;
   }

   switch (wd->space)
   {
      case WM_SPACE_EEPROM:
         if (address + wd->size > EEPROM_FREE_SIZE)
         {
            common_log(LOG_WARNING, "WriteData: address + size out of bounds!");
            error = WM_ERROR_INVALID_ADDRESS;
         }
         else
         {
            memcpy((uint8_t*)&self->eeprom + address, wd->data, wd->size);
            self->eeprom_dirty = true;
         }
         break;
      case WM_SPACE_I2C:
      case WM_SPACE_I2C_ALT:
         if (wd->slave_address == EEPROM_I2C_ADDR)
         {
            common_log(LOG_WARNING, "Attempt to write EEPROM directly.");
            error = WM_ERROR_INVALID_ADDRESS;
         }
         /* The bus has no use for the address's high byte */
         else if (wm_i2c_bus_write(&self->i2c_bus, wd->slave_address, (uint8_t)address, wd->size,
                  wd->data) != wd->size)
            error = WM_ERROR_NACK;
         break;
      default:
         common_log(LOG_WARNING, "WriteData: invalid address space: %#x", (unsigned)wd->space);
         error = WM_ERROR_INVALID_SPACE;
         break;
   }
   send_ack(self, WM_OUTPUT_WRITE_DATA, error);
}

static void read_data(wiimote_emu_t *self, const wm_output_read_data_t *rd)
{
   if (self->read_request.size)
   {
      common_log(LOG_WARNING, "ReadData: attempting read during active request.");
      send_ack(self, WM_OUTPUT_READ_DATA, WM_ERROR_BUSY);
      return;
   }
   self->read_request.space         = rd->space;
   self->read_request.slave_address = rd->slave_address;
   self->read_request.address       = common_read_be16(rd->address);
   self->read_request.size          = common_read_be16(rd->size);
   /* The first part right away, and the others at the updates that follow. There is no
    * acknowledgement. */
   send_read_data(self);
}

static void speaker_data(wiimote_emu_t *self, const wm_output_speaker_data_t *sd)
{
   /* TODO: does it go on being decoded while it is muted? There are remotes that acknowledge it
    * with errors when it comes too fast. */
   if (self->speaker_mute)
      return;
   if (sd->length > sizeof(sd->data))
      common_log(LOG_ERROR, "Bad speaker data length: %u", (unsigned)sd->length);
   else
      wm_i2c_bus_write(&self->i2c_bus, SPEAKER_I2C_ADDR, SPEAKER_DATA_OFFSET, sd->length,
            sd->data);
}

/* The bytes a report has to have after its id, 0 for one that is not known */
static size_t output_size(uint8_t id)
{
   switch (id)
   {
      case WM_OUTPUT_RUMBLE:
      case WM_OUTPUT_LED:
      case WM_OUTPUT_IR_LOGIC_ENABLE:
      case WM_OUTPUT_IR_LOGIC_ENABLE2:
      case WM_OUTPUT_SPEAKER_ENABLE:
      case WM_OUTPUT_SPEAKER_MUTE:
      case WM_OUTPUT_REQUEST_STATUS:
         return 1;
      case WM_OUTPUT_REPORT_MODE:
         return sizeof(wm_output_mode_t);
      case WM_OUTPUT_WRITE_DATA:
         return sizeof(wm_output_write_data_t);
      case WM_OUTPUT_READ_DATA:
         return sizeof(wm_output_read_data_t);
      case WM_OUTPUT_SPEAKER_DATA:
         return sizeof(wm_output_speaker_data_t);
      default:
         return 0;
   }
}

/* What the emulated Bluetooth has it as (HidSource.h) */

static wiimote_emu_t *from_source(hid_source_t *source)
{
   return (wiimote_emu_t*)((char*)source - offsetof(wiimote_emu_t, source));
}

static void source_output(hid_source_t *source, const uint8_t *data, uint32_t size)
{
   wiimote_emu_t *const self = from_source(source);
   /* Any report's first byte, and those of the reports that have no more */
   const wm_output_feature_t *feature;
   uint8_t id;

   if (size < 2)
   {
      common_log(LOG_ERROR, "OutputData: a report of %u bytes", (unsigned)size);
      return;
   }
   id      = *data++;
   feature = (const wm_output_feature_t*)data;
   set_rumble(self, feature->rumble);

   if (!output_size(id))
   {
      common_msg_alert(false, COMMON_MSG_WARNING, COMMON_LOG_MASTER_LOG, __FILE__, __LINE__,
            "HidOutputReport: Unknown report ID %#04x", (unsigned)id);
      return;
   }
   if (size - 1 < output_size(id))
   {
      common_log(LOG_ERROR, "Report %#04x has an invalid size: %u", (unsigned)id,
            (unsigned)size - 1);
      return;
   }

   switch (id)
   {
      case WM_OUTPUT_LED:
         self->status.leds = ((const wm_output_leds_t*)data)->leds;
         break;
      case WM_OUTPUT_REPORT_MODE:
      {
         const wm_output_mode_t *const mode = (const wm_output_mode_t*)data;
         if (!wm_is_data_mode(mode->mode))
         {
            /* A real one does nothing at all */
            common_log(LOG_WARNING, "Game requested invalid report mode: %#04x",
                  (unsigned)mode->mode);
            return;
         }
         /* TODO: a real one sends a report after the acknowledgement, whatever the mode */
         self->reporting_continuous = mode->continuous;
         self->reporting_mode       = mode->mode;
         break;
      }
      case WM_OUTPUT_IR_LOGIC_ENABLE:
         /* Whether the camera answers on the bus, and the bit in the status */
         self->status.ir      = feature->enable;
         self->camera_enabled = feature->enable;
         break;
      case WM_OUTPUT_IR_LOGIC_ENABLE2:
         break;
      case WM_OUTPUT_SPEAKER_ENABLE:
         self->status.speaker = feature->enable;
         break;
      case WM_OUTPUT_SPEAKER_MUTE:
         self->speaker_mute = feature->enable;
         break;

      /* These answer otherwise, or not */
      case WM_OUTPUT_REQUEST_STATUS:
         send_status(self);
         return;
      case WM_OUTPUT_WRITE_DATA:
         write_data(self, (const wm_output_write_data_t*)data);
         return;
      case WM_OUTPUT_READ_DATA:
         read_data(self, (const wm_output_read_data_t*)data);
         return;
      case WM_OUTPUT_SPEAKER_DATA:
         speaker_data(self, (const wm_output_speaker_data_t*)data);
         return;
      default:
         return;
   }
   if (feature->ack)
      send_ack(self, id, WM_ERROR_NONE);
}

static void source_set_index(hid_source_t *source, uint8_t index)
{
   from_source(source)->bt_index = index;
}

static void source_reset(hid_source_t *source)
{
   wiimote_emu_reset(&from_source(source)->container);
}

static void source_prepare(hid_source_t *source, bool is_sensor_bar_on)
{
   wiimote_emu_t *const self = from_source(source);
   /* The bindings are the same ones for all of it */
   quiesce_enter(ciface_input_quiesce());
   read_controls(self, &self->desired, is_sensor_bar_on);
   quiesce_exit(ciface_input_quiesce());
}

static void source_update(hid_source_t *source)
{
   wiimote_emu_t *const self            = from_source(source);
   const desired_state_t *const desired = &self->desired;

   self->status.buttons = desired->buttons;
   swap_extension(self, desired->extension.type, desired->has_motion_plus);

   wm_extension_update(get_extension(self, self->active_extension), &desired->extension);
   if (self->motion_plus_attached)
      wm_extension_update(&self->motion_plus.base, &desired->extension);

   /* One report at most. With something attached or detached the title is told, and has to set the
    * mode again; a read that is going on still goes on after that (WiiBrew). */
   if (wm_extension_port_is_device_connected(&self->extension_port) != self->status.extension)
   {
      self->reporting_mode = WM_INPUT_DISABLED;
      send_status(self);
   }
   else if (!send_read_data(self))
      send_data(self, desired);
}

static bool source_is_button_held(hid_source_t *source)
{
   wiimote_emu_t *const self = from_source(source);
   bool held;
   quiesce_enter(ciface_input_quiesce());
   held = read_buttons(self, is_turned(self, &self->sideways, 0)) != 0;
   quiesce_exit(ciface_input_quiesce());
   return held;
}

static const hid_source_ops_t s_source_ops = {
   source_set_index,
   source_reset,
   source_reset,
   source_prepare,
   source_update,
   source_output,
   source_is_button_held
};

/* ---- The remote */

/* path is room for one */
static void default_eeprom(eeprom_t *eeprom, char *path, size_t path_size)
{
   static const uint8_t unknown_0x16d0[24] = { 0x00, 0x00, 0x00, 0xFF, 0x11, 0xEE, 0x00, 0x00, 0x33,
      0xCC, 0x44, 0xBB, 0x00, 0x00, 0x66, 0x99, 0x77, 0x88, 0x00, 0x00, 0x2B, 0x01, 0xE8, 0x13 };
   /* Four points, the 2 high bits of two of them in one byte, and the checksum */
   static const uint8_t ir_calibration[11] = {
      IR_LOW_X & 0xFF, IR_LOW_Y & 0xFF,
      (IR_LOW_Y & 0x300) >> 2 | (IR_LOW_X & 0x300) >> 4 | (IR_LOW_Y & 0x300) >> 6
         | (IR_HIGH_X & 0x300) >> 8,
      IR_HIGH_X & 0xFF, IR_LOW_Y & 0xFF,
      IR_HIGH_X & 0xFF, IR_HIGH_Y & 0xFF,
      (IR_HIGH_Y & 0x300) >> 2 | (IR_HIGH_X & 0x300) >> 4 | (IR_HIGH_Y & 0x300) >> 6
         | (IR_LOW_X & 0x300) >> 8,
      IR_LOW_X & 0xFF, IR_HIGH_Y & 0xFF,
      0
   };
   static const uint8_t accel_calibration[10] = { ACCEL_ZERO_G, ACCEL_ZERO_G, ACCEL_ZERO_G, 0,
      ACCEL_ONE_G, ACCEL_ONE_G, ACCEL_ONE_G, 0, 0, 0 };
   int i;

   memset(eeprom, 0, sizeof(*eeprom));
   memcpy(eeprom->unknown_0x16d0, unknown_0x16d0, sizeof(unknown_0x16d0));
   for (i = 0; i < 2; i++)
   {
      memcpy(eeprom->ir_calibration[i], ir_calibration, sizeof(ir_calibration));
      wm_update_calibration_checksum(eeprom->ir_calibration[i], sizeof(ir_calibration), 1);
      memcpy(eeprom->accel_calibration[i], accel_calibration, sizeof(accel_calibration));
      wm_update_calibration_checksum(eeprom->accel_calibration[i], sizeof(accel_calibration), 1);
   }

   snprintf(path, path_size, "%s/mii.bin", common_file_user_path(D_SESSION_WIIROOT_IDX));
   if (common_file_exists(path))
   {
      rfile_read_first(path, eeprom->mii_data[0], sizeof(eeprom->mii_data[0]));
      memcpy(eeprom->mii_data[1], eeprom->mii_data[0], sizeof(eeprom->mii_data[0]));
   }
}

/* TODO: the Wii's folder can be another when it is written than it was when it was read */
static void reload_eeprom(wiimote_emu_t *self)
{
   char path[2048];

   snprintf(path, sizeof(path), "%s/%s.bin", common_file_user_path(D_SESSION_WIIROOT_IDX),
         self->name);
   if (self->eeprom_dirty)
   {
      common_log(LOG_INFO, "Wrote EEPROM for %s", self->name);
      filestream_write_file(path, &self->eeprom, sizeof(self->eeprom));
      self->eeprom_dirty = false;
   }
   if (       !common_file_exists(path)
         || !rfile_read_first(path, &self->eeprom, sizeof(self->eeprom)))
      default_eeprom(&self->eeprom, path, sizeof(path));
}

void wiimote_emu_reset(cemu_container_t *remote)
{
   wiimote_emu_t *const self = (wiimote_emu_t*)remote;

   set_rumble(self, false);
   self->reporting_mode       = WM_INPUT_CORE;
   self->reporting_continuous = false;
   self->speaker_mute         = false;
   memset(&self->read_request, 0, sizeof(self->read_request));
   reload_eeprom(self);

   wm_i2c_bus_reset(&self->i2c_bus);
   wm_i2c_bus_add_slave(&self->i2c_bus, &self->speaker_slave);
   wm_i2c_bus_add_slave(&self->i2c_bus, &self->camera_slave);

   /* Nothing attached, and from there one step to what is wanted */
   self->motion_plus_attached = false;
   self->active_extension     = WM_EXTENSION_NONE;
   wm_extension_port_attach(&self->extension_port, get_extension(self, WM_EXTENSION_NONE));
   wm_extension_port_attach(&self->motion_plus.extension_port,
         get_extension(self, WM_EXTENSION_NONE));
   swap_extension(self, (wm_extension_number_t)cemu_attachments_selected(
            self->groups[WIIMOTE_EMU_GROUP_ATTACHMENTS]),
         cemu_setting_get_bool(&self->motion_plus_wanted));

   memset(&self->speaker, 0, sizeof(self->speaker));
   self->adpcm.predictor = 0;
   self->adpcm.step      = 127;
   memset(&self->camera, 0, sizeof(self->camera));
   self->camera_enabled = false;

   /* No status is sent for a connection, but one is for an extension that is there already: the
    * first update sees one that the status does not have */
   memset(&self->status, 0, sizeof(self->status));

   memset(&self->swing_state, 0, sizeof(self->swing_state));
   memset(&self->tilt_state, 0, sizeof(self->tilt_state));
   memset(&self->point_state, 0, sizeof(self->point_state));
   memset(&self->shake_state, 0, sizeof(self->shake_state));
   wm_imu_cursor_state_init(&self->imu_cursor_state);
}

void wiimote_emu_do_state(cemu_container_t *remote, pointer_wrap_t *p)
{
   wiimote_emu_t *const self = (wiimote_emu_t*)remote;

   POINTER_WRAP_DO(p, self->reporting_mode);
   pointer_wrap_do_bool(p, &self->reporting_continuous);
   pointer_wrap_do_bool(p, &self->speaker_mute);
   POINTER_WRAP_DO(p, self->status);
   POINTER_WRAP_DO(p, self->eeprom);
   POINTER_WRAP_DO(p, self->read_request);
   POINTER_WRAP_DO(p, self->adpcm);
   POINTER_WRAP_DO(p, self->speaker);
   POINTER_WRAP_DO(p, self->camera);
   pointer_wrap_do_bool(p, &self->motion_plus_attached);
   POINTER_WRAP_DO(p, self->active_extension);

   if (pointer_wrap_is_read(p))
   {
      self->camera_enabled = self->status.ir;
      if (self->active_extension >= WM_EXTENSION_MAX)
         self->active_extension = WM_EXTENSION_NONE;
   }

   wm_extension_port_attach(&self->extension_port, self->motion_plus_attached
         ? &self->motion_plus.base : get_extension(self, WM_EXTENSION_NONE));
   wm_extension_port_attach(self->motion_plus_attached ? &self->motion_plus.extension_port
         : &self->extension_port, get_extension(self, self->active_extension));
   if (self->motion_plus_attached)
      wm_extension_do_state(&self->motion_plus.base, p);
   if (self->active_extension != WM_EXTENSION_NONE)
      wm_extension_do_state(get_extension(self, self->active_extension), p);

   /* The IMU cursor's is where the player holds a real controller, which a state does not change */
   POINTER_WRAP_DO(p, self->swing_state);
   POINTER_WRAP_DO(p, self->tilt_state);
   POINTER_WRAP_DO(p, self->point_state);
   POINTER_WRAP_DO(p, self->shake_state);
   pointer_wrap_do_marker(p, "Wiimote");
}

hid_source_t *wiimote_emu_hid_source(cemu_container_t *remote)
{
   return remote ? &((wiimote_emu_t*)remote)->source : NULL;
}

cemu_group_t *wiimote_emu_get_group(cemu_container_t *remote, enum wiimote_emu_group group)
{
   return ((wiimote_emu_t*)remote)->groups[group];
}

wm_extension_t *wiimote_emu_get_extension(cemu_container_t *remote, wm_extension_number_t number)
{
   return get_extension((wiimote_emu_t*)remote, number);
}

/* As the config's controller */

static const char *remote_name(const cemu_container_t *container)
{
   return ((const wiimote_emu_t*)container)->name;
}

static void remote_destroy(cemu_container_t *container)
{
   wiimote_emu_t *const self = (wiimote_emu_t*)container;
   wm_motion_plus_deinit(&self->motion_plus);
   /* the groups go first: the expressions still bound hold the controller's variables */
   cemu_container_deinit(&self->container);
   cemu_setting_value_deinit(&self->sideways);
   cemu_setting_value_deinit(&self->upright);
   cemu_setting_value_deinit(&self->battery);
   cemu_setting_value_deinit(&self->motion_plus_wanted);
   cemu_setting_value_deinit(&self->fov_x);
   cemu_setting_value_deinit(&self->fov_y);
   cemu_setting_value_deinit(&self->speaker_pan);
   cemu_controller_deinit(&self->controller);
   free(self);
}

static cemu_controller_t *remote_controller(cemu_container_t *container)
{
   return &((wiimote_emu_t*)container)->controller;
}

/* The expressions for the first controls of a group */
static void set_expressions(wiimote_emu_t *self, enum wiimote_emu_group group,
      const char *const *expressions, int count)
{
   int i;
   for (i = 0; i < count; i++)
      cemu_group_set_control_expression(self->groups[group], i, expressions[i]);
}

static void remote_load_defaults(cemu_container_t *container)
{
   wiimote_emu_t *const self = (wiimote_emu_t*)container;
#ifdef ANDROID
   static const char *const rumble[] = { "`Android/0/Device Sensors:Motor 0`" };
   static const char *const accelerometer[] = {
      "`Android/0/Device Sensors:Accel Up`", "`Android/0/Device Sensors:Accel Down`",
      "`Android/0/Device Sensors:Accel Left`", "`Android/0/Device Sensors:Accel Right`",
      "`Android/0/Device Sensors:Accel Forward`", "`Android/0/Device Sensors:Accel Backward`"
   };
   static const char *const gyroscope[] = {
      "`Android/0/Device Sensors:Gyro Pitch Up`", "`Android/0/Device Sensors:Gyro Pitch Down`",
      "`Android/0/Device Sensors:Gyro Roll Left`", "`Android/0/Device Sensors:Gyro Roll Right`",
      "`Android/0/Device Sensors:Gyro Yaw Left`", "`Android/0/Device Sensors:Gyro Yaw Right`"
   };
#else
   /* A, B, 1, 2, -, +, Home */
   static const char *const buttons[] = {
#if defined(HAVE_X11) && HAVE_X11
      "`Click 1`", "`Click 3`",
#elif defined(__APPLE__)
      "`Left Click`", "`Right Click`",
#else
      "`Click 0`", "`Click 1`",
#endif
      "`1`", "`2`", "Q", "E",
#ifdef _WIN32
      "RETURN"
#else
      "Return"
#endif
   };
#ifdef _WIN32
   static const char *const dpad[] = { "UP", "DOWN", "LEFT", "RIGHT" };
#elif defined(__APPLE__)
   static const char *const dpad[] = { "`Up Arrow`", "`Down Arrow`", "`Left Arrow`",
      "`Right Arrow`" };
#else
   static const char *const dpad[] = { "Up", "Down", "Left", "Right" };
#endif
#ifdef __APPLE__
   static const char *const shake[] = { "`Middle Click`", "`Middle Click`", "`Middle Click`" };
#else
   static const char *const shake[] = { "`Click 2`", "`Click 2`", "`Click 2`" };
#endif
   static const char *const point[] = { "`Cursor Y-`", "`Cursor Y+`", "`Cursor X-`",
      "`Cursor X+`" };
   static const char *const accelerometer[] = { "`Accel Up`", "`Accel Down`", "`Accel Left`",
      "`Accel Right`", "`Accel Forward`", "`Accel Backward`" };
   static const char *const gyroscope[] = { "`Gyro Pitch Up`", "`Gyro Pitch Down`",
      "`Gyro Roll Left`", "`Gyro Roll Right`", "`Gyro Yaw Left`", "`Gyro Yaw Right`" };
   static const char *const passthrough[] = {
      "`IR Object 1 X`", "`IR Object 1 Y`", "`IR Object 1 Size`",
      "`IR Object 2 X`", "`IR Object 2 Y`", "`IR Object 2 Size`",
      "`IR Object 3 X`", "`IR Object 3 Y`", "`IR Object 3 Size`",
      "`IR Object 4 X`", "`IR Object 4 Y`", "`IR Object 4 Size`"
   };
#endif

   cemu_controller_load_defaults(&self->controller, container);

#ifdef ANDROID
   set_expressions(self, WIIMOTE_EMU_GROUP_RUMBLE, rumble, 1);
#else
   set_expressions(self, WIIMOTE_EMU_GROUP_BUTTONS, buttons, 7);
   set_expressions(self, WIIMOTE_EMU_GROUP_DPAD, dpad, 4);
   set_expressions(self, WIIMOTE_EMU_GROUP_SHAKE, shake, 3);
   set_expressions(self, WIIMOTE_EMU_GROUP_POINT, point, 4);
   set_expressions(self, WIIMOTE_EMU_GROUP_IR_PASSTHROUGH, passthrough, 12);
#endif
   set_expressions(self, WIIMOTE_EMU_GROUP_IMU_ACCELEROMETER, accelerometer, 6);
   set_expressions(self, WIIMOTE_EMU_GROUP_IMU_GYROSCOPE, gyroscope, 6);

   cemu_attachments_set_selected(self->groups[WIIMOTE_EMU_GROUP_ATTACHMENTS],
         WM_EXTENSION_NUNCHUK);
   wm_nunchuk_load_defaults(get_extension(self, WM_EXTENSION_NUNCHUK));
}

static const cemu_container_ops_t s_container_ops = {
   remote_name,
   remote_destroy,
   remote_controller,
   remote_load_defaults
};

/* A group that a typed init made in cemu_group_alloc's storage */
static void add_group(wiimote_emu_t *self, enum wiimote_emu_group index, cemu_group_t *group)
{
   self->groups[index] = group;
   cemu_container_add_group(&self->container, cemu_group_adopt(group));
}

static void add_plain_group(wiimote_emu_t *self, enum wiimote_emu_group index, const char *name)
{
   cemu_group_t *const group = cemu_group_alloc();
   cemu_group_init(group, name, name, CEMU_GROUP_OTHER, CEMU_ALWAYS_ENABLED);
   add_group(self, index, group);
}

static void add_setting(wiimote_emu_t *self, enum wiimote_emu_group group,
      cemu_setting_value_t *value, enum cemu_setting_type type, const char *name,
      double default_value)
{
   cemu_setting_value_init(value);
   cemu_group_add_setting(self->groups[group], value, type, name, default_value);
}

static void add_attachments(cemu_group_t *group)
{
   /* In the order of the WM_EXTENSION_* */
   static wm_extension_t *(*const makers[WM_EXTENSION_MAX])(void) = {
      wm_extension_none_new,
      wm_nunchuk_new,
      wm_classic_new,
      wm_guitar_new,
      wm_drums_new,
      wm_turntable_new,
      wm_udraw_tablet_new,
      wm_drawsome_tablet_new,
      wm_tatacon_new,
      wm_shinkansen_new
   };
   int i;
   for (i = 0; i < WM_EXTENSION_MAX; i++)
      cemu_attachments_add(group, &makers[i]()->container);
}

cemu_container_t *wiimote_emu_new(unsigned index)
{
   static const char *const buttons[]    = { "A", "B", "1", "2", "-", "+", "Home" };
   static const char *const directions[] = { "Up", "Down", "Left", "Right" };
   wiimote_emu_t *const self             = (wiimote_emu_t*)calloc(1, sizeof(*self));
   cemu_group_t *group;
   int i;

   if (!self)
      abort();
   cemu_container_init(&self->container, &s_container_ops);
   cemu_controller_init(&self->controller);
   self->source.ops        = &s_source_ops;
   self->speaker_slave.ops = &s_speaker_ops;
   self->camera_slave.ops  = &s_camera_ops;
   self->index             = (uint8_t)index;
   self->bt_index          = (uint8_t)index;
   if (index == WIIMOTE_BALANCE_BOARD)
      snprintf(self->name, sizeof(self->name), "BalanceBoard");
   else
      snprintf(self->name, sizeof(self->name), "Wiimote%u", index + 1);
   wm_motion_plus_init(&self->motion_plus);
   wm_i2c_bus_init(&self->i2c_bus);
   wm_extension_port_init(&self->extension_port, &self->i2c_bus);

   group = cemu_group_alloc();
   cemu_buttons_init(group, "Buttons", "Buttons");
   for (i = 0; i < 7; i++)
      cemu_group_add_input(group, CEMU_DO_NOT_TRANSLATE, buttons[i],
            i == 6 ? "HOME" : buttons[i]);
   add_group(self, WIIMOTE_EMU_GROUP_BUTTONS, group);

   group = cemu_group_alloc();
   cemu_buttons_init(group, "D-Pad", "D-Pad");
   for (i = 0; i < 4; i++)
      cemu_group_add_input(group, CEMU_TRANSLATE, directions[i], directions[i]);
   add_group(self, WIIMOTE_EMU_GROUP_DPAD, group);

   group = cemu_group_alloc();
   cemu_cursor_init(group, "IR", "Point");
   add_group(self, WIIMOTE_EMU_GROUP_POINT, group);
   group = cemu_group_alloc();
   cemu_shake_init(group, "Shake", 1);
   add_group(self, WIIMOTE_EMU_GROUP_SHAKE, group);
   group = cemu_group_alloc();
   cemu_tilt_init(group, "Tilt");
   add_group(self, WIIMOTE_EMU_GROUP_TILT, group);
   group = cemu_group_alloc();
   cemu_force_init(group, "Swing");
   add_group(self, WIIMOTE_EMU_GROUP_SWING, group);

   group = cemu_group_alloc();
   cemu_imu_cursor_init(group, "IMUIR", "Point");
   add_group(self, WIIMOTE_EMU_GROUP_IMU_POINT, group);
   add_setting(self, WIIMOTE_EMU_GROUP_IMU_POINT, &self->fov_x, CEMU_SETTING_DOUBLE,
         "Horizontal FOV", CAMERA_FOV_X / COMMON_TAU * 360);
   add_setting(self, WIIMOTE_EMU_GROUP_IMU_POINT, &self->fov_y, CEMU_SETTING_DOUBLE,
         "Vertical FOV", CAMERA_FOV_Y / COMMON_TAU * 360);

   group = cemu_group_alloc();
   cemu_ir_passthrough_init(group, "IRPassthrough", "Point (Passthrough)");
   add_group(self, WIIMOTE_EMU_GROUP_IR_PASSTHROUGH, group);
   group = cemu_group_alloc();
   cemu_imu_accelerometer_init(group, "IMUAccelerometer", "Accelerometer");
   add_group(self, WIIMOTE_EMU_GROUP_IMU_ACCELEROMETER, group);
   group = cemu_group_alloc();
   cemu_imu_gyroscope_init(group, "IMUGyroscope", "Gyroscope");
   add_group(self, WIIMOTE_EMU_GROUP_IMU_GYROSCOPE, group);

   /* In is_turned's order */
   group = cemu_group_alloc();
   cemu_modify_settings_init(group, "Hotkeys");
   cemu_modify_settings_add_input(group, "Sideways Toggle", true);
   cemu_modify_settings_add_input(group, "Upright Toggle", true);
   cemu_modify_settings_add_input(group, "Sideways Hold", false);
   cemu_modify_settings_add_input(group, "Upright Hold", false);
   add_group(self, WIIMOTE_EMU_GROUP_HOTKEYS, group);

   group = cemu_group_alloc();
   cemu_attachments_init(group, "Extension");
   add_attachments(group);
   add_group(self, WIIMOTE_EMU_GROUP_ATTACHMENTS, group);
   add_setting(self, WIIMOTE_EMU_GROUP_ATTACHMENTS, &self->motion_plus_wanted, CEMU_SETTING_BOOL,
         "Attach MotionPlus", 1);

   add_plain_group(self, WIIMOTE_EMU_GROUP_RUMBLE, "Rumble");
   cemu_group_add_output(self->groups[WIIMOTE_EMU_GROUP_RUMBLE], CEMU_TRANSLATE, "Motor");

   /* Sideways and upright at once, it points to the left with the buttons towards the player */
   add_plain_group(self, WIIMOTE_EMU_GROUP_OPTIONS, "Options");
   add_setting(self, WIIMOTE_EMU_GROUP_OPTIONS, &self->speaker_pan, CEMU_SETTING_DOUBLE,
         "Speaker Pan", 0);
   add_setting(self, WIIMOTE_EMU_GROUP_OPTIONS, &self->battery, CEMU_SETTING_DOUBLE, "Battery",
         95);
   add_setting(self, WIIMOTE_EMU_GROUP_OPTIONS, &self->upright, CEMU_SETTING_BOOL,
         "Upright Wiimote", 0);
   add_setting(self, WIIMOTE_EMU_GROUP_OPTIONS, &self->sideways, CEMU_SETTING_BOOL,
         "Sideways Wiimote", 0);

   wiimote_emu_reset(&self->container);
   self->desired.acceleration.x = ACCEL_ZERO_G << 2;
   self->desired.acceleration.y = ACCEL_ZERO_G << 2;
   self->desired.acceleration.z = ACCEL_ONE_G << 2;
   clear_camera_points(self->desired.camera_points);
   return &self->container;
}
