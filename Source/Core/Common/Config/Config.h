// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>
#include <string>

#include "Common/Config/ConfigInfo.h"
#include "Common/Config/Enums.h"
#include "Common/Config/Layer.h"

namespace Config
{
struct ConfigChangedCallbackID
{
  size_t id = COMMON_CONFIG_NO_CALLBACK;

  bool operator==(const ConfigChangedCallbackID&) const = default;
  // whether it names a callback: a default one names none
  bool IsSet() const { return id != COMMON_CONFIG_NO_CALLBACK; }
};

// called as func(user)
using ConfigChangedCallback = void (*)(void* user);

// Layer management
// takes loader
inline void AddLayer(ConfigLayerLoader* loader)
{
  common_config_add_layer(loader->GetCLoader());
}

// The layer of a type, kept alive while this is in scope; nullptr when there is none
class LayerAccess
{
public:
  explicit LayerAccess(LayerType type)
      : m_c_layer(common_config_enter_layer(static_cast<int>(type))), m_view(m_c_layer),
        layer(m_c_layer ? &m_view : nullptr)
  {
  }
  ~LayerAccess() { common_config_exit_layer(); }
  LayerAccess(const LayerAccess&) = delete;
  LayerAccess& operator=(const LayerAccess&) = delete;

private:
  config_layer_t* const m_c_layer;
  Layer m_view;

public:
  Layer* const layer;
};

inline void RemoveLayer(LayerType layer)
{
  common_config_remove_layer(static_cast<int>(layer));
}

// Returns an ID that should be passed to RemoveConfigChangedCallback() when the callback is no
// longer needed. The callback may be called from any thread.
[[nodiscard]] inline ConfigChangedCallbackID AddConfigChangedCallback(ConfigChangedCallback func,
                                                                      void* user)
{
  return ConfigChangedCallbackID{common_config_add_callback(func, user)};
}
inline void RemoveConfigChangedCallback(ConfigChangedCallbackID callback_id)
{
  common_config_remove_callback(callback_id.id);
}
inline void OnConfigChanged()
{
  common_config_on_changed();
}

// Returns the number of times the config has changed in the current execution of the program
inline u64 GetConfigVersion()
{
  return common_config_version();
}

// Explicit load and save of layers
inline void Load()
{
  common_config_load();
}
inline void Save()
{
  common_config_save();
}

inline void Init()
{
  common_config_init();
}
inline void Shutdown()
{
  common_config_shutdown();
}
inline void ClearCurrentRunLayer()
{
  common_config_clear_current_run_layer();
}

inline const char* GetSystemName(System system)
{
  return common_config_system_name(static_cast<int>(system));
}
// The system with this name into *system; false when there is none
inline bool GetSystemFromName(const char* name, System* system)
{
  int value;
  if (!common_config_system_from_name(name, &value))
    return false;
  *system = static_cast<System>(value);
  return true;
}
inline LayerType GetActiveLayerForConfig(const Location& location)
{
  return static_cast<LayerType>(common_config_active_layer(static_cast<int>(location.system),
                                                           location.section, location.key));
}

// False when no layer has a value there
inline bool GetAsString(const Location& location, std::string* out)
{
  return common_config_get(
      static_cast<int>(location.system), location.section, location.key,
      [](void* user, const char* value) { *static_cast<std::string*>(user) = value; }, out);
}

template <typename T>
T Get(LayerType layer, const Info<T>& info)
{
  if (layer == LayerType::Meta)
    return Get(info);
  const LayerAccess access(layer);
  return access.layer->Get(info);
}

template <typename T>
T Get(const Layer* game_layer, const Info<T>& setting)
{
  if (game_layer != nullptr)
    return game_layer->Get(setting);
  return Get(setting);
}

template <typename T>
T Get(const Info<T>& info)
{
  CachedValue<T> cached = info.GetCachedValue();
  const u64 config_version = GetConfigVersion();

  if (cached.config_version < config_version)
  {
    cached.value = GetUncached(info);
    cached.config_version = config_version;

    info.TryToSetCachedValue(cached);
  }

  return std::move(cached.value);
}

template <typename T>
T GetUncached(const Info<T>& info)
{
  std::string str;
  if (!GetAsString(info.GetLocation(), &str))
    return info.GetDefaultValue();

  T value;
  if (!detail::TryParse(str.c_str(), &value))
    return info.GetDefaultValue();
  return value;
}

template <typename T>
LayerType GetActiveLayerForConfig(const Info<T>& info)
{
  return GetActiveLayerForConfig(info.GetLocation());
}

template <typename InfoT, typename ValueT>
void Set(LayerType layer, const InfoT& info, const ValueT& value)
{
  bool changed;
  {
    const LayerAccess access(layer);
    changed = access.layer->Set(info, value);
  }
  if (changed)
    OnConfigChanged();
}

template <typename InfoT, typename ValueT>
void SetBase(const Info<InfoT>& info, const ValueT& value)
{
  Set(LayerType::Base, info, value);
}

template <typename InfoT, typename ValueT>
void SetCurrent(const Info<InfoT>& info, const ValueT& value)
{
  Set(LayerType::CurrentRun, info, value);
}

template <typename InfoT, typename ValueT>
void SetBaseOrCurrent(const Info<InfoT>& info, const ValueT& value)
{
  if (GetActiveLayerForConfig(info) == LayerType::Base)
    Set(LayerType::Base, info, value);
  else
    Set(LayerType::CurrentRun, info, value);
}

template <typename T>
void DeleteKey(LayerType layer, const Info<T>& info)
{
  bool changed;
  {
    const LayerAccess access(layer);
    changed = access.layer->DeleteKey(info.GetLocation());
  }
  if (changed)
    OnConfigChanged();
}

// Used to defer OnConfigChanged until after the completion of many config changes.
class ConfigChangeCallbackGuard
{
public:
  ConfigChangeCallbackGuard() { common_config_guard_begin(); }
  ~ConfigChangeCallbackGuard() { common_config_guard_end(); }

  ConfigChangeCallbackGuard(const ConfigChangeCallbackGuard&) = delete;
  ConfigChangeCallbackGuard& operator=(const ConfigChangeCallbackGuard&) = delete;
};
}  // namespace Config
