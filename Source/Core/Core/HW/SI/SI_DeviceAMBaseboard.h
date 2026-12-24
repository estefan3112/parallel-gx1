/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_SI_SI_DEVICE_AM_BASEBOARD_H
#define CORE_HW_SI_SI_DEVICE_AM_BASEBOARD_H

#include <retro_common_api.h>

#include "Core/HW/SI/SI_Device.h"

RETRO_BEGIN_DECLS

/* The Triforce's (GC-AM) baseboard on a controller port, with what is connected to it: the JVS I/O
 * board, and the devices on its serial ports, by the running game */
si_device_t *am_baseboard_new(const si_device_t *base);
void am_baseboard_deinit(si_device_t *device);
int am_baseboard_run_buffer(si_device_t *device, u8 *buffer, int request_length);
void am_baseboard_do_state(si_device_t *device, struct pointer_wrap *p);

RETRO_END_DECLS

#endif
