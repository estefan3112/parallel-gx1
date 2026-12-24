/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
/* strerror_r */
#define _POSIX_C_SOURCE 200112L
#endif

#include "Common/CommonFuncs.h"

#include <errno.h>
#include <string.h>

#include <compat/strl.h>
#include <retro_atomic.h>

#ifdef _WIN32
#define strerror_r(err, buf, len) strerror_s(buf, len, err)
#endif

/* There are two variants of strerror_r. The XSI version stores the message to the passed-in
 * buffer and returns an int (0 on success). The GNU version returns a pointer to the message,
 * which might have been stored in the passed-in buffer or might be a static string.
 *
 * This function might change the errno value.
 *
 * References:
 * https://www.gnu.org/software/gnulib/manual/html_node/strerror_005fr.html
 * https://pubs.opengroup.org/onlinepubs/9699919799/functions/strerror_r.html
 * https://refspecs.linuxbase.org/LSB_5.0.0/LSB-Core-generic/LSB-Core-generic/baselib-strerror-r.html
 */
const char *common_strerror_r(int error, char *buffer, size_t length)
{
   /* We check defines in order to figure out which variant is in use. */
#if (defined(__GLIBC__) || defined(__SWITCH__) || __ANDROID_API__ >= 23) && \
      (_GNU_SOURCE || (_POSIX_C_SOURCE < 200112L && _XOPEN_SOURCE < 600))
   return strerror_r(error, buffer, length);
#else
   const int error_code = strerror_r(error, buffer, length);
   return error_code == 0 ? buffer : "";
#endif
}

common_error_string_t common_strerror(int error)
{
   common_error_string_t out;
   const char *message = common_strerror_r(error, out.str, sizeof(out.str));
   if (message != out.str)
      strlcpy(out.str, message, sizeof(out.str));
   return out;
}

common_error_string_t common_last_strerror(void)
{
   return common_strerror(errno);
}

#ifdef _WIN32
common_error_string_t common_last_error_string(void)
{
   return common_win32_error_string(GetLastError());
}

common_error_string_t common_win32_error_string(unsigned long error_code)
{
   common_error_string_t out;
   wchar_t error_message[256];

   error_message[0] = 0;
   out.str[0]       = '\0';
   FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM, NULL, error_code,
         MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), error_message, 256, NULL);
   /* 256 UTF-16 units are at most 768 octets of UTF-8, with the terminator */
   if (!WideCharToMultiByte(CP_UTF8, 0, error_message, -1, out.str, sizeof(out.str), NULL,
            NULL))
      out.str[0] = '\0';
   return out;
}
#endif

bool common_is_uwp(void)
{
#if defined(_WIN32)
   /* 0 not asked yet, 1 not packaged, 2 packaged: the answer never changes, so threads that
    * ask at once each find it and store the same */
   static retro_atomic_int_t cached;
   int state = retro_atomic_load_acquire_int(&cached);
   if (!state)
   {
      UINT32 length = 0;
      state = GetCurrentPackageFamilyName(&length, NULL) != APPMODEL_ERROR_NO_PACKAGE ? 2 : 1;
      retro_atomic_store_release_int(&cached, state);
   }
   return state == 2;
#else
   return false;
#endif
}
