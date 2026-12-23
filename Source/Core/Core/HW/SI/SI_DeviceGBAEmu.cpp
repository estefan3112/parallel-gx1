// Copyright 2021 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#ifdef HAS_LIBMGBA

#include "Core/HW/SI/SI_DeviceGBAEmu.h"

#include <vector>

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/HW/GBACore.h"
#include "Core/HW/GBAPad.h"
#include "Core/HW/SI/SI.h"
#include "Core/HW/SI/SI_DeviceGCController.h"
#include "Core/HW/SystemTimers.h"
#include "Core/Host.h"
#include "Core/System.h"

namespace SerialInterface
{
static s64 GetSyncInterval(const system_timers_t* timers)
{
  return st_ticks_per_second(timers) / 1000;
}

CSIDevice_GBAEmu::CSIDevice_GBAEmu(Core::System& system, SIDevices device, int device_number)
    : ISIDevice(system, SIDeviceClass::GBAEmu, device, device_number)
{
  m_core = new HW::GBA::Core(system, m_device_number);
  m_core->Start(ct_ticks(&system.GetCoreTiming()));
  si_schedule_event(&system.GetSerialInterface(), m_device_number,
                    GetSyncInterval(&system.GetSystemTimers()), 0);
}

CSIDevice_GBAEmu::~CSIDevice_GBAEmu()
{
  si_remove_event(&m_system.GetSerialInterface(), m_device_number);
  m_core->Stop();
  delete m_core;
  m_core = nullptr;
}

int CSIDevice_GBAEmu::RunBuffer(u8* buffer, int request_length)
{
  switch (m_next_action)
  {
  case NextAction::SendCommand:
  {
#ifdef _DEBUG
    NOTICE_LOG(SERIALINTERFACE, "%d cmd %02x [> %02x%02x%02x%02x]", m_device_number, buffer[0],
               buffer[1], buffer[2], buffer[3], buffer[4]);
#endif
    m_last_cmd = static_cast<EBufferCommands>(buffer[0]);
    m_timestamp_sent = ct_ticks(&m_system.GetCoreTiming());
    m_core->SendJoybusCommand(m_timestamp_sent, TransferInterval(), buffer, m_keys);

    serial_interface_t* const si = &m_system.GetSerialInterface();
    si_remove_event(si, m_device_number);
    si_schedule_event(si, m_device_number,
                      TransferInterval() + GetSyncInterval(&m_system.GetSystemTimers()), 0);
    for (int i = 0; i < MAX_SI_CHANNELS; ++i)
    {
      if (i == m_device_number || si_device_type(si, i) != GetDeviceType())
        continue;
      si_remove_event(si, i);
      si_schedule_event(si, i, 0, static_cast<u64>(TransferInterval()));
    }

    m_next_action = NextAction::WaitTransferTime;
    [[fallthrough]];
  }

  case NextAction::WaitTransferTime:
  {
    const int elapsed_time =
        static_cast<int>(ct_ticks(&m_system.GetCoreTiming()) - m_timestamp_sent);
    // Tell SI to ask again after TransferInterval() cycles
    if (TransferInterval() > elapsed_time)
      return 0;
    m_next_action = NextAction::ReceiveResponse;
    [[fallthrough]];
  }

  case NextAction::ReceiveResponse:
  {
    m_next_action = NextAction::SendCommand;
    const auto response_length = m_core->GetJoybusResponse(buffer);
    if (response_length == 0)
      return -1;

#ifdef _DEBUG
    const Common::Log::LogLevel log_level =
        (m_last_cmd == EBufferCommands::CMD_STATUS || m_last_cmd == EBufferCommands::CMD_RESET) ?
            Common::Log::LogLevel::LERROR :
            Common::Log::LogLevel::LWARNING;
    GENERIC_LOG(Common::Log::LogType::SERIALINTERFACE, log_level,
                "%d                              [< %02x%02x%02x%02x%02x] (%d)", m_device_number,
                buffer[0], buffer[1], buffer[2], buffer[3], buffer[4],
                static_cast<int>(response_length));
#endif

    return response_length;
  }
  }

  // This should never happen, but appease MSVC which thinks it might.
  ERROR_LOG(SERIALINTERFACE, "Unknown state %d\n", static_cast<int>(m_next_action));
  return -1;
}

int CSIDevice_GBAEmu::TransferInterval()
{
  return SIDevice_GetGBATransferTime(&m_system.GetSystemTimers(), m_last_cmd);
}

DataResponse CSIDevice_GBAEmu::GetData(u32& hi, u32& low)
{
  GCPadStatus pad_status = pad_get_gba_status(m_device_number);

  static const PadButton buttons_map[10] = {
      PadButton::PAD_BUTTON_A,      // A
      PadButton::PAD_BUTTON_B,      // B
      PadButton::PAD_TRIGGER_Z,     // Select
      PadButton::PAD_BUTTON_START,  // Start
      PadButton::PAD_BUTTON_RIGHT,  // Right
      PadButton::PAD_BUTTON_LEFT,   // Left
      PadButton::PAD_BUTTON_UP,     // Up
      PadButton::PAD_BUTTON_DOWN,   // Down
      PadButton::PAD_TRIGGER_R,     // R
      PadButton::PAD_TRIGGER_L,     // L
  };

  m_keys = 0;
  for (size_t i = 0; i < sizeof(buttons_map) / sizeof(buttons_map[0]); ++i)
    m_keys |= static_cast<u16>(static_cast<bool>((pad_status.button & buttons_map[i]))) << i;

  // Use X button as a reset signal for NetPlay/Movies
  if (pad_status.button & PadButton::PAD_BUTTON_X)
    m_core->Reset();

  return DataResponse::NoData;
}

void CSIDevice_GBAEmu::SendCommand(u32 command, u8 poll)
{
}

void CSIDevice_GBAEmu::DoState(pointer_wrap_t* p)
{
  POINTER_WRAP_DO(p, m_next_action);
  POINTER_WRAP_DO(p, m_last_cmd);
  POINTER_WRAP_DO(p, m_timestamp_sent);
  POINTER_WRAP_DO(p, m_keys);
  m_core->DoState(p);
}

void CSIDevice_GBAEmu::OnEvent(u64 userdata, s64 cycles_late)
{
  m_core->SyncJoybus(ct_ticks(&m_system.GetCoreTiming()) + userdata, m_keys);

  const auto num_cycles = userdata + GetSyncInterval(&m_system.GetSystemTimers());
  si_schedule_event(&m_system.GetSerialInterface(), m_device_number, num_cycles, 0);
}
}  // namespace SerialInterface
#endif  // HAS_LIBMGBA
