/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_GCKEYBOARD_H
#define CORE_HW_GCKEYBOARD_H

#include <retro_common_api.h>

#include "Core/HW/GCKeyboardEmu.h"
#include "InputCommon/InputConfig.h"
#include "InputCommon/KeyboardStatus.h"

RETRO_BEGIN_DECLS

/* The four emulated GameCube keyboards */
void keyboard_shutdown(void);
void keyboard_initialize(void);
void keyboard_load_config(void);
void keyboard_generate_dynamic_input_textures(void);
input_config_t *keyboard_get_config(void);
cemu_group_t *keyboard_get_group(int port, enum gc_keyboard_group group);
KeyboardStatus keyboard_get_status(int port);

RETRO_END_DECLS

#endif
