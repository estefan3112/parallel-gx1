/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_HW_H
#define CORE_HW_HW_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;
struct sram;

/* All of the console's hardware. False, with nothing to shut down, when there is no memory for it;
 * @override_sram is NULL for the SRAM on file. */
bool hw_init(core_system_t *system, const struct sram *override_sram);
void hw_shutdown(core_system_t *system);
void hw_do_state(core_system_t *system, struct pointer_wrap *p);

RETRO_END_DECLS

#endif
