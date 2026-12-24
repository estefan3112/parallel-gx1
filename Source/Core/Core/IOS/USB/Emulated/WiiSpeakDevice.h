/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_USB_WII_SPEAK_DEVICE_H
#define CORE_IOS_USB_WII_SPEAK_DEVICE_H

#include <stdint.h>

#include <retro_common_api.h>

#include "Core/IOS/USB/UsbDevice.h"

RETRO_BEGIN_DECLS

/* The Wii Speak microphone; NULL when out of memory */
extern const usb_descriptors_t wii_speak_device_tables;
usb_device_t *wii_speak_device_new(uint64_t id);

RETRO_END_DECLS

#endif
