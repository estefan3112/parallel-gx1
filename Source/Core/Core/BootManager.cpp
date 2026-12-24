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
#include <cstdlib>
#include <cstring>
#include <string>
#include <variant>

#include "Common/CommonPaths.h"
#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/StringUtil.h"

#include "Core/Boot/Boot.h"
#include "Core/Config/GraphicsSettings.h"
#include "Core/Config/MainSettings.h"
#include "Core/ConfigLoaders/BaseConfigLoader.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/FifoPlayer/FifoDataFile.h"
#include "Core/FifoPlayer/FifoPlayer.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/SI/SI.h"
#include "Core/HW/SI/SI_Device.h"
#include "Core/HW/Sram.h"
#include "Core/Host.h"
#include "Core/IOS/ES/ES.h"
#include "Core/IOS/ES/Formats.h"
#include "Core/IOS/IOS.h"
#include "Core/System.h"
#include "Core/WiiRoot.h"
#include "VideoCommon/Fifo.h"

#include "DiscIO/Enums.h"
#include "DiscIO/VolumeDisc.h"
#include "DiscIO/VolumeWad.h"

namespace BootManager
{
struct SetGameMetadata
{
  explicit SetGameMetadata(Core::System& system_) : system(system_) {}

  bool operator()(const BootParameters::Disc& disc) const
  {
    g_core_config.region = disc.volume->GetRegion();
    system.SetIsWii(disc.volume->GetVolumeType() == DISC_PLATFORM_WII_DISC);
    system.SetIsTriforce(disc.volume->GetVolumeType() == DISC_PLATFORM_TRIFORCE);
    g_core_config.disc_booted_from_game_list = true;
    CBoot::SetRunningGame(*disc.volume, disc.volume->GetGamePartition());
    return true;
  }

  bool operator()(const BootParameters::Executable& executable) const
  {
    if (executable.program.kind == EXECUTABLE_NONE)
      return false;

    g_core_config.region = DISC_REGION_UNKNOWN;
    system.SetIsWii(executable_is_wii(&executable.program));

    // The game ID of an executable is its file's name, without the directories and the extension
    {
      char id[CORE_GAME_ID_SIZE];
      size_t dir_end = 0;
      size_t name_end = 0;
      const char* const backslash = std::strrchr(executable.path, '\\');
      const char* const name = backslash ? backslash + 1 : executable.path;
      common_path_split(name, std::strlen(name), &dir_end, &name_end);
      snprintf(id, sizeof(id), "ID-%.*s", static_cast<int>(name_end - dir_end), name + dir_end);
      core_game_set(id, "", 0, 0, 0);
      core_game_set_elf_dol_id(id);
    }

    host_title_changed();

    return true;
  }

  bool operator()(const DiscIO::VolumeWAD& wad) const
  {
    if (!wad.GetTMD().IsValid())
    {
      PanicAlert("This WAD is not valid.");
      return false;
    }
    if (!IOS::ES::IsChannel(wad.GetTMD().GetTitleId()))
    {
      PanicAlert("This WAD is not bootable.");
      return false;
    }

    const IOS::ES::TMDReader& tmd = wad.GetTMD();
    g_core_config.region = tmd.GetRegion();
    system.SetIsWii(true);
    CBoot::SetRunningGame(tmd, DISC_PLATFORM_WII_WAD);

    return true;
  }

  bool operator()(const BootParameters::NANDTitle& nand_title) const
  {
    // The kernel is too large for the stack
    IOS::HLE::Kernel* const ios = new IOS::HLE::Kernel;
    const IOS::ES::TMDReader tmd = ios->GetESCore().FindInstalledTMD(nand_title.id);
    delete ios;
    if (!tmd.IsValid() || !IOS::ES::IsChannel(nand_title.id))
    {
      PanicAlert("This title cannot be booted.");
      return false;
    }

    g_core_config.region = tmd.GetRegion();
    system.SetIsWii(true);
    CBoot::SetRunningGame(tmd, DISC_PLATFORM_WII_WAD);

    return true;
  }

  bool operator()(const BootParameters::IPL& ipl) const
  {
    g_core_config.region = ipl.region;
    system.SetIsWii(false);
    host_title_changed();

    return true;
  }

