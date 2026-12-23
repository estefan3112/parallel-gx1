/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/Logging/LogManager.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>

#include <compat/strl.h>
#include <retro_atomic.h>

#include "Common/Config/ConfigC.h"
#include "Common/FileUtil.h"
#include "Common/Logging/ConsoleListener.h"
#include "Common/StringUtil.h"
#include "Common/ValueText.h"
#include "Common/FrameClock.h"

typedef struct log_container
{
   const char *short_name;
   const char *full_name;
} log_container_t;

static const log_container_t s_log_names[COMMON_LOG_NUMBER_OF_LOGS] = {
      {"RetroAchievements", "Achievements"},
      {"ActionReplay", "Action Replay"},
      {"Audio", "Audio Emulator"},
      {"AI", "Audio Interface"},
      {"BOOT", "Boot"},
      {"CP", "Command Processor"},
      {"COMMON", "Common"},
      {"CONSOLE", "Dolphin Console"},
      {"CI", "Controller Interface"},
      {"CORE", "Core"},
      {"DIO", "Disc IO"},
      {"DSPHLE", "DSP HLE"},
      {"DSPLLE", "DSP LLE"},
      {"DSPMails", "DSP Mails"},
      {"DSP", "DSP Interface"},
      {"DVD", "DVD Interface"},
      {"AMMB", "AMMB Interface"},
      {"AMMB_NET", "AMMB - Network"},
      {"JIT", "JIT Dynamic Recompiler"},
      {"EXI", "Expansion Interface"},
      {"FileMon", "File Monitor"},
      {"FRAMEDUMP", "FrameDump"},
      {"GP", "GatherPipe FIFO"},
      {"Host GPU", "Host GPU"},
      {"HSP", "High-Speed Port"},
      {"IOS", "IOS"},
      {"IOS_DI", "IOS - Drive Interface"},
      {"IOS_ES", "IOS - ETicket Services"},
      {"IOS_FS", "IOS - Filesystem Services"},
      {"IOS_NET", "IOS - Network"},
      {"IOS_SD", "IOS - SDIO"},
      {"IOS_SSL", "IOS - SSL"},
      {"IOS_STM", "IOS - State Transition Manager"},
      {"IOS_USB", "IOS - USB"},
      {"IOS_WC24", "IOS - WiiConnect24"},
      {"IOS_WFS", "IOS - WFS"},
      {"IOS_WIIMOTE", "IOS - Wii Remote"},
      {"MASTER", "Master Log"},
      {"MI", "Memory Interface & Memory Map"},
      {"MemCard Manager", "Memory Card Manager"},
      {"NETPLAY", "Netplay"},
      {"HLE", "OSHLE"},
      {"OSREPORT", "OSReport EXI"},
      {"OSREPORT_HLE", "OSReport HLE"},
      {"PE", "Pixel Engine"},
      {"PI", "Processor Interface"},
      {"PowerPC", "PowerPC IBM CPU"},
      {"SI", "Serial Interface"},
      {"SI_AMBB", "AMBB Interface"},
      {"SI_CARD", "CARD Interface"},
      {"SI_JVS", "JVS-I/O"},
      {"SP1", "Serial Port 1"},
      {"SYMBOLS", "Symbols"},
      {"Video", "Video Backend"},
      {"VI", "Video Interface"},
      {"WII_IPC", "WII IPC"},
      {"Wiimote", "Wii Remote"},
};

static const char s_level_to_char[7] = "-NEWID";

typedef struct log_listener
{
   common_log_listener_fn log;
   void *context;
} log_listener_t;

static retro_atomic_int_t s_running;
static retro_atomic_int_t s_effective_level; /* a COMMON_LOG_L* level */
static bool s_enabled[COMMON_LOG_NUMBER_OF_LOGS];
static log_listener_t s_listeners[COMMON_LOG_LISTENER_COUNT];
static unsigned s_listener_mask;
static size_t s_path_cutoff_point;
static size_t s_config_callback_id = COMMON_CONFIG_NO_CALLBACK;

/* The Logger system's Options and Logs: the value there, read by the layers in search order */
static void log_found_value(void *user, const char *value)
{
   /* longer than any value that parses: left empty, so it does not parse either */
   if (strlcpy((char *)user, value, COMMON_VALUE_TEXT_SIZE) >= COMMON_VALUE_TEXT_SIZE)
      *(char *)user = '\0';
}

