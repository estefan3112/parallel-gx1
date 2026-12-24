/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_CONFIG_SYSCONF_SETTINGS_H
#define CORE_CONFIG_SYSCONF_SETTINGS_H

#include <retro_common_api.h>

#include "Common/Config/Config.h"
#include "Core/SysConf.h"

RETRO_BEGIN_DECLS

/* The settings of a Wii's SYSCONF. Some are bytes there, though wider here. */

/* SYSCONF.IPL */

extern config_bool_t SYSCONF_SCREENSAVER;
extern config_uint_t SYSCONF_LANGUAGE;
extern config_uint_t SYSCONF_COUNTRY;
extern config_bool_t SYSCONF_WIDESCREEN;
extern config_bool_t SYSCONF_PROGRESSIVE_SCAN;
extern config_bool_t SYSCONF_PAL60;
extern config_uint_t SYSCONF_SOUND_MODE;

/* SYSCONF.BT */

extern config_uint_t SYSCONF_SENSOR_BAR_POSITION;
extern config_uint_t SYSCONF_SENSOR_BAR_SENSITIVITY;
extern config_uint_t SYSCONF_SPEAKER_VOLUME;
extern config_bool_t SYSCONF_WIIMOTE_MOTOR;

/* All of the above, and what they are there */
typedef struct sysconf_setting
{
   /* one of these */
   config_uint_t *as_uint;
   config_bool_t *as_bool;
   sysconf_entry_type_t type;
} sysconf_setting_t;

#define SYSCONF_SETTING_COUNT 11
extern const sysconf_setting_t sysconf_settings[SYSCONF_SETTING_COUNT];

RETRO_END_DECLS

#endif
