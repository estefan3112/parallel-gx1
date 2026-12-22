/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_WIIMOTEEMU_EXTENSION_UDRAWTABLET_H
#define CORE_HW_WIIMOTEEMU_EXTENSION_UDRAWTABLET_H

#include <stdint.h>

#include <retro_common_api.h>

#include "Core/HW/WiimoteEmu/Extension/Extension.h"

RETRO_BEGIN_DECLS

enum wm_udraw_tablet_group
{
   WM_UDRAW_TABLET_GROUP_BUTTONS,
   WM_UDRAW_TABLET_GROUP_STYLUS,
   WM_UDRAW_TABLET_GROUP_TOUCH
};

/* The 6 bytes of report data: stylus x and y (12 bits, 0xfff lifted), pressure, 0xff and the
 * buttons (0 == pressed) */
typedef struct wm_udraw_tablet_data
{
   uint8_t bytes[6];
} wm_udraw_tablet_data_t;

wm_extension_t *wm_udraw_tablet_new(void);
/* Null for no such group */
cemu_group_t *wm_udraw_tablet_get_group(wm_extension_t *extension,
                                        enum wm_udraw_tablet_group group);

RETRO_END_DECLS

#endif
