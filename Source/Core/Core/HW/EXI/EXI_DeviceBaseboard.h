// Copyright 2025 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"
#include "Common/RFile.h"
#include "Core/HW/EXI/EXI_Device.h"

namespace Core
{
class System;
}

namespace ExpansionInterface
{
void GenerateInterrupt(int flag);

class CEXIBaseboard final : public IEXIDevice
{
  // the base branches to its calls, private ones included
  friend class IEXIDevice;

public:
  explicit CEXIBaseboard(Core::System& system);
  ~CEXIBaseboard();

  void SetCS(int cs);
  bool IsInterruptSet();
  bool IsPresent() const;
  void DoState(struct pointer_wrap* p);
  void DMAWrite(u32 addr, u32 size);
  void DMARead(u32 addr, u32 size);

private:
  enum Command
  {
    BackupOffsetSet = 0x01,
    BackupWrite = 0x02,
    BackupRead = 0x03,

    DMAOffsetLengthSet = 0x05,

    ReadISR = 0x82,
    WriteISR = 0x83,
    ReadIMR = 0x86,
    WriteIMR = 0x87,

    WriteLANCNT = 0xFF,
  };

  u32 m_position = 0;
  u32 m_backup_dma_offset = 0;
  u32 m_backup_dma_length = 0;
  u8 m_command[4]{};
  u16 m_backup_offset = 0;
  RFILE* m_backup = nullptr;

protected:
  void TransferByte(u8& byte);
};
}  // namespace ExpansionInterface
