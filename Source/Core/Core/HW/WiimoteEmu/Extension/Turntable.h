/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_WIIMOTEEMU_EXTENSION_TURNTABLE_H
#define CORE_HW_WIIMOTEEMU_EXTENSION_TURNTABLE_H

#include <stdint.h>

#include <retro_common_api.h>

#include "Core/HW/WiimoteEmu/Extension/Extension.h"

RETRO_BEGIN_DECLS

enum wm_turntable_group
{
   WM_TURNTABLE_GROUP_BUTTONS,
   WM_TURNTABLE_GROUP_STICK,
   WM_TURNTABLE_GROUP_EFFECT_DIAL,
   WM_TURNTABLE_GROUP_LEFT_TABLE,
   WM_TURNTABLE_GROUP_RIGHT_TABLE,
   WM_TURNTABLE_GROUP_CROSSFADE
};

/* The 6 bytes of report data: the 6-bit stick, the turntables, effect dial and crossfade
 * packed in 4 bytes, then the buttons, little endian (0 == pressed) */
typedef struct wm_turntable_data
{
   uint8_t bytes[6];
} wm_turntable_data_t;

wm_extension_t *wm_turntable_new(void);
/* Null for no such group */
cemu_group_t *wm_turntable_get_group(wm_extension_t *extension, enum wm_turntable_group group);

RETRO_END_DECLS

#endif
