// Copyright 2022 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/Config/Config.h"

// What moves a Wii Remote, or the Balance Board. The settings and the states keep the numbers.
typedef enum wiimote_source
{
  WIIMOTE_SOURCE_NONE = 0,
  WIIMOTE_SOURCE_EMULATED,
  WIIMOTE_SOURCE_REAL
} wiimote_source_t;

namespace Config
{
extern config_int_t WIIMOTE_1_SOURCE;
extern config_int_t WIIMOTE_2_SOURCE;
extern config_int_t WIIMOTE_3_SOURCE;
extern config_int_t WIIMOTE_4_SOURCE;
extern config_int_t WIIMOTE_BB_SOURCE;

config_int_t* GetInfoForWiimoteSource(int index);

}  // namespace Config
