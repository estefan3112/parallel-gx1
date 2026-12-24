/* Copyright 2009 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef COMMON_LOGGING_LOG_C_H
#define COMMON_LOGGING_LOG_C_H

#if defined(__MINGW32__)
/* __MINGW_PRINTF_FORMAT, the printf its headers picked */
#include <stdio.h>
#endif

/* The log's types and levels, and its messages */

#ifdef __cplusplus
extern "C" {
#endif

enum common_log_type
{
   COMMON_LOG_ACHIEVEMENTS,
   COMMON_LOG_ACTIONREPLAY,
   COMMON_LOG_AUDIO,
   COMMON_LOG_AUDIO_INTERFACE,
   COMMON_LOG_BOOT,
   COMMON_LOG_COMMANDPROCESSOR,
   COMMON_LOG_COMMON,
   COMMON_LOG_CONSOLE,
   COMMON_LOG_CONTROLLERINTERFACE,
   COMMON_LOG_CORE,
   COMMON_LOG_DISCIO,
   COMMON_LOG_DSPHLE,
   COMMON_LOG_DSPLLE,
   COMMON_LOG_DSP_MAIL,
   COMMON_LOG_DSPINTERFACE,
   COMMON_LOG_DVDINTERFACE,
   COMMON_LOG_AMMEDIABOARD,
   COMMON_LOG_AMMEDIABOARD_NET,
   COMMON_LOG_DYNA_REC,
   COMMON_LOG_EXPANSIONINTERFACE,
   COMMON_LOG_FILEMON,
   COMMON_LOG_FRAMEDUMP,
   COMMON_LOG_GPFIFO,
   COMMON_LOG_HOST_GPU,
   COMMON_LOG_HSP,
   COMMON_LOG_IOS,
   COMMON_LOG_IOS_DI,
   COMMON_LOG_IOS_ES,
   COMMON_LOG_IOS_FS,
   COMMON_LOG_IOS_NET,
   COMMON_LOG_IOS_SD,
   COMMON_LOG_IOS_SSL,
   COMMON_LOG_IOS_STM,
   COMMON_LOG_IOS_USB,
   COMMON_LOG_IOS_WC24,
   COMMON_LOG_IOS_WFS,
   COMMON_LOG_IOS_WIIMOTE,
   COMMON_LOG_MASTER_LOG,
   COMMON_LOG_MEMMAP,
   COMMON_LOG_MEMCARD_MANAGER,
   COMMON_LOG_NETPLAY,
   COMMON_LOG_OSHLE,
   COMMON_LOG_OSREPORT,
   COMMON_LOG_OSREPORT_HLE,
   COMMON_LOG_PIXELENGINE,
   COMMON_LOG_PROCESSORINTERFACE,
   COMMON_LOG_POWERPC,
   COMMON_LOG_SERIALINTERFACE,
   COMMON_LOG_SERIALINTERFACE_AMBB,
   COMMON_LOG_SERIALINTERFACE_CARD,
   COMMON_LOG_SERIALINTERFACE_JVSIO,
   COMMON_LOG_SP1,
   COMMON_LOG_SYMBOLS,
   COMMON_LOG_VIDEO,
   COMMON_LOG_VIDEOINTERFACE,
   COMMON_LOG_WII_IPC,
   COMMON_LOG_WIIMOTE,
   COMMON_LOG_NUMBER_OF_LOGS
};

enum common_log_level
{
   COMMON_LOG_LNOTICE  = 1, /* VERY important information that is NOT errors */
   COMMON_LOG_LERROR   = 2, /* Critical errors */
   COMMON_LOG_LWARNING = 3, /* Something is suspicious */
   COMMON_LOG_LINFO    = 4, /* General information */
   COMMON_LOG_LDEBUG   = 5  /* Detailed debugging - might make things slow */
};

/* The most detailed level a message can have and go anywhere: a message past it is to be compiled
 * out, its level compared with this first. */
#if defined(_DEBUG) || defined(DEBUGFAST)
#define COMMON_LOG_MAX_EFFECTIVE_LEVEL COMMON_LOG_LDEBUG
/* For the preprocessor, which has no value for the names of an enum */
#define COMMON_LOG_HAS_DEBUG 1
#else
#define COMMON_LOG_HAS_DEBUG 0
#define COMMON_LOG_MAX_EFFECTIVE_LEVEL COMMON_LOG_LINFO
#endif

/* A message in printf's terms, of a type at a level, from file and line (__FILE__, __LINE__);
 * formatted only when it goes somewhere. */
void common_log(int level, int type, const char *file, int line, const char *format, ...)
#if defined(__MINGW32__)
   __attribute__((format(__MINGW_PRINTF_FORMAT, 5, 6)))
#elif defined(__GNUC__)
   __attribute__((format(printf, 5, 6)))
#endif
   ;

#ifdef __cplusplus
}
#endif

#endif
