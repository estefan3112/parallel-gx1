// Copyright 2009 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>

#include "Common/CommonTypes.h"
#include "Common/Logging/LogManager.h"

namespace Common::Log
{
enum class LogType : int
{
  ACHIEVEMENTS,
  ACTIONREPLAY,
  AUDIO,
  AUDIO_INTERFACE,
  BOOT,
  COMMANDPROCESSOR,
  COMMON,
  CONSOLE,
  CONTROLLERINTERFACE,
  CORE,
  DISCIO,
  DSPHLE,
  DSPLLE,
  DSP_MAIL,
  DSPINTERFACE,
  DVDINTERFACE,
  AMMEDIABOARD,
  AMMEDIABOARD_NET,
  DYNA_REC,
  EXPANSIONINTERFACE,
  FILEMON,
  FRAMEDUMP,
  GPFIFO,
  HOST_GPU,
  HSP,
  IOS,
  IOS_DI,
  IOS_ES,
  IOS_FS,
  IOS_NET,
  IOS_SD,
  IOS_SSL,
  IOS_STM,
  IOS_USB,
  IOS_WC24,
  IOS_WFS,
  IOS_WIIMOTE,
  MASTER_LOG,
  MEMMAP,
  MEMCARD_MANAGER,
  NETPLAY,
  OSHLE,
  OSREPORT,
  OSREPORT_HLE,
  PIXELENGINE,
  PROCESSORINTERFACE,
  POWERPC,
  SERIALINTERFACE,
  SERIALINTERFACE_AMBB,
  SERIALINTERFACE_CARD,
  SERIALINTERFACE_JVSIO,
  SP1,
  SYMBOLS,
  VIDEO,
  VIDEOINTERFACE,
  WII_IPC,
  WIIMOTE,

