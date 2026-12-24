// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HLE/HLE_OS.h"
#include <encodings/shiftjis.h>

#include <bit>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/StringUtil.h"
#include "Common/ValueText.h"
#include "Core/Core.h"
#include "Core/HLE/HLE_VarArgs.h"
#include "Core/PowerPC/MMU.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/System.h"

namespace HLE_OS
{
enum class ParameterType : bool
{
  ParameterList = false,
  VariableArgumentList = true
};

static std::string GetStringVA(Core::System& system, u32 str_reg = 3,
                               ParameterType parameter_type = ParameterType::ParameterList);

void HLE_OSPanic()
{
  auto& system = Core::System::GetInstance();
  auto& ppc_state = system.GetPPCState();

  std::string error = GetStringVA(system);
  std::string msg = GetStringVA(system, 5);

  if (!error.empty() && error.back() == '\n')
    error.pop_back();
  if (!msg.empty() && msg.back() == '\n')
    msg.pop_back();

  PanicAlert("OSPanic: %s: %s", error.c_str(), msg.c_str());
  ERROR_LOG(OSREPORT_HLE, "%08x->%08x| OSPanic: %s: %s", LR(ppc_state), ppc_state.pc, error.c_str(),
            msg.c_str());

  ppc_state.npc = LR(ppc_state);
}

// Generalized function for printing formatted string.
static void HLE_GeneralDebugPrint(ParameterType parameter_type)
{
  auto& system = Core::System::GetInstance();
  const auto& ppc_state = system.GetPPCState();

  std::string report_message;

  // Is gpr3 pointing to a pointer (including nullptr) rather than an ASCII string
  if (mmu_host_is_ram_address(ppc_state.gpr[3]) &&
      (mmu_host_is_ram_address(mmu_host_read_u32(ppc_state.gpr[3])) ||
       mmu_host_read_u32(ppc_state.gpr[3]) == 0))
  {
    if (mmu_host_is_ram_address(ppc_state.gpr[4]))
    {
      // ___blank(void* this, const char* fmt, ...);
      report_message = GetStringVA(system, 4, parameter_type);
    }
    else
    {
      // ___blank(void* this, int log_type, const char* fmt, ...);
      report_message = GetStringVA(system, 5, parameter_type);
    }
  }
  else
  {
    if (mmu_host_is_ram_address(ppc_state.gpr[3]))
    {
      // ___blank(const char* fmt, ...);
      report_message = GetStringVA(system, 3, parameter_type);
    }
    else
    {
      // ___blank(int log_type, const char* fmt, ...);
      report_message = GetStringVA(system, 4, parameter_type);
    }
  }

  if (!report_message.empty() && report_message.back() == '\n')
    report_message.pop_back();

  NOTICE_LOG(OSREPORT_HLE, "%08x->%08x| %s", LR(ppc_state), ppc_state.pc,
             common_sjis_to_utf8_text(report_message.data(), report_message.size()).str);
}

// Generalized function for printing formatted string using parameter list.
void HLE_GeneralDebugPrint()
{
  HLE_GeneralDebugPrint(ParameterType::ParameterList);
}

// Generalized function for printing formatted string using va_list.
void HLE_GeneralDebugVPrint()
{
  HLE_GeneralDebugPrint(ParameterType::VariableArgumentList);
}

// __write_console(int fd, const void* buffer, const u32* size)
void HLE_write_console()
{
  auto& system = Core::System::GetInstance();
  const auto& ppc_state = system.GetPPCState();

  std::string report_message = GetStringVA(system, 4);
  if (mmu_host_is_ram_address(ppc_state.gpr[5]))
  {
    const u32 size = mmu_read_u32(&system.GetMMU(), ppc_state.gpr[5]);
    if (size > report_message.size())
      WARN_LOG(OSREPORT_HLE, "__write_console uses an invalid size of %#010x", size);
    else if (size == 0)
      WARN_LOG(OSREPORT_HLE, "__write_console uses a size of zero");
    else
      report_message = report_message.substr(0, size);
  }
  else
  {
    ERROR_LOG(OSREPORT_HLE, "__write_console uses an unreachable size pointer");
  }

  if (!report_message.empty() && report_message.back() == '\n')
    report_message.pop_back();

  NOTICE_LOG(OSREPORT_HLE, "%08x->%08x| %s", LR(ppc_state), ppc_state.pc,
             common_sjis_to_utf8_text(report_message.data(), report_message.size()).str);
}

// Log (v)dprintf message if fd is 1 (stdout) or 2 (stderr)
static void HLE_LogDPrint(ParameterType parameter_type)
{
  auto& system = Core::System::GetInstance();
  const auto& ppc_state = system.GetPPCState();

  if (ppc_state.gpr[3] != 1 && ppc_state.gpr[3] != 2)
    return;

  std::string report_message = GetStringVA(system, 4, parameter_type);
  if (!report_message.empty() && report_message.back() == '\n')
    report_message.pop_back();
  NOTICE_LOG(OSREPORT_HLE, "%08x->%08x| %s", LR(ppc_state), ppc_state.pc,
             common_sjis_to_utf8_text(report_message.data(), report_message.size()).str);
}

// Log dprintf message
//  -> int dprintf(int fd, const char* format, ...);
void HLE_LogDPrint()
{
  HLE_LogDPrint(ParameterType::ParameterList);
}

// Log vdprintf message
//  -> int vdprintf(int fd, const char* format, va_list ap);
void HLE_LogVDPrint()
{
  HLE_LogDPrint(ParameterType::VariableArgumentList);
}

// Log (v)fprintf message if FILE is stdout or stderr
static void HLE_LogFPrint(ParameterType parameter_type)
{
  auto& system = Core::System::GetInstance();
  const auto& ppc_state = system.GetPPCState();

  // The structure FILE is implementation defined.
  // Both libogc and Dolphin SDK seem to store the fd at the same address.
  int fd = -1;
  if (mmu_host_is_ram_address(ppc_state.gpr[3]) && mmu_host_is_ram_address(ppc_state.gpr[3] + 0xF))
  {
    // The fd is stored as a short at FILE+0xE.
    fd = static_cast<short>(mmu_host_read_u16(ppc_state.gpr[3] + 0xE));
  }
  if (fd != 1 && fd != 2)
  {
    // On RVL SDK it seems stored at FILE+0x2.
    fd = static_cast<short>(mmu_host_read_u16(ppc_state.gpr[3] + 0x2));
  }
  if (fd != 1 && fd != 2)
    return;

  std::string report_message = GetStringVA(system, 4, parameter_type);
  if (!report_message.empty() && report_message.back() == '\n')
    report_message.pop_back();
  NOTICE_LOG(OSREPORT_HLE, "%08x->%08x| %s", LR(ppc_state), ppc_state.pc,
             common_sjis_to_utf8_text(report_message.data(), report_message.size()).str);
}

// Log fprintf message
//  -> int fprintf(FILE* stream, const char* format, ...);
void HLE_LogFPrint()
{
  HLE_LogFPrint(ParameterType::ParameterList);
}

// Log vfprintf message
//  -> int vfprintf(FILE* stream, const char* format, va_list ap);
void HLE_LogVFPrint()
{
  HLE_LogFPrint(ParameterType::VariableArgumentList);
}

u32 HLEPrintArgs::GetU32()
{
  return m_va_list->GetArgT<u32>();
}

u64 HLEPrintArgs::GetU64()
{
  return m_va_list->GetArgT<u64>();
}

double HLEPrintArgs::GetF64()
{
  return m_va_list->GetArgT<double>();
}

std::string HLEPrintArgs::GetString(const u32* max_length)
{
  if (max_length && *max_length == 0)
    return std::string();
  return mmu_host_get_string(m_va_list->GetArgT<u32>(), max_length ? *max_length : 0);
}

std::u16string HLEPrintArgs::GetU16String(const u32* max_length)
{
  if (max_length && *max_length == 0)
    return std::u16string();
  return mmu_host_get_u16string(m_va_list->GetArgT<u32>(), max_length ? *max_length : 0);
}

// Appends @text, padded with spaces to @width (to its left, or its right when @left).
// UTF-16 text as the Shift-JIS a game prints
static std::string UTF16ToShiftJIS(std::u16string_view text)
{
  // UTF-8 takes three bytes a unit at most, and Shift-JIS no more than the UTF-8
  const size_t size = text.size() * 3 + 1;
  char* const utf8 = static_cast<char*>(malloc(size * 2));
  if (!utf8)
    return {};
  char* const sjis = utf8 + size;
  const size_t utf8_length =
      common_utf16_to_utf8(utf8, size, reinterpret_cast<const uint16_t*>(text.data()), text.size());
  const size_t sjis_length = utf8_to_sjis(sjis, size, utf8, utf8_length);
  std::string result(sjis, sjis_length);
  free(utf8);
  return result;
}

static void AppendPadded(std::string& result, std::string_view text, u32 width, bool left)
{
  const size_t pad = width > text.size() ? width - text.size() : 0;
  if (!left)
    result.append(pad, ' ');
  result += text;
  if (left)
    result.append(pad, ' ');
}

// Appends @value formatted by the host's printf with @spec (the guest's flags, width and
// precision) and @conversion; on the stack unless the guest asked for a wider field.
template <typename T>
static void AppendFormatted(std::string& result, const char* spec, const char* conversion, T value)
{
  char format[64];
  char text[256];
  snprintf(format, sizeof(format), "%s%s", spec, conversion);
  const int n = snprintf(text, sizeof(text), format, value);
  if (n < 0)
    return;
  if (static_cast<size_t>(n) < sizeof(text))
  {
    result.append(text, static_cast<size_t>(n));
    return;
  }
  const size_t at = result.size();
  result.resize(at + static_cast<size_t>(n) + 1);
  snprintf(&result[at], static_cast<size_t>(n) + 1, format, value);
  result.resize(at + static_cast<size_t>(n));
}

static std::string GetStringVA(Core::System& system, u32 str_reg, ParameterType parameter_type)
{
  auto& ppc_state = system.GetPPCState();

  std::string string = mmu_host_get_string(ppc_state.gpr[str_reg], 0);
  // on the stack: a VAListStruct is held as the VAList it is
  HLE::SystemVABI::VAList ap = parameter_type == ParameterType::VariableArgumentList ?
                                   HLE::SystemVABI::VAListStruct(ppc_state.gpr[str_reg + 1]) :
                                   HLE::SystemVABI::VAList(ppc_state.gpr[1] + 0x8, str_reg + 1);

  HLEPrintArgs args(&ap);
  return GetStringVA(&args, string);
}

std::string GetStringVA(HLEPrintArgs* args, std::string_view string)
{
  std::string result;
  for (size_t i = 0; i < string.size(); ++i)
  {
    if (string[i] != '%')
    {
      result += string[i];
      continue;
    }

    const size_t formatting_start_position = i;
    ++i;
    if (i < string.size() && string[i] == '%')
    {
      result += '%';
      continue;
    }

    bool left_justified_flag = false;
    bool sign_prepended_flag = false;
    bool space_prepended_flag = false;
    bool alternative_form_flag = false;
    bool padding_zeroes_flag = false;
    while (i < string.size())
    {
      if (string[i] == '-')
        left_justified_flag = true;
      else if (string[i] == '+')
        sign_prepended_flag = true;
      else if (string[i] == ' ')
        space_prepended_flag = true;
      else if (string[i] == '#')
        alternative_form_flag = true;
      else if (string[i] == '0')
        padding_zeroes_flag = true;
      else
        break;
      ++i;
    }

    // false when the guest gives none
    const auto take_field_or_precision = [&](bool* left_justified_flag_ptr, u32* out) -> bool {
      if (i >= string.size())
        return false;

      if (string[i] == '*')
      {
        ++i;
        const s32 result_tmp = std::bit_cast<s32>(args->GetU32());
        if (result_tmp >= 0)
        {
          *out = static_cast<u32>(result_tmp);
          return true;
        }

        if (left_justified_flag_ptr)
        {
          // field width; this results in positive field width and left_justified flag set
          *left_justified_flag_ptr = true;
          *out = static_cast<u32>(-static_cast<s64>(result_tmp));
          return true;
        }

        // precision; this is ignored
        return false;
      }

      size_t start = i;
      while (i < string.size() && string[i] >= '0' && string[i] <= '9')
        ++i;
      if (start != i)
      {
        while (start < i && string[start] == '0')
          ++start;
        if (start == i)
        {
          *out = 0;
          return true;
        }
        uint64_t result_tmp = 0;
        const std::string tmp(string, start, i - start);
        if (common_value_parse_unsigned(tmp.c_str(), 10, UINT32_MAX, &result_tmp))
        {
          *out = static_cast<u32>(result_tmp);
          return true;
        }
      }

      return false;
    };

    u32 field_width = 0;
    const bool has_field_width = take_field_or_precision(&left_justified_flag, &field_width);
    if (!has_field_width)
      field_width = 0;
    u32 precision = 0;
    bool has_precision = false;
    if (i < string.size() && string[i] == '.')
    {
      ++i;
      if (!take_field_or_precision(nullptr, &precision))
        precision = 0;
      has_precision = true;
    }

    enum class LengthModifier
    {
      None,
      hh,
      h,
      l,
      ll,
      L,
    };
    auto length_modifier = LengthModifier::None;

    if (i < string.size() && (string[i] == 'h' || string[i] == 'l' || string[i] == 'L'))
    {
      ++i;
      if (i < string.size() && string[i - 1] == 'h' && string[i] == 'h')
      {
        ++i;
        length_modifier = LengthModifier::hh;
      }
      else if (i < string.size() && string[i - 1] == 'l' && string[i] == 'l')
      {
        ++i;
        length_modifier = LengthModifier::ll;
      }
      else if (string[i - 1] == 'h')
      {
        length_modifier = LengthModifier::h;
      }
      else if (string[i - 1] == 'l')
      {
        length_modifier = LengthModifier::l;
      }
      else if (string[i - 1] == 'L')
      {
        length_modifier = LengthModifier::L;
      }
    }

    if (i >= string.size())
    {
      // not a valid formatting string, print the formatting string as-is
      result += string.substr(formatting_start_position);
      break;
    }

    const char format_specifier = string[i];
    // the guest's flags, width and precision, as a host printf spec without its conversion
    char spec[48];
    const auto build_spec = [&](bool alternative_allowed, bool precision_allowed) {
      int n = snprintf(spec, sizeof(spec), "%%%s%s%s%s%s", left_justified_flag ? "-" : "",
                       sign_prepended_flag ? "+" : "", space_prepended_flag ? " " : "",
                       alternative_allowed && alternative_form_flag ? "#" : "",
                       padding_zeroes_flag ? "0" : "");
      if (has_field_width)
        n += snprintf(spec + n, sizeof(spec) - n, "%u", field_width);
      if (precision_allowed && has_precision)
        snprintf(spec + n, sizeof(spec) - n, ".%u", precision);
    };
    switch (format_specifier)
    {
    case 's':
    {
      if (length_modifier == LengthModifier::l)
      {
        // This is a bit of a mess... wchar_t could be 16 bits or 32 bits per character depending
        // on the software. Retail software seems usually to use 16 bits and homebrew 32 bits, but
        // that's really just a guess. Ideally we can figure out a way to autodetect this, but if
        // not we should probably just expose a setting for it in the debugger somewhere. For now
        // we just assume 16 bits.
        AppendPadded(result,
                     UTF16ToShiftJIS(args->GetU16String(has_precision ? &precision : nullptr)),
                     field_width, left_justified_flag);
      }
      else
      {
        AppendPadded(result, args->GetString(has_precision ? &precision : nullptr), field_width,
                     left_justified_flag);
      }
      break;
    }
    case 'c':
    {
      const s32 value = std::bit_cast<s32>(args->GetU32());
      if (length_modifier == LengthModifier::l)
      {
        // Same problem as with wide strings here.
        const char16_t wide_char = static_cast<char16_t>(value);
        AppendPadded(result, UTF16ToShiftJIS(std::u16string_view(&wide_char, 1)), field_width,
                     left_justified_flag);
      }
      else
      {
        const char c = static_cast<char>(value);
        AppendPadded(result, std::string_view(&c, 1), field_width, left_justified_flag);
      }
      break;
    }
    case 'd':
    case 'i':
    {
      build_spec(false, true);
      if (length_modifier == LengthModifier::ll)
      {
        const s64 value = std::bit_cast<s64>(args->GetU64());
        AppendFormatted(result, spec, PRId64, value);
      }
      else
      {
        s32 value = std::bit_cast<s32>(args->GetU32());
        if (length_modifier == LengthModifier::h)
          value = static_cast<s16>(value);
        else if (length_modifier == LengthModifier::hh)
          value = static_cast<s8>(value);
        AppendFormatted(result, spec, PRId32, value);
      }
      break;
    }
    case 'o':
    case 'x':
    case 'X':
    case 'u':
    {
      build_spec(format_specifier != 'u', true);
      const bool upper = format_specifier == 'X';
      if (length_modifier == LengthModifier::ll)
      {
        const u64 value = args->GetU64();
        const char* const conversion = format_specifier == 'o' ? PRIo64 :
                                       format_specifier == 'u' ? PRIu64 :
                                       upper                   ? PRIX64 :
                                                                 PRIx64;
        AppendFormatted(result, spec, conversion, value);
      }
      else
      {
        u32 value = args->GetU32();
        if (length_modifier == LengthModifier::h)
          value = static_cast<u16>(value);
        else if (length_modifier == LengthModifier::hh)
          value = static_cast<u8>(value);
        const char* const conversion = format_specifier == 'o' ? PRIo32 :
                                       format_specifier == 'u' ? PRIu32 :
                                       upper                   ? PRIX32 :
                                                                 PRIx32;
        AppendFormatted(result, spec, conversion, value);
      }
      break;
    }
    case 'f':
    case 'F':
    case 'e':
    case 'E':
    case 'a':
    case 'A':
    case 'g':
    case 'G':
    {
      build_spec(true, true);
      const char conversion[2] = {format_specifier, '\0'};
      AppendFormatted(result, spec, conversion, args->GetF64());
      break;
    }
    case 'n':
      // %n doesn't output anything, so the result variable is untouched
      // the actual PPC function will take care of the memory write
      break;
    case 'p':
    {
      build_spec(false, false);
      AppendFormatted(result, spec, PRIx32, args->GetU32());
      break;
    }
    default:
      // invalid conversion specifier, print the formatting string as-is
      result += string.substr(formatting_start_position, formatting_start_position - i + 1);
      break;
    }
  }

  return result;
}

}  // namespace HLE_OS
