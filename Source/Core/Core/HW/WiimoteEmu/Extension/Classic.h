/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_WIIMOTEEMU_EXTENSION_CLASSIC_H
#define CORE_HW_WIIMOTEEMU_EXTENSION_CLASSIC_H

#include <stdint.h>

#include <retro_common_api.h>

#include "Core/HW/WiimoteEmu/Extension/Extension.h"

RETRO_BEGIN_DECLS

enum wm_classic_group
{
   WM_CLASSIC_GROUP_BUTTONS,
   WM_CLASSIC_GROUP_TRIGGERS,
   WM_CLASSIC_GROUP_DPAD,
   WM_CLASSIC_GROUP_LEFT_STICK,
   WM_CLASSIC_GROUP_RIGHT_STICK
};

/* The 6 bytes of report data: the 6-bit left stick, 5-bit right stick and 5-bit triggers
 * packed in 4 bytes, then the buttons, little endian (0 == pressed) */
typedef struct wm_classic_data
{
   uint8_t bytes[6];
} wm_classic_data_t;

wm_extension_t *wm_classic_new(void);
/* Null for no such group */
cemu_group_t *wm_classic_get_group(wm_extension_t *extension, enum wm_classic_group group);

RETRO_END_DECLS

#endif
