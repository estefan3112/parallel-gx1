/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_LOGGING_LOG_MANAGER_H
#define COMMON_LOGGING_LOG_MANAGER_H

#include <stdarg.h>

#include <boolean.h>
#include <retro_common_api.h>

#include "Common/Logging/LogC.h"

RETRO_BEGIN_DECLS

/* Where log messages go */
enum common_log_listener_id
{
   COMMON_LOG_FILE_LISTENER = 0,
   COMMON_LOG_CONSOLE_LISTENER,
   COMMON_LOG_WINDOW_LISTENER,
   COMMON_LOG_CUSTOM_LISTENER,
   COMMON_LOG_LISTENER_COUNT
};

/* A listener: any thread may call it, with a COMMON_LOG_L* level and the formatted line. Its
 * owner keeps context alive while the listener is registered. */
typedef void (*common_log_listener_fn)(void *context, int level, const char *text);

/* Starts the log with the file and console listeners and the settings of the Logger system;
 * a second start drops the first without saving it */
void common_log_manager_init(void);
/* Saves the settings and stops the log */
void common_log_manager_shutdown(void);

/* Whether a message of this type and level goes anywhere; false while the log is stopped */
bool common_log_is_enabled(int type, int level);
/* common_log with the arguments in a va_list */
void common_log_v(int level, int type, const char *file, int line, const char *format,
                  va_list args);

/* The level the log goes down to: the configured one, kept within what the build logs */
int common_log_effective_level(void);
void common_log_set_config_level(int level);

void common_log_set_enable(int type, bool enable);
const char *common_log_short_name(int type);
const char *common_log_full_name(int type);

/* A null function takes the one there away */
void common_log_register_listener(int id, common_log_listener_fn log, void *context);
void common_log_enable_listener(int id, bool enable);
bool common_log_is_listener_enabled(int id);

void common_log_save_settings(void);

RETRO_END_DECLS

#endif
