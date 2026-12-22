// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/ConfigManager.h"
#include "Core/ConfigManagerC.h"

#include <compat/strl.h>
#include <retro_miscellaneous.h>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <variant>

#include <Core/Core.h>


#include "Common/CommonPaths.h"
#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/IniData.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/StringUtil.h"

#include "Core/Boot/Boot.h"
#include "Core/Config/DefaultLocale.h"
#include "Core/Config/MainSettings.h"
#include "Core/Config/SYSCONFSettings.h"
#include "Core/ConfigLoaders/GameConfigLoader.h"
#include "Core/Core.h"
#include "Core/FifoPlayer/FifoDataFile.h"
#include "Core/FifoPlayer/FifoPlayer.h"
#include "Core/HLE/HLE.h"
#include "Core/HW/DVD/DVDInterface.h"
#include "Core/HW/EXI/EXI_Device.h"
#include "Core/HW/GCKeyboard.h"
#include "Core/HW/GCPad.h"
#include "Core/HW/SI/SI.h"
#include "Core/HW/SI/SI_Device.h"
#include "Core/HW/Wiimote.h"
#include "Core/Host.h"
#include "Core/IOS/ES/ES.h"
#include "Core/IOS/ES/Formats.h"
#include "Core/PatchEngine.h"
#include "Core/PowerPC/PPCSymbolDB.h"
#include "Core/System.h"
#include "Core/WC24PatchEngine.h"

#include "VideoCommon/HiresTextures.h"

#include "DiscIO/Enums.h"
#include "DiscIO/Volume.h"
#include "DiscIO/VolumeWad.h"

SConfig* SConfig::m_Instance;

SConfig::SConfig()
{
  LoadDefaults();
  // Make sure we have log manager
  LoadSettings();
}

void SConfig::Init()
{
  m_Instance = new SConfig;
}

void SConfig::Shutdown()
{
  delete m_Instance;
  m_Instance = nullptr;
}

SConfig::~SConfig()
{
  SaveSettings();
  delete static_cast<Metadata*>(retro_atomic_exchange_ptr(&m_metadata, nullptr));
  quiesce_deinit(&m_metadata_quiesce);
}

void SConfig::SaveSettings()
{
  NOTICE_LOG(BOOT, "Saving settings to %s", common_file_user_path(F_DOLPHINCONFIG_IDX));
  Config::Save();
}

void SConfig::LoadSettings()
{
  INFO_LOG(BOOT, "Loading Settings from %s", common_file_user_path(F_DOLPHINCONFIG_IDX));
  Config::Load();
}

void SConfig::FreeMetadata(quiesce_node_t* node)
{
  delete reinterpret_cast<Metadata*>(node);
}

SConfig::Metadata SConfig::ReadMetadata() const
{
  quiesce_enter(&m_metadata_quiesce);
  const auto* metadata = static_cast<const Metadata*>(retro_atomic_load_acquire_ptr(&m_metadata));
  Metadata copy = metadata ? *metadata : Metadata{};
  quiesce_exit(&m_metadata_quiesce);
  return copy;
}

template <typename Edit>
void SConfig::EditMetadata(Edit&& edit)
{
  auto* next = new Metadata(ReadMetadata());
  next->node = {};
  edit(*next);
  if (void* old = retro_atomic_exchange_ptr(&m_metadata, next))
    quiesce_retire(&m_metadata_quiesce, &static_cast<Metadata*>(old)->node, FreeMetadata);
}

const std::string SConfig::GetGameID() const
{
  return ReadMetadata().game_id;
}

const std::string SConfig::GetGameTDBID() const
{
  return ReadMetadata().gametdb_id;
}

const std::string SConfig::GetGameIDForTextures() const
{
  return GetGameIDsForTextures().front();
}

const std::vector<std::string> SConfig::GetGameIDsForTextures() const
{
  const Metadata metadata = ReadMetadata();

  if (metadata.game_id_elf_dol.empty())
    return {metadata.game_id};

  char text[PATH_MAX_LENGTH];
  snprintf(text, sizeof(text), "%s-%s", metadata.game_id_elf_dol.c_str(), metadata.game_id.c_str());
  return {text, metadata.game_id};
}

u64 SConfig::GetTitleID() const
{
  return ReadMetadata().title_id;
}

u16 SConfig::GetRevision() const
{
  return ReadMetadata().revision;
}

