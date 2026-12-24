/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A shader that did not compile, kept in the dump directory with what the
 * compiler said of it. */

#ifndef VIDEOCOMMON_SHADER_DUMP_H
#define VIDEOCOMMON_SHADER_DUMP_H

#include <stddef.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Where the next failed stage's text goes: a name of its own each time */
void shader_dump_path(char *path, size_t size, const char *stage);

/* Logs that rslc could not compile stage, and writes its text and err there */
void shader_dump_failed(const char *stage, const char *text, size_t len, const char *err);

/* What the backend in use is called in file names (VideoBackendBase.cpp) */
const char *video_backend_config_name(void);

RETRO_END_DECLS

#endif
