/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_EXI_EXI_DEVICE_AGP_H
#define CORE_HW_EXI_EXI_DEVICE_AGP_H

/* The Advance Game Port: a GBA cartridge in a memory card slot. The calls are EXI_Device.h's. */

#include "Core/HW/EXI/EXI_Device.h"

RETRO_BEGIN_DECLS

/* slot is A or B */
exi_device_t *exi_agp_new(exi_slot_t slot);
void exi_agp_free(exi_device_t *device);
void exi_agp_imm_write(exi_device_t *device, u32 data, u32 size);
u32 exi_agp_imm_read(exi_device_t *device, u32 size);
void exi_agp_do_state(exi_device_t *device, struct pointer_wrap *p);

RETRO_END_DECLS

#endif
