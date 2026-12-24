/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_USB_BLUETOOTH_REALTEK_FIRMWARE_H
#define CORE_IOS_USB_BLUETOOTH_REALTEK_FIRMWARE_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

struct bluetooth_adapter;

/* Adapters with a chip of Realtek's have no firmware until they are given it */

/* Whether it is an adapter known to have one, whatever its descriptor says */
bool realtek_is_known_adapter(uint16_t vid, uint16_t pid);
/* The same, or anything of Realtek's own */
bool realtek_is_adapter(uint16_t vid, uint16_t pid);

/* Loads what it needs, which the user is asked about when it has to be downloaded first. True as
 * well when it needs nothing. */
bool realtek_load_firmware(struct bluetooth_adapter *adapter);

RETRO_END_DECLS

#endif
