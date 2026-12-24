// Copyright 2009 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/DSP/DSPCodeUtil.h"

#include <cstdlib>
#include <cstring>
#include <string>

#include <cstdio>

#include "Common/CommonTypes.h"
#include "Common/FileUtil.h"
#include "Common/MsgHandler.h"
#include "Common/RFile.h"
#include "Common/Swap.h"

#include "Core/DSP/DSPDisassembler.h"

namespace DSP
{
static bool Disassemble(const u16* code, size_t size, bool line_numbers, std::string& text)
{
  if (!size)
    return false;

  AssemblerSettings settings;

  // These two prevent roundtripping.
  settings.show_hex = true;
  settings.show_pc = line_numbers;
  settings.ext_separator = '\'';
  settings.decode_names = true;
  settings.decode_registers = true;

  DSPDisassembler disasm(settings);
  bool success = disasm.Disassemble(code, size, text);
  return success;
}

bool DumpDSPCode(const u8* code_be, size_t size_in_bytes, u32 crc)
{
  char name[24];
  snprintf(name, sizeof(name), "DSP_UC_%08X", crc);
  const std::string root_name = std::string(common_file_user_path(D_DUMPDSP_IDX)) + name;
  const std::string binary_file = root_name + ".bin";
  const std::string text_file = root_name + ".txt";

  if (!filestream_write_file(binary_file.c_str(), code_be, size_in_bytes))
  {
    PanicAlert("Can't dump UCode to file '%s'!!", binary_file.c_str());
    return false;
  }

  // The disassembler works in native endian
  const size_t code_size = size_in_bytes / 2;
  u16* const code = static_cast<u16*>(malloc(code_size * sizeof(u16) + 1));
  if (!code)
    return false;
  for (size_t i = 0; i < code_size; i++)
    code[i] = common_read_be16(&code_be[i * 2]);

  std::string text;
  const bool disassembled = Disassemble(code, code_size, true, text);
  free(code);
  if (!disassembled)
    return false;

  return common_file_write_string(text_file.c_str(), text.data(), text.size());
}

}  // namespace DSP
