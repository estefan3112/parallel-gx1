/* Copyright 2016 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DolphinLibretro/Log.h"

#include <stdio.h>
#include <string.h>

#include "Common/Logging/LogC.h"
#include "Common/Logging/LogManager.h"
#include "Common/MsgHandler.h"
#include "DolphinLibretro/Common/GlobalsC.h"
#include "DolphinLibretro/Common/OptionsC.h"
#if defined(ANDROID)
#include <android/log.h>
#endif

unsigned libretro_msg_interface_version;

/* The frontend's log, where the core's messages go when it has one */
static retro_log_printf_t s_frontend_log;

static void log_to_frontend(void *context, int level, const char *text)
{
   (void)context;
   switch (level)
   {
      case COMMON_LOG_LDEBUG:
         s_frontend_log(RETRO_LOG_DEBUG, text);
         break;
      case COMMON_LOG_LWARNING:
         s_frontend_log(RETRO_LOG_WARN, text);
         break;
      case COMMON_LOG_LERROR:
         s_frontend_log(RETRO_LOG_ERROR, text);
         break;
      case COMMON_LOG_LNOTICE:
      case COMMON_LOG_LINFO:
      default:
         s_frontend_log(RETRO_LOG_INFO, text);
         break;
   }
#if defined(ANDROID) && defined(_DEBUG)
   __android_log_print(ANDROID_LOG_INFO, "DolphinEmuLibretro", "%s", text);
#endif
}

static void log_apply_options(void)
{
   common_log_set_config_level(libretro_options_get_cached_int(
         libretro_option_main_interface_log_level, COMMON_LOG_LINFO));
   common_log_set_enable(COMMON_LOG_BOOT, libretro_options_get_cached_bool(
                                                libretro_option_main_interface_log_boot, true));
   common_log_set_enable(COMMON_LOG_CORE, libretro_options_get_cached_bool(
                                                libretro_option_main_interface_log_core, true));
   common_log_set_enable(COMMON_LOG_VIDEO, libretro_options_get_cached_bool(
                                                 libretro_option_main_interface_log_video, true));
   common_log_set_enable(COMMON_LOG_COMMON, libretro_options_get_cached_bool(
                                                  libretro_option_main_interface_log_common, true));
   common_log_set_enable(
         COMMON_LOG_HOST_GPU,
         libretro_options_get_cached_bool(libretro_option_main_interface_log_host_gpu, false));
   common_log_set_enable(
         COMMON_LOG_MEMMAP,
         libretro_options_get_cached_bool(libretro_option_main_interface_log_memmap, false));
   common_log_set_enable(
         COMMON_LOG_DSPINTERFACE,
         libretro_options_get_cached_bool(libretro_option_main_interface_log_dspinterface, false));
   common_log_set_enable(
         COMMON_LOG_DSPHLE,
         libretro_options_get_cached_bool(libretro_option_main_interface_log_dsphle, false));
   common_log_set_enable(
         COMMON_LOG_DSPLLE,
         libretro_options_get_cached_bool(libretro_option_main_interface_log_dsplle, false));
   common_log_set_enable(
         COMMON_LOG_DSP_MAIL,
         libretro_options_get_cached_bool(libretro_option_main_interface_log_dsp_mail, false));
}

void libretro_log_init(void)
{
   struct retro_log_callback log;
   log.log = NULL;
   if (!libretro_environ_cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log) || !log.log)
      return;

   s_frontend_log = log.log;
   log_apply_options();
   common_log_register_listener(COMMON_LOG_CUSTOM_LISTENER, log_to_frontend, NULL);
   common_log_enable_listener(COMMON_LOG_CUSTOM_LISTENER, true);
   common_log_enable_listener(COMMON_LOG_CONSOLE_LISTENER, false);
}

enum retro_log_level libretro_log_level(int level)
{
   switch (level)
   {
      case COMMON_LOG_LNOTICE:
         return RETRO_LOG_INFO;
      case COMMON_LOG_LERROR:
         return RETRO_LOG_ERROR;
      case COMMON_LOG_LWARNING:
         return RETRO_LOG_WARN;
      case COMMON_LOG_LINFO:
         return RETRO_LOG_INFO;
      case COMMON_LOG_LDEBUG:
         return RETRO_LOG_DEBUG;
   }
   return RETRO_LOG_INFO;
}

enum retro_log_level libretro_log_level_for_msg_type(int style)
{
   switch (style)
   {
      case COMMON_MSG_INFORMATION:
         return RETRO_LOG_INFO;
      case COMMON_MSG_QUESTION:
         return RETRO_LOG_INFO;
      case COMMON_MSG_WARNING:
         return RETRO_LOG_WARN;
      case COMMON_MSG_CRITICAL:
         return RETRO_LOG_ERROR;
   }
   return RETRO_LOG_INFO;
}

void libretro_log_frontend(enum retro_log_level level, const char *text, unsigned duration)
{
   if (libretro_msg_interface_version >= 1)
   {
      struct retro_message_ext message;
      message.msg = text;
      message.duration = duration;
      message.priority = 3;
      message.level = level;
      message.target = RETRO_MESSAGE_TARGET_ALL;
      message.type = RETRO_MESSAGE_TYPE_NOTIFICATION;
      message.progress = -1;
      libretro_environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE_EXT, &message);
   }
   else
   {
      struct retro_message message;
      message.msg = text;
      message.frames = 180;
      libretro_environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
   }
}

void libretro_log_frontend_level(int level, const char *text, unsigned duration)
{
   libretro_log_frontend(libretro_log_level(level), text, duration);
}

void libretro_log_frontend_alert(int style, const char *caption, const char *text,
                                 unsigned duration)
{
   char message[1024];

   if (text && !strcmp(text, "Failed to create shared context for shader compiling."))
      return; /* ignore */

   snprintf(message, sizeof(message), "%s - %s", caption ? caption : "", text ? text : "");

   libretro_log_frontend(libretro_log_level_for_msg_type(style), message, duration);
}
