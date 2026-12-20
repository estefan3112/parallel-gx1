// Copyright 2014 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "UICommon/UICommon.h"

#include <algorithm>
#include <clocale>
#include <cmath>
#include <cstdio>
#include <locale>
#include <memory>

#include "Common/Common.h"
#include "Common/CommonPaths.h"
#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/Logging/LogManager.h"
#include "Common/MathUtil.h"
#include "Common/MsgHandler.h"

#include "Core/Config/MainSettings.h"
#include "Core/ConfigLoaders/BaseConfigLoader.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/HW/GBAPad.h"
#include "Core/HW/GCKeyboard.h"
#include "Core/HW/GCPad.h"
#include "Core/HW/ProcessorInterface.h"
#include "Core/HW/Wiimote.h"
#include "Core/IOS/IOS.h"
#include "Core/IOS/STM/STM.h"
#include "Core/System.h"
#include "Core/WiiRoot.h"

#include "InputCommon/ControllerInterface/ControllerInterface.h"
#include "InputCommon/GCAdapter.h"


#include "VideoCommon/VideoBackendBase.h"
#include "VideoCommon/VideoConfig.h"

namespace UICommon
{
static Config::ConfigChangedCallbackID s_config_changed_callback_id;
static Common::HookableEvent<> s_flush_unsaved_data_event_hook;

static void CreateDumpPath(std::string path)
{
  if (!path.empty())
    common_file_set_user_path(D_DUMP_IDX, path.c_str());
  common_file_create_full_path(common_file_user_path(D_DUMPAUDIO_IDX));
  common_file_create_full_path(common_file_user_path(D_DUMPDSP_IDX));
  common_file_create_full_path(common_file_user_path(D_DUMPSSL_IDX));
  common_file_create_full_path(common_file_user_path(D_DUMPOBJECTS_IDX));
  common_file_create_full_path(common_file_user_path(D_DUMPTEXTURES_IDX));
}

static void CreateLoadPath(std::string path)
{
  if (!path.empty())
    common_file_set_user_path(D_LOAD_IDX, path.c_str());
  common_file_create_full_path(common_file_user_path(D_HIRESTEXTURES_IDX));
  common_file_create_full_path(common_file_user_path(D_GRAPHICSMOD_IDX));
  common_file_create_full_path(common_file_user_path(D_DYNAMICINPUT_IDX));
}

static void CreateWFSPath(const std::string& path)
{
  if (!path.empty())
    common_file_set_user_path(D_WFSROOT_IDX, (path + '/').c_str());
}

static void InitCustomPaths()
{
  common_file_set_user_path(D_WIIROOT_IDX, Config::Get(Config::MAIN_FS_PATH).c_str());
  CreateLoadPath(Config::Get(Config::MAIN_LOAD_PATH));
  CreateDumpPath(Config::Get(Config::MAIN_DUMP_PATH));
  CreateWFSPath(Config::Get(Config::MAIN_WFS_PATH));
  common_file_set_user_path(F_WIISDCARDIMAGE_IDX,
                            Config::Get(Config::MAIN_WII_SD_CARD_IMAGE_PATH).c_str());
  common_file_set_user_path(D_WIISDCARDSYNCFOLDER_IDX,
                            Config::Get(Config::MAIN_WII_SD_CARD_SYNC_FOLDER_PATH).c_str());
  common_file_create_full_path(common_file_user_path(D_WIISDCARDSYNCFOLDER_IDX));
#ifdef HAS_LIBMGBA
  common_file_set_user_path(F_GBABIOS_IDX, Config::Get(Config::MAIN_GBA_BIOS_PATH).c_str());
  common_file_set_user_path(D_GBASAVES_IDX, Config::Get(Config::MAIN_GBA_SAVES_PATH).c_str());
  common_file_create_full_path(common_file_user_path(D_GBASAVES_IDX));
#endif
}

static void RefreshConfig()
{
  common_set_enable_alert(Config::Get(Config::MAIN_USE_PANIC_HANDLERS));
  common_set_abort_on_panic_alert(Config::Get(Config::MAIN_ABORT_ON_PANIC_ALERT));
}

void Init()
{
  Core::RestoreWiiSettings(Core::RestoreReason::CrashRecovery);

  Config::Init();
  s_config_changed_callback_id = Config::AddConfigChangedCallback(
      [](void*) {
        InitCustomPaths();
        RefreshConfig();
      },
      nullptr);
  Config::AddLayer(ConfigLoaders::GenerateBaseConfigLoader());
  SConfig::Init();
  g_Config.Init();
  Common::Log::LogManager::Init();
  VideoBackendBase::ActivateBackend(Config::Get(Config::MAIN_GFX_BACKEND));

  RefreshConfig();
}

void Shutdown()
{
  Config::RemoveConfigChangedCallback(s_config_changed_callback_id);

  GCAdapter::Shutdown();
  WiimoteReal::Shutdown();
  Common::Log::LogManager::Shutdown();
  g_Config.Shutdown();
  SConfig::Shutdown();
  Config::Shutdown();
}

void ShutdownControllers()
{
  g_controller_interface.Shutdown();
}

void CreateDirectories()
{
  common_file_create_full_path(common_file_user_path(D_USER_IDX));
  common_file_create_full_path(common_file_user_path(D_CACHE_IDX));
  common_file_create_full_path(common_file_user_path(D_COVERCACHE_IDX));
  common_file_create_full_path(common_file_user_path(D_CONFIG_IDX));
  common_file_create_full_path(
      (std::string(common_file_user_path(D_CONFIG_IDX)) + GRAPHICSMOD_CONFIG_DIR DIR_SEP).c_str());
  common_file_create_full_path(common_file_user_path(D_DUMPDSP_IDX));
  common_file_create_full_path(common_file_user_path(D_DUMPSSL_IDX));
  common_file_create_full_path(common_file_user_path(D_DUMPTEXTURES_IDX));
  common_file_create_full_path(common_file_user_path(D_GAMESETTINGS_IDX));
  common_file_create_full_path(common_file_user_path(D_GCUSER_IDX));
  common_file_create_full_path(
      (std::string(common_file_user_path(D_GCUSER_IDX)) + USA_DIR DIR_SEP).c_str());
  common_file_create_full_path(
      (std::string(common_file_user_path(D_GCUSER_IDX)) + EUR_DIR DIR_SEP).c_str());
  common_file_create_full_path(
      (std::string(common_file_user_path(D_GCUSER_IDX)) + JAP_DIR DIR_SEP).c_str());
  common_file_create_full_path(common_file_user_path(D_TRIUSER_IDX));
  common_file_create_full_path(common_file_user_path(D_HIRESTEXTURES_IDX));
  common_file_create_full_path(common_file_user_path(D_GRAPHICSMOD_IDX));
  common_file_create_full_path(common_file_user_path(D_LOGS_IDX));
  common_file_create_full_path(common_file_user_path(D_MAPS_IDX));
  common_file_create_full_path(common_file_user_path(D_RETROACHIEVEMENTSCACHE_IDX));
  common_file_create_full_path(common_file_user_path(D_ASM_ROOT_IDX));
  common_file_create_full_path(common_file_user_path(D_WFSROOT_IDX));
#ifdef ANDROID
  // Disable media scanning in directories with a .nomedia file
  common_file_create_empty(
      (std::string(common_file_user_path(D_COVERCACHE_IDX)) + DIR_SEP NOMEDIA_FILE).c_str());
#endif
}

void SetUserDirectory(std::string custom_path)
{
  common_file_create_full_path((custom_path + DIR_SEP).c_str());
  common_file_set_user_path(D_USER_IDX, custom_path.c_str());
}

bool TriggerSTMPowerEvent()
{
  const auto ios = Core::System::GetInstance().GetIOS();
  if (!ios)
    return false;

  const auto stm = ios->GetDeviceByName("/dev/stm/eventhook");
  if (!stm || !static_cast<IOS::HLE::STMEventHookDevice*>(stm)->HasHookInstalled())
    return false;

  Core::DisplayMessage("Shutting down");
  pi_power_button_tap(&ios->GetSystem().GetProcessorInterface());

  return true;
}

std::string FormatSize(u64 bytes, int decimals)
{
  // i18n: The symbol for the unit "bytes"
  const char* const unit_symbols[] = {_trans("B"),   _trans("KiB"), _trans("MiB"), _trans("GiB"),
                                      _trans("TiB"), _trans("PiB"), _trans("EiB")};

  // Find largest power of 2 less than size.
  // div 10 to get largest named unit less than size
  // 10 == log2(1024) (number of B in a KiB, KiB in a MiB, etc)
  // Max value is 63 / 10 = 6
  const int unit = MathUtil::IntLog2(std::max<u64>(bytes, 1)) / 10;

  // Don't need exact values, only 5 most significant digits
  const double unit_size = std::pow(2, unit * 10);
  char text[48];
  snprintf(text, sizeof(text), "%.*f %s", decimals, bytes / unit_size, unit_symbols[unit]);
  return text;
}
}  // namespace UICommon
