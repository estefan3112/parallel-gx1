/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_DEBUGGER_DEBUGGER_SYMBOLMAP_H
#define CORE_DEBUGGER_DEBUGGER_SYMBOLMAP_H

#include <retro_common_api.h>

#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

/* Logs what called what is at the PC, a COMMON_LOG_* type at a level. CPU thread only. */
void debugger_print_callstack(core_system_t *system, int type, int level);

RETRO_END_DECLS

#endif
