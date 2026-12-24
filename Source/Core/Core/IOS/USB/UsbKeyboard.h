/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_USB_USB_KEYBOARD_H
#define CORE_IOS_USB_USB_KEYBOARD_H

#include <retro_common_api.h>

#include "Core/IOS/IosKernel.h"

RETRO_BEGIN_DECLS

/* /dev/usb/kbd, a keyboard that is the host's, on Windows alone; NULL when out of memory */
ios_device_t *ios_keyboard_device_new(ios_kernel_t *kernel);

RETRO_END_DECLS

#endif
