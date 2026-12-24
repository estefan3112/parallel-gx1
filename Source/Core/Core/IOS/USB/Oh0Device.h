/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_USB_OH0_DEVICE_H
#define CORE_IOS_USB_OH0_DEVICE_H

#include <retro_common_api.h>

#include "Core/IOS/IosKernel.h"

RETRO_BEGIN_DECLS

/* /dev/usb/oh0, the external USB ports; NULL when out of memory. The devices on them are opened
 * below that, as /dev/usb/oh0/VID/PID: these are made by ios_oh0_device_new (IosKernel.h). */
ios_device_t *ios_oh0_host_new(ios_kernel_t *kernel);

RETRO_END_DECLS

#endif