u32 SConfig::GetSimulatedMemorySize() const
{
  return ReadMetadata().simulated_memory_size;
}

void SConfig::ResetRunningGameMetadata()
{
  SetRunningGameMetadata("00000000", "", 0, 0, DiscIO::Region::Unknown, 0);
  SetElfDolID("");
}

void SConfig::SetRunningGameMetadata(const DiscIO::Volume& volume,
                                     const DiscIO::Partition& partition)
{
  if (partition == volume.GetGamePartition())
  {
    u64 title_id;
    u16 revision;
    if (!volume.GetTitleID(&title_id))
      title_id = 0;
    if (!volume.GetRevision(DiscIO::PARTITION_NONE, &revision))
      revision = 0;
    SetRunningGameMetadata(volume.GetGameID(), volume.GetGameTDBID(), title_id, revision,
                           volume.GetRegion(), volume.GetSimulatedMemorySize());
  }
  else
  {
    u64 title_id;
    u16 revision;
    if (!volume.GetTitleID(partition, &title_id))
      title_id = 0;
    if (!volume.GetRevision(partition, &revision))
      revision = 0;
    SetRunningGameMetadata(volume.GetGameID(partition), volume.GetGameTDBID(partition), title_id,
                           revision, volume.GetRegion(), volume.GetSimulatedMemorySize());
  }
}

void SConfig::SetRunningGameMetadata(const IOS::ES::TMDReader& tmd, DiscIO::Platform platform)
{
  const u64 tmd_title_id = tmd.GetTitleId();

  // If we're launching a disc game, we want to read the revision from
  // the disc header instead of the TMD. They can differ.
  // (IOS HLE ES calls us with a TMDReader rather than a volume when launching
  // a disc game, because ES has no reason to be accessing the disc directly.)
  if (platform == DiscIO::Platform::WiiWAD ||
      !dvdi_update_running_game_metadata(&Core::System::GetInstance().GetDVDInterface(),
                                         &tmd_title_id))
  {
    // If not launching a disc game, just read everything from the TMD.
    SetRunningGameMetadata(tmd.GetGameID(), tmd.GetGameTDBID(), tmd_title_id, tmd.GetTitleVersion(),
                           tmd.GetRegion(), 0);
  }
}

void SConfig::SetRunningGameMetadata(const std::string& game_id)
{
  SetRunningGameMetadata(game_id, "", 0, 0, DiscIO::Region::Unknown, 0);
}

void SConfig::SetRunningGameMetadata(const std::string& game_id, const std::string& gametdb_id,
                                     u64 title_id, u16 revision, DiscIO::Region region,
                                     u32 simulated_memory_size)
{
  const Metadata current = ReadMetadata();
  const bool was_changed = current.game_id != game_id || current.gametdb_id != gametdb_id ||
                           current.title_id != title_id || current.revision != revision ||
                           current.simulated_memory_size != simulated_memory_size;

  if (game_id.length() == 6)
  {
    m_debugger_game_id = game_id;
  }
  else if (title_id != 0)
  {
    char text[64];
    snprintf(text, sizeof(text), "%08X_%08X", static_cast<u32>(title_id >> 32),
             static_cast<u32>(title_id));
    m_debugger_game_id = text;
  }
  else
  {
    m_debugger_game_id.clear();
  }

  EditMetadata([&](Metadata& metadata) {
    metadata.game_id = game_id;
    metadata.gametdb_id = gametdb_id;
    metadata.title_id = title_id;
    metadata.revision = revision;
    metadata.simulated_memory_size = simulated_memory_size;
  });

  if (!was_changed || game_id == "00000000")
    return;

  NOTICE_LOG(CORE, "Active title: %s", game_id.c_str());
  host_title_changed();

  Config::AddLayer(ConfigLoaders::GenerateGlobalGameConfigLoader(game_id, revision));
  Config::AddLayer(ConfigLoaders::GenerateLocalGameConfigLoader(game_id, revision));
}

void SConfig::SetElfDolID(const std::string& game_id)
{
  EditMetadata([&game_id](Metadata& metadata) { metadata.game_id_elf_dol = game_id; });
}

void SConfig::OnESTitleChanged()
{
  auto& system = Core::System::GetInstance();
  pad_load_config();
  keyboard_load_config();
  if (system.IsWii() && !Config::Get(Config::MAIN_BLUETOOTH_PASSTHROUGH_ENABLED))
  {
    Wiimote::LoadConfig();
  }

  ReloadTextures(system);
}

