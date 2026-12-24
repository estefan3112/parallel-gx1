/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_USB_UTILS_H
#define CORE_USB_UTILS_H

#include <stdint.h>

/* What tells one model of USB device from another */
typedef struct usb_device_id
{
   uint16_t vid;
   uint16_t pid;
} usb_device_id_t;

#endif
