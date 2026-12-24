/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HW_WIIMOTEEMU_EXTENSION_DESIREDEXTENSIONSTATE_H
#define CORE_HW_WIIMOTEEMU_EXTENSION_DESIREDEXTENSIONSTATE_H

#include <stdint.h>

#include "Core/HW/WiimoteEmu/Extension/Classic.h"
#include "Core/HW/WiimoteEmu/Extension/DrawsomeTablet.h"
#include "Core/HW/WiimoteEmu/Extension/Drums.h"
#include "Core/HW/WiimoteEmu/Extension/Extension.h"
#include "Core/HW/WiimoteEmu/Extension/Guitar.h"
#include "Core/HW/WiimoteEmu/Extension/Nunchuk.h"
#include "Core/HW/WiimoteEmu/Extension/Shinkansen.h"
#include "Core/HW/WiimoteEmu/Extension/TaTaCon.h"
#include "Core/HW/WiimoteEmu/Extension/Turntable.h"
#include "Core/HW/WiimoteEmu/Extension/UDrawTablet.h"
#include "Core/HW/WiimoteEmu/ExtensionPort.h"

/* What the active extension should report next; all zero is none */
struct wm_desired_extension_state
{
   wm_extension_number_t type;
   union
   {
      uint8_t none;
      wm_nunchuk_data_t nunchuk;
      wm_classic_data_t classic;
      wm_guitar_data_t guitar;
      wm_drums_desired_state_t drums;
      wm_turntable_data_t turntable;
      wm_udraw_tablet_data_t udraw_tablet;
      wm_drawsome_tablet_data_t drawsome_tablet;
      wm_tatacon_desired_state_t tatacon;
      wm_shinkansen_desired_state_t shinkansen;
   } data;
};

#endif