  NUMBER_OF_LOGS  // Must be last
};

constexpr LogType LAST_LOG_TYPE =
    static_cast<LogType>(static_cast<int>(LogType::NUMBER_OF_LOGS) - 1);

enum class LogLevel : int
{
  LNOTICE = 1,   // VERY important information that is NOT errors. Like startup and OSReports.
  LERROR = 2,    // Critical errors
  LWARNING = 3,  // Something is suspicious.
  LINFO = 4,     // General information.
  LDEBUG = 5,    // Detailed debugging - might make things slow.
};

#if defined(_DEBUG) || defined(DEBUGFAST)
constexpr auto MAX_EFFECTIVE_LOGLEVEL = Common::Log::LogLevel::LDEBUG;
#else
constexpr auto MAX_EFFECTIVE_LOGLEVEL = Common::Log::LogLevel::LINFO;
#endif  // logging

static const char LOG_LEVEL_TO_CHAR[7] = "-NEWID";

/* Whether a message of this type and level goes anywhere. */
inline bool IsLogEnabled(LogType type, LogLevel level)
{
  return common_log_is_enabled(static_cast<int>(type), static_cast<int>(level));
}

/* C's names of the types and levels are the same numbers */
static_assert(COMMON_LOG_ACHIEVEMENTS == static_cast<int>(LogType::ACHIEVEMENTS),
              "log type ACHIEVEMENTS");
static_assert(COMMON_LOG_ACTIONREPLAY == static_cast<int>(LogType::ACTIONREPLAY),
              "log type ACTIONREPLAY");
static_assert(COMMON_LOG_AUDIO == static_cast<int>(LogType::AUDIO), "log type AUDIO");
static_assert(COMMON_LOG_AUDIO_INTERFACE == static_cast<int>(LogType::AUDIO_INTERFACE),
              "log type AUDIO_INTERFACE");
static_assert(COMMON_LOG_BOOT == static_cast<int>(LogType::BOOT), "log type BOOT");
static_assert(COMMON_LOG_COMMANDPROCESSOR == static_cast<int>(LogType::COMMANDPROCESSOR),
              "log type COMMANDPROCESSOR");
static_assert(COMMON_LOG_COMMON == static_cast<int>(LogType::COMMON), "log type COMMON");
static_assert(COMMON_LOG_CONSOLE == static_cast<int>(LogType::CONSOLE), "log type CONSOLE");
static_assert(COMMON_LOG_CONTROLLERINTERFACE == static_cast<int>(LogType::CONTROLLERINTERFACE),
              "log type CONTROLLERINTERFACE");
static_assert(COMMON_LOG_CORE == static_cast<int>(LogType::CORE), "log type CORE");
static_assert(COMMON_LOG_DISCIO == static_cast<int>(LogType::DISCIO), "log type DISCIO");
static_assert(COMMON_LOG_DSPHLE == static_cast<int>(LogType::DSPHLE), "log type DSPHLE");
static_assert(COMMON_LOG_DSPLLE == static_cast<int>(LogType::DSPLLE), "log type DSPLLE");
static_assert(COMMON_LOG_DSP_MAIL == static_cast<int>(LogType::DSP_MAIL), "log type DSP_MAIL");
static_assert(COMMON_LOG_DSPINTERFACE == static_cast<int>(LogType::DSPINTERFACE),
              "log type DSPINTERFACE");
static_assert(COMMON_LOG_DVDINTERFACE == static_cast<int>(LogType::DVDINTERFACE),
              "log type DVDINTERFACE");
static_assert(COMMON_LOG_AMMEDIABOARD == static_cast<int>(LogType::AMMEDIABOARD),
              "log type AMMEDIABOARD");
static_assert(COMMON_LOG_AMMEDIABOARD_NET == static_cast<int>(LogType::AMMEDIABOARD_NET),
              "log type AMMEDIABOARD_NET");
static_assert(COMMON_LOG_DYNA_REC == static_cast<int>(LogType::DYNA_REC), "log type DYNA_REC");
static_assert(COMMON_LOG_EXPANSIONINTERFACE == static_cast<int>(LogType::EXPANSIONINTERFACE),
              "log type EXPANSIONINTERFACE");
static_assert(COMMON_LOG_FILEMON == static_cast<int>(LogType::FILEMON), "log type FILEMON");
static_assert(COMMON_LOG_FRAMEDUMP == static_cast<int>(LogType::FRAMEDUMP), "log type FRAMEDUMP");
static_assert(COMMON_LOG_GPFIFO == static_cast<int>(LogType::GPFIFO), "log type GPFIFO");
static_assert(COMMON_LOG_HOST_GPU == static_cast<int>(LogType::HOST_GPU), "log type HOST_GPU");
static_assert(COMMON_LOG_HSP == static_cast<int>(LogType::HSP), "log type HSP");
static_assert(COMMON_LOG_IOS == static_cast<int>(LogType::IOS), "log type IOS");
static_assert(COMMON_LOG_IOS_DI == static_cast<int>(LogType::IOS_DI), "log type IOS_DI");
static_assert(COMMON_LOG_IOS_ES == static_cast<int>(LogType::IOS_ES), "log type IOS_ES");
static_assert(COMMON_LOG_IOS_FS == static_cast<int>(LogType::IOS_FS), "log type IOS_FS");
static_assert(COMMON_LOG_IOS_NET == static_cast<int>(LogType::IOS_NET), "log type IOS_NET");
static_assert(COMMON_LOG_IOS_SD == static_cast<int>(LogType::IOS_SD), "log type IOS_SD");
static_assert(COMMON_LOG_IOS_SSL == static_cast<int>(LogType::IOS_SSL), "log type IOS_SSL");
static_assert(COMMON_LOG_IOS_STM == static_cast<int>(LogType::IOS_STM), "log type IOS_STM");
static_assert(COMMON_LOG_IOS_USB == static_cast<int>(LogType::IOS_USB), "log type IOS_USB");
static_assert(COMMON_LOG_IOS_WC24 == static_cast<int>(LogType::IOS_WC24), "log type IOS_WC24");
static_assert(COMMON_LOG_IOS_WFS == static_cast<int>(LogType::IOS_WFS), "log type IOS_WFS");
static_assert(COMMON_LOG_IOS_WIIMOTE == static_cast<int>(LogType::IOS_WIIMOTE),
              "log type IOS_WIIMOTE");
static_assert(COMMON_LOG_MASTER_LOG == static_cast<int>(LogType::MASTER_LOG),
              "log type MASTER_LOG");
static_assert(COMMON_LOG_MEMMAP == static_cast<int>(LogType::MEMMAP), "log type MEMMAP");
static_assert(COMMON_LOG_MEMCARD_MANAGER == static_cast<int>(LogType::MEMCARD_MANAGER),
              "log type MEMCARD_MANAGER");
static_assert(COMMON_LOG_NETPLAY == static_cast<int>(LogType::NETPLAY), "log type NETPLAY");
static_assert(COMMON_LOG_OSHLE == static_cast<int>(LogType::OSHLE), "log type OSHLE");
static_assert(COMMON_LOG_OSREPORT == static_cast<int>(LogType::OSREPORT), "log type OSREPORT");
static_assert(COMMON_LOG_OSREPORT_HLE == static_cast<int>(LogType::OSREPORT_HLE),
              "log type OSREPORT_HLE");
static_assert(COMMON_LOG_PIXELENGINE == static_cast<int>(LogType::PIXELENGINE),
              "log type PIXELENGINE");
static_assert(COMMON_LOG_PROCESSORINTERFACE == static_cast<int>(LogType::PROCESSORINTERFACE),
              "log type PROCESSORINTERFACE");
static_assert(COMMON_LOG_POWERPC == static_cast<int>(LogType::POWERPC), "log type POWERPC");
static_assert(COMMON_LOG_SERIALINTERFACE == static_cast<int>(LogType::SERIALINTERFACE),
              "log type SERIALINTERFACE");
static_assert(COMMON_LOG_SERIALINTERFACE_AMBB == static_cast<int>(LogType::SERIALINTERFACE_AMBB),
              "log type SERIALINTERFACE_AMBB");
static_assert(COMMON_LOG_SERIALINTERFACE_CARD == static_cast<int>(LogType::SERIALINTERFACE_CARD),
              "log type SERIALINTERFACE_CARD");
static_assert(COMMON_LOG_SERIALINTERFACE_JVSIO == static_cast<int>(LogType::SERIALINTERFACE_JVSIO),
              "log type SERIALINTERFACE_JVSIO");
static_assert(COMMON_LOG_SP1 == static_cast<int>(LogType::SP1), "log type SP1");
static_assert(COMMON_LOG_SYMBOLS == static_cast<int>(LogType::SYMBOLS), "log type SYMBOLS");
static_assert(COMMON_LOG_VIDEO == static_cast<int>(LogType::VIDEO), "log type VIDEO");
static_assert(COMMON_LOG_VIDEOINTERFACE == static_cast<int>(LogType::VIDEOINTERFACE),
              "log type VIDEOINTERFACE");
static_assert(COMMON_LOG_WII_IPC == static_cast<int>(LogType::WII_IPC), "log type WII_IPC");
static_assert(COMMON_LOG_WIIMOTE == static_cast<int>(LogType::WIIMOTE), "log type WIIMOTE");
static_assert(COMMON_LOG_NUMBER_OF_LOGS == static_cast<int>(LogType::NUMBER_OF_LOGS),
              "log type NUMBER_OF_LOGS");
static_assert(COMMON_LOG_LNOTICE == static_cast<int>(LogLevel::LNOTICE), "log level");
static_assert(COMMON_LOG_LERROR == static_cast<int>(LogLevel::LERROR), "log level");
static_assert(COMMON_LOG_LWARNING == static_cast<int>(LogLevel::LWARNING), "log level");
static_assert(COMMON_LOG_LINFO == static_cast<int>(LogLevel::LINFO), "log level");
static_assert(COMMON_LOG_LDEBUG == static_cast<int>(LogLevel::LDEBUG), "log level");
static_assert(COMMON_LOG_MAX_EFFECTIVE_LEVEL == static_cast<int>(MAX_EFFECTIVE_LOGLEVEL),
              "log level");
}  // namespace Common::Log

