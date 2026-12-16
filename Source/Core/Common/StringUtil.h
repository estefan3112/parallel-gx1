// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <charconv>
#include <concepts>
#include <cstdarg>
#include <cstddef>
#include <cstdlib>
#include <limits>
#include <locale>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "Common/CommonTypes.h"
#include "Common/TypeUtils.h"
#include "Common/ValueText.h"

std::string StringFromFormat(const char* format, ...) DOLPHIN_PRINTF_ATTR(1, 2);

// Cheap!
bool CharArrayFromFormatV(char* out, int outsize, const char* format, va_list args);

/* In the C locale, whatever the frontend set: for text that is stored. */
template <size_t Count>
inline void CharArrayFromFormat(char (&out)[Count], const char* format, ...)
    DOLPHIN_PRINTF_ATTR(2, 3);
template <size_t Count>
inline void CharArrayFromFormat(char (&out)[Count], const char* format, ...)
{
  va_list args;
  va_start(args, format);
  CharArrayFromFormatV(out, Count, format, args);
  va_end(args);
}

// Good
std::string ArrayToString(const u8* data, u32 size, int line_len = 20, bool spaces = true);

std::string_view StripWhitespace(std::string_view s);
std::string_view StripSpaces(std::string_view s);

std::string ReplaceAll(std::string result, std::string_view src, std::string_view dest);

void TruncateToCString(std::string* s);

// The TryParse forms read a terminated string; those taking a std::string read its text.
bool TryParse(const char* str, bool* output);

template <typename T>
requires(std::is_integral_v<T> || (std::is_enum_v<T> && !Common::BooleanEnum<T>))
bool TryParse(const char* str, T* output, int base = 0)
{
  using LimitsType = typename std::conditional_t<std::is_enum_v<T>, std::underlying_type<T>,
                                                 std::common_type<T>>::type;
  // Unsigned types read as a u64, anything else (enums included) as an s64
  if constexpr (std::is_unsigned_v<T>)
  {
    uint64_t value;
    if (!common_value_parse_unsigned(str, base, std::numeric_limits<LimitsType>::max(), &value))
      return false;
    *output = static_cast<T>(value);
  }
  else
  {
    constexpr int64_t min = static_cast<int64_t>(std::numeric_limits<LimitsType>::min());
    constexpr int64_t max =
        static_cast<uint64_t>(std::numeric_limits<LimitsType>::max()) > uint64_t(INT64_MAX) ?
            INT64_MAX :
            static_cast<int64_t>(std::numeric_limits<LimitsType>::max());
    int64_t value;
    if (!common_value_parse_signed(str, base, min, max, &value))
      return false;
    *output = static_cast<T>(value);
  }
  return true;
}

template <Common::BooleanEnum T>
bool TryParse(const char* str, T* output)
{
  bool value;
  if (!TryParse(str, &value))
    return false;

  *output = static_cast<T>(value);
  return true;
}

/* A decimal number with '.' or ',' as the decimal separator, whatever the host locale is; the
 * whole string must be the number. */
bool TryParse(const char* str, float* output);
bool TryParse(const char* str, double* output);

template <typename T>
bool TryParse(const std::string& str, T* output)
{
  return TryParse(str.c_str(), output);
}

template <typename T>
requires(std::is_integral_v<T> || (std::is_enum_v<T> && !Common::BooleanEnum<T>))
bool TryParse(const std::string& str, T* output, int base)
{
  return TryParse(str.c_str(), output, base);
}

std::string ValueToString(u16 value);
std::string ValueToString(u32 value);
std::string ValueToString(u64 value);
std::string ValueToString(float value);
std::string ValueToString(double value);
std::string ValueToString(int value);
std::string ValueToString(s64 value);
std::string ValueToString(bool value);
std::string ValueToString(Common::Enum auto value)
{
  return ValueToString(std::to_underlying(value));
}

// Generates an hexdump-like representation of a binary data blob.
std::string HexDump(const u8* data, size_t size);

namespace Common
{
std::from_chars_result FromChars(std::string_view sv, std::integral auto& value, int base = 10)
{
  const char* const first = sv.data();
  const char* const last = first + sv.size();
  return std::from_chars(first, last, value, base);
}
std::from_chars_result FromChars(std::string_view sv, std::floating_point auto& value,
                                 std::chars_format fmt = std::chars_format::general)
{
  const char* const first = sv.data();
  const char* const last = first + sv.size();
  return std::from_chars(first, last, value, fmt);
}
}  // namespace Common

std::vector<std::string> SplitString(const std::string& str, char delim);

// Splits subject at delim into count parts; false, with parts unspecified, unless subject holds
// exactly count - 1 delims.
bool SplitStringIntoArray(std::string_view subject, char delim, std::string_view* parts,
                          std::size_t count);

// "C:/Windows/winhelp.exe" to "C:/Windows/", "winhelp", ".exe"
// This requires forward slashes to be used for the path separators, even on Windows.
bool SplitPath(std::string_view full_path, std::string* path, std::string* filename,
               std::string* extension);

// Converts the path separators of a path into forward slashes on Windows, which is assumed to be
// true for paths at various places in the codebase.
void UnifyPathSeparators(std::string& path);
std::string WithUnifiedPathSeparators(std::string path);

// Extracts just the filename (including extension) from a full path.
// This requires forward slashes to be used for the path separators, even on Windows.
std::string PathToFileName(std::string_view path);

void StringPopBackIf(std::string* s, char c);

std::string CP1252ToUTF8(std::string_view input);
std::string SHIFTJISToUTF8(std::string_view input);
std::string UTF8ToSHIFTJIS(std::string_view input);
std::string WStringToUTF8(std::wstring_view input);
std::string UTF16ToUTF8(std::u16string_view input);
std::u16string UTF8ToUTF16(std::string_view input);

#ifdef _WIN32

std::wstring UTF8ToWString(std::string_view str);

#ifdef _UNICODE
inline std::wstring UTF8ToTStr(std::string_view str)
{
  return UTF8ToWString(str);
}
#else
inline std::string UTF8ToTStr(std::string_view str)
{
  return str;
}
#endif

#endif

namespace Common
{
/// Returns whether a character is printable, i.e. whether 0x20 <= c <= 0x7e is true.
/// Use this instead of calling std::isprint directly to ensure
/// the C locale is being used and to avoid possibly undefined behaviour.
inline bool IsPrintableCharacter(char c)
{
  return std::isprint(c, std::locale::classic());
}

inline bool IsAlnum(char c)
{
  return std::isalnum(c, std::locale::classic());
}

inline bool IsUpper(char c)
{
  return std::isupper(c, std::locale::classic());
}

inline bool IsXDigit(char c)
{
  return std::isxdigit(c /* no locale needed */) != 0;
}

inline char ToLower(char ch)
{
  return std::tolower(ch, std::locale::classic());
}

inline char ToUpper(char ch)
{
  return std::toupper(ch, std::locale::classic());
}

void ToLower(std::string* str);
void ToUpper(std::string* str);
bool CaseInsensitiveEquals(std::string_view a, std::string_view b);

// 'std::less'-like comparison function object type for case-insensitive strings.
struct CaseInsensitiveLess
{
  using is_transparent = void;  // Allow heterogeneous lookup.
  bool operator()(std::string_view a, std::string_view b) const;
};

std::string BytesToHexString(const u8* bytes, size_t size);
}  // namespace Common
