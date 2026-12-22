/* Copyright 2019 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/HW/WiimoteEmu/ExtensionPort.h"

#include <stddef.h>

#include "Core/HW/WiimoteEmu/Extension/Extension.h"

void wm_extension_port_init(wm_extension_port_t *port, wm_i2c_bus_t *i2c_bus)
{
   port->extension = NULL;
   port->i2c_bus = i2c_bus;
}

bool wm_extension_port_is_device_connected(const wm_extension_port_t *port)
{
   return wm_extension_read_device_detect_pin(port->extension);
}

void wm_extension_port_attach(wm_extension_port_t *port, wm_extension_t *extension)
{
   wm_i2c_bus_remove_slave(port->i2c_bus, port->extension ? &port->extension->slave : NULL);
   port->extension = extension;
   wm_i2c_bus_add_slave(port->i2c_bus, extension ? &extension->slave : NULL);
}
