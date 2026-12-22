/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/WiimoteEmu/MotionPlus.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#include "Common/Hash.h"
#include "Common/Logging/LogC.h"
#include "Common/StringUtil.h"
#include "Core/HW/WiimoteEmu/Extension/DesiredExtensionState.h"

/* The M+ challenge parameters, little endian. A real M+ uses random values each run (any m with
 * 2 <= m < n will do); these are fixed, from m = "DOLPHIN DOES WHAT NINTENDON'T." with its
 * terminator as a big-endian integer, the certificate modulus n and sqrt(v):
 * x = m^2 mod n, y0 = m, y1 = m * sqrt(v) mod n. */
static const uint8_t s_challenge_x[0x40] = {
      0x00, 0x00, 0x44, 0x38, 0xb2, 0xc9, 0xba, 0x61, 0xe2, 0x50, 0x9e, 0x53, 0x06,
      0xbe, 0xa5, 0x35, 0x0a, 0x81, 0xf0, 0x53, 0x7e, 0x70, 0x27, 0x62, 0xc5, 0xdf,
      0xbe, 0x52, 0x13, 0x22, 0x72, 0xa3, 0x28, 0x25, 0x1b, 0x7c, 0xb5, 0x48, 0xe4,
      0xd5, 0x37, 0x45, 0x98, 0xc4, 0x5a, 0x16, 0x4f, 0x3d, 0xdc, 0x81, 0x6a, 0x93,
      0xd1, 0x24, 0xd8, 0x52, 0xb3, 0xd6, 0x1a, 0x39, 0x3a, 0x12, 0x00, 0x00,
};
static const uint8_t s_challenge_y0[0x40] = {
      0x00, 0x2e, 0x54, 0x27, 0x4e, 0x4f, 0x44, 0x4e, 0x45, 0x54, 0x4e, 0x49, 0x4e,
      0x20, 0x54, 0x41, 0x48, 0x57, 0x20, 0x53, 0x45, 0x4f, 0x44, 0x20, 0x4e, 0x49,
      0x48, 0x50, 0x4c, 0x4f, 0x44, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
static const uint8_t s_challenge_y1[0x40] = {
      0xaa, 0x4b, 0xba, 0xfd, 0xe9, 0xfe, 0xff, 0x8a, 0x91, 0x0f, 0xa1, 0xec, 0x60,
      0xc6, 0x5c, 0xf8, 0x46, 0x59, 0xe9, 0xa0, 0xc2, 0x73, 0xbd, 0x7f, 0xcf, 0x7c,
      0xd6, 0x39, 0x32, 0x70, 0x45, 0x00, 0x99, 0x4f, 0x87, 0xe0, 0x22, 0xfc, 0xce,
      0xf8, 0x8a, 0xbb, 0x87, 0x34, 0xd5, 0xc8, 0x08, 0x69, 0xe1, 0xa9, 0x27, 0x2f,
      0xef, 0x81, 0xde, 0x66, 0xac, 0x33, 0x68, 0x1d, 0x58, 0xc3, 0x44, 0x2e,
};

#define INACTIVE_DEVICE_ADDR 0x53
#define ACTIVE_DEVICE_ADDR 0x52

#define PASSTHROUGH_MODE_OFFSET 0xfe

#define CALIBRATION_BITS 16

#define CALIBRATION_ZERO (1 << (CALIBRATION_BITS - 1))
/* Values are similar to that of a typical real M+. */
#define CALIBRATION_SCALE_OFFSET 0x4400
#define CALIBRATION_FAST_SCALE_DEGREES 0x4b0
#define CALIBRATION_SLOW_SCALE_DEGREES 0x10e

#define BITS_OF_PRECISION 14
#define ZERO_VALUE (CALIBRATION_ZERO >> (CALIBRATION_BITS - BITS_OF_PRECISION))
#define MAX_VALUE ((1 << BITS_OF_PRECISION) - 1)

#define VALUE_SCALE (CALIBRATION_SCALE_OFFSET >> (CALIBRATION_BITS - BITS_OF_PRECISION))
#define MP_TAU 6.2831853071795865
/* In float, as the C++ constants were */
#define VALUE_SCALE_DEGREES ((float)VALUE_SCALE / (float)MP_TAU * 360)
#define SLOW_SCALE (VALUE_SCALE_DEGREES / CALIBRATION_SLOW_SCALE_DEGREES)
#define FAST_SCALE (VALUE_SCALE_DEGREES / CALIBRATION_FAST_SCALE_DEGREES)

/* SLOW_MAX_RAD_PER_SEC assumes calibrated zero is at center of sensor values. */
#define SENSOR_RANGE (1 << (BITS_OF_PRECISION - 1))
#define SLOW_MAX_RAD_PER_SEC (SENSOR_RANGE / SLOW_SCALE)

/* The Wii Remote's update rate, as ::Wiimote::UPDATE_FREQ has it */
#define UPDATE_FREQ 200

/* Bits of the 6 bytes of M+ data: bytes 0-2 are yaw, roll and pitch's bits 0-7 */
#define DATA_PITCH_SLOW 0x01          /* byte 3 */
#define DATA_YAW_SLOW 0x02            /* byte 3, above it yaw's bits 8-13 */
#define DATA_EXTENSION_CONNECTED 0x01 /* byte 4 */
#define DATA_ROLL_SLOW 0x02           /* byte 4, above it roll's bits 8-13 */
#define DATA_ZERO 0x01                /* byte 5 */
#define DATA_IS_MP_DATA 0x02          /* byte 5, above it pitch's bits 8-13 */

enum
{
   ACTIVATION_INACTIVE,
   ACTIVATION_ACTIVATING,
   ACTIVATION_DEACTIVATING,
   ACTIVATION_ACTIVE
};

static int activation_status(const wm_motion_plus_t *mp)
{
   if ((ACTIVE_DEVICE_ADDR << 1) == mp->reg.ext_identifier[2])
   {
      if (WM_MP_CHALLENGE_ACTIVATING == mp->reg.challenge_state)
         return ACTIVATION_ACTIVATING;
      return ACTIVATION_ACTIVE;
   }

   if (mp->progress_timer != 0)
      return ACTIVATION_DEACTIVATING;
   return ACTIVATION_INACTIVE;
}

static uint8_t passthrough_mode(const wm_motion_plus_t *mp)
{
   return mp->reg.ext_identifier[4];
}

static void put_be16(uint8_t *out, uint16_t value)
{
   out[0] = (uint8_t)(value >> 8);
   out[1] = (uint8_t)value;
}

/* A calibration block: zeros and scales of yaw, roll and pitch, big endian, then degrees / 6 */
static void put_calibration_block(uint8_t *out, uint8_t degrees_div_6)
{
   /* Matching signedness of my real Wiimote+.
    * This also results in all values following the "right-hand rule". */
   const uint16_t yaw_scale = CALIBRATION_ZERO - CALIBRATION_SCALE_OFFSET;
   const uint16_t roll_scale = CALIBRATION_ZERO + CALIBRATION_SCALE_OFFSET;
   const uint16_t pitch_scale = CALIBRATION_ZERO - CALIBRATION_SCALE_OFFSET;

   put_be16(out + 0, CALIBRATION_ZERO);
   put_be16(out + 2, CALIBRATION_ZERO);
   put_be16(out + 4, CALIBRATION_ZERO);
   put_be16(out + 6, yaw_scale);
   put_be16(out + 8, roll_scale);
   put_be16(out + 10, pitch_scale);
   out[12] = degrees_div_6;
}

static void motion_plus_reset(wm_extension_t *extension)
{
   wm_motion_plus_t *const mp = (wm_motion_plus_t *)extension;
   /* Seeing as we allow disconnection of the M+, we'll say we're not integrated (0x00, not
    * 0x01). FYI: This ID changes on activation/deactivation */
   static const uint8_t initial_id[6] = {0x00, 0x00, 0xA6, 0x20, 0x00, 0x05};
   /* The fast block, uid 1 and the crc32's MSBs, then the slow block, uid 2 and the LSBs */
   uint8_t *const calibration = mp->reg.calibration_data;
   uint32_t crc_result;

   memset(&mp->reg, 0, sizeof(mp->reg));
   mp->progress_timer = 0;

   memcpy(mp->reg.ext_identifier, initial_id, sizeof(initial_id));

   /* Build calibration data. */
   put_calibration_block(calibration, CALIBRATION_FAST_SCALE_DEGREES / 6);
   put_calibration_block(calibration + 0x10, CALIBRATION_SLOW_SCALE_DEGREES / 6);

   /* From what I can tell, this value is only used to compare against a previously made copy.
    * If the value matches that of the last connected wiimote which passed the "challenge",
    * then it seems the "challenge" is not performed a second time. */
   calibration[0xd] = 0x0b;
   calibration[0x1d] = 0xe9;

   /* Checksum is crc32 of all data other than the checksum itself. */
   crc_result = common_crc32_start();
   crc_result = common_crc32_update(crc_result, calibration, 0xe);
   crc_result = common_crc32_update(crc_result, calibration + 0x10, 0xe);

   put_be16(calibration + 0x1e, (uint16_t)crc_result);
   put_be16(calibration + 0xe, (uint16_t)(crc_result >> 16));
}

static void motion_plus_do_state(wm_extension_t *extension, pointer_wrap_t *p)
{
   wm_motion_plus_t *const mp = (wm_motion_plus_t *)extension;
   pointer_wrap_do(p, &mp->reg, sizeof(mp->reg));
   pointer_wrap_do(p, &mp->progress_timer, 1);
}

static void activate(wm_motion_plus_t *mp)
{
#if COMMON_LOG_MAX_EFFECTIVE_LEVEL >= COMMON_LOG_LDEBUG
   common_log(COMMON_LOG_LDEBUG, COMMON_LOG_WIIMOTE, __FILE__, __LINE__, "M+ has been activated.");
#endif

   mp->reg.ext_identifier[2] = ACTIVE_DEVICE_ADDR << 1;

   /* We must do this to reset our extension_connected and is_mp_data flags: */
   memset(mp->reg.controller_data, 0, sizeof(mp->reg.controller_data));

   mp->reg.challenge_state = WM_MP_CHALLENGE_ACTIVATING;

   /* M+ takes a bit of time to activate. During which it is completely unresponsive.
    * This also affects the device detect pin which results in wiimote status reports. */
   mp->progress_timer = UPDATE_FREQ * 20 / 1000;
}

static void deactivate(wm_motion_plus_t *mp)
{
#if COMMON_LOG_MAX_EFFECTIVE_LEVEL >= COMMON_LOG_LDEBUG
   common_log(COMMON_LOG_LDEBUG, COMMON_LOG_WIIMOTE, __FILE__, __LINE__,
              "M+ has been deactivated.");
#endif

   mp->reg.ext_identifier[2] = INACTIVE_DEVICE_ADDR << 1;

   /* M+ takes a bit of time to deactivate. During which it is completely unresponsive.
    * This also affects the device detect pin which results in wiimote status reports. */
   mp->progress_timer = UPDATE_FREQ * 20 / 1000;
}

static void on_passthrough_mode_write(wm_motion_plus_t *mp)
{
   const int status = activation_status(mp);

   switch (passthrough_mode(mp))
   {
      case WM_MP_PASSTHROUGH_DISABLED:
      case WM_MP_PASSTHROUGH_NUNCHUK:
      case WM_MP_PASSTHROUGH_CLASSIC:
         if (ACTIVATION_ACTIVE != status)
            activate(mp);
         break;

      default:
         if (ACTIVATION_INACTIVE != status)
            deactivate(mp);
         break;
   }
}

static int motion_plus_bus_read(wm_i2c_slave_t *slave, uint8_t slave_addr, uint8_t addr, int count,
                                uint8_t *data_out)
{
   wm_motion_plus_t *const mp = (wm_motion_plus_t *)wm_extension_from_slave(slave);

   switch (activation_status(mp))
   {
      case ACTIVATION_INACTIVE:
         if (INACTIVE_DEVICE_ADDR != slave_addr)
         {
            /* Passthrough to the connected extension. (if any) */
            return wm_i2c_bus_read(&mp->i2c_bus, slave_addr, addr, count, data_out);
         }

         /* Perform a normal read of the M+ register. */
         return wm_i2c_raw_read(&mp->reg, addr, count, data_out);

      case ACTIVATION_ACTIVE:
         /* FYI: Motion plus does not respond to 0x53 when activated. */
         if (ACTIVE_DEVICE_ADDR != slave_addr)
         {
            /* No i2c passthrough when activated. */
            return 0;
         }

         /* Perform a normal read of the M+ register. */
         return wm_i2c_raw_read(&mp->reg, addr, count, data_out);

      default:
         /* Activating or deactivating: the extension port is completely unresponsive here. */
         return 0;
   }
}

static int motion_plus_bus_write(wm_i2c_slave_t *slave, uint8_t slave_addr, uint8_t addr, int count,
                                 const uint8_t *data_in)
{
   wm_motion_plus_t *const mp = (wm_motion_plus_t *)wm_extension_from_slave(slave);
   int result;

   switch (activation_status(mp))
   {
      case ACTIVATION_INACTIVE:
         if (INACTIVE_DEVICE_ADDR != slave_addr)
         {
            /* Passthrough to the connected extension. (if any) */
            return wm_i2c_bus_write(&mp->i2c_bus, slave_addr, addr, count, data_in);
         }

#if COMMON_LOG_MAX_EFFECTIVE_LEVEL >= COMMON_LOG_LDEBUG
         {
            const common_log_text_t text = common_array_to_string(data_in, count, 20, true);
            common_log(COMMON_LOG_LDEBUG, COMMON_LOG_WIIMOTE, __FILE__, __LINE__,
                       "Inactive M+ write %#x : %s", (unsigned)addr, text.str);
         }
#endif

         result = wm_i2c_raw_write(&mp->reg, addr, count, data_in);

         if (PASSTHROUGH_MODE_OFFSET == addr)
            on_passthrough_mode_write(mp);

         return result;

      case ACTIVATION_ACTIVE:
         /* FYI: Motion plus does not respond to 0x53 when activated. */
         if (ACTIVE_DEVICE_ADDR != slave_addr)
         {
            /* No i2c passthrough when activated. */
            return 0;
         }

#if COMMON_LOG_MAX_EFFECTIVE_LEVEL >= COMMON_LOG_LDEBUG
         {
            const common_log_text_t text = common_array_to_string(data_in, count, 20, true);
            common_log(COMMON_LOG_LDEBUG, COMMON_LOG_WIIMOTE, __FILE__, __LINE__,
                       "Active M+ write %#x : %s", (unsigned)addr, text.str);
         }
#endif

         result = wm_i2c_raw_write(&mp->reg, addr, count, data_in);

         switch (addr)
         {
            case offsetof(wm_motion_plus_register_t, init_trigger):
               /* It seems a write of any value here triggers deactivation on a real M+. */
               deactivate(mp);

               /* Passthrough the write to the attached extension.
                * The M+ deactivation signal is cleverly the same as EXT initialization. */
               wm_i2c_bus_write(&mp->i2c_bus, slave_addr, addr, count, data_in);
               break;

            case offsetof(wm_motion_plus_register_t, challenge_type):
               if (WM_MP_CHALLENGE_PARAMETER_X_READY == mp->reg.challenge_state)
               {
#if COMMON_LOG_MAX_EFFECTIVE_LEVEL >= COMMON_LOG_LDEBUG
                  common_log(COMMON_LOG_LDEBUG, COMMON_LOG_WIIMOTE, __FILE__, __LINE__,
                             "M+ challenge: %#x", (unsigned)mp->reg.challenge_type);
#endif

                  /* After games read parameter x they write here to request y0 or y1. */
                  if (0 == mp->reg.challenge_type)
                  {
                     /* Preparing y0 on the real M+ is almost instant (30ms maybe). */
                     mp->progress_timer = UPDATE_FREQ * 30 / 1000;
                  }
                  else
                  {
                     /* A real M+ takes about 1200ms to prepare y1.
                      * Games seem to not care that we don't take that long. */
                     mp->progress_timer = UPDATE_FREQ * 500 / 1000;
                  }

                  /* Games give the M+ a bit of time to compute the value.
                   * y0 gets about half a second.
                   * y1 gets at about 9.5 seconds.
                   * After this the M+ will fail the "challenge". */

                  mp->reg.challenge_state = WM_MP_CHALLENGE_PREPARING_Y;
               }
               break;

            case offsetof(wm_motion_plus_register_t, calibration_trigger):
               /* Games seem to invoke this to start and stop calibration. Exact consequences
                * unknown. */
#if COMMON_LOG_MAX_EFFECTIVE_LEVEL >= COMMON_LOG_LDEBUG
               common_log(COMMON_LOG_LDEBUG, COMMON_LOG_WIIMOTE, __FILE__, __LINE__,
                          "M+ calibration trigger: %#x", (unsigned)mp->reg.calibration_trigger);
#endif
               break;

            case PASSTHROUGH_MODE_OFFSET:
               /* Games sometimes (not often) write zero here to deactivate the M+. */
               on_passthrough_mode_write(mp);
               break;
         }

         return result;

      default:
         /* Activating or deactivating: the extension port is completely unresponsive here. */
         return 0;
   }
}

static bool motion_plus_read_device_detect_pin(const wm_extension_t *extension)
{
   const wm_motion_plus_t *const mp = (const wm_motion_plus_t *)extension;

   switch (activation_status(mp))
   {
      case ACTIVATION_INACTIVE:
         /* When inactive the device detect pin reads from the ext port: */
         return wm_extension_port_is_device_connected(&mp->extension_port);

      case ACTIVATION_ACTIVE:
         return true;

      default:
         return false;
   }
}

static void motion_plus_build_desired_state(wm_extension_t *extension,
                                            wm_desired_extension_state_t *target)
{
   /* MotionPlus is handled separately, nothing to do here. */
   (void)extension;
   (void)target;
}

static void motion_plus_update(wm_extension_t *extension,
                               const wm_desired_extension_state_t *target)
{
   wm_motion_plus_t *const mp = (wm_motion_plus_t *)extension;
   uint8_t *const data = mp->reg.controller_data;
   bool is_ext_connected;

   (void)target;

   if (mp->progress_timer)
      --mp->progress_timer;

   if (!mp->progress_timer && ACTIVATION_ACTIVATING == activation_status(mp))
   {
      /* M+ is active now that the timer is up. */
      mp->reg.challenge_state = WM_MP_CHALLENGE_PREPARING_X;

      /* Games give the M+ about a minute to prepare x before failure.
       * A real M+ can take about 1500ms.
       * The SDK seems to have a race condition that fails if a non-ready value is not read.
       * A necessary delay preventing challenge failure is not inserted if x is immediately
       * ready. So we must use at least a small delay.
       * Note: This does not delay game start. The challenge takes place in the background. */
      mp->progress_timer = UPDATE_FREQ * 500 / 1000;
   }

   if (ACTIVATION_ACTIVE != activation_status(mp))
      return;

   is_ext_connected = wm_extension_port_is_device_connected(&mp->extension_port);

   /* Check for extension change: */
   if (is_ext_connected != ((data[4] & DATA_EXTENSION_CONNECTED) != 0))
   {
      if (is_ext_connected)
      {
         /* Disable encryption */
         const uint8_t enc_data[1] = {0x55};
         uint8_t id_data[6] = {0, 0, 0, 0, 0, 0};

#if COMMON_LOG_MAX_EFFECTIVE_LEVEL >= COMMON_LOG_LDEBUG
         common_log(COMMON_LOG_LDEBUG, COMMON_LOG_WIIMOTE, __FILE__, __LINE__,
                    "M+ initializing new extension.");
#endif

         /* The M+ automatically initializes an extension when attached.
          * What we do here does not exactly match a real M+,
          * but it's close enough for our emulated extensions which are not very picky. */
         wm_i2c_bus_write(&mp->i2c_bus, ACTIVE_DEVICE_ADDR,
                          offsetof(wm_motion_plus_register_t, init_trigger), (int)sizeof(enc_data),
                          enc_data);

         /* Read identifier */
         wm_i2c_bus_read(&mp->i2c_bus, ACTIVE_DEVICE_ADDR,
                         offsetof(wm_motion_plus_register_t, ext_identifier), (int)sizeof(id_data),
                         id_data);
         mp->reg.passthrough_ext_id_0 = id_data[0];
         mp->reg.passthrough_ext_id_4 = id_data[4];
         mp->reg.passthrough_ext_id_5 = id_data[5];

         /* Read calibration data */
         wm_i2c_bus_read(&mp->i2c_bus, ACTIVE_DEVICE_ADDR,
                         offsetof(wm_motion_plus_register_t, calibration_data),
                         (int)sizeof(mp->reg.passthrough_ext_calib), mp->reg.passthrough_ext_calib);
      }

      /* Update flag in register: */
      data[4] = (uint8_t)((data[4] & ~DATA_EXTENSION_CONNECTED) |
                          (is_ext_connected ? DATA_EXTENSION_CONNECTED : 0));
   }

   /* Only perform any of the following challenge logic if our timer is up. */
   if (mp->progress_timer)
      return;

   switch (mp->reg.challenge_state)
   {
      case WM_MP_CHALLENGE_PREPARING_X:
         memcpy(mp->reg.challenge_data, s_challenge_x, sizeof(s_challenge_x));
#if COMMON_LOG_MAX_EFFECTIVE_LEVEL >= COMMON_LOG_LDEBUG
         common_log(COMMON_LOG_LDEBUG, COMMON_LOG_WIIMOTE, __FILE__, __LINE__,
                    "M+ parameter x ready.");
#endif
         mp->reg.challenge_state = WM_MP_CHALLENGE_PARAMETER_X_READY;
         break;

      case WM_MP_CHALLENGE_PREPARING_Y:
         memcpy(mp->reg.challenge_data,
                0 == mp->reg.challenge_type ? s_challenge_y0 : s_challenge_y1,
                sizeof(s_challenge_y0));
#if COMMON_LOG_MAX_EFFECTIVE_LEVEL >= COMMON_LOG_LDEBUG
         common_log(COMMON_LOG_LDEBUG, COMMON_LOG_WIIMOTE, __FILE__, __LINE__,
                    "M+ parameter y ready.");
#endif
         mp->reg.challenge_state = WM_MP_CHALLENGE_PARAMETER_Y_READY;
         break;

      default:
         break;
   }
}

static void motion_plus_destroy(wm_extension_t *extension)
{
   /* The M+ is its Wii Remote's, never an attachment */
   (void)extension;
}

static const wm_extension_ops_t motion_plus_ops = {
      motion_plus_read_device_detect_pin, motion_plus_reset,  motion_plus_do_state,
      motion_plus_build_desired_state,    motion_plus_update, motion_plus_destroy,
};

static const wm_i2c_slave_ops_t motion_plus_slave_ops = {motion_plus_bus_read,
                                                         motion_plus_bus_write};

void wm_motion_plus_init(wm_motion_plus_t *mp)
{
   memset(mp, 0, sizeof(*mp));
   wm_extension_init(&mp->base, &motion_plus_ops, &motion_plus_slave_ops, "MotionPlus");
   wm_i2c_bus_init(&mp->i2c_bus);
   wm_extension_port_init(&mp->extension_port, &mp->i2c_bus);
}

void wm_motion_plus_deinit(wm_motion_plus_t *mp)
{
   wm_extension_deinit(&mp->base);
}

wm_motion_plus_data_t wm_motion_plus_gyroscope_data(common_vec3_t angular_velocity)
{
   wm_motion_plus_data_t result;
   size_t i;

   memset(&result, 0, sizeof(result));

   for (i = 0; i != 3; ++i)
   {
      const float rad_per_sec = angular_velocity.data[i];
      /* Slow (high precision) scaling can be used if it fits in the sensor range. */
      const bool is_slow = fabsf(rad_per_sec) < SLOW_MAX_RAD_PER_SEC;
      const int32_t value = (int32_t)lroundf(rad_per_sec * (is_slow ? SLOW_SCALE : FAST_SCALE));
      const int32_t shifted = value + ZERO_VALUE;

      result.is_slow.data[i] = is_slow;
      result.gyro.data[i] =
            (uint16_t)(shifted < 0 ? 0 : (MAX_VALUE < shifted ? MAX_VALUE : shifted));
   }

   return result;
}

wm_motion_plus_data_t wm_motion_plus_default_gyroscope_data(void)
{
   wm_motion_plus_data_t result;
   size_t i;
   for (i = 0; i != 3; ++i)
   {
      result.gyro.data[i] = ZERO_VALUE;
      result.is_slow.data[i] = true;
   }
   return result;
}

/* Passthrough data modifications via wiibrew.org
 * Verified on real hardware via a test of every bit. */
static void apply_passthrough_modifications(uint8_t mode, uint8_t *data)
{
#define BIT(v, n) (((v) >> (n)) & 1)
#define SET_BIT(v, n, b) ((v) = (uint8_t)(((v) & ~(1 << (n))) | ((b) << (n))))
   if (mode == WM_MP_PASSTHROUGH_NUNCHUK)
   {
      /* Data passing through drops the least significant bit of the three accelerometer values.
       * Bit 7 of byte 5 is moved to bit 6 of byte 5, overwriting it */
      SET_BIT(data[5], 6, BIT(data[5], 7));
      /* Bit 0 of byte 4 is moved to bit 7 of byte 5 */
      SET_BIT(data[5], 7, BIT(data[4], 0));
      /* Bit 3 of byte 5 is moved to  bit 4 of byte 5, overwriting it */
      SET_BIT(data[5], 4, BIT(data[5], 3));
      /* Bit 1 of byte 5 is moved to bit 3 of byte 5 */
      SET_BIT(data[5], 3, BIT(data[5], 1));
      /* Bit 0 of byte 5 is moved to bit 2 of byte 5, overwriting it */
      SET_BIT(data[5], 2, BIT(data[5], 0));
   }
   else if (mode == WM_MP_PASSTHROUGH_CLASSIC)
   {
      /* Data passing through drops the least significant bit of the axes of the left (or only)
       * joystick Bit 0 of Byte 4 is overwritten [by the 'extension_connected' flag] Bits 0 and
       * 1 of Byte 5 are moved to bit 0 of Bytes 0 and 1, overwriting what was there before. */
      SET_BIT(data[0], 0, BIT(data[5], 0));
      SET_BIT(data[1], 0, BIT(data[5], 1));
   }
#undef BIT
#undef SET_BIT
}

void wm_motion_plus_prepare_input(wm_motion_plus_t *mp, const wm_motion_plus_data_t *gyroscope_data)
{
   uint8_t *const data = mp->reg.controller_data;
   uint8_t mplus_data[6];
   bool is_ext_connected;
   bool is_mp_data;

   if (activation_status(mp) != ACTIVATION_ACTIVE)
      return;

   /* FYI: A real M+ seems to always send some garbage/mystery data for the first report,
    * followed by a normal M+ data report, and then finally passhrough data (if enabled).
    * Things seem to work without doing that so we'll just send normal M+ data right away. */
   memcpy(mplus_data, data, sizeof(mplus_data));

   /* Maintain the current state of this bit rather than reading from the port.
    * We update this bit elsewhere and performs some tasks on change. */
   is_ext_connected = (mplus_data[4] & DATA_EXTENSION_CONNECTED) != 0;

   /* After the first "garbage" report a real M+ alternates between M+ and EXT data.
    * Failure to read from the extension results in a fallback to M+ data. */
   is_mp_data = (mplus_data[5] & DATA_IS_MP_DATA) == 0;

   /* If the last frame had M+ data try to send some non-M+ data: */
   if (!is_mp_data)
   {
      /* Real M+ only ever reads 6 bytes from the extension which is triggered by a read at 0x00.
       * Data after 6 bytes seems to be zero-filled.
       * After reading from the EXT, the real M+ uses that data for the next frame.
       * But we are going to use it for the current frame, because we can. */
      const int ext_amt = 6;

      switch (passthrough_mode(mp))
      {
         case WM_MP_PASSTHROUGH_DISABLED:
            /* Passthrough disabled, always send M+ data: */
            is_mp_data = true;
            break;

         case WM_MP_PASSTHROUGH_NUNCHUK:
         case WM_MP_PASSTHROUGH_CLASSIC:
            /* Always read from 0x52 @ 0x00: */
            if (ext_amt == wm_i2c_bus_read(&mp->i2c_bus, WM_EXTENSION_REPORT_I2C_SLAVE,
                                           WM_EXTENSION_REPORT_I2C_ADDR, ext_amt, data))
            {
               apply_passthrough_modifications(passthrough_mode(mp), data);
               memcpy(mplus_data, data, sizeof(mplus_data));
               /* Bit 0 and 1 of byte 5 contain a M+ flag and a zero bit which is set below. */
               is_mp_data = false;
            }
            else
            {
               /* Read failed (extension unplugged), Send M+ data instead */
               is_mp_data = true;
            }
            break;

         default:
            /* This really shouldn't happen as the M+ deactivates on an invalid mode write. */
            common_log(COMMON_LOG_LERROR, COMMON_LOG_WIIMOTE, __FILE__, __LINE__,
                       "M+ unknown passthrough-mode %d", (int)passthrough_mode(mp));
            is_mp_data = true;
            break;
      }
   }

   /* If the above logic determined this should be M+ data, update it here. */
   if (is_mp_data)
   {
      const uint16_t pitch_value = gyroscope_data->gyro.x;
      const uint16_t roll_value = gyroscope_data->gyro.y;
      const uint16_t yaw_value = gyroscope_data->gyro.z;

      /* Bits 0-7 */
      mplus_data[0] = (uint8_t)yaw_value;
      mplus_data[1] = (uint8_t)roll_value;
      mplus_data[2] = (uint8_t)pitch_value;

      /* The slow flags and bits 8-13 */
      mplus_data[3] = (uint8_t)((gyroscope_data->is_slow.x ? DATA_PITCH_SLOW : 0) |
                                (gyroscope_data->is_slow.z ? DATA_YAW_SLOW : 0) |
                                ((yaw_value >> 8) & 0x3f) << 2);
      mplus_data[4] = (uint8_t)((mplus_data[4] & DATA_EXTENSION_CONNECTED) |
                                (gyroscope_data->is_slow.y ? DATA_ROLL_SLOW : 0) |
                                ((roll_value >> 8) & 0x3f) << 2);
      mplus_data[5] = (uint8_t)((mplus_data[5] & DATA_ZERO) | DATA_IS_MP_DATA |
                                ((pitch_value >> 8) & 0x3f) << 2);
   }
   else
   {
      mplus_data[5] = (uint8_t)(mplus_data[5] & ~DATA_IS_MP_DATA);
   }

   mplus_data[4] = (uint8_t)((mplus_data[4] & ~DATA_EXTENSION_CONNECTED) |
                             (is_ext_connected ? DATA_EXTENSION_CONNECTED : 0));
   mplus_data[5] = (uint8_t)(mplus_data[5] & ~DATA_ZERO);

   memcpy(data, mplus_data, sizeof(mplus_data));
}
