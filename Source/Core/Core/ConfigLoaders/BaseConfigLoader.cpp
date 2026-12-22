// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/ConfigLoaders/BaseConfigLoader.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <memory>
#include <string>
#include <variant>

#include <retro_atomic.h>

#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Common/Config/Layer.h"
#include "Common/FileUtil.h"
#include "Common/IniData.h"
#include "Common/Logging/Log.h"

#include "Core/Config/MainSettings.h"
#include "Core/Config/SYSCONFSettings.h"
#include "Core/ConfigLoaders/IsSettingSaveable.h"
#include "Core/ConfigManager.h"
#include "Core/IOS/IOS.h"
#include "Core/IOS/USB/Bluetooth/BTBase.h"
#include "Core/SysConf.h"
#include "Core/System.h"

// Once the guest has SYSCONF, the host neither loads nor saves it, so the host's own accesses
// (config load and save) and the guest's never overlap; the hand-over itself is this flag.
static retro_atomic_int_t s_sysconf_controlled_by_guest;

namespace ConfigLoaders
{
void TransferSYSCONFControlToGuest()
{

  const int was_controlled = retro_atomic_exchange_int(&s_sysconf_controlled_by_guest, 1);
  ASSERT(!was_controlled);
}

void TransferSYSCONFControlFromGuest(WriteBackChangedValues write_back_changed_values)
{

  const int was_controlled = retro_atomic_exchange_int(&s_sysconf_controlled_by_guest, 0);
  ASSERT(was_controlled);

  if (write_back_changed_values == WriteBackChangedValues::No)
    return;

  // SYSCONF can be modified during emulation by the user and internally, which makes it
  // a bad idea to just always overwrite it with the settings from the base layer.
  //
  // Conversely, we also shouldn't just accept any changes to SYSCONF, as it may cause
  // temporary settings (from Movie, Netplay, game INIs, etc.) to stick around.
  //
  // To avoid inconveniences in most cases, we accept changes that aren't being overridden by a
  // non-base layer, and restore only the overridden settings.

  // This layer contains the new SYSCONF settings (including any temporary settings).
  // A layer of its own, outside the store: it loads through a loader of its own and, with
  // nothing set on it afterwards, saves nothing when it goes
  config_layer_t* const temp_c_layer =
      common_config_layer_new(CONFIG_LAYER_BASE, GenerateBaseConfigLoader()->GetCLoader());
  if (!temp_c_layer)
    return;
  Config::Layer temp_layer(temp_c_layer);

  for (const auto& setting : Config::SYSCONF_SETTINGS)
  {
    std::visit(
        [&](auto* info) {
          // If this setting was overridden, then we copy the base layer value back to the
          // SYSCONF. Otherwise we leave the new value in the SYSCONF.
          if (Config::GetActiveLayerForConfig(*info) == Config::LayerType::Base)
            Config::SetBase(*info, temp_layer.Get(*info));
        },
        setting.config_info);
  }
  common_config_layer_free(temp_c_layer);

  SaveToSYSCONF(Config::LayerType::Base, SkipIfControlledByGuest::No);
}

void SaveToSYSCONF(Config::LayerType layer, SkipIfControlledByGuest skip)
{
  if (skip == SkipIfControlledByGuest::Yes &&
      retro_atomic_load_acquire_int(&s_sysconf_controlled_by_guest))
    return;

  // The kernel is too large for the stack
  IOS::HLE::Kernel* const ios = new IOS::HLE::Kernel;
  {
    SysConf sysconf{ios->GetFS()};

    for (const Config::SYSCONFSetting& setting : Config::SYSCONF_SETTINGS)
    {
      std::visit(
          [&](auto* info) {
            char key[SysConf::MAX_NAME_LENGTH + 1];
            std::snprintf(key, sizeof(key), "%s.%s", info->GetLocation().section,
                          info->GetLocation().key);

            if (setting.type == SysConf::Entry::Type::Long)
            {
              sysconf.SetData<u32>(key, setting.type, Config::Get(layer, *info));
            }
            else if (setting.type == SysConf::Entry::Type::Byte)
            {
              sysconf.SetData<u8>(key, setting.type, static_cast<u8>(Config::Get(layer, *info)));
            }
            else if (setting.type == SysConf::Entry::Type::BigArray)
            {
              // Somewhat hacky support for IPL.SADR. The setting only stores the
              // first 4 bytes even thought the SYSCONF entry is much bigger.
              SysConf::Entry* entry = sysconf.GetOrAddEntry(key, setting.type);
              if (entry && (entry->size >= 0x1007 + 1 || SysConf::ResizeEntry(entry, 0x1007 + 1)))
              {
                const u32 value = Config::Get(layer, *info);
                std::memcpy(entry->bytes, &value, sizeof(value));
              }
            }
          },
          setting.config_info);
    }

    sysconf.SetData<u32>("IPL.CB", SysConf::Entry::Type::Long, 0);
    IOS::HLE::RestoreBTInfoSection(&sysconf);
    sysconf.Save();
  }
  delete ios;
}

// The systems kept in INI files, in the order of the enum, and the user path of each
static const struct
{
  Config::System system;
  int file;
} system_to_ini[] = {
    {Config::System::Main, F_DOLPHINCONFIG_IDX},
    {Config::System::GCPad, F_GCPADCONFIG_IDX},
    {Config::System::WiiPad, F_WIIPADCONFIG_IDX},
    {Config::System::GCKeyboard, F_GCKEYBOARDCONFIG_IDX},
    {Config::System::GFX, F_GFXCONFIG_IDX},
    {Config::System::Logger, F_LOGGERCONFIG_IDX},
    {Config::System::Achievements, F_RETROACHIEVEMENTSCONFIG_IDX},
    // Config::System::Session should not be added to this list
};

// INI layer configuration loader
class BaseConfigLayerLoader final : public Config::ConfigLayerLoader
{
public:
  BaseConfigLayerLoader() : ConfigLayerLoader(Config::LayerType::Base) {}
  void Load(Config::Layer* layer) override
  {
    // List of settings that under no circumstances should be loaded from the global config INI.
    static const auto s_setting_disallowed = {
        &Config::MAIN_MEMORY_CARD_SIZE.GetLocation(),
    };

    LoadFromSYSCONF(layer);
    for (const auto& system : system_to_ini)
    {
      ini_data ini;
      ini_data_init(&ini);
      ini_data_load(&ini, common_file_user_path(system.file), false);
      for (size_t s = 0; s < ini.num_sections; s++)
      {
        const ini_section& section = *ini.sections[s];

        for (size_t k = 0; k < section.num_keys; k++)
        {
          const Config::Location location{system.system, section.name, section.keys[k].name};
          const bool load_disallowed = std::ranges::any_of(
              s_setting_disallowed, [&location](const auto* l) { return *l == location; });
          if (load_disallowed)
            continue;

          layer->Set(location, std::string(section.keys[k].value));
        }
      }
      ini_data_free(&ini);
    }
  }

