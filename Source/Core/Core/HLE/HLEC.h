/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HLE_HLE_C_H
#define CORE_HLE_HLE_C_H

#include <stdint.h>

#include <retro_common_api.h>

#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

/* HLE::Patch (HLE.h), for C: the function at address is the one of that name from here on */
void hle_patch(core_system_t *system, uint32_t address, const char *name);

RETRO_END_DECLS

#endif
