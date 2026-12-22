/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/Logging/ConsoleListener.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <encodings/utf.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include "Common/FileUtil.h"

/* The file is opened for appending, where the OS makes each write land whole at the end, so a
 * message is one write and nothing is shared in user space. */
#ifdef _WIN32
static HANDLE s_log_file = INVALID_HANDLE_VALUE;
#else
static int s_log_file = -1;
#endif

void common_file_listener_open(const char *filename)
{
#ifdef _WIN32
   wchar_t *wide_filename;
#endif
   common_file_create_full_path(filename);
#ifdef _WIN32
   wide_filename = utf8_to_utf16_string_alloc(filename);
   s_log_file = CreateFileW(wide_filename ? wide_filename : L"", FILE_APPEND_DATA,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, NULL);
   free(wide_filename);
#else
   s_log_file = open(filename, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
#endif
}

void common_file_listener_close(void)
{
#ifdef _WIN32
   if (s_log_file != INVALID_HANDLE_VALUE)
      CloseHandle(s_log_file);
   s_log_file = INVALID_HANDLE_VALUE;
#else
   if (s_log_file >= 0)
      close(s_log_file);
   s_log_file = -1;
#endif
}

void common_file_listener_log(void *context, int level, const char *text)
{
   const size_t length = strlen(text);
#ifdef _WIN32
   DWORD written;
#endif
   (void)context;
   (void)level;
#ifdef _WIN32
   if (s_log_file != INVALID_HANDLE_VALUE)
      WriteFile(s_log_file, text, (DWORD)length, &written, NULL);
#else
   if (s_log_file >= 0)
   {
      const ssize_t written = write(s_log_file, text, length);
      (void)written;
   }
#endif
}
