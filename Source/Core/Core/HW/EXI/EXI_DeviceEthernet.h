/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_EXI_EXI_DEVICE_ETHERNET_H
#define CORE_HW_EXI_EXI_DEVICE_ETHERNET_H

/* The broadband adapter. The calls are EXI_Device.h's. */

#include "Core/HW/EXI/EXI_Device.h"

RETRO_BEGIN_DECLS

/* type is the EXI_DEVICE_ETHERNET* of the network to have */
exi_device_t *exi_ethernet_new(core_system_t *system, exi_device_type_t type);
void exi_ethernet_free(exi_device_t *device);
void exi_ethernet_imm_write(exi_device_t *device, u32 data, u32 size);
u32 exi_ethernet_imm_read(exi_device_t *device, u32 size);
void exi_ethernet_dma_write(exi_device_t *device, u32 address, u32 size);
void exi_ethernet_dma_read(exi_device_t *device, u32 address, u32 size);
void exi_ethernet_set_cs(exi_device_t *device, u32 cs);
void exi_ethernet_do_state(exi_device_t *device, struct pointer_wrap *p);
bool exi_ethernet_is_interrupt_set(exi_device_t *device);

RETRO_END_DECLS

#endif
