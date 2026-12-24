/* Copyright 2015 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/Logging/ConsoleListener.h"

#include <stdio.h>

#ifndef _WIN32
#include <unistd.h>
#endif

#include "Common/Logging/LogC.h"

static int s_use_color;

void common_console_listener_init(void)
{
   s_use_color = !!isatty(fileno(stdout));
}

void common_console_listener_shutdown(void)
{
   fflush(NULL);
}

void common_console_listener_log(void *context, int level, const char *text)
{
   const char *color_attr = "";
   const char *reset_attr = "";
   (void)context;

   if (s_use_color)
   {
      reset_attr = "\x1b[0m";
      switch (level)
      {
         case COMMON_LOG_LNOTICE:
            color_attr = "\x1b[92m"; /* light green */
            break;
         case COMMON_LOG_LERROR:
            color_attr = "\x1b[91m"; /* light red */
            break;
         case COMMON_LOG_LWARNING:
            color_attr = "\x1b[93m"; /* light yellow */
            break;
         default:
            break;
      }
   }
   fprintf(stderr, "%s%s%s", color_attr, text, reset_attr);
}
