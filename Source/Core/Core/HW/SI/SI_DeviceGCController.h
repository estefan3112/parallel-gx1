/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_SI_SI_DEVICE_GC_CONTROLLER_H
#define CORE_HW_SI_SI_DEVICE_GC_CONTROLLER_H

/* The GameCube's controller and the ones built on it: the bongos ("TaruKonga"), the steering wheel,
 * the dance mat, and what is on a port of the Wii U's adapter */

#include <retro_common_api.h>

#include "Core/HW/SI/SI_Device.h"

RETRO_BEGIN_DECLS

/* base has all that they have in common, as for the other devices */
si_device_t *si_gc_controller_new(const si_device_t *base);
int si_gc_controller_run_buffer(si_device_t *device, u8 *buffer);
si_data_response_t si_gc_controller_get_data(si_device_t *device, u32 *hi, u32 *lo);
void si_gc_controller_send_command(si_device_t *device, u32 command, bool is_poll);
void si_gc_controller_do_state(si_device_t *device, struct pointer_wrap *p);

RETRO_END_DECLS

#endif
