/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef DOLPHIN_LIBRETRO_LOG_H
#define DOLPHIN_LIBRETRO_LOG_H

#include <libretro.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The version of the frontend's message interface */
extern unsigned libretro_msg_interface_version;

/* With a log from the frontend, messages go there instead of the console, as the core's options
 * filter them; it stays until the log manager goes with the game. */
void libretro_log_init(void);

/* The frontend's level for a COMMON_LOG_L* level, and for a COMMON_MSG_* style */
enum retro_log_level libretro_log_level(int level);
enum retro_log_level libretro_log_level_for_msg_type(int style);

/* A message on the frontend's screen for duration milliseconds */
void libretro_log_frontend(enum retro_log_level level, const char *text, unsigned duration);
/* The same, at a COMMON_LOG_L* level */
void libretro_log_frontend_level(int level, const char *text, unsigned duration);
/* A message alert: "caption - text" at its style's level */
void libretro_log_frontend_alert(int style, const char *caption, const char *text,
                                 unsigned duration);

RETRO_END_DECLS

#endif
