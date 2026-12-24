/* Copyright 2010 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_LOGGING_CONSOLE_LISTENER_H
#define COMMON_LOGGING_CONSOLE_LISTENER_H

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The host's console, debugger output or system log: the listener the log manager starts
 * with. level is a COMMON_LOG_L* level. */
void common_console_listener_init(void);
void common_console_listener_shutdown(void);
void common_console_listener_log(void *context, int level, const char *text);

/* The log file: every message is one append, so any thread may log */
void common_file_listener_open(const char *filename);
void common_file_listener_close(void);
void common_file_listener_log(void *context, int level, const char *text);

RETRO_END_DECLS

#endif