  bool operator()(const BootParameters::DFF& dff) const
  {
    fdf_status_t status;
    fifo_data_file_t* const dff_file = fdf_load_header(dff.dff_path, &status);
    if (!dff_file)
    {
      fifop_alert_load_error(&status, 0, 0);
      return false;
    }

    // Force settings to match those used when the DFF was created. This only works because it is
    // read here, before HW::Init(), and again in full to play.
    config_set_bool(CONFIG_LAYER_CURRENT_RUN, &MAIN_RAM_OVERRIDE_ENABLE, true);
    config_set_uint(CONFIG_LAYER_CURRENT_RUN, &MAIN_MEM1_SIZE, dff_file->mem1_size);
    config_set_uint(CONFIG_LAYER_CURRENT_RUN, &MAIN_MEM2_SIZE, dff_file->mem2_size);

    g_core_config.region = DISC_REGION_NTSC_U;
    system.SetIsWii(fdf_is_wii(dff_file));

    if (!std::strcmp(dff_file->game_id, CORE_NO_GAME_ID))
    {
      host_title_changed();
    }
    else
    {
      core_game_set(dff_file->game_id, "", 0, 0, 0);
    }

    fdf_free(dff_file);
    return true;
  }

private:
  Core::System& system;
};

static bool SetPathsAndGameMetadata(Core::System& system, const BootParameters& boot)
{
  system.SetIsMIOS(false);
  g_core_config.disc_booted_from_game_list = false;
  if (!std::visit(SetGameMetadata(system), boot.parameters))
    return false;

  if (g_core_config.region == DISC_REGION_UNKNOWN)
    g_core_config.region = static_cast<disc_region_t>(config_get_int(&MAIN_FALLBACK_REGION));

  if (system.IsTriforce())
    g_core_config.region = DISC_REGION_DEV;

  std::free(g_core_config.boot_rom_path);
  g_core_config.boot_rom_path = main_boot_rom_path(
      main_region_directory(disc_region_to_gamecube(g_core_config.region), false));
  return true;
}

// Boot the ISO or file
bool BootCore(Core::System& system, BootParameters* boot)
{
  if (!boot)
    return false;

  if (!SetPathsAndGameMetadata(system, *boot))
  {
    delete boot;
    return false;
  }

  // Override out-of-region languages/countries to prevent games from crashing or behaving oddly
  if (!config_get_bool(&MAIN_OVERRIDE_REGION_SETTINGS))
  {
    config_set_int(CONFIG_LAYER_CURRENT_RUN, &MAIN_GC_LANGUAGE,
                   disc_language_to_gamecube(core_config_language(false, g_core_config.region)));

    if (system.IsWii())
    {
      const u32 wii_language = static_cast<u32>(core_config_language(true, g_core_config.region));
      if (wii_language != config_get_uint(&SYSCONF_LANGUAGE))
        config_set_uint(CONFIG_LAYER_CURRENT_RUN, &SYSCONF_LANGUAGE, wii_language);

      const u8 country_code = static_cast<u8>(config_get_uint(&SYSCONF_COUNTRY));
      if (g_core_config.region != disc_region_of_sysconf_country(country_code))
      {
        switch (g_core_config.region)
        {
        case DISC_REGION_NTSC_J:
          config_set_uint(CONFIG_LAYER_CURRENT_RUN, &SYSCONF_COUNTRY, 0x01);  // Japan
          break;
        case DISC_REGION_NTSC_U:
          config_set_uint(CONFIG_LAYER_CURRENT_RUN, &SYSCONF_COUNTRY,
                          0x31);  // United States
          break;
        case DISC_REGION_PAL:
          config_set_uint(CONFIG_LAYER_CURRENT_RUN, &SYSCONF_COUNTRY, 0x6c);  // Switzerland
          break;
        case DISC_REGION_NTSC_K:
          config_set_uint(CONFIG_LAYER_CURRENT_RUN, &SYSCONF_COUNTRY, 0x88);  // South Korea
          break;
        default:
          break;
        }
      }
    }
  }

  // Some NTSC Wii games such as Doc Louis's Punch-Out!! and
  // 1942 (Virtual Console) crash if the PAL60 option is enabled
  if (system.IsWii() && disc_region_is_ntsc(g_core_config.region) &&
      config_get_bool(&SYSCONF_PAL60))
    config_set_bool(CONFIG_LAYER_CURRENT_RUN, &SYSCONF_PAL60, false);

  if (system.IsTriforce())
  {
    // Attach Triforce Baseboard hardware if not overridden in any layer.
    // Users may set these in their GameConfig if they want them not automatically attached.
    if (config_key_layer(&MAIN_EXI_DEVICE[EXI_SLOT_SP1].at) == CONFIG_LAYER_BASE)
    {
      config_set_int(CONFIG_LAYER_CURRENT_RUN, &MAIN_EXI_DEVICE[EXI_SLOT_SP1],
                     EXI_DEVICE_BASEBOARD);
    }
    if (config_key_layer(&MAIN_SI_DEVICE[0].at) == CONFIG_LAYER_BASE)
    {
      config_set_int(CONFIG_LAYER_CURRENT_RUN, &MAIN_SI_DEVICE[0], SIDEVICE_AM_BASEBOARD);
    }

    // Mario Kart Arcade GP has widescreen heuristic issues.
    // All Triforce games are 4:3 so we'll just disable the heuristic for now.
    if (config_key_layer(&GFX_SUGGESTED_ASPECT_RATIO.at) == CONFIG_LAYER_BASE)
    {
      config_set_int(CONFIG_LAYER_CURRENT_RUN, &GFX_SUGGESTED_ASPECT_RATIO,
                     ASPECT_MODE_FORCE_STANDARD);
    }
  }

  system.Initialize();

  fifo_update_deterministic_gpu_thread(&system.GetFifo());

  sysconf_give_to_guest();

  if (system.IsWii())
  {
    Core::InitializeWiiRoot();

    // Ensure any new settings are written to the SYSCONF
    Core::BackupWiiSettings();
    sysconf_save_settings(CONFIG_LAYER_META);
  }


  // For Libretro we check for the IPL file here, the disc region is known by now
  // so we can easily get the correct path to check.
  if (!system.IsWii() && !config_get_bool(&MAIN_SKIP_IPL))
  {
    std::string ipl_path;
    switch (g_core_config.region)
    {
    case DISC_REGION_NTSC_J:
      ipl_path = JAP_DIR DIR_SEP GC_IPL;
      break;
    case DISC_REGION_NTSC_U:
      ipl_path = USA_DIR DIR_SEP GC_IPL;
      break;
    case DISC_REGION_PAL:
      ipl_path = EUR_DIR DIR_SEP GC_IPL;
      break;
    case DISC_REGION_DEV:
      ipl_path = DEV_DIR DIR_SEP GC_IPL;
      break;
    default:
      break;
    }

    bool skip_ipl = ipl_path.empty();
    if (!skip_ipl)
    {
      // Check for "<system_dir>/parallel-gx1/Sys/GC/<region>/IPL.bin"
      // and "<save_dir>/User/GC/<region>/IPL.bin" respectively
      skip_ipl = !(
          common_file_exists(
              (std::string(common_file_sys_directory()) + GC_SYS_DIR DIR_SEP + ipl_path).c_str()) ||
          common_file_exists(
              (std::string(common_file_user_path(D_GCUSER_IDX)) + ipl_path).c_str()));
    }

    // If the file is missing or if the returned region is unknown we set MAIN_SKIP_IPL
    // to true before the Core::Init() call below or it will just hang forever.
    // It also allows the user to just leave the "Skip BIOS" core options disabled, no matter
    // if they have the IPL for the current game region.
    if (skip_ipl)
    {
      WARN_LOG(BOOT, "Skipping IPL: %s.", ipl_path.empty() ? "region unknown" : "file not found");
      config_set_bool(CONFIG_LAYER_CURRENT_RUN, &MAIN_SKIP_IPL, true);
    }
  }

  const bool load_ipl = !system.IsWii() && !config_get_bool(&MAIN_SKIP_IPL) &&
                        std::holds_alternative<BootParameters::Disc>(boot->parameters);
  if (load_ipl)
  {
    BootParameters* const ipl_boot = new BootParameters(
        BootParameters::IPL{g_core_config.region,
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
  sysconf_take_from_guest();

  common_config_clear_current_run_layer();
  common_config_remove_layer(CONFIG_LAYER_MOVIE);
  common_config_remove_layer(CONFIG_LAYER_GLOBAL_GAME);
  common_config_remove_layer(CONFIG_LAYER_LOCAL_GAME);
  core_game_reset();
}

}  // namespace BootManager
