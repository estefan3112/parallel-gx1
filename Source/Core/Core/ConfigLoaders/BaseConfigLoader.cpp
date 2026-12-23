// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/ConfigLoaders/BaseConfigLoader.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>

#include <retro_atomic.h>

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/IniData.h"
#include "Common/Logging/Log.h"
#include "Common/ValueText.h"

#include "Core/Config/MainSettings.h"
#include "Core/Config/SYSCONFSettings.h"
#include "Core/ConfigLoaders/IsSettingSaveable.h"
#include "Core/ConfigManager.h"
#include "Core/IOS/IOS.h"
#include "Core/IOS/USB/Bluetooth/BTBase.h"
#include "Core/SysConf.h"
#include "Core/System.h"
#include "Core/WiiUtils.h"

// Once the guest has SYSCONF, the host neither loads nor saves it, so the host's own accesses
// (config load and save) and the guest's never overlap; the hand-over itself is this flag.
static retro_atomic_int_t s_sysconf_controlled_by_guest;

namespace ConfigLoaders
{
static const config_key_t* SysconfKey(const Config::SYSCONFSetting& setting)
{
  return setting.as_bool ? &setting.as_bool->at : &setting.as_uint->at;
}

static u32 SysconfDefault(const Config::SYSCONFSetting& setting)
{
  return setting.as_bool ? setting.as_bool->value : setting.as_uint->value;
}

// The value a layer has, or the one that wins for CONFIG_LAYER_META
static u32 SysconfValue(int layer, const Config::SYSCONFSetting& setting)
{
  if (layer == CONFIG_LAYER_META)
    return setting.as_bool ? config_get_bool(setting.as_bool) : config_get_uint(setting.as_uint);

  const config_layer_t* const from = common_config_enter_layer(layer);
  const u32 value = setting.as_bool ? config_layer_bool(from, setting.as_bool) :
                                      config_layer_uint(from, setting.as_uint);
  common_config_exit_layer();
  return value;
}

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
  config_layer_t* const temp_layer =
      common_config_layer_new(CONFIG_LAYER_BASE, GenerateBaseConfigLoader());
  if (!temp_layer)
    return;

  for (const Config::SYSCONFSetting& setting : Config::SYSCONF_SETTINGS)
  {
    // If this setting was overridden, then we copy the base layer value back to the
    // SYSCONF. Otherwise we leave the new value in the SYSCONF.
    if (config_key_layer(SysconfKey(setting)) != CONFIG_LAYER_BASE)
      continue;
    if (setting.as_bool)
      config_set_bool(CONFIG_LAYER_BASE, setting.as_bool,
                      config_layer_bool(temp_layer, setting.as_bool));
    else
      config_set_uint(CONFIG_LAYER_BASE, setting.as_uint,
                      config_layer_uint(temp_layer, setting.as_uint));
  }
  common_config_layer_free(temp_layer);

  SaveToSYSCONF(CONFIG_LAYER_BASE, SkipIfControlledByGuest::No);
}

void SaveToSYSCONF(int layer, SkipIfControlledByGuest skip)
{
  if (skip == SkipIfControlledByGuest::Yes &&
      retro_atomic_load_acquire_int(&s_sysconf_controlled_by_guest))
    return;

  // The kernel is too large for the stack
  IOS::HLE::Kernel* const ios = new IOS::HLE::Kernel;
  {
    sysconf_t conf;
    WiiUtils::LoadSysConf(ios->GetFS(), &conf);

    for (const Config::SYSCONFSetting& setting : Config::SYSCONF_SETTINGS)
    {
      const config_key_t* const at = SysconfKey(setting);
      const u32 value = SysconfValue(layer, setting);
      char key[SYSCONF_MAX_NAME_LENGTH + 1];
      std::snprintf(key, sizeof(key), "%s.%s", at->section, at->key);

      sysconf_entry_t* const entry = sysconf_find_or_add(&conf, key, setting.type);
      if (!entry)
        continue;
      if (setting.type != SYSCONF_ENTRY_BIG_ARRAY)
      {
        sysconf_entry_set_number(entry, value);
      }
      else if (entry->size >= 0x1007 + 1 || sysconf_entry_resize(entry, 0x1007 + 1))
      {
        // Somewhat hacky support for IPL.SADR. The setting only stores the
        // first 4 bytes even thought the SYSCONF entry is much bigger.
        std::memcpy(entry->bytes, &value, sizeof(value));
      }
    }

    sysconf_entry_t* const counter_bias = sysconf_find_or_add(&conf, "IPL.CB", SYSCONF_ENTRY_LONG);
    if (counter_bias)
      sysconf_entry_set_number(counter_bias, 0);
    IOS::HLE::RestoreBTInfoSection(&conf);
    WiiUtils::SaveSysConf(ios->GetFS(), &conf);
    sysconf_free(&conf);
  }
  delete ios;
}

