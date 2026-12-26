/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef UICOMMON_UI_COMMON_H
#define UICOMMON_UI_COMMON_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* What is up from the time a game is loaded until it is unloaded: the settings, the log, the paths
 * and the controllers. In this order, the user directory first. */
void ui_common_set_user_directory(const char *path);
void ui_common_create_directories(void);
void ui_common_init(void);
void ui_common_shutdown_controllers(void);
void ui_common_shutdown(void);

/* Taps the console's power button where the title heeds it; false where none does */
bool ui_common_trigger_stm_power_event(void);

RETRO_END_DECLS

#endif
