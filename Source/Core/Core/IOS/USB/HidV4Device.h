/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_USB_HID_V4_DEVICE_H
#define CORE_IOS_USB_HID_V4_DEVICE_H

#include <retro_common_api.h>

#include "Core/IOS/IosKernel.h"

RETRO_BEGIN_DECLS

/* /dev/usb/hid as it was before IOS57; NULL when out of memory */
ios_device_t *ios_hid_v4_device_new(ios_kernel_t *kernel);

RETRO_END_DECLS

#endif
