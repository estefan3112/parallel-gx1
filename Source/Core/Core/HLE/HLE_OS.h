/* Copyright 2008 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef CORE_HLE_HLE_OS_H
#define CORE_HLE_HLE_OS_H

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* What a game prints, logged. A message is cut where the log would cut it. */

/* ___blank(const char *format, ...), which can have a log type, a this pointer or both first */
void hle_debug_print(void);
/* The same with a va_list */
void hle_debug_vprint(void);
/* __write_console(int fd, const void *buffer, const u32 *size) */
void hle_write_console(void);
/* OSPanic(const char *file, int line, const char *format, ...), which does not return */
void hle_os_panic(void);

/* These print what goes to stdout or stderr:
 * int dprintf(int fd, const char *format, ...); */
void hle_dprintf(void);
/* int vdprintf(int fd, const char *format, va_list ap); */
void hle_vdprintf(void);
/* int fprintf(FILE *stream, const char *format, ...); */
void hle_fprintf(void);
/* int vfprintf(FILE *stream, const char *format, va_list ap); */
void hle_vfprintf(void);

RETRO_END_DECLS

#endif
