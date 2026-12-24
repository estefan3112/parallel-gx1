/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_USB_LIBUSB_DEVICE_H
#define CORE_IOS_USB_LIBUSB_DEVICE_H

#include <stdint.h>

#include <retro_common_api.h>

#include "Core/IOS/USB/UsbDevice.h"

RETRO_BEGIN_DECLS

struct libusb_device;

/* A device of the host's, which it keeps a reference to; NULL when out of memory. For cores with
 * libusb. */
usb_device_t *passthrough_device_new(struct libusb_device *device, uint64_t id);

RETRO_END_DECLS

#endif
