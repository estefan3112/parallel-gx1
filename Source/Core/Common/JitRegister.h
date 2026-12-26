/* Copyright 2014 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_JITREGISTER_H
#define COMMON_JITREGISTER_H

#if defined(__MINGW32__)
/* __MINGW_PRINTF_FORMAT */
#include <stdio.h>
#endif

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The Linux perf map of generated code, /tmp/perf-$pid.map or perf_dir/perf-$pid.map. A map is
 * opened when perf_dir is not empty or PERF_BUILDID_DIR is set. */
void common_jit_register_init(const char *perf_dir);
void common_jit_register_shutdown(void);
bool common_jit_register_is_enabled(void);

/* Names the generated code from start to end in the perf map. The name is only formatted when
 * a map is open, and must fit on one line. */
void common_jit_register(const void *start, const void *end, const char *format, ...)
#if defined(__MINGW32__)
   __attribute__((format(__MINGW_PRINTF_FORMAT, 3, 4)))
#elif defined(__GNUC__)
   __attribute__((format(printf, 3, 4)))
#endif
   ;

RETRO_END_DECLS

#endif
