/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Core/Config/WiimoteSettings.h"

config_int_t WIIMOTE_SOURCES[WIIMOTE_SOURCE_COUNT] = {
   CONFIG_SETTING(WIIPAD, "Wiimote1", "Source", WIIMOTE_SOURCE_EMULATED),
   CONFIG_SETTING(WIIPAD, "Wiimote2", "Source", WIIMOTE_SOURCE_NONE),
   CONFIG_SETTING(WIIPAD, "Wiimote3", "Source", WIIMOTE_SOURCE_NONE),
   CONFIG_SETTING(WIIPAD, "Wiimote4", "Source", WIIMOTE_SOURCE_NONE),
   CONFIG_SETTING(WIIPAD, "BalanceBoard", "Source", WIIMOTE_SOURCE_NONE)
};
