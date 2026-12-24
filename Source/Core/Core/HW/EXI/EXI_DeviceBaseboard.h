/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_EXI_EXI_DEVICE_BASEBOARD_H
#define CORE_HW_EXI_EXI_DEVICE_BASEBOARD_H

/* The Triforce's baseboard: its backup memory, a file, and the media board's interrupt */

#include "Core/HW/EXI/EXI_Device.h"

RETRO_BEGIN_DECLS

/* The media board's, with what the status is to be */
void exi_baseboard_raise_interrupt(core_system_t *system, u32 status);

/* The calls of EXI_Device.h */
exi_device_t *exi_baseboard_new(void);
void exi_baseboard_free(exi_device_t *device);
void exi_baseboard_set_cs(exi_device_t *device, u32 cs);
bool exi_baseboard_is_interrupt_set(exi_device_t *device);
void exi_baseboard_transfer_byte(exi_device_t *device, u8 *byte);
void exi_baseboard_dma_write(exi_device_t *device, u32 address, u32 size);
void exi_baseboard_dma_read(exi_device_t *device, u32 address, u32 size);
void exi_baseboard_do_state(exi_device_t *device, struct pointer_wrap *p);

RETRO_END_DECLS

#endif
