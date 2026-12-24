/* Copyright 2021 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_SI_SI_DEVICE_GBA_EMU_H
#define CORE_HW_SI_SI_DEVICE_GBA_EMU_H

/* The GameBoy Advance "Link Cable", to a GBA that is emulated here */

#include <retro_common_api.h>

#include "Core/HW/SI/SI_Device.h"

RETRO_BEGIN_DECLS

si_device_t *si_gba_emulated_new(const si_device_t *base);
void si_gba_emulated_deinit(si_device_t *device);
int si_gba_emulated_run_buffer(si_device_t *device, u8 *buffer);
int si_gba_emulated_transfer_interval(si_device_t *device);
/* Its keys are read; it has no input for the port */
void si_gba_emulated_poll(si_device_t *device);
void si_gba_emulated_do_state(si_device_t *device, struct pointer_wrap *p);
void si_gba_emulated_on_event(si_device_t *device, u64 userdata);

RETRO_END_DECLS

#endif
