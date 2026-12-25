/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_WIIMOTEEMU_WIIMOTEEMUC_H
#define CORE_HW_WIIMOTEEMU_WIIMOTEEMUC_H

/* The emulated Wii Remote (WiimoteEmu.h), for C: a controller of the remotes' input config */

#include <retro_common_api.h>

#include "InputCommon/ControllerEmu/ControllerEmuC.h"

RETRO_BEGIN_DECLS

struct hid_source;
struct pointer_wrap;

/* Freed as the config's controllers are */
cemu_container_t *wiimote_emu_new(unsigned index);
void wiimote_emu_reset(cemu_container_t *remote);
void wiimote_emu_do_state(cemu_container_t *remote, struct pointer_wrap *p);
/* What the emulated Bluetooth has of it */
struct hid_source *wiimote_emu_hid_source(cemu_container_t *remote);

RETRO_END_DECLS

#endif
