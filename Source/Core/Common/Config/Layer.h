// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <concepts>
#include <limits>
#include <string>
#include <type_traits>
#include <utility>

#include "Common/Config/ConfigInfo.h"
#include "Common/Config/Enums.h"
#include "Common/ValueText.h"

namespace Config
{
// Setting a key to an object of this type will delete the key.
struct DefaultState
{
  friend constexpr bool operator==(DefaultState, DefaultState) { return true; }
};

namespace detail
{
// A setting's value as its text holds it. Each TryParse is false, leaving out alone, when
// str_value does not parse as a T.
inline bool TryParse(const char* str_value, bool* out)
{
  return common_value_parse_bool(str_value, out);
}

inline bool TryParse(const char* str_value, float* out)
{
  return common_value_parse_float(str_value, out);
}

inline bool TryParse(const char* str_value, double* out)
{
  return common_value_parse_double(str_value, out);
}

inline bool TryParse(const char* str_value, std::string* out)
{
  *out = str_value;
  return true;
}

template <std::integral T> bool TryParse(const char* str_value, T* out)
{
  // Unsigned types read as a u64, anything else as an s64
  if constexpr (std::is_unsigned_v<T>)
  {
    uint64_t value;
    if (!common_value_parse_unsigned(str_value, 0, std::numeric_limits<T>::max(), &value))
      return false;
    *out = static_cast<T>(value);
  }
  else
  {
    int64_t value;
    if (!common_value_parse_signed(str_value, 0, std::numeric_limits<T>::min(),
                                   std::numeric_limits<T>::max(), &value))
      return false;
    *out = static_cast<T>(value);
  }
  return true;
}

template <typename T> bool TryParse(const char* str_value, T* out) requires(std::is_enum_v<T>)
{
  std::underlying_type_t<T> value;
  if (!TryParse(str_value, &value))
    return false;
  *out = static_cast<T>(value);
  return true;
}

// Room for any of the values' text
struct ValueText
{
  char str[COMMON_VALUE_TEXT_SIZE];
};

inline void FormatValue(ValueText* text, u16 value)
{
  common_value_format_u16(text->str, sizeof(text->str), value);
}

inline void FormatValue(ValueText* text, u32 value)
{
  common_value_format_u32(text->str, sizeof(text->str), value);
}

inline void FormatValue(ValueText* text, u64 value)
{
  common_value_format_u64(text->str, sizeof(text->str), value);
}

inline void FormatValue(ValueText* text, float value)
{
  common_value_format_float(text->str, sizeof(text->str), value);
}

inline void FormatValue(ValueText* text, double value)
{
  common_value_format_double(text->str, sizeof(text->str), value);
}

inline void FormatValue(ValueText* text, int value)
{
  common_value_format_signed(text->str, sizeof(text->str), value);
}

inline void FormatValue(ValueText* text, s64 value)
{
  common_value_format_signed(text->str, sizeof(text->str), value);
}

inline void FormatValue(ValueText* text, bool value)
{
  common_value_format_bool(text->str, sizeof(text->str), value);
}

template <typename T> void FormatValue(ValueText* text, T value) requires(std::is_enum_v<T>)
{
  FormatValue(text, std::to_underlying(value));
}
}  // namespace detail

template <typename T>
class Info;

class Layer;

// A key a layer has seen, with its value, or none once deleted. The strings are owned.
using LayerEntry = config_layer_entry_t;

// Fills a layer from where it lives and writes it back; a layer takes it
class ConfigLayerLoader
{
public:
  explicit ConfigLayerLoader(LayerType layer)
      : m_bridge{{LoadLayer, SaveLayer, FreeLoader, static_cast<int>(layer)}, this}
  {
  }
  virtual ~ConfigLayerLoader() = default;
  ConfigLayerLoader(const ConfigLayerLoader&) = delete;
  ConfigLayerLoader& operator=(const ConfigLayerLoader&) = delete;

