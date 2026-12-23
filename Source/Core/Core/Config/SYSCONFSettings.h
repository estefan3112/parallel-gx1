// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/Config/Config.h"
#include "Core/SysConf.h"

namespace Config
{
// Note: some settings are actually u8s, but stored as u32 in the layer because of limitations.

// SYSCONF.IPL

extern config_bool_t SYSCONF_SCREENSAVER;
extern config_uint_t SYSCONF_LANGUAGE;
extern config_uint_t SYSCONF_COUNTRY;
extern config_bool_t SYSCONF_WIDESCREEN;
extern config_bool_t SYSCONF_PROGRESSIVE_SCAN;
extern config_bool_t SYSCONF_PAL60;
extern config_uint_t SYSCONF_SOUND_MODE;

// SYSCONF.BT

extern config_uint_t SYSCONF_SENSOR_BAR_POSITION;
extern config_uint_t SYSCONF_SENSOR_BAR_SENSITIVITY;
extern config_uint_t SYSCONF_SPEAKER_VOLUME;
extern config_bool_t SYSCONF_WIIMOTE_MOTOR;

struct SYSCONFSetting
{
  // one of these
  config_uint_t* as_uint;
  config_bool_t* as_bool;
  SysConf::Entry::Type type;
};

extern const SYSCONFSetting SYSCONF_SETTINGS[11];

}  // namespace Config
