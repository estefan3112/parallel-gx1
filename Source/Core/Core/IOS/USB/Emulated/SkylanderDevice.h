/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_USB_SKYLANDER_DEVICE_H
#define CORE_IOS_USB_SKYLANDER_DEVICE_H

#include <stdint.h>

#include <retro_common_api.h>

#include "Core/IOS/USB/UsbDevice.h"

RETRO_BEGIN_DECLS

/* The Skylanders portal (Skylanders/SkylanderPortal.h) as a USB device; NULL when out of memory */
extern const usb_descriptors_t skylander_device_tables;
usb_device_t *skylander_device_new(uint64_t id);

RETRO_END_DECLS

#endif