void SConfig::OnTitleDirectlyBooted()
{
  auto& system = Core::System::GetInstance();
  if (!Core::IsRunningOrStarting(system))
    return;

  auto& ppc_symbol_db = system.GetPPCSymbolDB();

  ppc_symbols_load_map_on_boot(&ppc_symbol_db);
  HLE::Reload(system);

  PatchEngine::Reload(system);
  WC24PatchEngine::Reload();

  // Note: Wii is handled by ES title change
  if (!system.IsWii())
  {
    ReloadTextures(system);
  }
}

void SConfig::ReloadTextures(Core::System& system)
{
  pad_generate_dynamic_input_textures();
  keyboard_generate_dynamic_input_textures();
  if (system.IsWii() && !Config::Get(Config::MAIN_BLUETOOTH_PASSTHROUGH_ENABLED))
  {
    Wiimote::GenerateDynamicInputTextures();
  }

  HiresTexture::Update();
}

void SConfig::LoadDefaults()
{
  bBootToPause = false;

  auto& system = Core::System::GetInstance();
  system.SetIsWii(false);
  system.SetIsTriforce(false);

  ResetRunningGameMetadata();
}

// Static method to make a simple game ID for elf/dol files
std::string SConfig::MakeGameID(std::string_view file_name)
{
  size_t lastdot = file_name.find_last_of(".");
  if (lastdot == std::string::npos)
    return "ID-" + std::string(file_name);
  return "ID-" + std::string(file_name.substr(0, lastdot));
}

struct SetGameMetadata
{
  SetGameMetadata(SConfig* config_, Core::System& system_, DiscIO::Region* region_)
      : config(config_), system(system_), region(region_)
  {
  }
  bool operator()(const BootParameters::Disc& disc) const
  {
    *region = disc.volume->GetRegion();
    system.SetIsWii(disc.volume->GetVolumeType() == DiscIO::Platform::WiiDisc);
    system.SetIsTriforce(disc.volume->GetVolumeType() == DiscIO::Platform::Triforce);
    config->m_disc_booted_from_game_list = true;
    config->SetRunningGameMetadata(*disc.volume, disc.volume->GetGamePartition());
    return true;
  }

  bool operator()(const BootParameters::Executable& executable) const
  {
    if (!executable.reader->IsValid())
      return false;

    *region = DiscIO::Region::Unknown;
    system.SetIsWii(executable.reader->IsWii());

    // Strip the .elf/.dol file extension and directories before the name
    {
      size_t dir_end = 0;
      size_t name_end = 0;
      const char* const path = executable.path;
      if (common_path_split(path, strlen(path), &dir_end, &name_end))
        config->m_debugger_game_id.assign(path + dir_end, name_end - dir_end);
    }

    // Set DOL/ELF game ID appropriately
    std::string executable_path = executable.path;
    constexpr char BACKSLASH = '\\';
    constexpr char FORWARDSLASH = '/';
    std::ranges::replace(executable_path, BACKSLASH, FORWARDSLASH);
    size_t file_name_start = 0;
    common_path_split(executable_path.c_str(), executable_path.size(), &file_name_start, nullptr);
    const std::string made_game_id =
        SConfig::MakeGameID(std::string_view(executable_path).substr(file_name_start));
    config->SetRunningGameMetadata(made_game_id);
    config->SetElfDolID(made_game_id);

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
    *region = tmd.GetRegion();
    system.SetIsWii(true);
    config->SetRunningGameMetadata(tmd, DiscIO::Platform::WiiWAD);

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

    *region = tmd.GetRegion();
    system.SetIsWii(true);
    config->SetRunningGameMetadata(tmd, DiscIO::Platform::WiiWAD);

    return true;
  }

  bool operator()(const BootParameters::IPL& ipl) const
  {
    *region = ipl.region;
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
    Config::SetCurrent(Config::MAIN_RAM_OVERRIDE_ENABLE, true);
    Config::SetCurrent(Config::MAIN_MEM1_SIZE, dff_file->mem1_size);
    Config::SetCurrent(Config::MAIN_MEM2_SIZE, dff_file->mem2_size);

    *region = DiscIO::Region::NTSC_U;
    system.SetIsWii(fdf_is_wii(dff_file));

    if (DEFAULT_GAME_ID == dff_file->game_id)
    {
      host_title_changed();
    }
    else
    {
      config->SetRunningGameMetadata(std::string(dff_file->game_id));
    }

    fdf_free(dff_file);
    return true;
  }

private:
  SConfig* config;
  Core::System& system;
  DiscIO::Region* region;
};

