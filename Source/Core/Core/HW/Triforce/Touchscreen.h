/* Copyright 2026 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_TRIFORCE_TOUCHSCREEN_H
#define CORE_HW_TRIFORCE_TOUCHSCREEN_H

#include <retro_common_api.h>

#include "Core/HW/Triforce/SerialDevice.h"

RETRO_BEGIN_DECLS

/* The touchscreen input used by The Key of Avalon games, which is no more than its streams.
 * Freed with tri_serial_free. */
tri_serial_t *touchscreen_new(void);
void touchscreen_update(tri_serial_t *screen);

RETRO_END_DECLS

#endif
