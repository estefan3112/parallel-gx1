/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef INPUTCOMMON_GCADAPTER_H
#define INPUTCOMMON_GCADAPTER_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The GameCube controller adapter. The libretro core reaches no USB adapter: the libusb and
 * Android Java paths belonged to the standalone builds. A libretro frontend owns the
 * controllers, so an adapter configured on a port simply never reports one connected. */
void gc_adapter_init(void);
void gc_adapter_shutdown(void);
void gc_adapter_reset_rumble(void);
/* Rumble on, off or hard stop for the controller on chan */
void gc_adapter_output(int chan, uint8_t rumble_command);
bool gc_adapter_device_connected(int chan);
/* The controller on chan reports its origin with its next status, as a new one does */
void gc_adapter_reset_device_type(int chan);

RETRO_END_DECLS

#endif
