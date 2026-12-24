/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_GCKEYBOARDEMU_H
#define CORE_HW_GCKEYBOARDEMU_H

#include <retro_common_api.h>

#include "InputCommon/ControllerEmu/ControllerEmuC.h"
#include "InputCommon/KeyboardStatus.h"

RETRO_BEGIN_DECLS

enum gc_keyboard_group
{
   GC_KEYBOARD_GROUP_KB0X,
   GC_KEYBOARD_GROUP_KB1X,
   GC_KEYBOARD_GROUP_KB2X,
   GC_KEYBOARD_GROUP_KB3X,
   GC_KEYBOARD_GROUP_KB4X,
   GC_KEYBOARD_GROUP_KB5X
};
#define GC_KEYBOARD_NUM_GROUPS 6

/* An emulated GameCube keyboard, named "GCKeyboard<index + 1>" in config files; freed through
 * its ops' destroy */
cemu_container_t *gc_keyboard_new(unsigned index);

KeyboardStatus gc_keyboard_get_input(cemu_container_t *keyboard);
/* Null for no such group */
cemu_group_t *gc_keyboard_get_group(cemu_container_t *keyboard, enum gc_keyboard_group group);

RETRO_END_DECLS

#endif
