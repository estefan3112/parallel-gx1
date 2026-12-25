/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_STATE_H
#define CORE_STATE_H

/* Savestates of the whole console */

#include <retro_common_api.h>

#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

struct pointer_wrap;

/* The CPU thread, or with it parked. One that does not fit leaves @p in another mode. */
void core_do_state(core_system_t *system, struct pointer_wrap *p);

/* Parts of it whose files are C++ still: the emulated Wii Remotes, and the Gecko codes */
void wiimotes_do_state(struct pointer_wrap *p);
void gecko_do_state(struct pointer_wrap *p);

RETRO_END_DECLS

#endif
