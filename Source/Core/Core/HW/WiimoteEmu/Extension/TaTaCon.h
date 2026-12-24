/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_WIIMOTEEMU_EXTENSION_TATACON_H
#define CORE_HW_WIIMOTEEMU_EXTENSION_TATACON_H

#include <stdint.h>

#include <retro_common_api.h>

#include "Core/HW/WiimoteEmu/Extension/Extension.h"

RETRO_BEGIN_DECLS

enum wm_tatacon_group
{
   WM_TATACON_GROUP_CENTER,
   WM_TATACON_GROUP_RIM
};

typedef struct wm_tatacon_desired_state
{
   uint8_t state;
} wm_tatacon_desired_state_t;

wm_extension_t *wm_tatacon_new(void);
/* Null for no such group */
cemu_group_t *wm_tatacon_get_group(wm_extension_t *extension, enum wm_tatacon_group group);

RETRO_END_DECLS

#endif
