/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_COMMONFUNCS_H
#define COMMON_COMMONFUNCS_H

#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#include <windows.h>
#include <appmodel.h>
#endif
#ifdef __MINGW32__
#include <sys/stat.h>
#endif

#include <boolean.h>
#include <retro_common_api.h>

#ifndef _WIN32

/* go to debugger mode */
#define Crash() \
   { \
      __builtin_trap(); \
   }

#else /* WIN32 */
/* Function Cross-Compatibility */
#define strcasecmp _stricmp
#define strncasecmp _strnicmp
#define unlink _unlink
#define vscprintf _vscprintf

#define atoll _atoi64
#ifndef __MINGW32__
#define stat _stat64
#define fstat _fstat64
#endif
#define fileno _fileno

RETRO_BEGIN_DECLS
__declspec(dllimport) void __stdcall DebugBreak(void);
RETRO_END_DECLS
#define Crash() \
   { \
      DebugBreak(); \
   }
#endif /* _WIN32 */

RETRO_BEGIN_DECLS

/* An error message, returned by value: callers keep the struct in a local. */
#define COMMON_ERROR_STRING_SIZE 768
typedef struct common_error_string
{
   char str[COMMON_ERROR_STRING_SIZE];
} common_error_string_t;

/* strerror_r wrapper to handle XSI and GNU versions: the message, in buffer or a static
 * string; "" when there is none */
const char *common_strerror_r(int error, char *buffer, size_t length);

/* strerror(error) itself is not thread-safe. These might change errno. */
common_error_string_t common_strerror(int error);
common_error_string_t common_last_strerror(void);

#ifdef _WIN32
/* GetLastError()'s message; might change the error code */
common_error_string_t common_last_error_string(void);
/* Like common_last_error_string() but for an error code already queried */
common_error_string_t common_win32_error_string(unsigned long error_code);
#endif

#ifdef __APPLE__
typedef struct common_macos_version /* NSOperatingSystemVersion */
{
   int64_t major; /* NSInteger majorVersion */
   int64_t minor; /* NSInteger minorVersion */
   int64_t patch; /* NSInteger patchVersion */
} common_macos_version_t;

common_macos_version_t common_get_macos_version(void);
#endif

/* Whether the core runs as a packaged (UWP) app */
bool common_is_uwp(void);

RETRO_END_DECLS

#endif
