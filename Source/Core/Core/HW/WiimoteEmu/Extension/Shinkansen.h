/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_WIIMOTEEMU_EXTENSION_SHINKANSEN_H
#define CORE_HW_WIIMOTEEMU_EXTENSION_SHINKANSEN_H

#include <stdint.h>

#include <retro_common_api.h>

#include "Core/HW/WiimoteEmu/Extension/Extension.h"

RETRO_BEGIN_DECLS

enum wm_shinkansen_group
{
   WM_SHINKANSEN_GROUP_BUTTONS,
   WM_SHINKANSEN_GROUP_LEVERS,
   WM_SHINKANSEN_GROUP_LIGHT
};

typedef struct wm_shinkansen_desired_state
{
   uint8_t brake;
   uint8_t power;
   uint16_t buttons;
} wm_shinkansen_desired_state_t;

wm_extension_t *wm_shinkansen_new(void);

RETRO_END_DECLS

#endif
