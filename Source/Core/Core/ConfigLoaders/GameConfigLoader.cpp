// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/ConfigLoaders/GameConfigLoader.h"
#include <retro_miscellaneous.h>

#include <map>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <cstdio>
#include <cstring>

#include "Common/CommonPaths.h"
#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/IniData.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/StringUtil.h"

#include "Core/Config/MainSettings.h"
#include "Core/Config/SYSCONFSettings.h"
#include "Core/Config/WiimoteSettings.h"
#include "Core/ConfigLoaders/IsSettingSaveable.h"

namespace ConfigLoaders
{
// Returns all possible filenames in ascending order of priority
std::vector<std::string> GetGameIniFilenames(std::string_view id, u16 revision)
{
  std::vector<std::string> filenames;
  char filename[PATH_MAX_LENGTH];

  if (id.empty())
    return filenames;

  // Using the first letter or the 3 letters of the ID only makes sense
  // if the ID is an actual game ID (which has 6 characters).
  if (id.length() == 6)
  {
    // INIs that match the system code (unique for each Virtual Console system)
    snprintf(filename, sizeof(filename), "%.1s.ini", id.data());
    filenames.push_back(filename);

    // INIs that match all regions
    snprintf(filename, sizeof(filename), "%.3s.ini", id.data());
    filenames.push_back(filename);
  }

  // Regular INIs
  snprintf(filename, sizeof(filename), "%.*s.ini", static_cast<int>(id.size()), id.data());
  filenames.push_back(filename);

  // INIs with specific revisions
  snprintf(filename, sizeof(filename), "%.*sr%u.ini", static_cast<int>(id.size()), id.data(),
           (unsigned)revision);
  filenames.push_back(filename);

  return filenames;
}

struct SectionKey
{
  std::string section;
  std::string key;
  friend auto operator<=>(const SectionKey&, const SectionKey&) = default;
};

struct SystemSection
{
  Config::System system;
  std::string section;
};

using Location = Config::Location;
using INIToLocationMap = std::map<SectionKey, Location>;
using INIToSectionMap = std::map<std::string, SystemSection>;

// This is a mapping from the legacy section-key pairs to Locations.
// New settings do not need to be added to this mapping.
// See also: MapINIToRealLocation and GetINILocationFromConfig.
static const INIToLocationMap& GetINIToLocationMap()
{
  static const INIToLocationMap ini_to_location = {
      {{"Core", "ProgressiveScan"}, {Config::SYSCONF_PROGRESSIVE_SCAN.GetLocation()}},
      {{"Core", "PAL60"}, {Config::SYSCONF_PAL60.GetLocation()}},
      {{"Wii", "Widescreen"}, {Config::SYSCONF_WIDESCREEN.GetLocation()}},
      {{"Wii", "Language"}, {Config::SYSCONF_LANGUAGE.GetLocation()}},
      {{"Core", "HLE_BS2"}, {Config::MAIN_SKIP_IPL.GetLocation()}},
      {{"Core", "GameCubeLanguage"}, {Config::MAIN_GC_LANGUAGE.GetLocation()}},
      {{"Controls", "PadType0"}, {Config::GetInfoForSIDevice(0).GetLocation()}},
      {{"Controls", "PadType1"}, {Config::GetInfoForSIDevice(1).GetLocation()}},
      {{"Controls", "PadType2"}, {Config::GetInfoForSIDevice(2).GetLocation()}},
      {{"Controls", "PadType3"}, {Config::GetInfoForSIDevice(3).GetLocation()}},
      {{"Controls", "WiimoteSource0"}, {Config::WIIMOTE_1_SOURCE.GetLocation()}},
      {{"Controls", "WiimoteSource1"}, {Config::WIIMOTE_2_SOURCE.GetLocation()}},
      {{"Controls", "WiimoteSource2"}, {Config::WIIMOTE_3_SOURCE.GetLocation()}},
      {{"Controls", "WiimoteSource3"}, {Config::WIIMOTE_4_SOURCE.GetLocation()}},
      {{"Controls", "WiimoteSourceBB"}, {Config::WIIMOTE_BB_SOURCE.GetLocation()}},
  };
  return ini_to_location;
}

// This is a mapping from the legacy section names to system + section.
// New settings do not need to be added to this mapping.
// See also: MapINIToRealLocation and GetINILocationFromConfig.
static const INIToSectionMap& GetINIToSectionMap()
{
  static const INIToSectionMap ini_to_section = {
      {"Core", {Config::System::Main, "Core"}},
      {"DSP", {Config::System::Main, "DSP"}},
      {"Display", {Config::System::Main, "Display"}},
      {"Video_Hardware", {Config::System::GFX, "Hardware"}},
      {"Video_Settings", {Config::System::GFX, "Settings"}},
      {"Video_Enhancements", {Config::System::GFX, "Enhancements"}},
      {"Video_Stereoscopy", {Config::System::GFX, "Stereoscopy"}},
      {"Video_Hacks", {Config::System::GFX, "Hacks"}},
      {"Video", {Config::System::GFX, "GameSpecific"}},
      {"Controls", {Config::System::GameSettingsOnly, "Controls"}},
  };
  return ini_to_section;
}

// Converts from a legacy GameINI section-key tuple to a Location, which may point into key and
// section_buffer, a buffer of SECTION_BUFFER_SIZE.
// Also supports the following format:
// [System.Section]
// Key = Value
static constexpr size_t SECTION_BUFFER_SIZE = 64;
static Location MapINIToRealLocation(const std::string& section, const std::string& key,
                                     char* section_buffer)
{
  static const INIToLocationMap& ini_to_location = GetINIToLocationMap();
  const auto it = ini_to_location.find({section, key});
  if (it != ini_to_location.end())
    return it->second;

  static const INIToSectionMap& ini_to_section = GetINIToSectionMap();
  const auto it2 = ini_to_section.find(section);
  if (it2 != ini_to_section.end())
    return {it2->second.system, it2->second.section.c_str(), key.c_str()};

  // Attempt to load it as a configuration option
  // It will be in the format of '<System>.<Section>'
  const size_t dot = section.find('.');
  const bool fail = dot == std::string::npos || dot + 1 >= section.size();
  const std::string system_str = section.substr(0, dot);
  size_t section_length = 0;
  if (!fail)
  {
    const size_t end = section.find('.', dot + 1);
    section_length = (end == std::string::npos ? section.size() : end) - dot - 1;
  }

  Config::System system;
  if (!fail && section_length < SECTION_BUFFER_SIZE &&
      Config::GetSystemFromName(system_str.c_str(), &system))
  {
    std::memcpy(section_buffer, section.c_str() + dot + 1, section_length);
    section_buffer[section_length] = '\0';
    return {system, section_buffer, key.c_str()};
  }

  WARN_LOG(CORE, "Unknown game INI option in section %s: %s", section.c_str(), key.c_str());
  return {Config::System::Main, "", ""};
}

static SectionKey GetINILocationFromConfig(const Location& location)
{
  for (auto& [ini_location, config_location] : GetINIToLocationMap())
  {
    if (config_location == location)
      return ini_location;
  }

  for (auto& [section_name, sys_sec] : GetINIToSectionMap())
  {
    if (sys_sec.system == location.system && sys_sec.section == location.section)
      return {section_name, location.key};
  }

  return {std::string(Config::GetSystemName(location.system)) + "." + location.section,
          location.key};
}

// INI Game layer configuration loader
class INIGameConfigLayerLoader final : public Config::ConfigLayerLoader
{
public:
  INIGameConfigLayerLoader(std::string id, u16 revision, bool global)
      : ConfigLayerLoader(global ? Config::LayerType::GlobalGame : Config::LayerType::LocalGame),
        m_id(std::move(id)), m_revision(revision)
  {
  }

