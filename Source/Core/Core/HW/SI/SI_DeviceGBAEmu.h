// Copyright 2021 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#ifdef HAS_LIBMGBA

#include "Common/CommonTypes.h"
#include "Core/HW/SI/SI_Device.h"

namespace HW::GBA
{
class Core;
}  // namespace HW::GBA


namespace SerialInterface
{
class CSIDevice_GBAEmu final : public ISIDevice
{
public:
  CSIDevice_GBAEmu(Core::System& system, si_device_kind_t device, int device_number);
  ~CSIDevice_GBAEmu();

  int RunBuffer(u8* buffer, int request_length);
  int TransferInterval();
  DataResponse GetData(u32& hi, u32& low);
  void SendCommand(u32 command, u8 poll);
  void DoState(struct pointer_wrap* p);
  void OnEvent(u64 userdata, s64 cycles_late);

private:
  enum class NextAction
  {
    SendCommand,
    WaitTransferTime,
    ReceiveResponse
  };

  NextAction m_next_action = NextAction::SendCommand;
  EBufferCommands m_last_cmd{};
  u64 m_timestamp_sent = 0;
  u16 m_keys = 0;

  // made with the device and deleted with it
  HW::GBA::Core* m_core = nullptr;
};
}  // namespace SerialInterface
#endif  // HAS_LIBMGBA
