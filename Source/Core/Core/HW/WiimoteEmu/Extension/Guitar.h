/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_WIIMOTEEMU_EXTENSION_GUITAR_H
#define CORE_HW_WIIMOTEEMU_EXTENSION_GUITAR_H

#include <stdint.h>

#include <retro_common_api.h>

#include "Core/HW/WiimoteEmu/Extension/Extension.h"

RETRO_BEGIN_DECLS

enum wm_guitar_group
{
   WM_GUITAR_GROUP_BUTTONS,
   WM_GUITAR_GROUP_FRETS,
   WM_GUITAR_GROUP_STRUM,
   WM_GUITAR_GROUP_WHAMMY,
   WM_GUITAR_GROUP_STICK,
   WM_GUITAR_GROUP_SLIDER_BAR
};

/* The 6 bytes of report data: the 6-bit stick, the 5-bit slider bar and whammy bar, then the
 * buttons, little endian (0 == pressed) */
typedef struct wm_guitar_data
{
   uint8_t bytes[6];
} wm_guitar_data_t;

wm_extension_t *wm_guitar_new(void);
/* Null for no such group */
cemu_group_t *wm_guitar_get_group(wm_extension_t *extension, enum wm_guitar_group group);

RETRO_END_DECLS

#endif
