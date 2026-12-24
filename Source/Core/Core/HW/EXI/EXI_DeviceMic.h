/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_EXI_EXI_DEVICE_MIC_H
#define CORE_HW_EXI_EXI_DEVICE_MIC_H

/* The GameCube microphone. The calls are EXI_Device.h's, but for the last. */

#include "Core/HW/EXI/EXI_Device.h"

RETRO_BEGIN_DECLS

exi_device_t *exi_mic_new(int slot);
void exi_mic_free(exi_device_t *device);
void exi_mic_set_cs(exi_device_t *device, u32 cs);
/* Writes nothing to the state; the interrupt goes on from the time a loaded one has */
void exi_mic_do_state(exi_device_t *device, struct pointer_wrap *p);
bool exi_mic_is_interrupt_set(exi_device_t *device);
void exi_mic_transfer_byte(exi_device_t *device, u8 *byte);

/* The frontend's thread, once a frame: takes what its microphone has, where the device is one */
void exi_mic_poll(exi_device_t *device);

RETRO_END_DECLS

#endif
