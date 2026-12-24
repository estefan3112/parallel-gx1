/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_EXI_EXI_DEVICE_GECKO_H
#define CORE_HW_EXI_EXI_DEVICE_GECKO_H

/* The USB Gecko, with a TCP port for its USB side. The calls are EXI_Device.h's. */

#include "Core/HW/EXI/EXI_Device.h"

RETRO_BEGIN_DECLS

exi_device_t *exi_gecko_new(void);
void exi_gecko_free(exi_device_t *device);
void exi_gecko_imm_read_write(exi_device_t *device, u32 *data);

RETRO_END_DECLS

#endif
