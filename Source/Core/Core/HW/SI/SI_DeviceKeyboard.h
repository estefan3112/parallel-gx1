/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_SI_SI_DEVICE_KEYBOARD_H
#define CORE_HW_SI_SI_DEVICE_KEYBOARD_H

/* The GameCube's keyboard */

#include <retro_common_api.h>

#include "Core/HW/SI/SI_Device.h"

RETRO_BEGIN_DECLS

si_device_t *si_keyboard_new(const si_device_t *base);
int si_keyboard_run_buffer(si_device_t *device, u8 *buffer);
si_data_response_t si_keyboard_get_data(si_device_t *device, u32 *hi, u32 *lo);
void si_keyboard_send_command(si_device_t *device, u32 command);
void si_keyboard_do_state(si_device_t *device, struct pointer_wrap *p);

RETRO_END_DECLS

#endif
