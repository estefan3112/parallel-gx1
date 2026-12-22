// Copyright 2020 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/Config/DefaultLocale.h"

#include <algorithm>
#include <retro_miscellaneous.h>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/StringUtil.h"
#include "Core/Host.h"
#include "DiscIO/Enums.h"

namespace Config
{
static std::vector<std::string> GetPreferredLocales()
{
  size_t count;
  const char* const* const names = host_get_preferred_locales(&count);
  return std::vector<std::string>(names, names + count);
}

// Whether one of the parts of a locale, which '-' separates, is part
static bool LocaleHas(const std::string& locale, std::string_view part)
{
  const char* piece;
  size_t piece_length;
  size_t pos = 0;
  while (common_string_split_next(locale.data(), locale.size(), '-', &pos, &piece, &piece_length))
  {
    if (std::string_view(piece, piece_length) == part)
      return true;
  }
  return false;
}

static bool TryParseLanguage(const std::string& locale, DiscIO::Language* language)
{
  const char* piece;
  size_t piece_length;
  size_t pos = 0;
  if (!common_string_split_next(locale.data(), locale.size(), '-', &pos, &piece, &piece_length))
    return false;
  const std::string_view first_part(piece, piece_length);
  const std::string& split_locale = locale;

  // Special handling of Chinese due to its two writing systems
  if (first_part == "zh")
  {
    if (LocaleHas(split_locale, "Hans"))
      *language = DiscIO::Language::SimplifiedChinese;
    else if (LocaleHas(split_locale, "Hant"))
      *language = DiscIO::Language::TraditionalChinese;
    // Mainland China and Singapore use simplified characters
    else if (LocaleHas(split_locale, "CN") || LocaleHas(split_locale, "SG"))
      *language = DiscIO::Language::SimplifiedChinese;
    else
      *language = DiscIO::Language::TraditionalChinese;
    return true;
  }

  // Same order as in Wii SYSCONF
  constexpr std::string_view LANGUAGES[10] = {
      "ja", "en", "de", "fr", "es", "it", "nl", "zh", "zh", "ko",
  };

  for (size_t i = 0; i < ARRAY_SIZE(LANGUAGES); i++)
  {
    if (LANGUAGES[i] == first_part)
    {
      *language = static_cast<DiscIO::Language>(i);
      return true;
    }
  }
  return false;
}

static DiscIO::Language ComputeDefaultLanguage()
{
  for (const std::string& locale : GetPreferredLocales())
  {
    DiscIO::Language language;
    if (TryParseLanguage(locale, &language))
      return language;
  }

  return DiscIO::Language::English;
}

static bool TryParseCountryCode(const std::string& locale, std::string* country_code)
{
  const char* part;
  size_t part_length;
  size_t pos = 0;
  while (common_string_split_next(locale.data(), locale.size(), '-', &pos, &part, &part_length))
  {
    if (part_length == 2 && common_char_is_upper(part[0]) && common_char_is_upper(part[1]))
    {
      country_code->assign(part, part_length);
      return true;
    }
  }

  return false;
}

static std::string ComputeDefaultCountryCode()
{
#ifdef _WIN32
  // Windows codepath: Check the regional information.
  // More likely to match the user's physical location than locales are.
  const int buffer_size = GetUserDefaultGeoName(nullptr, 0);
  if (buffer_size == 3)
  {
    wchar_t buffer[3] = {};
    const int result = GetUserDefaultGeoName(buffer, buffer_size);
    if (result > 0)
    {
      char utf8[2 * 4 + 1];
      common_wchar_to_utf8(utf8, sizeof(utf8), buffer, 2);
      return utf8;
    }
  }
#endif

  // Generic codepath: Check the locales.
  // Might be entirely unrelated to someone's actual country (for instance someone in a
  // non-English-speaking country using en-US), but could also be a perfect match.
  for (const std::string& locale : GetPreferredLocales())
  {
    std::string country_code;
    if (TryParseCountryCode(locale, &country_code))
      return country_code;
  }

  return "";
}

// False when the host gives no country the Wii knows
static bool ComputeDefaultCountry(u8* country_out)
{
  // clang-format off
  // Same order as in Wii SYSCONF
  static constexpr std::string_view COUNTRIES[178] = {
    "--", "JP", "--", "--", "--", "--", "--", "--", "AI", "AG", "AR", "AW", "BS", "BB", "BZ", "BO",
    "BR", "VG", "CA", "KY", "CL", "CO", "CR", "DM", "DO", "EC", "SV", "GF", "GD", "GP", "GT", "GY",
    "HT", "HN", "JM", "MQ", "MX", "MS", "AN", "NI", "PA", "PY", "PE", "KN", "LC", "VC", "SR", "TT",
    "TC", "US", "UY", "VI", "VE", "--", "--", "--", "--", "--", "--", "--", "--", "--", "--", "--",
    "AL", "AU", "AT", "BE", "BA", "BW", "BG", "HR", "CY", "CZ", "DK", "EE", "FI", "FR", "DE", "GR",
    "HU", "IS", "IE", "IT", "LV", "LS", "LI", "LT", "LU", "MK", "MT", "ME", "MZ", "NA", "NL", "NZ",
    "NO", "PL", "PT", "RO", "RU", "RS", "SK", "SI", "ZA", "ES", "SZ", "SE", "CH", "TR", "GB", "ZM",
    "ZW", "AZ", "MR", "ML", "NE", "TD", "SD", "ER", "DJ", "SO", "--", "--", "--", "--", "--", "--",
    "TW", "--", "--", "--", "--", "--", "--", "--", "KR", "--", "--", "--", "--", "--", "--", "--",
    "HK", "MO", "--", "--", "--", "--", "--", "--", "ID", "SG", "TH", "PH", "MY", "--", "--", "--",
    "CN", "--", "--", "--", "--", "--", "--", "--", "AE", "IN", "EG", "OM", "QA", "KW", "SA", "SY",
    "BH", "JO",
  };
  // clang-format on

  std::string country = ComputeDefaultCountryCode();

  // Netherlands Antilles was split into three new codes after the release of the Wii
  if (country == "BQ" || country == "CW" || country == "SX")
    country = "AN";

  for (size_t i = 0; i < ARRAY_SIZE(COUNTRIES); i++)
  {
    if (COUNTRIES[i] == country)
    {
      *country_out = static_cast<u8>(i);
      return true;
    }
  }
  return false;
}

// From the default country, which always has a value (the fallback when the host gives none)
static DiscIO::Region ComputeDefaultRegion()
{
  const DiscIO::Region region = DiscIO::SysConfCountryToRegion(GetDefaultCountry());
  ASSERT(region != DiscIO::Region::Unknown);
  return region;
}

DiscIO::Language GetDefaultLanguage()
{
  static const DiscIO::Language language = ComputeDefaultLanguage();
  return language;
}

static u8 ComputeDefaultCountryOrFallback()
{
  constexpr u8 FALLBACK_COUNTRY = 0x6c;  // Switzerland, as per Dolphin tradition
  u8 country;
  return ComputeDefaultCountry(&country) ? country : FALLBACK_COUNTRY;
}

u8 GetDefaultCountry()
{
  static const u8 country = ComputeDefaultCountryOrFallback();
  return country;
}

DiscIO::Region GetDefaultRegion()
{
  static const DiscIO::Region region = ComputeDefaultRegion();
  return region;
}

}  // namespace Config
