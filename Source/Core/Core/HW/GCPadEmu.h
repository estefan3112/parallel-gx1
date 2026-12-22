/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_GCPADEMU_H
#define CORE_HW_GCPADEMU_H

#include <boolean.h>
#include <retro_common_api.h>

#include "InputCommon/ControllerEmu/ControllerEmuC.h"
#include "InputCommon/GCPadStatus.h"

RETRO_BEGIN_DECLS

enum gc_pad_group
{
   GC_PAD_GROUP_BUTTONS,
   GC_PAD_GROUP_MAIN_STICK,
   GC_PAD_GROUP_C_STICK,
   GC_PAD_GROUP_DPAD,
   GC_PAD_GROUP_TRIGGERS,
   GC_PAD_GROUP_RUMBLE,
   GC_PAD_GROUP_MIC,
   GC_PAD_GROUP_OPTIONS,
   GC_PAD_GROUP_TRIFORCE
};

/* Values averaged from multiple genuine GameCube controllers. */
#define GC_PAD_MAIN_STICK_GATE_RADIUS 0.7937125
#define GC_PAD_C_STICK_GATE_RADIUS 0.7221375

/* An emulated GameCube controller, named "GCPad<index + 1>" in config files; freed through its
 * ops' destroy */
cemu_container_t *gc_pad_new(unsigned index);

GCPadStatus gc_pad_get_input(cemu_container_t *pad);
void gc_pad_set_output(cemu_container_t *pad, ControlState strength);
/* Whether the frontend holds any controller's microphone button */
bool gc_pad_get_mic_button(void);
/* Null for no such group */
cemu_group_t *gc_pad_get_group(cemu_container_t *pad, enum gc_pad_group group);

RETRO_END_DECLS

#endif