static bool log_config_get_bool(const char *section, const char *key, bool default_value)
{
   char text[COMMON_VALUE_TEXT_SIZE];
   bool value;
   if (!common_config_get(CONFIG_SYSTEM_LOGGER, section, key, log_found_value, text) ||
       !common_value_parse_bool(text, &value))
      return default_value;
   return value;
}

static int log_config_get_level(void)
{
   char text[COMMON_VALUE_TEXT_SIZE];
   int64_t value;
   if (!common_config_get(CONFIG_SYSTEM_LOGGER, "Options", "Verbosity", log_found_value, text) ||
       !common_value_parse_signed(text, 0, INT_MIN, INT_MAX, &value))
      return COMMON_LOG_LNOTICE;
   return (int)value;
}

/* In the base layer when that is where the setting comes from, otherwise in the current run */
static void log_config_set(const char *section, const char *key, const char *text)
{
   const int type =
         common_config_active_layer(CONFIG_SYSTEM_LOGGER, section, key) == CONFIG_LAYER_BASE
               ? CONFIG_LAYER_BASE
               : CONFIG_LAYER_CURRENT_RUN;
   config_layer_t *const layer = common_config_enter_layer(type);
   const bool changed =
         layer && common_config_layer_set(layer, CONFIG_SYSTEM_LOGGER, section, key, text);
   common_config_exit_layer();
   if (changed)
      common_config_on_changed();
}

static void log_config_set_bool(const char *section, const char *key, bool value)
{
   char text[COMMON_VALUE_TEXT_SIZE];
   common_value_format_bool(text, sizeof(text), value);
   log_config_set(section, key, text);
}

static void log_update_effective_level(void)
{
   const int level = log_config_get_level();
   const int clamped_level = level < COMMON_LOG_LNOTICE ? COMMON_LOG_LNOTICE
                             : level > COMMON_LOG_MAX_EFFECTIVE_LEVEL
                                   ? COMMON_LOG_MAX_EFFECTIVE_LEVEL
                                   : level;
   retro_atomic_store_relaxed_int(&s_effective_level, clamped_level);
}

static void log_config_changed(void *user)
{
   (void)user;
   log_update_effective_level();
}

/* Where the source tree starts in __FILE__, which the messages leave out */
static size_t log_path_cutoff_point(void)
{
   static const char pattern[] = "/source/core/";
#ifdef _WIN32
   static const char pattern2[] = "\\source\\core\\";
#endif
   char path[sizeof(__FILE__)];
   const char *found;
   memcpy(path, __FILE__, sizeof(path));
   common_string_to_lower(path, strlen(path));
   found = strstr(path, pattern);
#ifdef _WIN32
   if (!found)
      found = strstr(path, pattern2);
#endif
   if (found)
      return (size_t)(found - path) + strlen(pattern);
   return 0;
}

/* Everything init sets up but the settings it saves */
static void log_manager_stop(void)
{
   retro_atomic_store_release_int(&s_running, 0);
   if (s_config_callback_id != COMMON_CONFIG_NO_CALLBACK)
      common_config_remove_callback(s_config_callback_id);
   s_config_callback_id = COMMON_CONFIG_NO_CALLBACK;
   common_file_listener_close();
   common_console_listener_shutdown();
   memset(s_listeners, 0, sizeof(s_listeners));
   s_listener_mask = 0;
}

void common_log_manager_init(void)
{
   int i;
   if (retro_atomic_load_acquire_int(&s_running))
      log_manager_stop();

   common_file_listener_open(common_file_user_path(F_MAINLOG_IDX));
   common_log_register_listener(COMMON_LOG_FILE_LISTENER, common_file_listener_log, NULL);
   common_console_listener_init();
   common_log_register_listener(COMMON_LOG_CONSOLE_LISTENER, common_console_listener_log, NULL);

   log_update_effective_level();
   common_log_enable_listener(COMMON_LOG_FILE_LISTENER,
                              log_config_get_bool("Options", "WriteToFile", false));
   common_log_enable_listener(COMMON_LOG_CONSOLE_LISTENER,
                              log_config_get_bool("Options", "WriteToConsole", true));
   common_log_enable_listener(COMMON_LOG_WINDOW_LISTENER,
                              log_config_get_bool("Options", "WriteToWindow", true));

   for (i = 0; i < COMMON_LOG_NUMBER_OF_LOGS; i++)
      s_enabled[i] = log_config_get_bool("Logs", s_log_names[i].short_name, false);

   s_path_cutoff_point = log_path_cutoff_point();
   s_config_callback_id = common_config_add_callback(log_config_changed, NULL);
   retro_atomic_store_release_int(&s_running, 1);
}