static void LoadFromSYSCONF(config_layer_t* layer)
{
  if (retro_atomic_load_acquire_int(&s_sysconf_controlled_by_guest))
    return;

  // The kernel is too large for the stack
  IOS::HLE::Kernel* const ios = new IOS::HLE::Kernel;
  {
    sysconf_t conf;
    // The guest is to find one
    if (!WiiUtils::LoadSysConf(ios->GetFS(), &conf))
      WiiUtils::SaveSysConf(ios->GetFS(), &conf);
    for (const Config::SYSCONFSetting& setting : Config::SYSCONF_SETTINGS)
    {
      const config_key_t* const at = SysconfKey(setting);
      u32 value = SysconfDefault(setting);
      char key[SYSCONF_MAX_NAME_LENGTH + 1];
      char text[COMMON_VALUE_TEXT_SIZE];
      std::snprintf(key, sizeof(key), "%s.%s", at->section, at->key);
      const sysconf_entry_t* const entry = sysconf_find(&conf, key);

      if (setting.type == SYSCONF_ENTRY_BYTE)
      {
        common_value_format_signed(text, sizeof(text),
                                   static_cast<u8>(sysconf_entry_number(entry, 1, value)));
      }
      else
      {
        if (setting.type == SYSCONF_ENTRY_LONG)
        {
          value = static_cast<u32>(sysconf_entry_number(entry, 4, value));
        }
        else if (entry)
        {
          // Somewhat hacky support for IPL.SADR. The setting only stores the
          // first 4 bytes even thought the SYSCONF entry is much bigger.
          std::memcpy(&value, entry->bytes,
                      entry->size < sizeof(value) ? entry->size : sizeof(value));
        }
        common_value_format_u32(text, sizeof(text), value);
      }
      common_config_layer_set(layer, at->system, at->section, at->key, text);
    }
    sysconf_free(&conf);
  }
  delete ios;
}

// The systems kept in INI files, and the user path of each. The session's are not to be added.
static const struct
{
  int system;
  unsigned int file;
} system_to_ini[] = {
    {CONFIG_SYSTEM_MAIN, F_DOLPHINCONFIG_IDX},
    {CONFIG_SYSTEM_GCPAD, F_GCPADCONFIG_IDX},
    {CONFIG_SYSTEM_WIIPAD, F_WIIPADCONFIG_IDX},
    {CONFIG_SYSTEM_GCKEYBOARD, F_GCKEYBOARDCONFIG_IDX},
    {CONFIG_SYSTEM_GFX, F_GFXCONFIG_IDX},
    {CONFIG_SYSTEM_LOGGER, F_LOGGERCONFIG_IDX},
    {CONFIG_SYSTEM_ACHIEVEMENTS, F_RETROACHIEVEMENTSCONFIG_IDX},
};

static void LoadBase(config_layer_loader_t*, config_layer_t* layer)
{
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
        const config_key_t at = {system.system, section.name, section.keys[k].name};
        // Under no circumstances should this one be loaded from the global config INI
        if (!config_key_equal(&at, &Config::MAIN_MEMORY_CARD_SIZE.at))
          common_config_layer_set(layer, at.system, at.section, at.key, section.keys[k].value);
      }
    }
    ini_data_free(&ini);
  }
}

static void SaveBase(config_layer_loader_t*, config_layer_t* layer)
{
  ini_data inis[std::size(system_to_ini)];
  size_t i;

  SaveToSYSCONF(common_config_layer_type(layer), SkipIfControlledByGuest::Yes);

  for (i = 0; i < std::size(system_to_ini); i++)
  {
    ini_data_init(&inis[i]);
    ini_data_load(&inis[i], common_file_user_path(system_to_ini[i].file), false);
  }

  u32 entry_count;
  const config_layer_entry_t* const entries = common_config_layer_entries(layer, &entry_count);
  for (u32 entry_index = 0; entry_index < entry_count; entry_index++)
  {
    const config_layer_entry_t& entry = entries[entry_index];
    const config_key_t at = {entry.system, entry.section, entry.key};

    // SYSCONF was done by SaveToSYSCONF; the others are never kept
    if (at.system == CONFIG_SYSTEM_SYSCONF || at.system == CONFIG_SYSTEM_SESSION ||
        at.system == CONFIG_SYSTEM_GAME_SETTINGS_ONLY)
      continue;

    for (i = 0; i < std::size(system_to_ini); i++)
    {
      if (system_to_ini[i].system == at.system)
        break;
    }
    if (i == std::size(system_to_ini))
    {
      ERROR_LOG(COMMON, "Config can't map system '%s' to an INI file!",
                common_config_system_name(at.system));
      continue;
    }

    if (!config_is_saveable(&at))
      continue;

    if (entry.value)
    {
      ini_section* const section = ini_data_section_make_named(&inis[i], at.section);
      if (section)
        ini_section_set_text(section, at.key, entry.value);
    }
    else
    {
      ini_section* const section = ini_data_section_named(&inis[i], at.section);
      if (section)
        ini_section_delete(section, at.key, std::strlen(at.key));
    }
  }

  for (i = 0; i < std::size(system_to_ini); i++)
  {
    ini_data_save(&inis[i], common_file_user_path(system_to_ini[i].file));
    ini_data_free(&inis[i]);
  }
}

static void FreeBase(config_layer_loader_t* loader)
{
  std::free(loader);
}

config_layer_loader_t* GenerateBaseConfigLoader()
{
  config_layer_loader_t* const loader =
      static_cast<config_layer_loader_t*>(std::malloc(sizeof(*loader)));
  if (!loader)
    std::abort();
  loader->load = LoadBase;
  loader->save = SaveBase;
  loader->free = FreeBase;
  loader->layer = CONFIG_LAYER_BASE;
  return loader;
}
}  // namespace ConfigLoaders