  void Load(Config::Layer* layer) override
  {
    ini_data ini;
    ini_data_init(&ini);
    if (layer->GetLayer() == Config::LayerType::GlobalGame)
    {
      for (const std::string& filename : GetGameIniFilenames(m_id, m_revision))
      {
        const std::string path =
            std::string(common_file_sys_directory()) + GAMESETTINGS_DIR DIR_SEP + filename;
        ini_data_load(&ini, path.c_str(), true);
      }
    }
    else
    {
      for (const std::string& filename : GetGameIniFilenames(m_id, m_revision))
      {
        const std::string path = std::string(common_file_user_path(D_GAMESETTINGS_IDX)) + filename;
        ini_data_load(&ini, path.c_str(), true);
      }
    }

    for (size_t i = 0; i < ini.num_sections; i++)
      LoadFromSystemSection(layer, *ini.sections[i]);
    ini_data_free(&ini);

    LoadControllerConfig(layer);
  }

  void Save(Config::Layer* layer) override;

private:
  void LoadControllerConfig(Config::Layer* layer) const
  {
    // Game INIs can have controller profiles embedded in to them
    static const char nums[4] = {'1', '2', '3', '4'};

    if (m_id == "00000000")
      return;

    static const struct
    {
      const char* type;
      const char* profile_dir;
      Config::System system;
    } profile_info[] = {
        {"Pad", "GCPad", Config::System::GCPad},
        {"GBA", "GBA", Config::System::GCPad},
        {"Wiimote", "Wiimote", Config::System::WiiPad},
    };

    for (const auto& use_data : profile_info)
    {
      std::string type = use_data.type;
      std::string path = std::string("Profiles/") + use_data.profile_dir + "/";

      for (const char num : nums)
      {
        std::string profile;
        const std::string profile_key = type + "Profile" + num;
        if (layer->Get<std::string>(
                Config::Location{use_data.system, "Controls", profile_key.c_str()}, &profile))
        {
          std::string ini_path =
              std::string(common_file_user_path(D_CONFIG_IDX)) + path + profile + ".ini";
          if (!common_file_exists(ini_path.c_str()))
          {
            // TODO: PanicAlert shouldn't be used for this.
            PanicAlert("Selected controller profile does not exist");
            continue;
          }

          ini_data profile_ini;
          ini_data_init(&profile_ini);
          ini_data_load(&profile_ini, ini_path.c_str(), false);

          const ini_section* const profile_section =
              ini_data_section_named(&profile_ini, "Profile");
          // the profile directory, then the number
          char section_name[16];
          snprintf(section_name, sizeof(section_name), "%s%c", use_data.profile_dir, num);
          for (size_t i = 0; profile_section && i < profile_section->num_keys; i++)
          {
            const Config::Location location{use_data.system, section_name,
                                            profile_section->keys[i].name};
            layer->Set(location, profile_section->keys[i].value);
          }
          ini_data_free(&profile_ini);
        }
      }
    }
  }

