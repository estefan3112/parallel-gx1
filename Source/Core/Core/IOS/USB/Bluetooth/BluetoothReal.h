/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_USB_BLUETOOTH_BLUETOOTH_REAL_H
#define CORE_IOS_USB_BLUETOOTH_BLUETOOTH_REAL_H

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/IOS/IosKernel.h"

RETRO_BEGIN_DECLS

/* The Wii's Bluetooth module (BluetoothEmu.h) with an adapter of the host in its place. Without
 * libusb there is one that cannot be opened. NULL when out of memory. */
ios_device_t *ios_bluetooth_real_device_new(ios_kernel_t *kernel);

/* The console's red button, from any thread: the software looks for new Wii Remotes, or with a long
 * press forgets those it knows. ios is the running kernel, NULL when there is none, and does
 * nothing when its module is the emulated one. */
void bluetooth_real_press_sync(ios_kernel_t *ios, bool is_long);

RETRO_END_DECLS

#endif
