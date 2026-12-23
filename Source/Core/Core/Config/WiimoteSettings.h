/* Copyright 2022 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_CONFIG_WIIMOTE_SETTINGS_H
#define CORE_CONFIG_WIIMOTE_SETTINGS_H

#include <retro_common_api.h>

#include "Common/Config/Config.h"

RETRO_BEGIN_DECLS

/* What moves a Wii Remote, or the Balance Board. The settings and the states keep the numbers. */
typedef enum wiimote_source
{
   WIIMOTE_SOURCE_NONE = 0,
   WIIMOTE_SOURCE_EMULATED,
   WIIMOTE_SOURCE_REAL
} wiimote_source_t;

/* A WIIMOTE_SOURCE_* for each WIIMOTE_CHAN_* and the WIIMOTE_BALANCE_BOARD */
#define WIIMOTE_SOURCE_COUNT 5
extern config_int_t WIIMOTE_SOURCES[WIIMOTE_SOURCE_COUNT];

RETRO_END_DECLS

#endif
