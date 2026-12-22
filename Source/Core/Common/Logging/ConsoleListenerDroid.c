/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/Logging/ConsoleListener.h"

#include <android/log.h>

#include "Common/Logging/LogC.h"

void common_console_listener_init(void)
{
}

void common_console_listener_shutdown(void)
{
}

void common_console_listener_log(void *context, int level, const char *text)
{
   android_LogPriority priority = ANDROID_LOG_UNKNOWN;
   (void)context;

   switch (level)
   {
      case COMMON_LOG_LDEBUG:
         priority = ANDROID_LOG_DEBUG;
         break;
      case COMMON_LOG_LINFO:
      case COMMON_LOG_LNOTICE:
         priority = ANDROID_LOG_INFO;
         break;
      case COMMON_LOG_LWARNING:
         priority = ANDROID_LOG_WARN;
         break;
      case COMMON_LOG_LERROR:
         priority = ANDROID_LOG_ERROR;
         break;
   }

   __android_log_write(priority, "Dolphinemu", text);
}
