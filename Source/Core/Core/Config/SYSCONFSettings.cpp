// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/Config/SYSCONFSettings.h"

#include "Core/Config/DefaultLocale.h"

namespace Config
{
// SYSCONF.IPL

config_bool_t SYSCONF_SCREENSAVER = CONFIG_SETTING(SYSCONF, "IPL", "SSV", false);
config_uint_t SYSCONF_LANGUAGE =
    CONFIG_SETTING(SYSCONF, "IPL", "LNG", static_cast<u32>(GetDefaultLanguage()));
config_uint_t SYSCONF_COUNTRY = CONFIG_SETTING(SYSCONF, "IPL", "SADR", GetDefaultCountry());
config_bool_t SYSCONF_WIDESCREEN = CONFIG_SETTING(SYSCONF, "IPL", "AR", true);
config_bool_t SYSCONF_PROGRESSIVE_SCAN = CONFIG_SETTING(SYSCONF, "IPL", "PGS", true);
config_bool_t SYSCONF_PAL60 = CONFIG_SETTING(SYSCONF, "IPL", "E60", true);
config_uint_t SYSCONF_SOUND_MODE = CONFIG_SETTING(SYSCONF, "IPL", "SND", 0x01);

// SYSCONF.BT

config_uint_t SYSCONF_SENSOR_BAR_POSITION = CONFIG_SETTING(SYSCONF, "BT", "BAR", 0x01);
config_uint_t SYSCONF_SENSOR_BAR_SENSITIVITY = CONFIG_SETTING(SYSCONF, "BT", "SENS", 0x03);
config_uint_t SYSCONF_SPEAKER_VOLUME = CONFIG_SETTING(SYSCONF, "BT", "SPKV", 0x58);
config_bool_t SYSCONF_WIIMOTE_MOTOR = CONFIG_SETTING(SYSCONF, "BT", "MOT", true);

const SYSCONFSetting SYSCONF_SETTINGS[11]{
    {nullptr, &SYSCONF_SCREENSAVER, SysConf::Entry::Type::Byte},
    {&SYSCONF_LANGUAGE, nullptr, SysConf::Entry::Type::Byte},
    {&SYSCONF_COUNTRY, nullptr, SysConf::Entry::Type::BigArray},
    {nullptr, &SYSCONF_WIDESCREEN, SysConf::Entry::Type::Byte},
    {nullptr, &SYSCONF_PROGRESSIVE_SCAN, SysConf::Entry::Type::Byte},
    {nullptr, &SYSCONF_PAL60, SysConf::Entry::Type::Byte},
    {&SYSCONF_SOUND_MODE, nullptr, SysConf::Entry::Type::Byte},
    {&SYSCONF_SENSOR_BAR_POSITION, nullptr, SysConf::Entry::Type::Byte},
    {&SYSCONF_SENSOR_BAR_SENSITIVITY, nullptr, SysConf::Entry::Type::Long},
    {&SYSCONF_SPEAKER_VOLUME, nullptr, SysConf::Entry::Type::Byte},
    {nullptr, &SYSCONF_WIIMOTE_MOTOR, SysConf::Entry::Type::Byte}};
}  // namespace Config
