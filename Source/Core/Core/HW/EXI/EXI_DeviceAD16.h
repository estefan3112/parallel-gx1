/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_EXI_EXI_DEVICE_AD16_H
#define CORE_HW_EXI_EXI_DEVICE_AD16_H

/* The AD16 debugging device: a register the program writes how far it got to. The calls are
 * EXI_Device.h's. */

#include "Core/HW/EXI/EXI_Device.h"

RETRO_BEGIN_DECLS

exi_device_t *exi_ad16_new(void);
void exi_ad16_set_cs(exi_device_t *device, u32 cs);
void exi_ad16_transfer_byte(exi_device_t *device, u8 *byte);
void exi_ad16_do_state(exi_device_t *device, struct pointer_wrap *p);

RETRO_END_DECLS

#endif