bool SConfig::SetPathsAndGameMetadata(Core::System& system, const BootParameters& boot)
{
  system.SetIsMIOS(false);
  m_disc_booted_from_game_list = false;
  if (!std::visit(SetGameMetadata(this, system, &m_region), boot.parameters))
    return false;

  if (m_region == DiscIO::Region::Unknown)
    m_region = Config::Get(Config::MAIN_FALLBACK_REGION);

  if (system.IsTriforce())
    m_region = DiscIO::Region::DEV;

  // Set up paths
  const std::string region_dir = Config::GetDirectoryForRegion(Config::ToGameCubeRegion(m_region));
  m_strSRAM = common_file_user_path(F_GCSRAM_IDX);
  m_strBootROM = Config::GetBootROMPath(region_dir);

  return true;
}

DiscIO::Language SConfig::GetCurrentLanguage(bool wii) const
{
  DiscIO::Language language;
  if (wii)
    language = static_cast<DiscIO::Language>(Config::Get(Config::SYSCONF_LANGUAGE));
  else
    language = DiscIO::FromGameCubeLanguage(Config::Get(Config::MAIN_GC_LANGUAGE));

  // Get rid of invalid values (probably doesn't matter, but might as well do it)
  if (language > DiscIO::Language::Unknown || language < DiscIO::Language::Japanese)
    language = DiscIO::Language::Unknown;
  return language;
}

DiscIO::Language SConfig::GetLanguageAdjustedForRegion(bool wii, DiscIO::Region region) const
{
  const DiscIO::Language language = GetCurrentLanguage(wii);

  if (!wii && region == DiscIO::Region::NTSC_K)
    region = DiscIO::Region::NTSC_J;  // NTSC-K only exists on Wii, so use a fallback

  if (!wii && region == DiscIO::Region::NTSC_J && language == DiscIO::Language::English)
    return DiscIO::Language::Japanese;  // English and Japanese both use the value 0 in GC SRAM

  if (!Config::Get(Config::MAIN_OVERRIDE_REGION_SETTINGS))
  {
    if (region == DiscIO::Region::NTSC_J)
      return DiscIO::Language::Japanese;

    if (region == DiscIO::Region::NTSC_U && language != DiscIO::Language::English &&
        (!wii || (language != DiscIO::Language::French && language != DiscIO::Language::Spanish)))
    {
      return DiscIO::Language::English;
    }

    if (region == DiscIO::Region::PAL &&
        (language < DiscIO::Language::English || language > DiscIO::Language::Dutch))
    {
      return DiscIO::Language::English;
    }

    if (region == DiscIO::Region::NTSC_K)
      return DiscIO::Language::Korean;
  }

  return language;
}

void SConfig::LoadDefaultGameIni(ini_data* ini) const
{
  for (const std::string& filename : ConfigLoaders::GetGameIniFilenames(GetGameID(), GetRevision()))
  {
    const std::string path =
        std::string(common_file_sys_directory()) + GAMESETTINGS_DIR DIR_SEP + filename;
    ini_data_load(ini, path.c_str(), true);
  }
}

void SConfig::LoadLocalGameIni(ini_data* ini) const
{
  for (const std::string& filename : ConfigLoaders::GetGameIniFilenames(GetGameID(), GetRevision()))
  {
    const std::string path = std::string(common_file_user_path(D_GAMESETTINGS_IDX)) + filename;
    ini_data_load(ini, path.c_str(), true);
  }
}

void SConfig::LoadGameIni(ini_data* ini) const
{
  LoadDefaultGameIni(ini);
  LoadLocalGameIni(ini);
}

void core_config_game_id(char* out, size_t size)
{
  strlcpy(out, SConfig::GetInstance().GetGameID().c_str(), size);
}

void core_config_load_game_ini(ini_data* ini)
{
  SConfig::GetInstance().LoadGameIni(ini);
}

unsigned core_config_texture_game_ids(char* first, char* second, size_t size)
{
  const std::vector<std::string> ids = SConfig::GetInstance().GetGameIDsForTextures();
  strlcpy(first, ids[0].c_str(), size);
  if (ids.size() < 2)
    return 1;
  strlcpy(second, ids[1].c_str(), size);
  return 2;
}