void common_log_manager_shutdown(void)
{
   if (!retro_atomic_load_acquire_int(&s_running))
      return;
   common_log_save_settings();
   log_manager_stop();
}

void common_log_save_settings(void)
{
   int i;
   common_config_guard_begin();
   log_config_set_bool("Options", "WriteToFile",
                       common_log_is_listener_enabled(COMMON_LOG_FILE_LISTENER));
   log_config_set_bool("Options", "WriteToConsole",
                       common_log_is_listener_enabled(COMMON_LOG_CONSOLE_LISTENER));
   log_config_set_bool("Options", "WriteToWindow",
                       common_log_is_listener_enabled(COMMON_LOG_WINDOW_LISTENER));
   for (i = 0; i < COMMON_LOG_NUMBER_OF_LOGS; i++)
      log_config_set_bool("Logs", s_log_names[i].short_name, s_enabled[i]);
   common_config_guard_end();

   common_config_save();
}

int common_log_effective_level(void)
{
   return retro_atomic_load_relaxed_int(&s_effective_level);
}

void common_log_set_config_level(int level)
{
   char text[COMMON_VALUE_TEXT_SIZE];
   common_value_format_signed(text, sizeof(text), level);
   log_config_set("Options", "Verbosity", text);
   log_update_effective_level();
}

void common_log_set_enable(int type, bool enable)
{
   s_enabled[type] = enable;
}

bool common_log_is_enabled(int type, int level)
{
   return retro_atomic_load_relaxed_int(&s_running) && s_enabled[type] &&
          common_log_effective_level() >= level;
}

const char *common_log_short_name(int type)
{
   return s_log_names[type].short_name;
}

const char *common_log_full_name(int type)
{
   return s_log_names[type].full_name;
}

void common_log_register_listener(int id, common_log_listener_fn log, void *context)
{
   s_listeners[id].log = log;
   s_listeners[id].context = context;
}

void common_log_enable_listener(int id, bool enable)
{
   if (enable)
      s_listener_mask |= 1u << id;
   else
      s_listener_mask &= ~(1u << id);
}

bool common_log_is_listener_enabled(int id)
{
   return (s_listener_mask >> id) & 1;
}

/* Hands a message to every listener, with its time and where it comes from */
static void log_with_full_path(int level, int type, const char *file, int line, const char *message)
{
   /* minutes, seconds and milliseconds of the hour, of the frontend's time (FrameClock.h) */
   const uint64_t ms = frame_clock_time_us() / 1000;
   char msg[1280];
   int id;
   snprintf(msg, sizeof(msg), "%02d:%02d:%03d %s:%d %c[%s]: %s\n", (int)((ms / 60000) % 60),
            (int)((ms / 1000) % 60), (int)(ms % 1000), file, line, s_level_to_char[level],
            s_log_names[type].short_name, message);

   for (id = 0; id < COMMON_LOG_LISTENER_COUNT; id++)
   {
      if (((s_listener_mask >> id) & 1) && s_listeners[id].log)
         s_listeners[id].log(s_listeners[id].context, level, msg);
   }
}

void common_log_v(int level, int type, const char *file, int line, const char *format, va_list args)
{
   char message[1024];
   if (level > COMMON_LOG_MAX_EFFECTIVE_LEVEL || !common_log_is_enabled(type, level) ||
       !s_listener_mask)
      return;
   vsnprintf(message, sizeof(message), format, args);
   log_with_full_path(level, type, file + s_path_cutoff_point, line, message);
}

void common_log(int level, int type, const char *file, int line, const char *format, ...)
{
   va_list args;
   va_start(args, format);
   common_log_v(level, type, file, line, format, args);
   va_end(args);
}
