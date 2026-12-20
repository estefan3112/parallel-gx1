// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "InputCommon/ControllerEmu/Setting/NumericSetting.h"
#include "Common/ValueText.h"

#include "Common/StringUtil.h"

#include <cstdlib>
#include <cstring>

namespace ControllerEmu
{
void LoadExpressionFromIni(const ini_section& section, const char* key,
                           ControlReference* ref)
{
  const char* const found = ini_section_get(&section, key, std::strlen(key));
  ref->SetExpression(found ? found : "");
}

void SaveExpressionToIni(ini_section& section, const char* key,
                         const ControlReference& ref, const char* default_value)
{
  char* const expression = ref.CopyExpression();
  const char* value = "";
  size_t length = 0;
  if (expression)
  {
    // We can't save line breaks in a single line config. Restoring them is too complicated.
    char* c;
    for (c = expression; *c; c++)
    {
      if (*c == '\r' || *c == '\n')
        *c = ' ';
    }
    value = expression;
    length = static_cast<size_t>(c - expression);
  }
  if (std::strcmp(value, default_value))
    ini_section_set(&section, key, std::strlen(key), value, length);
  else
    ini_section_delete(&section, key, std::strlen(key));
  std::free(expression);
}

NumericSetting::NumericSetting(SettingValue<int>* value, const NumericSettingDetails& details,
                               int default_value, int, int)
    : m_bits(&value->m_value), m_input(&value->m_input), m_ini_name(details.ini_name),
      m_default_value(default_value), m_type(Type::Int)
{
  SetToDefault();
}

NumericSetting::NumericSetting(SettingValue<double>* value, const NumericSettingDetails& details,
                               double default_value, double, double)
    : m_bits(&value->m_value), m_input(&value->m_input), m_ini_name(details.ini_name),
      m_default_value(default_value), m_type(Type::Double)
{
  SetToDefault();
}

NumericSetting::NumericSetting(SettingValue<bool>* value, const NumericSettingDetails& details,
                               bool default_value, bool, bool)
    : m_bits(&value->m_value), m_input(&value->m_input), m_ini_name(details.ini_name),
      m_default_value(default_value ? 1 : 0), m_type(Type::Bool)
{
  SetToDefault();
}

double NumericSetting::GetCachedValue() const
{
  const s64 bits = retro_atomic_load_relaxed_64(m_bits);
  switch (m_type)
  {
  case Type::Int:
  {
    int value;
    SettingFromBits(bits, &value);
    return value;
  }
  case Type::Bool:
  {
    bool value;
    SettingFromBits(bits, &value);
    return value ? 1 : 0;
  }
  default:
  {
    double value;
    SettingFromBits(bits, &value);
    return value;
  }
  }
}

void NumericSetting::SetValue(double value)
{
  s64 bits;
  switch (m_type)
  {
  case Type::Int:
    bits = SettingToBits(static_cast<int>(value));
    break;
  case Type::Bool:
    bits = SettingToBits(value != 0);
    break;
  default:
    bits = SettingToBits(value);
    break;
  }
  retro_atomic_store_relaxed_64(m_bits, bits);

  // Clear the expression to use our new "simple" value.
  m_input->SetExpression("");
}

void NumericSetting::LoadFromIni(const ini_section& section, const char* group_name)
{
  char key[256];
  const char* found = nullptr;
  if (ini_join_key(key, sizeof(key), group_name, m_ini_name, ""))
    found = ini_section_get(&section, key, std::strlen(key));
  if (found)
  {
    m_input->SetExpression(found);
    SimplifyIfPossible();
  }
  else
  {
    SetValue(m_default_value);
  }
}

void NumericSetting::SaveToIni(ini_section& section, const char* group_name) const
{
  char key[256];
  if (!ini_join_key(key, sizeof(key), group_name, m_ini_name, ""))
    return;
  if (IsSimpleValue())
  {
    const double value = GetCachedValue();
    switch (m_type)
    {
    case Type::Int:
      if (static_cast<int>(value) != static_cast<int>(m_default_value))
        ini_section_set_int(&section, key, static_cast<int>(value));
      else
        ini_section_delete(&section, key, std::strlen(key));
      break;
    case Type::Bool:
      if ((value != 0) != (m_default_value != 0))
        ini_section_set_bool(&section, key, value != 0);
      else
        ini_section_delete(&section, key, std::strlen(key));
      break;
    default:
      if (value != m_default_value)
        ini_section_set_double(&section, key, value);
      else
        ini_section_delete(&section, key, std::strlen(key));
      break;
    }
  }
  else
  {
    SaveExpressionToIni(section, key, *m_input, "");
  }
}

void NumericSetting::SimplifyIfPossible()
{
  char* const expression = m_input->CopyExpression();
  // The expression without the whitespace around it; none reads as empty text
  char empty[1] = {'\0'};
  char* text = expression ? expression : empty;
  char* end = text + std::strlen(text);
  while (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n')
    text++;
  while (end > text && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n'))
    end--;
  *end = '\0';
  switch (m_type)
  {
  case Type::Int:
  {
    int64_t value;
    if (common_value_parse_signed(text, 0, INT_MIN, INT_MAX, &value))
      SetValue(static_cast<int>(value));
    break;
  }
  case Type::Bool:
  {
    bool value;
    if (common_value_parse_bool(text, &value))
      SetValue(value ? 1 : 0);
    break;
  }
  default:
  {
    double value;
    if (common_value_parse_double(text, &value))
      SetValue(value);
    break;
  }
  }
  std::free(expression);
}
}  // namespace ControllerEmu
