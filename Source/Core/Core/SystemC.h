/* Copyright 2023 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_SYSTEM_C_H
#define CORE_SYSTEM_C_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Whether the emulated console is a Wii */
bool core_system_is_wii(void);
/* Whether the caller is the CPU thread */
bool core_is_cpu_thread(void);

RETRO_END_DECLS

#endif
