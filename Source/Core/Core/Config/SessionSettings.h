/* Copyright 2021 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_CONFIG_SESSION_SETTINGS_H
#define CORE_CONFIG_SESSION_SETTINGS_H

#include <retro_common_api.h>

#include "Common/Config/Config.h"

RETRO_BEGIN_DECLS

/* The settings that are never kept */

extern config_bool_t SESSION_USE_FMA;
extern config_bool_t SESSION_LOAD_IPL_DUMP;
extern config_bool_t SESSION_GCI_FOLDER_CURRENT_GAME_ONLY;
extern config_bool_t SESSION_SAVE_DATA_WRITABLE;
extern config_bool_t SESSION_SHOULD_FAKE_ERROR_001;

RETRO_END_DECLS

#endif
