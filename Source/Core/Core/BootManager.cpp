// Copyright 2011 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// File description
// -------------
// Purpose of this file: Collect boot settings for Core::Init()

// Call sequence: This file has one of the first function called when a game is booted,
// the boot sequence in the code is:

// DolphinWX:    FrameTools.cpp         StartGame
// Core          BootManager.cpp        BootCore
//               Core.cpp               Init                     Thread creation
//                                      EmuThread                Calls CBoot::BootUp
//               Boot.cpp               CBoot::BootUp()
//                                      CBoot::EmulatedBS2_Wii() / GC() or Load_BS2()

#include "Core/BootManager.h"
#include "VideoCommon/VideoConfig.h"
#include "Core/HW/EXI/EXI_Device.h"
#include "Core/Config/SYSCONFSettings.h"

#include <cstdio>

#include "Common/CommonPaths.h"
#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Common/FileUtil.h"

#include "Core/Boot/Boot.h"
#include "Core/Config/GraphicsSettings.h"
#include "Core/Config/MainSettings.h"
#include "Core/ConfigLoaders/BaseConfigLoader.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/SI/SI.h"
#include "Core/HW/SI/SI_Device.h"
#include "Core/HW/Sram.h"
#include "Core/System.h"
#include "Core/WiiRoot.h"
#include "VideoCommon/Fifo.h"

#include "DiscIO/Enums.h"

