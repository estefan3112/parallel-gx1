/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_USB_BLUETOOTH_BLUETOOTH_EMU_H
#define CORE_IOS_USB_BLUETOOTH_BLUETOOTH_EMU_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/IOS/IosKernel.h"
#include "Core/IOS/USB/Bluetooth/hci.h"

RETRO_BEGIN_DECLS

struct hid_source;
struct wiimote_device;

/* /dev/usb/oh1/57e/305, the Wii's Bluetooth module on its internal USB bus, a BCM2045, with
 * emulated or real Wii Remotes behind it */

typedef struct bluetooth_emu bluetooth_emu_t;

/* NULL when out of memory */
ios_device_t *ios_bluetooth_emu_device_new(ios_kernel_t *kernel);

/* A slot's Wii Remote changed: ios is the running kernel, NULL when there is none, and its module
 * may be one that is passed through */
void bluetooth_emu_set_source(ios_kernel_t *ios, unsigned index, struct hid_source *source);

/* For the Wii Remotes on it */

ios_kernel_t *bluetooth_emu_kernel(const bluetooth_emu_t *device);
/* Where to write a packet of size bytes for the title: in its own buffer when it gave one and
 * nothing is before it, else in the queue. NULL when it is dropped; otherwise
 * bluetooth_emu_send_packet has to follow. */
uint8_t *bluetooth_emu_new_packet(bluetooth_emu_t *device, const bdaddr_t source, uint32_t size);
void bluetooth_emu_send_packet(bluetooth_emu_t *device);
/* The remote wants a connection; false when the title does not see that now */
bool bluetooth_emu_request_connection(bluetooth_emu_t *device,
      const struct wiimote_device *remote);
/* The remote is gone */
void bluetooth_emu_drop_connection(bluetooth_emu_t *device, const struct wiimote_device *remote);

RETRO_END_DECLS

#endif
