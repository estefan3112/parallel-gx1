/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_USB_USB_V5_DEVICE_H
#define CORE_IOS_USB_USB_V5_DEVICE_H

#include <retro_common_api.h>

#include "Core/IOS/IosKernel.h"

RETRO_BEGIN_DECLS

/* What IOS57 brought for the external USB ports, in place of /dev/usb/oh0: /dev/usb/ven, for all
 * devices, and /dev/usb/hid. NULL when out of memory. */
ios_device_t *ios_usb_ven_device_new(ios_kernel_t *kernel);
ios_device_t *ios_hid_v5_device_new(ios_kernel_t *kernel);

RETRO_END_DECLS

#endif
