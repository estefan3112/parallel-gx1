// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <limits>
#include <memory>
#include <string>

#include "Common/Config/ConfigInfo.h"
#include "Common/Config/Enums.h"
#include "Common/Config/Layer.h"

namespace Config
{
struct ConfigChangedCallbackID
{
  size_t id = std::numeric_limits<size_t>::max();

  bool operator==(const ConfigChangedCallbackID&) const = default;
  // whether it names a callback: a default one names none
  bool IsSet() const { return id != std::numeric_limits<size_t>::max(); }
};

// called as func(user)
using ConfigChangedCallback = void (*)(void* user);

// Layer management
// takes loader
void AddLayer(ConfigLayerLoader* loader);

// The layer of a type, kept alive while this is in scope; nullptr when there is none
class LayerAccess
{
public:
  explicit LayerAccess(LayerType type);
  ~LayerAccess();
  LayerAccess(const LayerAccess&) = delete;
  LayerAccess& operator=(const LayerAccess&) = delete;

  Layer* const layer;
};
void RemoveLayer(LayerType layer);

// Returns an ID that should be passed to RemoveConfigChangedCallback() when the callback is no
// longer needed. The callback may be called from any thread.
[[nodiscard]] ConfigChangedCallbackID AddConfigChangedCallback(ConfigChangedCallback func,
                                                               void* user);
void RemoveConfigChangedCallback(ConfigChangedCallbackID callback_id);
void OnConfigChanged();

// Returns the number of times the config has changed in the current execution of the program
u64 GetConfigVersion();

// Explicit load and save of layers
void Load();
void Save();

void Init();
void Shutdown();
void ClearCurrentRunLayer();

const char* GetSystemName(System system);
// The system with this name into *system; false when there is none
bool GetSystemFromName(const char* name, System* system);
LayerType GetActiveLayerForConfig(const Location&);

// False when no layer has a value there
bool GetAsString(const Location& location, std::string* out);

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
  ConfigChangeCallbackGuard();
  ~ConfigChangeCallbackGuard();

  ConfigChangeCallbackGuard(const ConfigChangeCallbackGuard&) = delete;
  ConfigChangeCallbackGuard& operator=(const ConfigChangeCallbackGuard&) = delete;
};
}  // namespace Config
