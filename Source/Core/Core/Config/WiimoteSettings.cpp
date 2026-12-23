// Copyright 2022 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/Config/WiimoteSettings.h"

#include "Core/HW/Wiimote.h"

namespace Config
{
config_int_t WIIMOTE_1_SOURCE =
    CONFIG_SETTING(WIIPAD, "Wiimote1", "Source", static_cast<int>(WiimoteSource::Emulated));
config_int_t WIIMOTE_2_SOURCE =
    CONFIG_SETTING(WIIPAD, "Wiimote2", "Source", static_cast<int>(WiimoteSource::None));
config_int_t WIIMOTE_3_SOURCE =
    CONFIG_SETTING(WIIPAD, "Wiimote3", "Source", static_cast<int>(WiimoteSource::None));
config_int_t WIIMOTE_4_SOURCE =
    CONFIG_SETTING(WIIPAD, "Wiimote4", "Source", static_cast<int>(WiimoteSource::None));
config_int_t WIIMOTE_BB_SOURCE =
    CONFIG_SETTING(WIIPAD, "BalanceBoard", "Source", static_cast<int>(WiimoteSource::None));

config_int_t* GetInfoForWiimoteSource(int index)
{
  static config_int_t* const infos[5]{
      &WIIMOTE_1_SOURCE, &WIIMOTE_2_SOURCE,  &WIIMOTE_3_SOURCE,
      &WIIMOTE_4_SOURCE, &WIIMOTE_BB_SOURCE,
  };
  return infos[index];
}

}  // namespace Config
