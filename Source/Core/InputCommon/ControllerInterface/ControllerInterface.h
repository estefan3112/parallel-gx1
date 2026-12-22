/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef INPUTCOMMON_CONTROLLERINTERFACE_CONTROLLERINTERFACE_H
#define INPUTCOMMON_CONTROLLERINTERFACE_CONTROLLERINTERFACE_H

#include <boolean.h>
#include <retro_common_api.h>

#include "InputCommon/ControllerInterface/CoreDeviceC.h"

RETRO_BEGIN_DECLS

/* The input devices, from every backend, which the bindings find their controls among. The list
 * is published whole: reading it takes no lock and a change never waits for a reader. */

/* The most devices listed at once */
#define CIFACE_MAX_DEVICES 64

void ciface_initialize(void);
/* Any thread, at any time once initialized */
void ciface_refresh_devices(void);
void ciface_shutdown(void);
bool ciface_is_init(void);
/* Takes the caller's reference to device */
bool ciface_add_device(ciface_device_t *device);
/* Removes the devices should_remove returns true to, handed the context. With
 * force_devices_release the devices-changed callbacks run even during a population, so bindings
 * let go of the devices now. */
void ciface_remove_device(bool (*should_remove)(const ciface_device_t *device, void *context),
                          void *context, bool force_devices_release);
/* Runs a backend's population, holding back the devices-changed callbacks until it is done so
 * they run once for the batch. */
void ciface_platform_populate_devices(void (*populate)(void));
void ciface_update_input(void);

/* Calls fn(device, ctx) for every device, without copying the list */
void ciface_for_each_device(void (*fn)(ciface_device_t *device, void *ctx), void *ctx);
/* The qualifier of the device to bind by default; false when there is none */
bool ciface_get_default_device(ciface_device_qualifier_t *qualifier);
/* The device matching qualifier with a reference the caller releases; null when there is none */
ciface_device_t *ciface_find_device(const ciface_device_qualifier_t *qualifier);
bool ciface_has_connected_device(const ciface_device_qualifier_t *qualifier);

/* A registered devices-changed callback */
typedef struct ciface_hook ciface_hook_t;
/* callback(user) runs when a device is added or removed, as from a backend's hotplug thread, or
 * when the devices are refreshed; null when no more callbacks fit. */
ciface_hook_t *ciface_register_devices_changed(void (*callback)(void *user), void *user);
/* Removes the callback: one unregistered from inside its callback is not called again, and
 * unregistering while another thread is inside the callback waits for that call to return.
 * Null is no callback. */
void ciface_unregister_devices_changed(ciface_hook_t *hook);

RETRO_END_DECLS

#endif
