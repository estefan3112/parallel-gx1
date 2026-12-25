/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_WIIMOTE_COMMON_WIIMOTE_REPORT_H
#define CORE_HW_WIIMOTE_COMMON_WIIMOTE_REPORT_H

/* The reports a Wii Remote sends and is sent */

#include <stdint.h>

/* The most bytes of one, with the HID header */
#define WM_MAX_PAYLOAD 23

/* From the remote */
enum
{
   WM_INPUT_DISABLED        = 0x00, /* none of the remote's: no reports are sent */
   WM_INPUT_STATUS          = 0x20,
   WM_INPUT_READ_DATA_REPLY = 0x21,
   WM_INPUT_ACK             = 0x22,
   /* The data reports, by what is in them (DataReport.h) */
   WM_INPUT_CORE                 = 0x30,
   WM_INPUT_CORE_ACCEL_IR10_EXT6 = 0x37,
   WM_INPUT_EXT21                = 0x3d,
   WM_INPUT_INTERLEAVE1          = 0x3e,
   WM_INPUT_INTERLEAVE2          = 0x3f
};

/* To the remote */
enum
{
   WM_OUTPUT_RUMBLE           = 0x10,
   WM_OUTPUT_LED              = 0x11,
   WM_OUTPUT_REPORT_MODE      = 0x12,
   WM_OUTPUT_IR_LOGIC_ENABLE  = 0x13,
   WM_OUTPUT_SPEAKER_ENABLE   = 0x14,
   WM_OUTPUT_REQUEST_STATUS   = 0x15,
   WM_OUTPUT_WRITE_DATA       = 0x16,
   WM_OUTPUT_READ_DATA        = 0x17,
   WM_OUTPUT_SPEAKER_DATA     = 0x18,
   WM_OUTPUT_SPEAKER_MUTE     = 0x19,
   WM_OUTPUT_IR_LOGIC_ENABLE2 = 0x1a
};

/* Where data is read and written */
enum
{
   /* Also at offset 0x0070 of the I2C slave 0x50, where access to it is an error */
   WM_SPACE_EEPROM = 0x00,
   WM_SPACE_I2C    = 0x01,
   /* Never used by games, but a real remote has it */
   WM_SPACE_I2C_ALT = 0x02
};

/* In acknowledgements and replies */
enum
{
   WM_ERROR_NONE = 0,
   /* A read or write during a read */
   WM_ERROR_BUSY = 4,
   /* No WM_SPACE_* */
   WM_ERROR_INVALID_SPACE = 6,
   /* No I2C slave answers at the address */
   WM_ERROR_NACK = 7,
   /* Outside of the EEPROM, or the EEPROM over I2C */
   WM_ERROR_INVALID_ADDRESS = 8
};

/* The bits of the buttons, two bytes, that are buttons: the others have accelerometer bits */
#define WM_BUTTON_MASK 0x9f1f

#pragma pack(push, 1)

/* To the remote, each after its id. The first bit of every one's first byte is the rumble. */
typedef struct wm_output_rumble
{
   uint8_t rumble : 1;
} wm_output_rumble_t;

/* WM_OUTPUT_IR_LOGIC_ENABLE, its second one, WM_OUTPUT_SPEAKER_ENABLE and _MUTE */
typedef struct wm_output_feature
{
   uint8_t rumble : 1;
   uint8_t ack : 1; /* to be acknowledged */
   uint8_t enable : 1;
} wm_output_feature_t;

typedef struct wm_output_leds
{
   uint8_t rumble : 1;
   uint8_t ack : 1;
   uint8_t : 2;
   uint8_t leds : 4;
} wm_output_leds_t;

typedef struct wm_output_mode
{
   uint8_t rumble : 1;
   uint8_t ack : 1;
   uint8_t continuous : 1;
   uint8_t : 5;
   uint8_t mode;
} wm_output_mode_t;

typedef struct wm_output_write_data
{
   uint8_t rumble : 1;
   uint8_t : 1;
   uint8_t space : 2;
   uint8_t : 4;
   uint8_t i2c_rw_ignored : 1;
   uint8_t slave_address : 7; /* for I2C */
   uint8_t address[2];        /* big endian */
   uint8_t size;
   uint8_t data[16];
} wm_output_write_data_t;

typedef struct wm_output_read_data
{
   uint8_t rumble : 1;
   uint8_t : 1;
   uint8_t space : 2;
   uint8_t : 4;
   uint8_t i2c_rw_ignored : 1;
   uint8_t slave_address : 7; /* for I2C */
   uint8_t address[2];        /* big endian */
   uint8_t size[2];           /* big endian */
} wm_output_read_data_t;

typedef struct wm_output_speaker_data
{
   uint8_t rumble : 1;
   uint8_t : 2;
   uint8_t length : 5;
   uint8_t data[20];
} wm_output_speaker_data_t;

/* From the remote. The status, which savestates have, is without its id. */
typedef struct wm_input_status
{
   uint16_t buttons;
   uint8_t battery_low : 1;
   uint8_t extension : 1;
   uint8_t speaker : 1;
   uint8_t ir : 1;
   uint8_t leds : 4;
   uint8_t padding[2];
   uint8_t battery;
} wm_input_status_t;

typedef struct wm_input_ack
{
   uint8_t report_id; /* WM_INPUT_ACK */
   uint16_t buttons;
   uint8_t acknowledged_id;
   uint8_t error_code;
} wm_input_ack_t;

typedef struct wm_input_read_data_reply
{
   uint8_t report_id; /* WM_INPUT_READ_DATA_REPLY */
   uint16_t buttons;
   uint8_t error : 4;
   uint8_t size_minus_one : 4;
   uint16_t address; /* big endian */
   uint8_t data[16];
} wm_input_read_data_reply_t;

#pragma pack(pop)

typedef char wm_report_size_check[sizeof(wm_output_leds_t) == 1 && sizeof(wm_output_mode_t) == 2
      && sizeof(wm_output_write_data_t) == 21 && sizeof(wm_output_read_data_t) == 6
      && sizeof(wm_output_speaker_data_t) == 21 && sizeof(wm_input_status_t) == 6
      && sizeof(wm_input_ack_t) == 5 && sizeof(wm_input_read_data_reply_t) == 22 ? 1 : -1];

#endif
