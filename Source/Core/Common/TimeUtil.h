/* Copyright 2024 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_TIME_UTIL_H
#define COMMON_TIME_UTIL_H

#include <time.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Threadsafe and error-checking localtime(): fills local_time, false when t cannot be
 * converted. */
bool common_local_time(time_t t, struct tm *local_time);

/* Threadsafe gmtime(): fills out, false when t cannot be converted. */
bool common_gm_time(time_t t, struct tm *out);

RETRO_END_DECLS

#endif
