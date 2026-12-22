/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_WIIMOTEEMU_EXTENSION_NUNCHUK_H
#define CORE_HW_WIIMOTEEMU_EXTENSION_NUNCHUK_H

#include <stdint.h>

#include <retro_common_api.h>

#include "Core/HW/WiimoteEmu/Extension/Extension.h"

RETRO_BEGIN_DECLS

enum wm_nunchuk_group
{
   WM_NUNCHUK_GROUP_BUTTONS,
   WM_NUNCHUK_GROUP_STICK,
   WM_NUNCHUK_GROUP_TILT,
   WM_NUNCHUK_GROUP_SWING,
   WM_NUNCHUK_GROUP_SHAKE,
   WM_NUNCHUK_GROUP_IMU_ACCELEROMETER
};

/* The 6 bytes of report data: stick x and y, the accelerometer's 8 MSBs of x, y and z, then
 * Z and C (0 == pressed) with the accelerometer's 2 LSBs of x, y and z */
typedef struct wm_nunchuk_data
{
   uint8_t bytes[6];
} wm_nunchuk_data_t;

#define WM_NUNCHUK_BUTTON_C 0x02
#define WM_NUNCHUK_BUTTON_Z 0x01

wm_extension_t *wm_nunchuk_new(void);
/* Null for no such group */
cemu_group_t *wm_nunchuk_get_group(wm_extension_t *extension, enum wm_nunchuk_group group);
/* The keyboard mapping a new Wii Remote starts with */
void wm_nunchuk_load_defaults(wm_extension_t *extension);

RETRO_END_DECLS

#endif
