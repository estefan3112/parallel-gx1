/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_WIIMOTEEMU_EXTENSION_DRUMS_H
#define CORE_HW_WIIMOTEEMU_EXTENSION_DRUMS_H

#include <stdint.h>

#include <retro_common_api.h>

#include "Core/HW/WiimoteEmu/Extension/Extension.h"

RETRO_BEGIN_DECLS

enum wm_drums_group
{
   WM_DRUMS_GROUP_BUTTONS,
   WM_DRUMS_GROUP_PADS,
   WM_DRUMS_GROUP_STICK
};

typedef struct wm_drums_desired_state
{
   uint8_t stick_x;   /* 6 bits */
   uint8_t stick_y;   /* 6 bits */
   uint8_t buttons;   /* 2 bits */
   uint8_t drum_pads; /* 6 bits */
   uint8_t softness;  /* 7 bits */
} wm_drums_desired_state_t;

wm_extension_t *wm_drums_new(void);
/* Null for no such group */
cemu_group_t *wm_drums_get_group(wm_extension_t *extension, enum wm_drums_group group);

RETRO_END_DECLS

#endif
