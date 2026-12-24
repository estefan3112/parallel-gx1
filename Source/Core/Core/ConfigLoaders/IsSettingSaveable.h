/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_CONFIG_LOADERS_IS_SETTING_SAVEABLE_H
#define CORE_CONFIG_LOADERS_IS_SETTING_SAVEABLE_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/Config/Config.h"

RETRO_BEGIN_DECLS

/* False for what the controllers' own files keep: saving it with the settings would trample on
 * them */
bool config_is_saveable(const config_key_t *at);

RETRO_END_DECLS

#endif
