/* Copyright 2021 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_GBAPADEMU_H
#define CORE_HW_GBAPADEMU_H

#include <boolean.h>
#include <retro_common_api.h>

#include "InputCommon/ControllerEmu/ControllerEmuC.h"
#include "InputCommon/GCPadStatus.h"

RETRO_BEGIN_DECLS

enum gba_pad_group
{
   GBA_PAD_GROUP_DPAD,
   GBA_PAD_GROUP_BUTTONS
};

/* An emulated GBA's buttons, named "GBA<index + 1>" in config files; freed through its ops'
 * destroy */
cemu_container_t *gba_pad_new(unsigned index);

/* Its buttons as a GameCube controller's, X held for a reset asked for since the last call */
GCPadStatus gba_pad_get_input(cemu_container_t *pad);
void gba_pad_set_reset(cemu_container_t *pad, bool reset);
/* Null for no such group */
cemu_group_t *gba_pad_get_group(cemu_container_t *pad, enum gba_pad_group group);

RETRO_END_DECLS

#endif