  void LoadFromSystemSection(Config::Layer* layer, const ini_section& section) const
  {
    const std::string section_name = section.name;

    for (size_t i = 0; i < section.num_keys; i++)
    {
      const std::string key = section.keys[i].name;
      const std::string value = section.keys[i].value;
      char section_buffer[SECTION_BUFFER_SIZE];
      const auto location = MapINIToRealLocation(section_name, key, section_buffer);

      if (!*location.section && !*location.key)
        continue;

      if (location.system == Config::System::Session)
        continue;

      layer->Set(location, value);
    }
  }

  const std::string m_id;
  const u16 m_revision;
};

void INIGameConfigLayerLoader::Save(Config::Layer* layer)
{
  if (layer->GetLayer() != Config::LayerType::LocalGame)
    return;

  ini_data ini;
  ini_data_init(&ini);
  for (const std::string& file_name : GetGameIniFilenames(m_id, m_revision))
  {
    const std::string path = std::string(common_file_user_path(D_GAMESETTINGS_IDX)) + file_name;
    ini_data_load(&ini, path.c_str(), true);
  }

  u32 entry_count;
  const Config::LayerEntry* const entries = layer->GetEntries(&entry_count);
  for (u32 entry_index = 0; entry_index < entry_count; entry_index++)
  {
    const Config::LayerEntry& entry = entries[entry_index];
    const Config::Location location{static_cast<Config::System>(entry.system), entry.section,
                                    entry.key};
    const char* const value = entry.value;
    if (!IsSettingSaveable(location) || location.system == Config::System::Session)
      continue;

    const auto ini_location = GetINILocationFromConfig(location);
    if (ini_location.section.empty() && ini_location.key.empty())
      continue;

    if (value)
    {
      ini_section* const section = ini_data_section_make_named(&ini, ini_location.section.c_str());
      if (section)
        ini_section_set_text(section, ini_location.key.c_str(), value);
    }
    else
    {
      ini_section* const section = ini_data_section_named(&ini, ini_location.section.c_str());
      if (section)
        ini_section_delete(section, ini_location.key.data(), ini_location.key.size());
    }
  }

  // Try to save to the revision specific INI first, if it exists.
  char gameini[PATH_MAX_LENGTH];
  snprintf(gameini, sizeof(gameini), "%s%sr%u.ini", common_file_user_path(D_GAMESETTINGS_IDX),
           m_id.c_str(), (unsigned)m_revision);
  if (common_file_exists(gameini))
  {
    ini_data_save(&ini, gameini);
    ini_data_free(&ini);
    return;
  }

  // Otherwise, save to the game INI. We don't try any INI broader than that because it will
  // likely cause issues with cheat codes and game patches.
  snprintf(gameini, sizeof(gameini), "%s%s.ini", common_file_user_path(D_GAMESETTINGS_IDX),
           m_id.c_str());
  ini_data_save(&ini, gameini);
  ini_data_free(&ini);
}

// Loader generation
Config::ConfigLayerLoader* GenerateGlobalGameConfigLoader(const std::string& id, u16 revision)
{
  return new INIGameConfigLayerLoader(id, revision, true);
}

Config::ConfigLayerLoader* GenerateLocalGameConfigLoader(const std::string& id, u16 revision)
{
  return new INIGameConfigLayerLoader(id, revision, false);
}
}  // namespace ConfigLoaders
