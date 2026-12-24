/* Copyright 2024 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_EXI_EXI_DEVICE_MODEM_H
#define CORE_HW_EXI_EXI_DEVICE_MODEM_H

/* The modem adapter, with a tapserver at the other end of the line. The calls are
 * EXI_Device.h's. */

#include "Core/HW/EXI/EXI_Device.h"

RETRO_BEGIN_DECLS

exi_device_t *exi_modem_new(core_system_t *system);
void exi_modem_free(exi_device_t *device);
void exi_modem_imm_write(exi_device_t *device, u32 data, u32 size);
u32 exi_modem_imm_read(exi_device_t *device, u32 size);
void exi_modem_dma_write(exi_device_t *device, u32 address, u32 size);
void exi_modem_dma_read(exi_device_t *device, u32 address, u32 size);
void exi_modem_set_cs(exi_device_t *device, u32 cs);
bool exi_modem_is_interrupt_set(exi_device_t *device);

RETRO_END_DECLS

#endif
