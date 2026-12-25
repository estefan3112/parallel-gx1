/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_WIIMOTEEMU_WIIMOTEEMU_H
#define CORE_HW_WIIMOTEEMU_WIIMOTEEMU_H

/* The emulated Wii Remote: a controller of the remotes' input config */

#include <retro_common_api.h>

#include "Core/HW/WiimoteEmu/Extension/Extension.h"
#include "InputCommon/ControllerEmu/ControllerEmu.h"

RETRO_BEGIN_DECLS

struct hid_source;
struct pointer_wrap;

enum wiimote_emu_group
{
   WIIMOTE_EMU_GROUP_BUTTONS,
   WIIMOTE_EMU_GROUP_DPAD,
   WIIMOTE_EMU_GROUP_SHAKE,
   WIIMOTE_EMU_GROUP_POINT,
   WIIMOTE_EMU_GROUP_TILT,
   WIIMOTE_EMU_GROUP_SWING,
   WIIMOTE_EMU_GROUP_RUMBLE,
   WIIMOTE_EMU_GROUP_ATTACHMENTS,
   WIIMOTE_EMU_GROUP_OPTIONS,
   WIIMOTE_EMU_GROUP_HOTKEYS,
   WIIMOTE_EMU_GROUP_IMU_ACCELEROMETER,
   WIIMOTE_EMU_GROUP_IMU_GYROSCOPE,
   WIIMOTE_EMU_GROUP_IMU_POINT,
   WIIMOTE_EMU_GROUP_IR_PASSTHROUGH,
   WIIMOTE_EMU_GROUP_COUNT
};

/* Freed as the config's controllers are */
cemu_container_t *wiimote_emu_new(unsigned index);
/* As if just switched on */
void wiimote_emu_reset(cemu_container_t *remote);
void wiimote_emu_do_state(cemu_container_t *remote, struct pointer_wrap *p);
/* What the emulated Bluetooth has of it; NULL for no remote */
struct hid_source *wiimote_emu_hid_source(cemu_container_t *remote);

cemu_group_t *wiimote_emu_get_group(cemu_container_t *remote, enum wiimote_emu_group group);
/* What it can have attached, for the groups of that; attached or not */
wm_extension_t *wiimote_emu_get_extension(cemu_container_t *remote, wm_extension_number_t number);

RETRO_END_DECLS

#endif