  virtual void Load(Layer* config_layer) = 0;
  virtual void Save(Layer* config_layer) = 0;

  LayerType GetLayer() const { return static_cast<LayerType>(m_bridge.loader.layer); }
  // What the C store takes
  config_layer_loader_t* GetCLoader() { return &m_bridge.loader; }

private:
  // The C loader first, so a pointer to it is one to the whole
  struct Bridge
  {
    config_layer_loader_t loader;
    ConfigLayerLoader* self;
  };

  static ConfigLayerLoader* FromC(config_layer_loader_t* loader)
  {
    return reinterpret_cast<Bridge*>(loader)->self;
  }
  static void LoadLayer(config_layer_loader_t* loader, config_layer_t* layer);
  static void SaveLayer(config_layer_loader_t* loader, config_layer_t* layer);
  static void FreeLoader(config_layer_loader_t* loader) { delete FromC(loader); }

  Bridge m_bridge;
};

// A layer of the store, not owned
class Layer final
{
public:
  explicit Layer(config_layer_t* layer) : m_layer(layer) {}

  // Convenience functions
  bool Exists(const Location& location) const
  {
    return common_config_layer_exists(m_layer, static_cast<int>(location.system), location.section,
                                      location.key);
  }
  bool DeleteKey(const Location& location)
  {
    return common_config_layer_delete(m_layer, static_cast<int>(location.system), location.section,
                                      location.key);
  }

  template <typename T>
  T Get(const Info<T>& config_info) const
  {
    T value;
    return Get<T>(config_info.GetLocation(), &value) ? value : config_info.GetDefaultValue();
  }

  // False, leaving out alone, when the layer has no parseable value there
  template <typename T>
  bool Get(const Location& location, T* out) const
  {
    const char* const value = common_config_layer_get(m_layer, static_cast<int>(location.system),
                                                      location.section, location.key);
    return value && detail::TryParse(value, out);
  }

  template <typename T>
  bool Set(const Info<T>& config_info, DefaultState)
  {
    return DeleteKey(config_info.GetLocation());
  }

  template <typename T>
  bool Set(const Info<T>& config_info, const std::common_type_t<T>& value)
  {
    return Set(config_info.GetLocation(), value);
  }

  bool Set(const Location& location, DefaultState) { return DeleteKey(location); }

  template <typename T>
  bool Set(const Location& location, const T& value)
  {
    detail::ValueText text;
    detail::FormatValue(&text, value);
    const char* const value_text = text.str;
    return Set(location, value_text);
  }

  bool Set(const Location& location, const std::string& new_value)
  {
    return Set(location, new_value.c_str());
  }

  // Whether the value changed
  bool Set(const Location& location, const char* new_value)
  {
    return common_config_layer_set(m_layer, static_cast<int>(location.system), location.section,
                                   location.key, new_value);
  }

  void MarkAsDirty() { common_config_layer_mark_dirty(m_layer); }

  // Explicit load and save of layers
  void Load() { common_config_layer_load(m_layer); }
  void Save() { common_config_layer_save(m_layer); }

  LayerType GetLayer() const { return static_cast<LayerType>(common_config_layer_type(m_layer)); }

  // The keys the layer has seen, sorted by system, then section and key ignoring case
  // The entries and their number, from one snapshot
  const LayerEntry* GetEntries(u32* count) const
  {
    return common_config_layer_entries(m_layer, count);
  }

private:
  config_layer_t* const m_layer;
};

inline void ConfigLayerLoader::LoadLayer(config_layer_loader_t* loader, config_layer_t* layer)
{
  Layer view(layer);
  FromC(loader)->Load(&view);
}

inline void ConfigLayerLoader::SaveLayer(config_layer_loader_t* loader, config_layer_t* layer)
{
  Layer view(layer);
  FromC(loader)->Save(&view);
}
}  // namespace Config
