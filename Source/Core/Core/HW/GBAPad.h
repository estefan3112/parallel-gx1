/* Copyright 2021 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_GBAPAD_H
#define CORE_HW_GBAPAD_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/HW/GBAPadEmu.h"
#include "InputCommon/GCPadStatus.h"
#include "InputCommon/InputConfig.h"

RETRO_BEGIN_DECLS

/* The four emulated GBAs' buttons */
void pad_initialize_gba(void);
void pad_shutdown_gba(void);
void pad_load_gba_config(void);
input_config_t *pad_get_gba_config(void);
GCPadStatus pad_get_gba_status(int pad_num);
void pad_set_gba_reset(int pad_num, bool reset);
cemu_group_t *pad_get_gba_group(int pad_num, enum gba_pad_group group);

RETRO_END_DECLS

#endif
