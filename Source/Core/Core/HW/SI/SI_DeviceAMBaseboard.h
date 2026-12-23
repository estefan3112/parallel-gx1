// Copyright 2025 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Core/HW/MagCard/MagneticCardReader.h"
#include "Core/HW/SI/SI.h"
#include "Core/HW/SI/SI_Device.h"
#include "Core/HW/Triforce/IOPorts.h"

namespace Triforce
{
class JVSIOBoard;
class SerialDevice;
}  // namespace Triforce

namespace SerialInterface
{

// Triforce (GC-AM) baseboard
class CSIDevice_AMBaseboard final : public ISIDevice
{
public:
  CSIDevice_AMBaseboard(Core::System& system, si_device_kind_t device, int device_number);
  ~CSIDevice_AMBaseboard();

  int RunBuffer(u8* buffer, int request_length);

  DataResponse GetData(u32& hi, u32& low);

  void SendCommand(u32 command, u8 poll);

  void DoState(struct pointer_wrap*);

private:
  static constexpr u32 RESPONSE_SIZE = SI_BUFFER_SIZE;

  // Reply has to be delayed due a bug in the parser
  u8 m_response_buffers[2][RESPONSE_SIZE]{};
  u8 m_current_response_buffer_index = 0;

  Triforce::IOPorts m_io_ports;

  // the boards and devices made with the device, deleted with it
  Triforce::JVSIOBoard* m_jvs_io_board = nullptr;

  // Magnetic Card Reader
  MagCard::MagneticCardReader::Settings m_mag_card_settings;

  // Serial A
  Triforce::SerialDevice* m_serial_device_a = nullptr;

  // Serial B
  Triforce::SerialDevice* m_serial_device_b = nullptr;
};

}  // namespace SerialInterface
