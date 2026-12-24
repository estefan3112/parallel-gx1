/* Copyright 2025 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_IOS_USB_BLUETOOTH_BLUETOOTH_ADAPTER_H
#define CORE_IOS_USB_BLUETOOTH_BLUETOOTH_ADAPTER_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/SystemC.h"

RETRO_BEGIN_DECLS

/* A Bluetooth adapter of the host, driven through libusb. All of it is for one thread. */
typedef struct bluetooth_adapter bluetooth_adapter_t;

/* The first there is, or the one the settings name. When there is none that can be used, the user
 * is told and the emulation stops: what is asked of it then does nothing. NULL when out of
 * memory. */
bluetooth_adapter_t *bluetooth_adapter_open(core_system_t *system);
/* Waits for what is under way to be cancelled. NULL is let be. */
void bluetooth_adapter_close(bluetooth_adapter_t *adapter);

/* Whether it is a module out of a Wii */
bool bluetooth_adapter_is_wii(const bluetooth_adapter_t *adapter);

/* The oldest HCI event, lent to be read and changed in place; NULL when there is none, else
 * bluetooth_adapter_release_event has to follow. It is to be asked for regularly, as this also
 * sends commands that had to wait. */
uint8_t *bluetooth_adapter_lend_event(bluetooth_adapter_t *adapter, size_t *size);
void bluetooth_adapter_release_event(bluetooth_adapter_t *adapter);
/* The same for the oldest ACL packet */
const uint8_t *bluetooth_adapter_lend_packet(bluetooth_adapter_t *adapter, size_t *size);
void bluetooth_adapter_release_packet(bluetooth_adapter_t *adapter);

/* These copy the data and return at once */
void bluetooth_adapter_send_packet(bluetooth_adapter_t *adapter, uint8_t endpoint,
      const void *data, size_t size);
/* A whole HCI command as a control transfer has it */
void bluetooth_adapter_send_control(bluetooth_adapter_t *adapter, uint8_t type, uint8_t request,
      uint16_t value, uint16_t index, const void *data, size_t size);
/* One made of its HCI_CMD_* and its parameters */
void bluetooth_adapter_send_command(bluetooth_adapter_t *adapter, uint16_t opcode,
      const void *params, size_t size);
/* The same, which waits for its result, of result_size bytes, and drops the events before it. False
 * when that does not come. */
bool bluetooth_adapter_run_command(bluetooth_adapter_t *adapter, uint16_t opcode,
      const void *params, size_t size, void *result, size_t result_size);

RETRO_END_DECLS

#endif
