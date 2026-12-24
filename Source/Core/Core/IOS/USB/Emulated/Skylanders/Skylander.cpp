// Copyright 2022 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/USB/Emulated/Skylanders/Skylander.h"

#include "AudioCommon/FieldAudio.h"
#include "Common/Logging/Log.h"
#include "Core/Core.h"
#include "Core/HW/Memmap.h"
#include "Core/System.h"

namespace IOS::HLE::USB
{
static const ConfigDescriptor SKYLANDER_CONFIGS[] = {{0x9, 0x2, 0x29, 0x1, 0x1, 0x0, 0x80, 0xFA}};
static const InterfaceDescriptor SKYLANDER_INTERFACES[] = {
    {0x9, 0x4, 0x0, 0x0, 0x2, 0x3, 0x0, 0x0, 0x0}};
static const EndpointDescriptor SKYLANDER_ENDPOINTS[] = {{0x7, 0x5, 0x81, 0x3, 0x40, 0x1},
                                                         {0x7, 0x5, 0x2, 0x3, 0x40, 0x1}};

SkylanderUSB::SkylanderUSB()
{
  skylander_queries_init(&m_queries, 16);
  m_vid = 0x1430;
  m_pid = 0x0150;
  m_id = (static_cast<u64>(m_vid) << 32 | static_cast<u64>(m_pid) << 16 | static_cast<u64>(9) << 8 |
          static_cast<u64>(1));
  m_device_descriptor = DeviceDescriptor{0x12,   0x1,   0x200, 0x0, 0x0, 0x0, 0x40,
                                         0x1430, 0x150, 0x100, 0x1, 0x2, 0x0, 0x1};
}

SkylanderUSB::~SkylanderUSB()
{
  skylander_queries_free(&m_queries);
}

DeviceDescriptor SkylanderUSB::GetDeviceDescriptor() const
{
  return m_device_descriptor;
}

size_t SkylanderUSB::GetConfigurations(ConfigDescriptor* out, size_t max) const
{
  return CopyDescriptors(out, max, SKYLANDER_CONFIGS, ARRAY_SIZE(SKYLANDER_CONFIGS), sizeof(*out));
}

size_t SkylanderUSB::GetInterfaces(u8 config, InterfaceDescriptor* out, size_t max) const
{
  return CopyDescriptors(out, max, SKYLANDER_INTERFACES, ARRAY_SIZE(SKYLANDER_INTERFACES),
                         sizeof(*out));
}

size_t SkylanderUSB::GetEndpoints(u8 config, u8 iface, u8 alt, EndpointDescriptor* out,
                                  size_t max) const
{
  return CopyDescriptors(out, max, SKYLANDER_ENDPOINTS, ARRAY_SIZE(SKYLANDER_ENDPOINTS),
                         sizeof(*out));
}

bool SkylanderUSB::Attach()
{
  if (m_device_attached)
  {
    return true;
  }
  DEBUG_LOG(IOS_USB, "[%04x:%04x] Opening device", (unsigned)m_vid, (unsigned)m_pid);
  m_device_attached = true;
  return true;
}

bool SkylanderUSB::AttachAndChangeInterface(const u8 iface)
{
  if (!Attach())
    return false;

  if (iface != m_active_interface)
    return ChangeInterface(iface) == 0;

  return true;
}

int SkylanderUSB::CancelTransfer(const u8 endpoint)
{
  INFO_LOG(IOS_USB, "[%04x:%04x %u] Cancelling transfers (endpoint %#x)", (unsigned)m_vid,
           (unsigned)m_pid, (unsigned)m_active_interface, (unsigned)endpoint);

  return IPC_SUCCESS;
}

int SkylanderUSB::ChangeInterface(const u8 iface)
{
  DEBUG_LOG(IOS_USB, "[%04x:%04x %u] Changing interface to %u", (unsigned)m_vid, (unsigned)m_pid,
            (unsigned)m_active_interface, (unsigned)iface);
  m_active_interface = iface;
  return 0;
}

int SkylanderUSB::GetNumberOfAltSettings(u8 iface)
{
  return 0;
}

int SkylanderUSB::SetAltSetting(u8 alt_setting)
{
  return 0;
}

// Skylander Portal control transfers are handled via this method, if a transfer requires a
// response, then we request that data from the "Portal" and queue it to be responded to via the
// Interrupt Response, references can be found via:
// https://marijnkneppers.dev/posts
// https://github.com/tresni/PoweredPortals/wiki/USB-Protocols
// https://pastebin.com/EqtTRzeF
int SkylanderUSB::SubmitTransfer(CtrlMessage* cmd)
{
  const int ret = HandleTransfer(cmd);
  delete cmd;
  return ret;
}

int SkylanderUSB::SubmitTransfer(BulkMessage* cmd)
{
  const int ret = HandleTransfer(cmd);
  delete cmd;
  return ret;
}

int SkylanderUSB::SubmitTransfer(IntrMessage* cmd)
{
  const int ret = HandleTransfer(cmd);
  delete cmd;
  return ret;
}

int SkylanderUSB::SubmitTransfer(IsoMessage* cmd)
{
  const int ret = HandleTransfer(cmd);
  delete cmd;
  return ret;
}

int SkylanderUSB::HandleTransfer(CtrlMessage* cmd)
{
  DEBUG_LOG(IOS_USB,
            "[%04x:%04x %u] Control: bRequestType=%02x bRequest=%u wValue=%04x"
            " wIndex=%04x wLength=%04x",
            (unsigned)m_vid, (unsigned)m_pid, (unsigned)m_active_interface,
            (unsigned)cmd->request_type, (unsigned)cmd->request, (unsigned)cmd->value,
            (unsigned)cmd->index, (unsigned)cmd->length);

  // If not HID Host to Device type, return invalid
  if (cmd->request_type != 0x21)
    return IPC_EINVAL;

  // Data to be sent back via the control transfer immediately
  SkylanderQuery control_response = {{}};
  s32 expected_count = 0;
  u64 expected_time_us = 100;

  // Non 0x09 Requests are handled here - no portal data is requested
  if (cmd->request != 0x09)
  {
    switch (cmd->request)
    {
    // Get Interface
    case 0x0A:
      expected_count = 8;
      break;
    // Set Interface
    case 0x0B:
      expected_count = 8;
      break;
    default:
      ERROR_LOG(IOS_USB, "Unhandled Request %u", (unsigned)cmd->request);
      break;
    }
  }
  else
  {
    // Skylander Portal Requests
    auto& system = *cmd->GetKernel()->system;
    auto& memory = system.GetMemory();
    u8* buf = mem_get_pointer_for_range(&memory, cmd->data_address, cmd->length);
    if (cmd->length == 0 || buf == nullptr)
    {
      ERROR_LOG(IOS_USB, "Skylander command invalid");
      return IPC_EINVAL;
    }
    // Data to be queued to be sent back via the Interrupt Transfer (if needed)
    SkylanderQuery interrupt_response = {{}};

    // The first byte of the Control Request is always a char for Skylanders
    switch (buf[0])
    {
    case 'A':
    {
      // Activation
      // Command	{ 'A', (00 | 01), 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00,
      // 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00 }
      // Response	{ 'A', (00 | 01),
      // ff, 77, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00,
      // 00, 00, 00, 00, 00, 00, 00, 00 }
      // The 2nd byte of the command is whether to activate (0x01) or deactivate (0x00) the
      // portal. The response echos back the activation byte as the 2nd byte of the response. The
      // 3rd and 4th bytes of the response appear to vary from wired to wireless. On wired
      // portals, the bytes appear to always be ff 77. On wireless portals, during activation the
      // 3rd byte appears to count down from ff (possibly a battery power indication) and during
      // deactivation ed and eb responses have been observed. The 4th byte appears to always be 00
      // for wireless portals.

      // Wii U Wireless: 41 01 f4 00 41 00 ed 00 41 01 f4 00 41 00 eb 00 41 01 f3 00 41 00 ed 00
      if (cmd->length == 2)
      {
        control_response = {{buf[0], buf[1]}};
        interrupt_response = {{0x41, buf[1], 0xFF, 0x77, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                               0x00, 0x00,   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                               0x00, 0x00,   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}};
        skylander_queries_push_back_growing(&m_queries, &interrupt_response);
        expected_count = 10;
        sky_portal_activate(system.GetSkylanderPortal());
      }
      break;
    }
    case 'C':
    {
      // Color
      // Command	{ 'C', 12, 34, 56, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00,
      // 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00 }
      // Response	{ 'C', 12, 34, 56, 00, 00,
      // 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00,
      // 00, 00, 00, 00 }
      // The 3 bytes {12, 34, 56} are RGB values.

      // This command should set the color of the LED in the portal, however this appears
      // deprecated in most of the recent portals. On portals that do not have LEDs, this command
      // is silently ignored and do not require a response.
      if (cmd->length == 4)
      {
        sky_portal_set_leds(system.GetSkylanderPortal(), 0x01, buf[1], buf[2], buf[3]);
        control_response = {{0x43, buf[1], buf[2], buf[3]}};
        expected_count = 12;
      }
      break;
    }
    case 'J':
    {
      // Sided color
      // The 2nd byte is the side
      // 0x00: right
      // 0x02: left

      // The 3rd, 4th and 5th bytes are red, green and blue

      // The 6th and 7th bytes form a little-endian short for how long the fade duration should be
      // in milliseconds.
      // For example, 500 milliseconds becomes 0xF4, 0x01
      if (cmd->length == 7)
      {
        control_response = {{buf[0], buf[1], buf[2], buf[3], buf[4], buf[5], buf[6]}};
        expected_count = 15;
        interrupt_response = {{buf[0]}};
        skylander_queries_push_back_growing(&m_queries, &interrupt_response);
        sky_portal_set_leds(system.GetSkylanderPortal(), buf[1], buf[2], buf[3], buf[4]);
      }
      break;
    }
    case 'L':
    {
      // Light
      // This command is used while playing audio through the portal

      // The 2nd bytes is the position
      // 0x00: right
      // 0x01: trap led
      // 0x02: left

      // The 3rd, 4th and 5th bytes are red, green and blue
      // the trap led is white-only
      // increasing or decreasing the values results in a brighter or dimmer light
      if (cmd->length == 5)
      {
        control_response = {{buf[0], buf[1], buf[2], buf[3], buf[4]}};
        expected_count = 13;

        u8 side = buf[1];
        if (side == 0x02)
        {
          side = 0x04;
        }
        sky_portal_set_leds(system.GetSkylanderPortal(), side, buf[2], buf[3], buf[4]);
      }
      break;
    }
    case 'M':
    {
      // Audio Firmware version
      // Respond with version obtained from Trap Team wired portal
      if (cmd->length == 2)
      {
        control_response = {{buf[0], buf[1]}};
        expected_count = 10;
        interrupt_response = {{buf[0], buf[1], 0x00, 0x19}};
        skylander_queries_push_back_growing(&m_queries, &interrupt_response);
      }
      break;
    }
      // Query
      // Command	{ 'Q', 10, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00,
      // 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00 }
      // Response	{ 'Q', 10, 00, 00, 00, 00,
      // 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00,
      // 00, 00, 00, 00 }
      // In the command the 2nd byte indicates which Skylander to query data
      // from. Index starts at 0x10 for the 1st Skylander (as reported in the Status command.) The
      // 16th Skylander indexed would be 0x20. The 3rd byte indicate which block to read from.

      // A response with the 2nd byte of 0x01 indicates an error in the read. Otherwise, the
      // response indicates the Skylander's index in the 2nd byte, the block read in the 3rd byte,
      // data (16 bytes) is contained in bytes 4-19.

      // A Skylander has 64 blocks of data indexed from 0x00 to 0x3f. SwapForce characters have 2
      // character indexes, these may not be sequential.
    case 'Q':
    {
      if (cmd->length == 3)
      {
        const u8 sky_num = buf[1] & 0xF;
        const u8 block = buf[2];
        sky_portal_query_block(system.GetSkylanderPortal(), sky_num, block,
                               interrupt_response.bytes);
        skylander_queries_push_back_growing(&m_queries, &interrupt_response);
        control_response = {{buf[0], buf[1], buf[2]}};
        expected_count = 11;
      }
      break;
    }
    case 'R':
    {
      // Ready
      // Command	{ 'R', 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00,
      // 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00 }
      // Response	{ 'R', 02, 0a, 03, 02, 00,
      // 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00,
      // 00, 00, 00, 00 }
      // The 4 byte sequence after the R (0x52) is unknown, but appears consistent based on device
      // type.
      if (cmd->length == 2)
      {
        control_response = {{0x52, 0x00}};
        interrupt_response = {{0x52, 0x02, 0x1b, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                               0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                               0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}};
        skylander_queries_push_back_growing(&m_queries, &interrupt_response);
        expected_count = 10;
      }
      break;
    }
      // Status
      // Command	{ 'S', 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00,
      // 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00 }
      // Response	{ 'S', 55, 00, 00, 55, 3e,
      // (00|01), 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00,
      // 00, 00, 00, 00, 00 }
      // Status is the default command. If you open the HID device and
      // activate the portal, you will get status outputs.

      // The 4 bytes {55, 00, 00, 55} are the status of characters on the portal. The 4 bytes are
      // treated as a 32-bit binary array. Each unique Skylander placed on a board is represented
      // by 2 bits starting with the first Skylander in the least significant bit. This bit is
      // present whenever the Skylander is added or present on the portal. When the Skylander is
      // added to the board, both bits are set in the next status message as a one-time signal.
      // When a Skylander is removed from the board, only the most significant bit of the 2 bits
      // is set.

      // Different portals can track a different number of RFID tags. The Wii Wireless portal
      // tracks 4, the Wired portal can track 8. The maximum number of unique Skylanders tracked
      // at any time is 16, after which new Skylanders appear to cycle unused bits.

      // Certain Skylanders, e.g. SwapForce Skylanders, are represented as 2 ID in the bit array.
      // This may be due to the presence of 2 RFIDs, one for each half of the Skylander.

      // The 6th byte {3e} is a counter and increments by one. It will roll over when reaching
      // {ff}.

      // The purpose of the (00\|01) byte at the 7th position appear to indicate if the portal has
      // been activated: {01} when active and {00} when deactivated.
    case 'S':
    {
      if (cmd->length == 1)
      {
        // The Status interrupt responses are automatically handled via the GetStatus method
        control_response = {{buf[0]}};
        expected_count = 9;
      }
      break;
    }
    case 'V':
    {
      if (cmd->length == 4)
      {
        control_response = {{buf[0], buf[1], buf[2], buf[3]}};
        expected_count = 12;
      }
      break;
    }
      // Write
      // Command	{ 'W', 10, 00, 01, 02, 03, 04, 05, 06, 07, 08, 09, 0a, 0b, 0c, 0d, 0e, 0f, 00,
      // 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00 }
      // Response	{ 'W', 00, 00, 00, 00, 00,
      // 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00, 00,
      // 00, 00, 00, 00 }
      // In the command the 2nd byte indicates which Skylander to query data from. Index starts at
      // 0x10 for the 1st Skylander (as reported in the Status command.) The 16th Skylander
      // indexed would be 0x20.

      // 3rd byte is the block to write to.

      // Bytes 4 - 19 ({ 01, 02, 03, 04, 05, 06, 07, 08, 09, 0a, 0b, 0c, 0d, 0e, 0f }) are the
      // data to write.

      // The response does not appear to return the id of the Skylander being written, the 2nd
      // byte is 0x00; however, the 3rd byte echos the block that was written (0x00 in example
      // above.)

    case 'W':
    {
      if (cmd->length == 19)
      {
        const u8 sky_num = buf[1] & 0xF;
        const u8 block = buf[2];
        sky_portal_write_block(system.GetSkylanderPortal(), sky_num, block, &buf[3],
                               interrupt_response.bytes);
        skylander_queries_push_back_growing(&m_queries, &interrupt_response);
        control_response = {{buf[0], buf[1], buf[2], buf[3], buf[4], buf[5], buf[6], buf[7], buf[8],
                             buf[9], buf[10], buf[11], buf[12], buf[13], buf[14], buf[15], buf[16],
                             buf[17], buf[18]}};
        expected_count = 27;
      }
      break;
    }
    default:
      ERROR_LOG(IOS_USB, "Unhandled Skylander Portal Query: %u", (unsigned)buf[0]);
      break;
    }
  }

  if (expected_count == 0)
    return IPC_EINVAL;

  ScheduleTransfer(cmd, control_response.bytes, expected_count, expected_time_us);
  return 0;
}

int SkylanderUSB::HandleTransfer(BulkMessage* cmd)
{
  DEBUG_LOG(IOS_USB, "[%04x:%04x %u] Bulk: length=%u endpoint=%u", (unsigned)m_vid, (unsigned)m_pid,
            (unsigned)m_active_interface, cmd->length, (unsigned)cmd->endpoint);
  return 0;
}

// When an Interrupt Message is received by the Skylander Portal from the console,
// it needs to respond with either the status of the console if there are no Control Messages that
// require a response, or with the relevant response data that is requested from the Control
// Message.
int SkylanderUSB::HandleTransfer(IntrMessage* cmd)
{
  DEBUG_LOG(IOS_USB, "[%04x:%04x %u] Interrupt: length=%u endpoint=%u", (unsigned)m_vid,
            (unsigned)m_pid, (unsigned)m_active_interface, cmd->length, (unsigned)cmd->endpoint);

  auto& system = *cmd->GetKernel()->system;
  auto& memory = system.GetMemory();
  u8* buf = mem_get_pointer_for_range(&memory, cmd->data_address, cmd->length);
  if (cmd->length == 0 || buf == nullptr)
  {
    ERROR_LOG(IOS_USB, "Skylander command invalid");
    return IPC_EINVAL;
  }
  SkylanderQuery interrupt_response = {{}};
  s32 expected_count;
  u64 expected_time_us;
  // Audio requests are 64 bytes long, are the only Interrupt requests longer than 32 bytes,
  // echo the request as the response and respond immediately
  if (cmd->length > 32 && cmd->length <= 64)
  {
    /* The portal's speaker: 32 little-endian mono samples, mixed in where the output is now. */
    field_audio_mix_mono_le(FIELD_AUDIO_PORTAL, buf, cmd->length / 2);

    SkylanderQuery audio_interrupt_response = {};
    u8* audio_buf = audio_interrupt_response.bytes;
    memcpy(audio_buf, buf, cmd->length);
    expected_time_us = 0;
    expected_count = cmd->length;
    ScheduleTransfer(cmd, audio_interrupt_response.bytes, expected_count, expected_time_us);

    return 0;
  }
  // If some data was requested from the Control Message, then the Interrupt message needs to
  // respond with that data. Check if the queries queue is empty
  if (!skylander_queries_empty(&m_queries))
  {
    interrupt_response = *skylander_queries_front(&m_queries);
    skylander_queries_pop_front(&m_queries);
    // This needs to happen after ~22 milliseconds
    expected_time_us = 22000;
  }
  // If there is no relevant data to respond with, respond with the currentstatus of the Portal
  else
  {
    sky_portal_get_status(system.GetSkylanderPortal(), interrupt_response.bytes);
    expected_time_us = 2000;
  }
  expected_count = 32;
  ScheduleTransfer(cmd, interrupt_response.bytes, expected_count, expected_time_us);
  return 0;
}

int SkylanderUSB::HandleTransfer(IsoMessage* cmd)
{
  DEBUG_LOG(IOS_USB, "[%04x:%04x %u] Isochronous: length=%u endpoint=%u num_packets=%u",
            (unsigned)m_vid, (unsigned)m_pid, (unsigned)m_active_interface, cmd->length,
            (unsigned)cmd->endpoint, (unsigned)cmd->num_packets);
  return 0;
}

void SkylanderUSB::ScheduleTransfer(TransferCommand* command, const u8* data, s32 expected_count,
                                    u64 expected_time_us)
{
  command->FillBuffer(data, expected_count);
  command->ScheduleTransferCompletion(expected_count, expected_time_us);
}

}  // namespace IOS::HLE::USB
