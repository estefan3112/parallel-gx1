/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_USB_LOGITECH_MIC_DEVICE_H
#define CORE_IOS_USB_LOGITECH_MIC_DEVICE_H

#include <stdint.h>

#include <retro_common_api.h>

#include "Core/IOS/USB/UsbDevice.h"

RETRO_BEGIN_DECLS

/* A Logitech USB microphone, one of up to four, by its address on the bus from 1 on; NULL when out
 * of memory */
extern const usb_descriptors_t logitech_mic_device_tables;
usb_device_t *logitech_mic_device_new(uint64_t id);

RETRO_END_DECLS

#endif
