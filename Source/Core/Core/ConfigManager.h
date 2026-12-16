// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <retro_atomic.h>

#include "Common/Quiesce.h"
#include "Common/CommonTypes.h"

struct ini_data;

namespace Core
{
class System;
}  // namespace Core

namespace DiscIO
{
enum class Language;
enum class Platform;
enum class Region;
struct Partition;
class Volume;
}  // namespace DiscIO

namespace IOS::ES
{
class TMDReader;
}  // namespace IOS::ES

struct BootParameters;

static constexpr std::string_view DEFAULT_GAME_ID = "00000000";

struct SConfig
{
  // Settings
  bool bBootToPause = false;

  bool bJITNoBlockCache = false;
  bool bJITNoBlockLinking = false;


  DiscIO::Region m_region;

  // files
  std::string m_strBootROM;
  std::string m_strSRAM;
  std::string m_debugger_game_id;

  // TODO: remove this as soon as the ticket view hack in IOS/ES/Views is dropped.
  bool m_disc_booted_from_game_list = false;

  const std::string GetGameID() const;
  const std::string GetGameTDBID() const;

  // Returns a preference ordered list of ids to try for texture loading.
  // If launched via elf/dol, returns {elfdolid-gameid, gameid}. Otherwise returns {gameid}.
  const std::vector<std::string> GetGameIDsForTextures() const;

  // Returns the single most-preferred id from GetGameIDsForTextures(); see that function for
  // the full priority order.
  const std::string GetGameIDForTextures() const;

  u64 GetTitleID() const;
  u16 GetRevision() const;
  u32 GetSimulatedMemorySize() const;
  void ResetRunningGameMetadata();
  void SetRunningGameMetadata(const DiscIO::Volume& volume, const DiscIO::Partition& partition);
  void SetRunningGameMetadata(const IOS::ES::TMDReader& tmd, DiscIO::Platform platform);
  void SetRunningGameMetadata(const std::string& game_id);

  void SetElfDolID(const std::string& game_id);

  // Triggered when Dolphin loads a title directly
  // Reloads title-specific map files, patches, etc.
  static void OnTitleDirectlyBooted();

  // Direct title change from ES (Wii system)
  // Wii titles will still hit OnTitleDirectlyBooted
  // but GC titles will never see this call
  static void OnESTitleChanged();

  void LoadDefaults();
  static std::string MakeGameID(std::string_view file_name);
  bool SetPathsAndGameMetadata(Core::System& system, const BootParameters& boot);
  DiscIO::Language GetCurrentLanguage(bool wii) const;
  DiscIO::Language GetLanguageAdjustedForRegion(bool wii, DiscIO::Region region) const;

  // The game's INI files read into ini, which the caller has made with ini_data_init and
  // frees: the defaults, the user's, or the defaults and then the user's over them
  void LoadDefaultGameIni(ini_data* ini) const;
  void LoadLocalGameIni(ini_data* ini) const;
  void LoadGameIni(ini_data* ini) const;

  SConfig(const SConfig&) = delete;
  SConfig& operator=(const SConfig&) = delete;
  SConfig(SConfig&&) = delete;
  SConfig& operator=(SConfig&&) = delete;

  // Save settings
  void SaveSettings();

  // Load settings
  void LoadSettings();

  // Return the permanent and somewhat globally used instance of this struct
  static SConfig& GetInstance() { return (*m_Instance); }
  static void Init();
  static void Shutdown();

private:
  SConfig();
  ~SConfig();

  static void ReloadTextures(Core::System& system);

  void SetRunningGameMetadata(const std::string& game_id, const std::string& gametdb_id,
                              u64 title_id, u16 revision, DiscIO::Region region,
                              u32 simulated_memory_size);

  static SConfig* m_Instance;

  // The running game's identity: written by the emulation thread at boot and on a title
  // change, read from any thread. Published whole, each getter copies from one version.
  struct Metadata
  {
    quiesce_node_t node;  // first: the free callback casts it back
    std::string game_id;
    std::string game_id_elf_dol;
    std::string gametdb_id;
    u64 title_id = 0;
    u16 revision = 0;
    // Memory size requested by game's header.
    u32 simulated_memory_size = 0;
  };
  static void FreeMetadata(quiesce_node_t* node);
  // A copy of the current metadata.
  Metadata ReadMetadata() const;
  // Swaps in edit's result, made from a copy of the current metadata. Emulation thread.
  template <typename Edit>
  void EditMetadata(Edit&& edit);

  mutable quiesce_t m_metadata_quiesce{};
  retro_atomic_ptr_t m_metadata{};
};
