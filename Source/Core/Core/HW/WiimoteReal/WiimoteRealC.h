/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_WIIMOTEREAL_WIIMOTEREALC_H
#define CORE_HW_WIIMOTEREAL_WIIMOTEREALC_H

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Asks the scanner for the real remotes' devices, on its own thread */
void wiimote_real_populate_devices(void);

RETRO_END_DECLS

#endif
