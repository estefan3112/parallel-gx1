/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/WiimoteCommon/DataReport.h"

#include <string.h>

#include "Core/HW/WiimoteCommon/WiimoteReport.h"

/* How the accelerometer's bits are laid out. Two of them are in bits 5 and 6 of each of the
 * buttons' bytes. */
enum
{
   ACCEL_NONE = 0,
   ACCEL_NORMAL,      /* 8 bits an axis after the buttons, the low ones with the buttons */
   ACCEL_INTERLEAVE1, /* X's 8 bits, and the 4 high ones of Z with the buttons */
   ACCEL_INTERLEAVE2  /* Y's 8 bits, and the 4 low ones of Z with the buttons */
};

/* From WM_INPUT_CORE on */
static const wm_data_layout_t s_layouts[] = {
   /* 0x30: buttons */
   { 2, 1, ACCEL_NONE, 0, 0, 0, 0, 0 },
   /* 0x31: buttons, accelerometer */
   { 5, 1, ACCEL_NORMAL, 0, 0, 0, 0, 0 },
   /* 0x32: buttons, 8 bytes of the extension */
   { 10, 1, ACCEL_NONE, 0, 0, 0, 2, 8 },
   /* 0x33: buttons, accelerometer, 12 bytes of the camera */
   { 17, 1, ACCEL_NORMAL, 5, 12, 0, 0, 0 },
   /* 0x34: buttons, 19 bytes of the extension */
   { 21, 1, ACCEL_NONE, 0, 0, 0, 2, 19 },
   /* 0x35: buttons, accelerometer, 16 bytes of the extension */
   { 21, 1, ACCEL_NORMAL, 0, 0, 0, 5, 16 },
   /* 0x36: buttons, 10 bytes of the camera, 9 of the extension */
   { 21, 1, ACCEL_NONE, 2, 10, 0, 12, 9 },
   /* 0x37: buttons, accelerometer, 10 bytes of the camera, 6 of the extension */
   { 21, 1, ACCEL_NORMAL, 5, 10, 0, 15, 6 },
   /* 0x38 to 0x3c are none */
   { 0, 0, ACCEL_NONE, 0, 0, 0, 0, 0 },
   { 0, 0, ACCEL_NONE, 0, 0, 0, 0, 0 },
   { 0, 0, ACCEL_NONE, 0, 0, 0, 0, 0 },
   { 0, 0, ACCEL_NONE, 0, 0, 0, 0, 0 },
   { 0, 0, ACCEL_NONE, 0, 0, 0, 0, 0 },
   /* 0x3d: 21 bytes of the extension */
   { 21, 0, ACCEL_NONE, 0, 0, 0, 0, 21 },
   /* 0x3e, 0x3f: buttons, accelerometer and 36 bytes of the camera, over two reports */
   { 21, 1, ACCEL_INTERLEAVE1, 3, 18, 0, 0, 0 },
   { 21, 1, ACCEL_INTERLEAVE2, 3, 18, 18, 0, 0 }
};

static const wm_data_layout_t s_no_layout = { 0, 0, ACCEL_NONE, 0, 0, 0, 0, 0 };

bool wm_is_data_mode(uint8_t mode)
{
   return (mode >= WM_INPUT_CORE && mode <= WM_INPUT_CORE_ACCEL_IR10_EXT6)
      || (mode >= WM_INPUT_EXT21 && mode <= WM_INPUT_INTERLEAVE2);
}

const wm_data_layout_t *wm_data_layout_of(uint8_t mode)
{
   return wm_is_data_mode(mode) ? &s_layouts[mode - WM_INPUT_CORE] : &s_no_layout;
}

uint16_t wm_data_buttons(const wm_data_layout_t *layout, const uint8_t *data)
{
   uint16_t buttons;
   if (!layout->has_buttons)
      return 0;
   memcpy(&buttons, data, sizeof(buttons));
   return buttons & WM_BUTTON_MASK;
}

void wm_data_set_buttons(const wm_data_layout_t *layout, uint8_t *data, uint16_t buttons)
{
   uint16_t old;
   if (!layout->has_buttons)
      return;
   memcpy(&old, data, sizeof(old));
   buttons = (uint16_t)((old & ~WM_BUTTON_MASK) | (buttons & WM_BUTTON_MASK));
   memcpy(data, &buttons, sizeof(buttons));
}

/* The accelerometer bits with the buttons, two for each byte */
static void set_low_bits(uint8_t *data, unsigned first, unsigned second)
{
   data[0] = (uint8_t)((data[0] & ~0x60) | ((first & 3) << 5));
   data[1] = (uint8_t)((data[1] & ~0x60) | ((second & 3) << 5));
}

void wm_data_set_accel(const wm_data_layout_t *layout, uint8_t *data,
      const common_vec3_u16_t *accel)
{
   switch (layout->accel)
   {
      case ACCEL_NORMAL:
         data[2] = (uint8_t)(accel->x >> 2);
         data[3] = (uint8_t)(accel->y >> 2);
         data[4] = (uint8_t)(accel->z >> 2);
         /* one low bit of Y and Z each */
         set_low_bits(data, accel->x, ((accel->y >> 1) & 1) | (accel->z & 2));
         break;
      case ACCEL_INTERLEAVE1:
         data[2] = (uint8_t)(accel->x >> 2);
         set_low_bits(data, accel->z >> 6, accel->z >> 8);
         break;
      case ACCEL_INTERLEAVE2:
         data[2] = (uint8_t)(accel->y >> 2);
         set_low_bits(data, accel->z >> 2, accel->z >> 4);
         break;
      default:
         break;
   }
}
