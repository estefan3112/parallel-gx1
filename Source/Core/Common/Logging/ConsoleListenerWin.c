/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/Logging/ConsoleListener.h"

#include <windows.h>

void common_console_listener_init(void)
{
}

void common_console_listener_shutdown(void)
{
}

void common_console_listener_log(void *context, int level, const char *text)
{
   /* a message is at most what the log manager formats it into */
   wchar_t wide[1280];
   (void)context;
   (void)level;
   if (MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, sizeof(wide) / sizeof(wide[0])) > 0)
      OutputDebugStringW(wide);
}