// printf capable API: the arguments are evaluated only when the message goes somewhere, so
// they must not do anything the code relies on

#define GENERIC_LOG(t, v, ...)                                                                     \
  do                                                                                               \
  {                                                                                                \
    if (v <= Common::Log::MAX_EFFECTIVE_LOGLEVEL && Common::Log::IsLogEnabled(t, v))               \
      common_log(static_cast<int>(v), static_cast<int>(t), __FILE__, __LINE__, __VA_ARGS__);       \
  } while (0)

#define ERROR_LOG(t, ...)                                                                          \
  GENERIC_LOG(Common::Log::LogType::t, Common::Log::LogLevel::LERROR, __VA_ARGS__)
#define WARN_LOG(t, ...)                                                                           \
  GENERIC_LOG(Common::Log::LogType::t, Common::Log::LogLevel::LWARNING, __VA_ARGS__)
#define NOTICE_LOG(t, ...)                                                                         \
  GENERIC_LOG(Common::Log::LogType::t, Common::Log::LogLevel::LNOTICE, __VA_ARGS__)
#define INFO_LOG(t, ...)                                                                           \
  GENERIC_LOG(Common::Log::LogType::t, Common::Log::LogLevel::LINFO, __VA_ARGS__)
#define DEBUG_LOG(t, ...)                                                                          \
  GENERIC_LOG(Common::Log::LogType::t, Common::Log::LogLevel::LDEBUG, __VA_ARGS__)