namespace BootManager
{
// Boot the ISO or file
bool BootCore(Core::System& system, BootParameters* boot)
{
  if (!boot)
    return false;

  SConfig& StartUp = SConfig::GetInstance();

  if (!StartUp.SetPathsAndGameMetadata(system, *boot))
  {
    delete boot;
    return false;
  }

  // Override out-of-region languages/countries to prevent games from crashing or behaving oddly
  if (!Config::Get(Config::MAIN_OVERRIDE_REGION_SETTINGS))
  {
    Config::SetCurrent(
        Config::MAIN_GC_LANGUAGE,
        DiscIO::ToGameCubeLanguage(StartUp.GetLanguageAdjustedForRegion(false, StartUp.m_region)));

    if (system.IsWii())
    {
      const u32 wii_language =
          static_cast<u32>(StartUp.GetLanguageAdjustedForRegion(true, StartUp.m_region));
      if (wii_language != Config::Get(Config::SYSCONF_LANGUAGE))
        Config::SetCurrent(Config::SYSCONF_LANGUAGE, wii_language);

      const u8 country_code = static_cast<u8>(Config::Get(Config::SYSCONF_COUNTRY));
      if (StartUp.m_region != DiscIO::SysConfCountryToRegion(country_code))
      {
        switch (StartUp.m_region)
        {
        case DiscIO::Region::NTSC_J:
          Config::SetCurrent(Config::SYSCONF_COUNTRY, 0x01);  // Japan
          break;
        case DiscIO::Region::NTSC_U:
          Config::SetCurrent(Config::SYSCONF_COUNTRY, 0x31);  // United States
          break;
        case DiscIO::Region::PAL:
          Config::SetCurrent(Config::SYSCONF_COUNTRY, 0x6c);  // Switzerland
          break;
        case DiscIO::Region::NTSC_K:
          Config::SetCurrent(Config::SYSCONF_COUNTRY, 0x88);  // South Korea
          break;
        default:
          break;
        }
      }
    }
  }

  // Some NTSC Wii games such as Doc Louis's Punch-Out!! and
  // 1942 (Virtual Console) crash if the PAL60 option is enabled
  if (system.IsWii() && DiscIO::IsNTSC(StartUp.m_region) && Config::Get(Config::SYSCONF_PAL60))
    Config::SetCurrent(Config::SYSCONF_PAL60, false);

  if (system.IsTriforce())
  {
    // Attach Triforce Baseboard hardware if not overridden in any layer.
    // Users may set these in their GameConfig if they want them not automatically attached.
    if (GetActiveLayerForConfig(Config::MAIN_SERIAL_PORT_1) == Config::LayerType::Base)
    {
      Config::SetCurrent(Config::MAIN_SERIAL_PORT_1, ExpansionInterface::EXIDeviceType::Baseboard);
    }
    if (GetActiveLayerForConfig(Config::GetInfoForSIDevice(0)) == Config::LayerType::Base)
    {
      Config::SetCurrent(Config::GetInfoForSIDevice(0),
                         SerialInterface::SIDevices::SIDEVICE_AM_BASEBOARD);
    }

    // Mario Kart Arcade GP has widescreen heuristic issues.
    // All Triforce games are 4:3 so we'll just disable the heuristic for now.
    if (GetActiveLayerForConfig(Config::GFX_SUGGESTED_ASPECT_RATIO) == Config::LayerType::Base)
    {
      Config::SetCurrent(Config::GFX_SUGGESTED_ASPECT_RATIO, AspectMode::ForceStandard);
    }
  }

  system.Initialize();

  fifo_update_deterministic_gpu_thread(&system.GetFifo());

  ConfigLoaders::TransferSYSCONFControlToGuest();

  if (system.IsWii())
  {
    Core::InitializeWiiRoot();

    // Ensure any new settings are written to the SYSCONF
    Core::BackupWiiSettings();
    ConfigLoaders::SaveToSYSCONF(Config::LayerType::Meta,
                                 ConfigLoaders::SkipIfControlledByGuest::No);
  }


  // For Libretro we check for the IPL file here, the disc region is known by now
  // so we can easily get the correct path to check.
  if (!system.IsWii() && !Config::Get(Config::MAIN_SKIP_IPL))
  {
    std::string ipl_path;
    switch (StartUp.m_region)
    {
      case DiscIO::Region::NTSC_J:
        ipl_path = JAP_DIR DIR_SEP GC_IPL;
        break;
      case DiscIO::Region::NTSC_U:
        ipl_path = USA_DIR DIR_SEP GC_IPL;
        break;
      case DiscIO::Region::PAL:
        ipl_path = EUR_DIR DIR_SEP GC_IPL;
        break;
      case DiscIO::Region::DEV:
        ipl_path = DEV_DIR DIR_SEP GC_IPL;
        break;
      default:
        break;
    }

    bool skip_ipl = ipl_path.empty();
    if (!skip_ipl)
    {
      // Check for "<system_dir>/dolphin-emu/Sys/GC/<region>/IPL.bin"
      // and "<save_dir>/User/GC/<region>/IPL.bin" respectively
      skip_ipl = !(
          common_file_exists(
              (std::string(common_file_sys_directory()) + GC_SYS_DIR DIR_SEP + ipl_path).c_str()) ||
          common_file_exists(
              (std::string(common_file_user_path(D_GCUSER_IDX)) + ipl_path).c_str()));
    }

    // If the file is missing or if the returned region is unknown we set Config::MAIN_SKIP_IPL
    // to true before the Core::Init() call below or it will just hang forever.
    // It also allows the user to just leave the "Skip BIOS" core options disabled, no matter
    // if they have the IPL for the current game region.
    if (skip_ipl)
    {
      WARN_LOG(BOOT, "Skipping IPL: %s.", ipl_path.empty() ? "region unknown" : "file not found");
      Config::SetCurrent(Config::MAIN_SKIP_IPL, true);
    }
  }

  const bool load_ipl = !system.IsWii() && !Config::Get(Config::MAIN_SKIP_IPL) &&
                        std::holds_alternative<BootParameters::Disc>(boot->parameters);
  if (load_ipl)
  {
    BootParameters* const ipl_boot = new BootParameters(
        BootParameters::IPL{StartUp.m_region,
                            std::move(std::get<BootParameters::Disc>(boot->parameters))},
        std::move(boot->boot_session_data));
    const bool initialized = Core::Init(system, ipl_boot);
    delete boot;
    return initialized;
  }

  return Core::Init(system, boot);
}

void RestoreConfig()
{
  Core::ShutdownWiiRoot();

  Core::RestoreWiiSettings(Core::RestoreReason::EmulationEnd);
  ConfigLoaders::TransferSYSCONFControlFromGuest(ConfigLoaders::WriteBackChangedValues::Yes);

  Config::ClearCurrentRunLayer();
  Config::RemoveLayer(Config::LayerType::Movie);
  Config::RemoveLayer(Config::LayerType::GlobalGame);
  Config::RemoveLayer(Config::LayerType::LocalGame);
  SConfig::GetInstance().ResetRunningGameMetadata();
}

}  // namespace BootManager