  void Save(Config::Layer* layer) override
  {
    SaveToSYSCONF(layer->GetLayer(), SkipIfControlledByGuest::Yes);

    ini_data inis[std::size(system_to_ini)];
    size_t i;

    for (i = 0; i < std::size(system_to_ini); i++)
    {
      ini_data_init(&inis[i]);
      ini_data_load(&inis[i], common_file_user_path(system_to_ini[i].file), false);
    }

    u32 entry_count;
    const Config::LayerEntry* const entries = layer->GetEntries(&entry_count);
    for (u32 entry_index = 0; entry_index < entry_count; entry_index++)
    {
      const Config::LayerEntry& entry = entries[entry_index];
      const Config::Location location{static_cast<Config::System>(entry.system), entry.section,
                                      entry.key};
      const char* const value = entry.value;

      // Done by SaveToSYSCONF
      if (location.system == Config::System::SYSCONF)
        continue;

      if (location.system == Config::System::Session)
        continue;

      if (location.system == Config::System::GameSettingsOnly)
        continue;

      for (i = 0; i < std::size(system_to_ini); i++)
      {
        if (system_to_ini[i].system == location.system)
          break;
      }
      if (i == std::size(system_to_ini))
      {
        ERROR_LOG(COMMON, "Config can't map system '%s' to an INI file!",
                  Config::GetSystemName(location.system));
        continue;
      }

      if (!IsSettingSaveable(location))
        continue;

      if (value)
      {
        ini_section* const section = ini_data_section_make_named(&inis[i], location.section);
        if (section)
          ini_section_set_text(section, location.key, value);
      }
      else
      {
        ini_section* const section = ini_data_section_named(&inis[i], location.section);
        if (section)
          ini_section_delete(section, location.key, std::strlen(location.key));
      }
    }

    for (i = 0; i < std::size(system_to_ini); i++)
    {
      ini_data_save(&inis[i], common_file_user_path(system_to_ini[i].file));
      ini_data_free(&inis[i]);
    }
  }

private:
  void LoadFromSYSCONF(Config::Layer* layer)
  {
    if (retro_atomic_load_acquire_int(&s_sysconf_controlled_by_guest))
      return;

    // The kernel is too large for the stack
    IOS::HLE::Kernel* const ios = new IOS::HLE::Kernel;
    {
      SysConf sysconf{ios->GetFS()};
      for (const Config::SYSCONFSetting& setting : Config::SYSCONF_SETTINGS)
      {
        std::visit(
            [&](auto* info) {
              const Config::Location location = info->GetLocation();
              char key[SysConf::MAX_NAME_LENGTH + 1];
              std::snprintf(key, sizeof(key), "%s.%s", location.section, location.key);
              if (setting.type == SysConf::Entry::Type::Long)
              {
                layer->Set(location, sysconf.GetData<u32>(key, info->GetDefaultValue()));
              }
              else if (setting.type == SysConf::Entry::Type::Byte)
              {
                layer->Set(location, sysconf.GetData<u8>(key, info->GetDefaultValue()));
              }
              else if (setting.type == SysConf::Entry::Type::BigArray)
              {
                // Somewhat hacky support for IPL.SADR. The setting only stores the
                // first 4 bytes even thought the SYSCONF entry is much bigger.
                u32 value = info->GetDefaultValue();
                SysConf::Entry* entry = sysconf.GetEntry(key);
                if (entry)
                {
                  std::memcpy(&value, entry->bytes,
                              entry->size < sizeof(u32) ? entry->size : sizeof(u32));
                }
                layer->Set(location, value);
              }
            },
            setting.config_info);
      }
    }
    delete ios;
  }
};

// Loader generation
Config::ConfigLayerLoader* GenerateBaseConfigLoader()
{
  return new BaseConfigLayerLoader();
}
}  // namespace ConfigLoaders
