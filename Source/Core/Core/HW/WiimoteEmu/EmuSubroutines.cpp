// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/WiimoteEmu/WiimoteEmu.h"

#include <retro_miscellaneous.h>

#include <cmath>
#include <cstring>
#include <iterator>
#include <utility>

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"

#include "Core/Core.h"
#include "Core/HW/Wiimote.h"
#include "Core/HW/WiimoteCommon/DataReport.h"

namespace WiimoteEmu
{
void Wiimote::HandleReportMode(const wm_output_mode_t& dr)
{
  if (!wm_is_data_mode(dr.mode))
  {
    // A real wiimote ignores the entire message if the mode is invalid.
    WARN_LOG(WIIMOTE, "Game requested invalid report mode: %#04x",
             (unsigned)dr.mode);
    return;
  }

  // TODO: A real wiimote sends a report immediately.
  // even on REPORT_CORE and continuous off when the buttons haven't changed.
  // But.. it is sent after the ACK

  m_reporting_continuous = dr.continuous;
  m_reporting_mode = dr.mode;

  if (dr.ack)
    SendAck(WM_OUTPUT_REPORT_MODE, WM_ERROR_NONE);
}

// Tests that we have enough bytes for the report before we run the handler.
template <typename T, typename H>
void Wiimote::InvokeHandler(H&& handler, const u8* data, u32 size)
{
  if (size < sizeof(T))
  {
    ERROR_LOG(WIIMOTE, "InvokeHandler: report: %#04x invalid size: %u", (unsigned)data[-1], size);
    return;
  }

  T report;
  std::memcpy(&report, data, sizeof(report));
  (this->*handler)(report);
}

void Wiimote::EventLinked()
{
  Reset();
}

void Wiimote::EventUnlinked()
{
  Reset();
}

void Wiimote::InterruptDataOutput(const u8* data, u32 size)
{
  if (size == 0)
  {
    ERROR_LOG(WIIMOTE, "OutputData: zero sized data");
    return;
  }

  const u8* const rpt = data + 1;
  const u32 rpt_size = size - 1;

  if (rpt_size == 0)
  {
    ERROR_LOG(WIIMOTE, "OutputData: zero sized report");
    return;
  }

  // WiiBrew:
  // In every single Output Report, bit 0 (0x01) of the first byte controls the Rumble feature.
  InvokeHandler<wm_output_rumble_t>(&Wiimote::HandleReportRumble, rpt, rpt_size);

  switch (data[0])
  {
  case WM_OUTPUT_RUMBLE:
    // This is handled above.
    break;
  case WM_OUTPUT_LED:
    InvokeHandler<wm_output_leds_t>(&Wiimote::HandleReportLeds, rpt, rpt_size);
    break;
  case WM_OUTPUT_REPORT_MODE:
    InvokeHandler<wm_output_mode_t>(&Wiimote::HandleReportMode, rpt, rpt_size);
    break;
  case WM_OUTPUT_IR_LOGIC_ENABLE:
    InvokeHandler<wm_output_feature_t>(&Wiimote::HandleIRLogicEnable, rpt, rpt_size);
    break;
  case WM_OUTPUT_SPEAKER_ENABLE:
    InvokeHandler<wm_output_feature_t>(&Wiimote::HandleSpeakerEnable, rpt, rpt_size);
    break;
  case WM_OUTPUT_REQUEST_STATUS:
    HandleRequestStatus();
    break;
  case WM_OUTPUT_WRITE_DATA:
    InvokeHandler<wm_output_write_data_t>(&Wiimote::HandleWriteData, rpt, rpt_size);
    break;
  case WM_OUTPUT_READ_DATA:
    InvokeHandler<wm_output_read_data_t>(&Wiimote::HandleReadData, rpt, rpt_size);
    break;
  case WM_OUTPUT_SPEAKER_DATA:
    InvokeHandler<wm_output_speaker_data_t>(&Wiimote::HandleSpeakerData, rpt, rpt_size);
    break;
  case WM_OUTPUT_SPEAKER_MUTE:
    InvokeHandler<wm_output_feature_t>(&Wiimote::HandleSpeakerMute, rpt, rpt_size);
    break;
  case WM_OUTPUT_IR_LOGIC_ENABLE2:
    InvokeHandler<wm_output_feature_t>(&Wiimote::HandleIRLogicEnable2, rpt, rpt_size);
    break;
  default:
    PanicAlert("HidOutputReport: Unknown report ID %#04x", (unsigned)data[0]);
    break;
  }
}

void Wiimote::SendAck(u8 rpt_id, u8 error_code)
{
  wm_input_ack_t ack;

  ack.report_id = WM_INPUT_ACK;
  ack.buttons = m_status.buttons;
  ack.acknowledged_id = rpt_id;
  ack.error_code = error_code;

  SendInputReport(reinterpret_cast<const u8*>(&ack), sizeof(ack));
}

void Wiimote::HandleExtensionSwap(wm_extension_number_t desired_extension_number,
                                  bool desired_motion_plus)
{
  if (WIIMOTE_BALANCE_BOARD == m_index)
  {
    // Prevent M+ or anything else silly from being attached to a balance board.
    // In the future if we support an emulated balance board we can force the BB "extension" here.
    return;
  }

  // FYI: AttachExtension also connects devices to the i2c bus

  if (m_is_motion_plus_attached && !desired_motion_plus)
  {
    INFO_LOG(WIIMOTE, "Detaching Motion Plus (Wiimote %u in slot %u)", (unsigned)m_index,
             (unsigned)m_bt_device_index);

    // M+ is attached and it's not wanted, so remove it.
    wm_extension_port_attach(&m_extension_port, GetNoneExtension());
    m_is_motion_plus_attached = false;

    // Also remove extension (if any) from the M+'s ext port.
    m_active_extension = WM_EXTENSION_NONE;
    wm_extension_port_attach(&m_motion_plus.extension_port, GetNoneExtension());

    // Don't do anything else this update cycle.
    return;
  }

  if (desired_motion_plus && !m_is_motion_plus_attached)
  {
    // M+ is wanted and it's not attached

    if (GetActiveExtensionNumber() != WM_EXTENSION_NONE)
    {
      // But an extension is attached. Remove it first.
      // (handled below)
      desired_extension_number = WM_EXTENSION_NONE;
    }
    else
    {
      INFO_LOG(WIIMOTE, "Attaching Motion Plus (Wiimote %u in slot %u)", (unsigned)m_index,
               (unsigned)m_bt_device_index);

      // No extension attached so attach M+.
      m_is_motion_plus_attached = true;
      wm_extension_port_attach(&m_extension_port, &m_motion_plus.base);
      wm_extension_reset(&m_motion_plus.base);

      // Also attach extension below if desired:
    }
  }

  if (GetActiveExtensionNumber() != desired_extension_number)
  {
    // A different extension is wanted (either by user or by the M+ logic above)
    if (GetActiveExtensionNumber() != WM_EXTENSION_NONE)
    {
      INFO_LOG(WIIMOTE, "Detaching Extension (Wiimote %u in slot %u)", (unsigned)m_index,
               (unsigned)m_bt_device_index);

      // First we must detach the current extension.
      // The next call will change to the new extension if needed.
      m_active_extension = WM_EXTENSION_NONE;
    }
    else
    {
      INFO_LOG(WIIMOTE, "Switching to Extension %u (Wiimote %u in slot %u)",
               (unsigned)desired_extension_number, (unsigned)m_index,
               (unsigned)m_bt_device_index);

      m_active_extension = desired_extension_number;
    }

    if (m_is_motion_plus_attached)
    {
      // M+ is attached so attach to it.
      wm_extension_port_attach(&m_motion_plus.extension_port, GetActiveExtension());
    }
    else
    {
      // M+ is not attached so attach directly.
      wm_extension_port_attach(&m_extension_port, GetActiveExtension());
    }

    wm_extension_reset(GetActiveExtension());
  }
}

void Wiimote::HandleRequestStatus()
{
  // FYI: buttons are updated in Update() for determinism

  // Update status struct
  m_status.extension = wm_extension_port_is_device_connected(&m_extension_port);
  // A linear fit of the middles of the levels that the home menu's charge bars stand for
  const float charge = float(m_battery_setting.GetValue() / ciface::BATTERY_INPUT_MAX_VALUE);
  m_status.battery = u8(std::lround((charge + 0.013f) / 2.46f * 0xff));

  // Less than 0x20 triggers the low-battery flag:
  m_status.battery_low = m_status.battery < 0x20;

  u8 report[1 + sizeof(m_status)] = {WM_INPUT_STATUS};
  std::memcpy(report + 1, &m_status, sizeof(m_status));
  SendInputReport(report, sizeof(report));
}

void Wiimote::HandleWriteData(const wm_output_write_data_t& wd)
{
  if (m_read_request.size)
  {
    // FYI: Writes during an active read will occasionally produce a "busy" (0x4) ack.
    // We won't simulate that as it often does work. Poorly programmed games may rely on it.
    WARN_LOG(WIIMOTE, "WriteData: write during active read request.");
  }

  const u16 address = common_read_be16(wd.address);

  DEBUG_LOG(WIIMOTE, "Wiimote::WriteData: %#04x @ %#04x @ %#04x (%u)", (unsigned)wd.space,
            (unsigned)wd.slave_address, (unsigned)address, (unsigned)wd.size);

  if (0 == wd.size || wd.size > 16)
  {
    WARN_LOG(WIIMOTE, "WriteData: invalid size: %u", (unsigned)wd.size);
    // A real wiimote silently ignores such a request:
    return;
  }

  u8 error_code = WM_ERROR_NONE;

  switch (wd.space)
  {
  case WM_SPACE_EEPROM:
  {
    if (address + wd.size > EEPROM_FREE_SIZE)
    {
      WARN_LOG(WIIMOTE, "WriteData: address + size out of bounds!");
      error_code = WM_ERROR_INVALID_ADDRESS;
    }
    else
    {
      memcpy(m_eeprom.data + address, wd.data, wd.size);
      m_eeprom_dirty = true;
    }
  }
  break;

  case WM_SPACE_I2C:
  case WM_SPACE_I2C_ALT:
  {
    // Attempting to access the EEPROM directly over i2c results in error 8.
    if (EEPROM_I2C_ADDR == m_read_request.slave_address)
    {
      WARN_LOG(WIIMOTE, "Attempt to write EEPROM directly.");
      error_code = WM_ERROR_INVALID_ADDRESS;
      break;
    }

    // Top byte of address is ignored on the bus.
    auto const bytes_written =
        wm_i2c_bus_write(&m_i2c_bus, wd.slave_address, (u8)address, wd.size, wd.data);
    if (bytes_written != wd.size)
    {
      // A real wiimote gives error 7 for failed write to i2c bus (mainly a non-existent slave)
      error_code = WM_ERROR_NACK;
    }
  }
  break;

  default:
    WARN_LOG(WIIMOTE, "WriteData: invalid address space: %#x", (unsigned)wd.space);
    // A real wiimote gives error 6:
    error_code = WM_ERROR_INVALID_SPACE;
    break;
  }

  // Real wiimotes seem to always ACK data writes.
  SendAck(WM_OUTPUT_WRITE_DATA, error_code);
}

void Wiimote::HandleReportRumble(const wm_output_rumble_t& rpt)
{
  SetRumble(rpt.rumble);

  // FYI: A real wiimote never seems to ACK a rumble report:
}

void Wiimote::HandleReportLeds(const wm_output_leds_t& rpt)
{
  m_status.leds = rpt.leds;

  if (rpt.ack)
    SendAck(WM_OUTPUT_LED, WM_ERROR_NONE);
}

void Wiimote::HandleIRLogicEnable2(const wm_output_feature_t& rpt)
{
  // FYI: We ignore this and update camera data regardless.

  if (rpt.ack)
    SendAck(WM_OUTPUT_IR_LOGIC_ENABLE2, WM_ERROR_NONE);
}

void Wiimote::HandleIRLogicEnable(const wm_output_feature_t& rpt)
{
  // Note: Wiibrew currently refers to this report (0x13) as "Enable IR Pixel Clock"
  // however my testing shows this affects the relevant status bit and whether or not
  // the camera responds on the I2C bus.

  m_status.ir = rpt.enable;

  m_camera_logic.SetEnabled(m_status.ir);

  if (rpt.ack)
    SendAck(WM_OUTPUT_IR_LOGIC_ENABLE, WM_ERROR_NONE);
}

void Wiimote::HandleSpeakerMute(const wm_output_feature_t& rpt)
{
  m_speaker_mute = rpt.enable;

  if (rpt.ack)
    SendAck(WM_OUTPUT_SPEAKER_MUTE, WM_ERROR_NONE);
}

void Wiimote::HandleSpeakerEnable(const wm_output_feature_t& rpt)
{
  m_status.speaker = rpt.enable;

  if (rpt.ack)
    SendAck(WM_OUTPUT_SPEAKER_ENABLE, WM_ERROR_NONE);
}

void Wiimote::HandleSpeakerData(const wm_output_speaker_data_t& rpt)
{
  // TODO: Does speaker_mute stop speaker data processing?
  // and what about speaker_enable?
  // (important to keep decoder in proper state)
  if (!m_speaker_mute)
  {
    if (rpt.length > sizeof(rpt.data))
    {
      ERROR_LOG(WIIMOTE, "Bad speaker data length: %u", (unsigned)rpt.length);
    }
    else
    {
      // Speaker data reports result in a write to the speaker hardware at offset 0x00.
      wm_i2c_bus_write(&m_i2c_bus, SpeakerLogic::I2C_ADDR, SpeakerLogic::SPEAKER_DATA_OFFSET,
                       rpt.length, rpt.data);
    }
  }

  // FYI: Speaker data reports normally do not ACK but I have seen them ACK with error codes
  // It seems some wiimotes do this when receiving data too quickly.
  // More investigation is needed.
}

void Wiimote::HandleReadData(const wm_output_read_data_t& rd)
{
  if (m_read_request.size)
  {
    // There is already an active read being processed.
    WARN_LOG(WIIMOTE, "ReadData: attempting read during active request.");

    // A real wm+ sends a busy ack in this situation.
    SendAck(WM_OUTPUT_READ_DATA, WM_ERROR_BUSY);
    return;
  }

  // Save the request and process it on the next "Update()" call(s)
  m_read_request.space = rd.space;
  m_read_request.slave_address = rd.slave_address;
  m_read_request.address = common_read_be16(rd.address);
  // A zero size request is just ignored, like on the real wiimote.
  m_read_request.size = common_read_be16(rd.size);

  DEBUG_LOG(WIIMOTE, "Wiimote::ReadData: %u @ %#04x @ %#04x (%u)",
            (unsigned)m_read_request.space,
            (unsigned)m_read_request.slave_address, (unsigned)m_read_request.address,
            (unsigned)m_read_request.size);

  // Send up to one read-data-reply.
  // If more data needs to be sent it will happen on the next "Update()"
  // TODO: should this be removed and let Update() take care of it?
  ProcessReadDataRequest();

  // FYI: No "ACK" is sent under normal situations.
}

bool Wiimote::ProcessReadDataRequest()
{
  // Limit the amt to 16 bytes
  // AyuanX: the MTU is 640B though... what a waste!
  const u16 bytes_to_read = (u16)MIN(16, m_read_request.size);

  if (0 == bytes_to_read)
  {
    // No active request:
    return false;
  }

  wm_input_read_data_reply_t reply{};

  reply.report_id = WM_INPUT_READ_DATA_REPLY;
  reply.buttons = m_status.buttons;
  reply.address = common_swap16(m_read_request.address);

  u8 error_code = WM_ERROR_NONE;

  switch (m_read_request.space)
  {
  case WM_SPACE_EEPROM:
  {
    if (m_read_request.address + m_read_request.size > EEPROM_FREE_SIZE)
    {
      // Generate a read error. Even if the start of the block is readable a real wiimote just sends
      // error code 8

      // The real Wiimote generate an error for the first
      // request to 0x1770 if we don't replicate that the game will never
      // read the calibration data at the beginning of Eeprom.
      error_code = WM_ERROR_INVALID_ADDRESS;
    }
    else
    {
      // Read memory to be sent to Wii
      memcpy(reply.data, m_eeprom.data + m_read_request.address, bytes_to_read);
      reply.size_minus_one = bytes_to_read - 1;
    }
  }
  break;

  case WM_SPACE_I2C:
  case WM_SPACE_I2C_ALT:
  {
    // Attempting to access the EEPROM directly over i2c results in error 8.
    if (EEPROM_I2C_ADDR == m_read_request.slave_address)
    {
      WARN_LOG(WIIMOTE, "Attempt to read EEPROM directly.");
      error_code = WM_ERROR_INVALID_ADDRESS;
      break;
    }

    // Top byte of address is ignored on the bus, but it IS maintained in the read-reply.
    auto const bytes_read =
        wm_i2c_bus_read(&m_i2c_bus, m_read_request.slave_address, (u8)m_read_request.address,
                        bytes_to_read, reply.data);

    if (bytes_read != bytes_to_read)
    {
      DEBUG_LOG(WIIMOTE, "Responding with read error 7 @ %#x @ %#x (%u)",
                (unsigned)m_read_request.slave_address, (unsigned)m_read_request.address,
                (unsigned)m_read_request.size);
      error_code = WM_ERROR_NACK;
      break;
    }

    reply.size_minus_one = bytes_read - 1;
  }
  break;

  default:
    WARN_LOG(WIIMOTE, "ReadData: invalid address space: %#x", (unsigned)m_read_request.space);
    // A real wiimote gives error 6:
    error_code = WM_ERROR_INVALID_SPACE;
    break;
  }

  if (WM_ERROR_NONE != error_code)
  {
    // Stop processing request on read error:
    m_read_request.size = 0;
    // Real wiimote seems to set size to max value on read errors:
    reply.size_minus_one = 0xf;
  }
  else
  {
    // Modify the active read request, zero size == complete
    m_read_request.address += bytes_to_read;
    m_read_request.size -= bytes_to_read;
  }

  reply.error = error_code;

  SendInputReport(reinterpret_cast<const u8*>(&reply), sizeof(reply));

  return true;
}

void Wiimote::DoState(pointer_wrap_t* p)
{
  // No need to sync. Index will not change.
  // POINTER_WRAP_DO(p, m_index);

  // No need to sync. This is not wiimote state.
  // pointer_wrap_do_bool(p, &m_sensor_bar_on_top);

  POINTER_WRAP_DO(p, m_reporting_mode);
  pointer_wrap_do_bool(p, &m_reporting_continuous);

  pointer_wrap_do_bool(p, &m_speaker_mute);

  POINTER_WRAP_DO(p, m_status);
  POINTER_WRAP_DO(p, m_eeprom);
  POINTER_WRAP_DO(p, m_read_request);

  // Sub-devices:
  m_speaker_logic.DoState(p);
  m_camera_logic.DoState(p);

  if (pointer_wrap_is_read(p))
    m_camera_logic.SetEnabled(m_status.ir);

  pointer_wrap_do_bool(p, &m_is_motion_plus_attached);
  POINTER_WRAP_DO(p, m_active_extension);

  // Attach M+/Extensions.
  wm_extension_port_attach(&m_extension_port,
                           m_is_motion_plus_attached ? &m_motion_plus.base : GetNoneExtension());
  wm_extension_port_attach(m_is_motion_plus_attached ? &m_motion_plus.extension_port :
                                                       &m_extension_port,
                           GetActiveExtension());

  if (m_is_motion_plus_attached)
    wm_extension_do_state(&m_motion_plus.base, p);

  if (m_active_extension != WM_EXTENSION_NONE)
    wm_extension_do_state(GetActiveExtension(), p);

  // Dynamics
  POINTER_WRAP_DO(p, m_swing_state);
  POINTER_WRAP_DO(p, m_tilt_state);
  POINTER_WRAP_DO(p, m_point_state);
  POINTER_WRAP_DO(p, m_shake_state);

  // We'll consider the IMU state part of the user's physical controller state and not sync it.
  // (m_imu_cursor_state)

  pointer_wrap_do_marker(p, "Wiimote");
}

wm_extension_number_t Wiimote::GetActiveExtensionNumber() const
{
  return m_active_extension;
}

}  // namespace WiimoteEmu
