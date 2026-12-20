// Copyright 2014 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/PowerPC/Jit64Common/TrampolineCache.h"

#include "Common/CommonTypes.h"
#include "Common/JitRegister.h"
#include "Common/MsgHandler.h"
#include "Common/x64Emitter.h"
#include "Core/PowerPC/Jit64Common/TrampolineInfo.h"

#ifdef _WIN32
#include <windows.h>
#endif


void TrampolineCache::ClearCodeSpace()
{
  common_x64_block_clear_code_space(&m_code);
}

const u8* TrampolineCache::GenerateTrampoline(const TrampolineInfo& info)
{
  if (info.read)
  {
    return GenerateReadTrampoline(info);
  }

  return GenerateWriteTrampoline(info);
}

const u8* TrampolineCache::GenerateReadTrampoline(const TrampolineInfo& info)
{
  if (common_x64_block_get_space_left(&m_code) < 1024)
    PanicAlert("Trampoline cache full");

  const u8* trampoline = common_x64_get_code_ptr(&m_code.emit);

  SafeLoadToReg(info.op_reg, info.op_arg, info.accessSize << 3, info.offset, info.registersInUse,
                info.signExtend, info.flags | SAFE_LOADSTORE_FORCE_SLOW_ACCESS);

  common_x64_jmp(&m_code.emit, info.start + info.len, false);

  common_jit_register(trampoline, common_x64_get_code_ptr(&m_code.emit), "JIT_ReadTrampoline_%x",
                      info.pc);
  return trampoline;
}

const u8* TrampolineCache::GenerateWriteTrampoline(const TrampolineInfo& info)
{
  if (common_x64_block_get_space_left(&m_code) < 1024)
    PanicAlert("Trampoline cache full");

  const u8* trampoline = common_x64_get_code_ptr(&m_code.emit);

  // Don't treat FIFO writes specially for now because they require a burst
  // check anyway.

  SafeWriteRegToReg(info.op_arg, info.op_reg, info.accessSize << 3, info.offset,
                    info.registersInUse, info.flags | SAFE_LOADSTORE_FORCE_SLOW_ACCESS);

  common_x64_jmp(&m_code.emit, info.start + info.len, false);

  common_jit_register(trampoline, common_x64_get_code_ptr(&m_code.emit), "JIT_WriteTrampoline_%x",
                      info.pc);
  return trampoline;
}
