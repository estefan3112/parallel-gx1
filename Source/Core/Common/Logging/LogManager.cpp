// Copyright 2009 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Common/Logging/LogManager.h"
#include "Common/Logging/LogC.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

#ifdef _WIN32
#include <windows.h>
#include <cstdlib>
#include <encodings/utf.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/Logging/ConsoleListener.h"
#include "Common/Logging/Log.h"
#include "Common/StringUtil.h"
#include "Common/Timer.h"

namespace Common::Log
{
const Config::Info<bool> LOGGER_WRITE_TO_FILE{{Config::System::Logger, "Options", "WriteToFile"},
                                              false};
const Config::Info<bool> LOGGER_WRITE_TO_CONSOLE{
    {Config::System::Logger, "Options", "WriteToConsole"}, true};
const Config::Info<bool> LOGGER_WRITE_TO_WINDOW{
    {Config::System::Logger, "Options", "WriteToWindow"}, true};
const Config::Info<LogLevel> LOGGER_VERBOSITY{{Config::System::Logger, "Options", "Verbosity"},
                                              LogLevel::LNOTICE};

// Any thread may log. The file is opened for appending, where the OS makes each write land
// whole at the end, so a message is one write and nothing is shared in user space.
#ifdef _WIN32
static HANDLE s_log_file = INVALID_HANDLE_VALUE;
#else
static int s_log_file = -1;
#endif

static void FileLogOpen(const char* filename)
{
  common_file_create_full_path(filename);
#ifdef _WIN32
  wchar_t* const wide_filename = utf8_to_utf16_string_alloc(filename);
  s_log_file = CreateFileW(wide_filename ? wide_filename : L"", FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
  free(wide_filename);
#else
  s_log_file = open(filename, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
#endif
}

static void FileLogClose()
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

static void FileLog(void*, LogLevel, const char* msg)
{
  const size_t length = strlen(msg);
#ifdef _WIN32
  DWORD written;
  if (s_log_file != INVALID_HANDLE_VALUE)
    WriteFile(s_log_file, msg, static_cast<DWORD>(length), &written, nullptr);
#else
  if (s_log_file >= 0)
  {
    [[maybe_unused]] const ssize_t written = write(s_log_file, msg, length);
  }
#endif
}

bool IsLogEnabled(LogType type, LogLevel level)
{
  const auto* instance = LogManager::GetInstance();
  return instance != nullptr && instance->IsEnabled(type, level);
}

void GenericLog(LogLevel level, LogType type, const char* file, int line, const char* format, ...)
{
  char message[1024];
  va_list ap;
  auto* instance = LogManager::GetInstance();
  if (instance == nullptr || !instance->IsEnabled(type, level))
    return;
  va_start(ap, format);
  vsnprintf(message, sizeof(message), format, ap);
  va_end(ap);
  instance->Log(level, type, file, line, message);
}

}  // namespace Common::Log

/* C's names of the types and levels are the same numbers */
namespace Common::Log
{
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

void common_log(int level, int type, const char* file, int line, const char* format, ...)
{
  char message[1024];
  va_list ap;
  Common::Log::LogManager* const instance = Common::Log::LogManager::GetInstance();
  const Common::Log::LogLevel log_level = static_cast<Common::Log::LogLevel>(level);
  const Common::Log::LogType log_type = static_cast<Common::Log::LogType>(type);
  if (log_level > Common::Log::MAX_EFFECTIVE_LOGLEVEL || instance == nullptr ||
      !instance->IsEnabled(log_type, log_level))
    return;
  va_start(ap, format);
  vsnprintf(message, sizeof(message), format, ap);
  va_end(ap);
  instance->Log(log_level, log_type, file, line, message);
}

namespace Common::Log
{
static size_t DeterminePathCutOffPoint()
{
  constexpr const char* pattern = "/source/core/";
#ifdef _WIN32
  constexpr const char* pattern2 = "\\source\\core\\";
#endif
  std::string path = __FILE__;
  common_string_to_lower(path.data(), path.size());
  size_t pos = path.find(pattern);
#ifdef _WIN32
  if (pos == std::string::npos)
    pos = path.find(pattern2);
#endif
  if (pos != std::string::npos)
    return pos + strlen(pattern);
  return 0;
}

LogManager::LogManager()
{
  // create log containers
  m_log[LogType::ACHIEVEMENTS] = {"RetroAchievements", "Achievements"};
  m_log[LogType::ACTIONREPLAY] = {"ActionReplay", "Action Replay"};
  m_log[LogType::AUDIO] = {"Audio", "Audio Emulator"};
  m_log[LogType::AUDIO_INTERFACE] = {"AI", "Audio Interface"};
  m_log[LogType::BOOT] = {"BOOT", "Boot"};
  m_log[LogType::COMMANDPROCESSOR] = {"CP", "Command Processor"};
  m_log[LogType::COMMON] = {"COMMON", "Common"};
  m_log[LogType::CONSOLE] = {"CONSOLE", "Dolphin Console"};
  m_log[LogType::CONTROLLERINTERFACE] = {"CI", "Controller Interface"};
  m_log[LogType::CORE] = {"CORE", "Core"};
  m_log[LogType::DISCIO] = {"DIO", "Disc IO"};
  m_log[LogType::DSPHLE] = {"DSPHLE", "DSP HLE"};
  m_log[LogType::DSPLLE] = {"DSPLLE", "DSP LLE"};
  m_log[LogType::DSP_MAIL] = {"DSPMails", "DSP Mails"};
  m_log[LogType::DSPINTERFACE] = {"DSP", "DSP Interface"};
  m_log[LogType::DVDINTERFACE] = {"DVD", "DVD Interface"};
  m_log[LogType::AMMEDIABOARD] = {"AMMB", "AMMB Interface"};
  m_log[LogType::AMMEDIABOARD_NET] = {"AMMB_NET", "AMMB - Network"};
  m_log[LogType::DYNA_REC] = {"JIT", "JIT Dynamic Recompiler"};
  m_log[LogType::EXPANSIONINTERFACE] = {"EXI", "Expansion Interface"};
  m_log[LogType::FILEMON] = {"FileMon", "File Monitor"};
  m_log[LogType::FRAMEDUMP] = {"FRAMEDUMP", "FrameDump"};
  m_log[LogType::GPFIFO] = {"GP", "GatherPipe FIFO"};
  m_log[LogType::HOST_GPU] = {"Host GPU", "Host GPU"};
  m_log[LogType::HSP] = {"HSP", "High-Speed Port"};
  m_log[LogType::IOS] = {"IOS", "IOS"};
  m_log[LogType::IOS_DI] = {"IOS_DI", "IOS - Drive Interface"};
  m_log[LogType::IOS_ES] = {"IOS_ES", "IOS - ETicket Services"};
  m_log[LogType::IOS_FS] = {"IOS_FS", "IOS - Filesystem Services"};
  m_log[LogType::IOS_SD] = {"IOS_SD", "IOS - SDIO"};
  m_log[LogType::IOS_SSL] = {"IOS_SSL", "IOS - SSL"};
  m_log[LogType::IOS_STM] = {"IOS_STM", "IOS - State Transition Manager"};
  m_log[LogType::IOS_NET] = {"IOS_NET", "IOS - Network"};
  m_log[LogType::IOS_USB] = {"IOS_USB", "IOS - USB"};
  m_log[LogType::IOS_WC24] = {"IOS_WC24", "IOS - WiiConnect24"};
  m_log[LogType::IOS_WFS] = {"IOS_WFS", "IOS - WFS"};
  m_log[LogType::IOS_WIIMOTE] = {"IOS_WIIMOTE", "IOS - Wii Remote"};
  m_log[LogType::MASTER_LOG] = {"MASTER", "Master Log"};
  m_log[LogType::MEMCARD_MANAGER] = {"MemCard Manager", "Memory Card Manager"};
  m_log[LogType::MEMMAP] = {"MI", "Memory Interface & Memory Map"};
  m_log[LogType::NETPLAY] = {"NETPLAY", "Netplay"};
  m_log[LogType::OSHLE] = {"HLE", "OSHLE"};
  m_log[LogType::OSREPORT] = {"OSREPORT", "OSReport EXI"};
  m_log[LogType::OSREPORT_HLE] = {"OSREPORT_HLE", "OSReport HLE"};
  m_log[LogType::PIXELENGINE] = {"PE", "Pixel Engine"};
  m_log[LogType::PROCESSORINTERFACE] = {"PI", "Processor Interface"};
  m_log[LogType::POWERPC] = {"PowerPC", "PowerPC IBM CPU"};
  m_log[LogType::SERIALINTERFACE] = {"SI", "Serial Interface"};
  m_log[LogType::SERIALINTERFACE_AMBB] = {"SI_AMBB", "AMBB Interface"};
  m_log[LogType::SERIALINTERFACE_CARD] = {"SI_CARD", "CARD Interface"};
  m_log[LogType::SERIALINTERFACE_JVSIO] = {"SI_JVS", "JVS-I/O"};
  m_log[LogType::SP1] = {"SP1", "Serial Port 1"};
  m_log[LogType::SYMBOLS] = {"SYMBOLS", "Symbols"};
  m_log[LogType::VIDEO] = {"Video", "Video Backend"};
  m_log[LogType::VIDEOINTERFACE] = {"VI", "Video Interface"};
  m_log[LogType::WIIMOTE] = {"Wiimote", "Wii Remote"};
  m_log[LogType::WII_IPC] = {"WII_IPC", "WII IPC"};

  FileLogOpen(common_file_user_path(F_MAINLOG_IDX));
  RegisterListener(LogListener::FILE_LISTENER, LogListener{FileLog, nullptr});
  ConsoleListenerInit();
  RegisterListener(LogListener::CONSOLE_LISTENER, LogListener{ConsoleListenerLog, nullptr});

  // Set up log listeners
  SetEffectiveLogLevel();
  EnableListener(LogListener::FILE_LISTENER, Config::Get(LOGGER_WRITE_TO_FILE));
  EnableListener(LogListener::CONSOLE_LISTENER, Config::Get(LOGGER_WRITE_TO_CONSOLE));
  EnableListener(LogListener::LOG_WINDOW_LISTENER, Config::Get(LOGGER_WRITE_TO_WINDOW));

  for (auto& container : m_log)
  {
    container.m_enable = Config::Get(
        Config::Info<bool>{{Config::System::Logger, "Logs", container.m_short_name}, false});
  }

  m_path_cutoff_point = DeterminePathCutOffPoint();

  m_config_changed_callback_id = Config::AddConfigChangedCallback(
      [](void* user) { static_cast<LogManager*>(user)->SetEffectiveLogLevel(); }, this);
}

LogManager::~LogManager()
{
  Config::RemoveConfigChangedCallback(m_config_changed_callback_id);
  FileLogClose();
  ConsoleListenerShutdown();
}

void LogManager::SaveSettings()
{
  Config::ConfigChangeCallbackGuard config_guard;

  Config::SetBaseOrCurrent(LOGGER_WRITE_TO_FILE, IsListenerEnabled(LogListener::FILE_LISTENER));
  Config::SetBaseOrCurrent(LOGGER_WRITE_TO_CONSOLE,
                           IsListenerEnabled(LogListener::CONSOLE_LISTENER));
  Config::SetBaseOrCurrent(LOGGER_WRITE_TO_WINDOW,
                           IsListenerEnabled(LogListener::LOG_WINDOW_LISTENER));

  for (const auto& container : m_log)
  {
    const Config::Info<bool> info{{Config::System::Logger, "Logs", container.m_short_name}, false};
    Config::SetBaseOrCurrent(info, container.m_enable);
  }

  Config::Save();
}

void LogManager::Log(LogLevel level, LogType type, const char* file, int line, const char* message)
{
  if (!IsEnabled(type, level) || !static_cast<bool>(m_listener_ids))
    return;

  LogWithFullPath(level, type, file + m_path_cutoff_point, line, message);
}

void LogManager::LogWithFullPath(LogLevel level, LogType type, const char* file, int line,
                                 const char* message)
{
  /* minutes, seconds and milliseconds of the hour, UTC */
  const long long ms = static_cast<long long>(common_wall_clock_us() / 1000);
  char msg[1280];
  snprintf(msg, sizeof(msg), "%02d:%02d:%03d %s:%d %c[%s]: %s\n",
           static_cast<int>((ms / 60000) % 60), static_cast<int>((ms / 1000) % 60),
           static_cast<int>(ms % 1000), file, line, LOG_LEVEL_TO_CHAR[static_cast<int>(level)],
           GetShortName(type), message);

  for (const auto listener_id : m_listener_ids)
  {
    if (m_listeners[listener_id].log)
      m_listeners[listener_id].log(m_listeners[listener_id].context, level, msg);
  }
}

LogLevel LogManager::GetEffectiveLogLevel() const
{
  return static_cast<LogLevel>(retro_atomic_load_relaxed_int(&m_effective_level));
}

void LogManager::SetConfigLogLevel(const LogLevel level)
{
  Config::SetBaseOrCurrent(LOGGER_VERBOSITY, level);
  SetEffectiveLogLevel();
}

void LogManager::SetEffectiveLogLevel()
{
  const LogLevel level = Config::Get(LOGGER_VERBOSITY);
  const LogLevel clamped_level = level < LogLevel::LNOTICE         ? LogLevel::LNOTICE :
                                 level > MAX_EFFECTIVE_LOGLEVEL ? MAX_EFFECTIVE_LOGLEVEL :
                                                                  level;
  retro_atomic_store_relaxed_int(&m_effective_level, static_cast<int>(clamped_level));
}

void LogManager::SetEnable(LogType type, bool enable)
{
  m_log[type].m_enable = enable;
}

bool LogManager::IsEnabled(LogType type, LogLevel level) const
{
  return m_log[type].m_enable && GetEffectiveLogLevel() >= level;
}

const char* LogManager::GetShortName(LogType type) const
{
  return m_log[type].m_short_name;
}

const char* LogManager::GetFullName(LogType type) const
{
  return m_log[type].m_full_name;
}

void LogManager::RegisterListener(LogListener::LISTENER id, LogListener listener)
{
  m_listeners[id] = listener;
}

void LogManager::EnableListener(LogListener::LISTENER id, bool enable)
{
  m_listener_ids[id] = enable;
}

bool LogManager::IsListenerEnabled(LogListener::LISTENER id) const
{
  return m_listener_ids[id];
}

// Singleton. Ugh.
static LogManager* s_log_manager;

LogManager* LogManager::GetInstance()
{
  return s_log_manager;
}

void LogManager::Init()
{
  delete s_log_manager;
  s_log_manager = new LogManager();
}

void LogManager::Shutdown()
{
  if (s_log_manager)
    s_log_manager->SaveSettings();
  delete s_log_manager;
  s_log_manager = nullptr;
}
}  // namespace Common::Log
