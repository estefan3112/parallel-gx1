/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_WIIMOTEEMU_EXTENSIONPORT_H
#define CORE_HW_WIIMOTEEMU_EXTENSIONPORT_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Core/HW/WiimoteEmu/I2CBus.h"

RETRO_BEGIN_DECLS

/* The attachments' order in the Wii Remote's extension group */
enum
{
   WM_EXTENSION_NONE,
   WM_EXTENSION_NUNCHUK,
   WM_EXTENSION_CLASSIC,
   WM_EXTENSION_GUITAR,
   WM_EXTENSION_DRUMS,
   WM_EXTENSION_TURNTABLE,
   WM_EXTENSION_UDRAW_TABLET,
   WM_EXTENSION_DRAWSOME_TABLET,
   WM_EXTENSION_TATACON,
   WM_EXTENSION_SHINKANSEN,

   WM_EXTENSION_MAX
};
/* One byte, as savestates keep it */
typedef uint8_t wm_extension_number_t;

/* The real wiimote reads extension data from i2c slave 0x52 address 0x00: */
#define WM_EXTENSION_REPORT_I2C_SLAVE 0x52
#define WM_EXTENSION_REPORT_I2C_ADDR 0x00

typedef struct wm_extension wm_extension_t;

typedef struct wm_extension_port
{
   /* Unowned, null before the first attach */
   wm_extension_t *extension;
   wm_i2c_bus_t *i2c_bus;
} wm_extension_port_t;

void wm_extension_port_init(wm_extension_port_t *port, wm_i2c_bus_t *i2c_bus);
bool wm_extension_port_is_device_connected(const wm_extension_port_t *port);
/* The extension on the bus in place of the one before */
void wm_extension_port_attach(wm_extension_port_t *port, wm_extension_t *extension);

RETRO_END_DECLS

#endif
