/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_GCPAD_H
#define CORE_HW_GCPAD_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/HW/GCPadEmu.h"
#include "InputCommon/GCPadStatus.h"
#include "InputCommon/InputConfig.h"

RETRO_BEGIN_DECLS

/* The four emulated GameCube controllers */
void pad_shutdown(void);
void pad_initialize(void);
void pad_load_config(void);
void pad_generate_dynamic_input_textures(void);
bool pad_is_initialized(void);
input_config_t *pad_get_config(void);

GCPadStatus pad_get_status(int pad_num);
cemu_group_t *pad_get_group(int pad_num, enum gc_pad_group group);
void pad_rumble(int pad_num, ControlState strength);
void pad_reset_rumble(int pad_num);
bool pad_get_mic_button(int pad_num);

RETRO_END_DECLS

#endif
