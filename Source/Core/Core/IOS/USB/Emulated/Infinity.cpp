// Copyright 2023 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/USB/Emulated/Infinity.h"

#include <cstring>
#include <retro_miscellaneous.h>

#include "Common/Logging/Log.h"
#include "Core/Core.h"
#include "Core/HW/Memmap.h"
#include "Core/System.h"

namespace IOS::HLE::USB
{
static const ConfigDescriptor INFINITY_CONFIGS[] = {{0x9, 0x2, 0x29, 0x1, 0x1, 0x0, 0x80, 0xFA}};
static const InterfaceDescriptor INFINITY_INTERFACES[] = {
    {0x9, 0x4, 0x0, 0x0, 0x2, 0x3, 0x0, 0x0, 0x0}};
static const EndpointDescriptor INFINITY_ENDPOINTS[] = {{0x7, 0x5, 0x81, 0x3, 0x20, 0x1},
                                                        {0x7, 0x5, 0x1, 0x3, 0x20, 0x1}};

InfinityUSB::InfinityUSB()
{
  infinity_queries_init(&m_queries, 16);
  infinity_waiting_init(&m_response_list, 16);
  m_vid = 0x0E6F;
  m_pid = 0x0129;
  m_id = (u64(m_vid) << 32 | u64(m_pid) << 16 | u64(9) << 8 | u64(1));
  m_device_descriptor = DeviceDescriptor{0x12,   0x1,    0x200, 0x0, 0x0, 0x0, 0x20,
                                         0x0E6F, 0x0129, 0x200, 0x1, 0x2, 0x3, 0x1};
}

InfinityUSB::~InfinityUSB()
{
  while (!infinity_waiting_empty(&m_response_list))
  {
    delete *infinity_waiting_front(&m_response_list);
    infinity_waiting_pop_front(&m_response_list);
  }
  infinity_waiting_free(&m_response_list);
  infinity_queries_free(&m_queries);
}

DeviceDescriptor InfinityUSB::GetDeviceDescriptor() const
{
  return m_device_descriptor;
}

size_t InfinityUSB::GetConfigurations(ConfigDescriptor* out, size_t max) const
{
  return CopyDescriptors(out, max, INFINITY_CONFIGS, ARRAY_SIZE(INFINITY_CONFIGS), sizeof(*out));
}

size_t InfinityUSB::GetInterfaces(u8 config, InterfaceDescriptor* out, size_t max) const
{
  return CopyDescriptors(out, max, INFINITY_INTERFACES, ARRAY_SIZE(INFINITY_INTERFACES),
                         sizeof(*out));
}

size_t InfinityUSB::GetEndpoints(u8 config, u8 iface, u8 alt, EndpointDescriptor* out,
                                 size_t max) const
{
  return CopyDescriptors(out, max, INFINITY_ENDPOINTS, ARRAY_SIZE(INFINITY_ENDPOINTS),
                         sizeof(*out));
}

bool InfinityUSB::Attach()
{
  if (m_device_attached)
  {
    return true;
  }
  DEBUG_LOG(IOS_USB, "[%04x:%04x] Opening device", (unsigned)m_vid, (unsigned)m_pid);
  m_device_attached = true;
  return true;
}

bool InfinityUSB::AttachAndChangeInterface(const u8 iface)
{
  if (!Attach())
    return false;

  if (iface != m_active_interface)
    return ChangeInterface(iface) == 0;

  return true;
}

int InfinityUSB::CancelTransfer(const u8 endpoint)
{
  INFO_LOG(IOS_USB, "[%04x:%04x %u] Cancelling transfers (endpoint %#x)", (unsigned)m_vid,
           (unsigned)m_pid, (unsigned)m_active_interface, (unsigned)endpoint);

  return IPC_SUCCESS;
}

int InfinityUSB::ChangeInterface(const u8 iface)
{
  DEBUG_LOG(IOS_USB, "[%04x:%04x %u] Changing interface to %u", (unsigned)m_vid, (unsigned)m_pid,
            (unsigned)m_active_interface, (unsigned)iface);
  m_active_interface = iface;
  return 0;
}

int InfinityUSB::GetNumberOfAltSettings(u8 iface)
{
  return 0;
}

int InfinityUSB::SetAltSetting(u8 alt_setting)
{
  return 0;
}

int InfinityUSB::SubmitTransfer(CtrlMessage* cmd)
{
  DEBUG_LOG(IOS_USB,
            "[%04x:%04x %u] Control: bRequestType=%02x bRequest=%02x wValue=%04x"
            " wIndex=%04x wLength=%04x",
            (unsigned)m_vid, (unsigned)m_pid, (unsigned)m_active_interface,
            (unsigned)cmd->request_type, (unsigned)cmd->request, (unsigned)cmd->value,
            (unsigned)cmd->index, (unsigned)cmd->length);
  delete cmd;
  return 0;
}
int InfinityUSB::SubmitTransfer(BulkMessage* cmd)
{
  DEBUG_LOG(IOS_USB, "[%04x:%04x %u] Bulk: length=%04x endpoint=%02x", (unsigned)m_vid,
            (unsigned)m_pid, (unsigned)m_active_interface, cmd->length, (unsigned)cmd->endpoint);
  delete cmd;
  return 0;
}
int InfinityUSB::SubmitTransfer(IntrMessage* cmd)
{
  DEBUG_LOG(IOS_USB, "[%04x:%04x %u] Interrupt: length=%04x endpoint=%02x", (unsigned)m_vid,
            (unsigned)m_pid, (unsigned)m_active_interface, cmd->length, (unsigned)cmd->endpoint);

  auto& system = cmd->GetEmulationKernel().GetSystem();
  auto& memory = system.GetMemory();
  infinity_base_t* const infinity_base = system.GetInfinityBase();
  u8* buf = mem_get_pointer_for_range(&memory, cmd->data_address, cmd->length);
  if (cmd->length != 32 || buf == nullptr)
  {
    ERROR_LOG(IOS_USB, "Infinity Base command invalid");
    delete cmd;
    return IPC_EINVAL;
  }

  u8 data[32] = {};
  infinity_query_t response = {};
  u8* const response_data = response.bytes;
  // First call - constant device response
  if (buf[0] == 0x00)
  {
    IntrMessage* const waiting = cmd;
    infinity_waiting_push_back_growing(&m_response_list, &waiting);
  }
  // Respond with data requested from FF command
  else if (buf[0] == 0xAA || buf[0] == 0xAB)
  {
    // If a new figure has been added or removed, get the updated figure response
    if (infinity_base_has_added_removed(infinity_base))
    {
      u8 added_removed[32];
      infinity_base_pop_added_removed(infinity_base, added_removed);
      ScheduleTransfer(cmd, added_removed, 1000);
    }
    else if (infinity_queries_empty(&m_queries))
    {
      IntrMessage* const waiting = cmd;
      infinity_waiting_push_back_growing(&m_response_list, &waiting);
    }
    else
    {
      const infinity_query_t query = *infinity_queries_front(&m_queries);
      infinity_queries_pop_front(&m_queries);
      ScheduleTransfer(cmd, query.bytes, 1000);
    }
  }
  else if (buf[0] == 0xFF)
  {
    // FF <length of packet data> <packet data> <checksum>
    // <checksum> is the sum of all the bytes preceding it (including the FF and <packet length>).
    //
    // <packet data> consists of:
    // <command> <sequence> <optional attached data>
    //
    // <sequence> is an auto-incrementing sequence, so that the game can match up the command
    // packet with the response it goes with.
    // <length of packet data> includes <command>, <sequence> and <optional attached data>, but
    // not FF or <checksum>

    u8 command = buf[2];
    u8 sequence = buf[3];

    switch (command)
    {
    case 0x80:
    {
      // Activate Base, constant response (might be specific based on device type)
      static const u8 activate_response[24] = {0xaa, 0x15, 0x00, 0x00, 0x0f, 0x01, 0x00, 0x03,
                                               0x02, 0x09, 0x09, 0x43, 0x20, 0x32, 0x62, 0x36,
                                               0x36, 0x4b, 0x34, 0x99, 0x67, 0x31, 0x93, 0x8c};
      std::memcpy(response_data, activate_response, sizeof(activate_response));
      break;
    }
    case 0x81:
    {
      // Initiate random number generation, combine the 8 big endian aligned bytes sent in the
      // command in to a u64, and descramble this number, which is then used to generate
      // the seed for the random number generator to align with the game. Finally, respond with a
      // blank packet as this command doesn't need a response.
      infinity_base_descramble_and_seed(infinity_base, buf, sequence, response_data);
      break;
    }
    case 0x83:
    {
      // Respond with random generated numbers based on the seed from the 0x81 command. The next
      // random number is 4 bytes, which then needs to be scrambled in to an 8 byte unsigned
      // integer, and then passed back as 8 big endian aligned bytes.
      infinity_base_next_and_scramble(infinity_base, sequence, response_data);
      break;
    }
    case 0x90:
    case 0x92:
    case 0x93:
    case 0x95:
    case 0x96:
    {
      // Set Colors. Needs further input to actually emulate the 'colors', but none of these
      // commands expect a response. Potential commands could include turning the lights on
      // individual sections of the base, flashing lights, setting colors, initiating a color
      // sequence etc.
      infinity_base_blank_response(sequence, response_data);
      break;
    }
    case 0xA1:
    {
      // A1 - Get Presence Status:
      // Returns what figures, if any, are present and the order they were added.
      // For each figure on the infinity base, 2 blocks are sent in the response:
      // <index> <unknown>
      // <index> is 20 for player 1, 30 for player 2, and 10 for the hexagonal position.
      // This is also added with the order the figure was added, so 22 would indicate player one,
      // which was added 3rd to the base.
      // <unknown> is (for me) always 09. If nothing is on the
      // infinity base, no data is sent in the response.
      infinity_base_present_figures(infinity_base, sequence, response_data);
      break;
    }
    case 0xA2:
    {
      // A2 - Read Figure Data:
      // This reads a block of 16 bytes from a figure on the infinity base.
      // Attached data: II BB UU
      // II is the order the figure was added (00 for first, 01 for second and 02 for third etc).
      // BB is the block number. 00 is block 1, 01 is block 4, 02 is block 8, and 03 is block 12).
      // UU is either 00 or 01 -- not exactly sure what it indicates.
      infinity_base_query_block(infinity_base, buf[4], buf[5], response_data, sequence);
      break;
    }
    case 0xA3:
    {
      // A3 - Write Figure Data:
      // This writes a block of 16 bytes to a figure on the infinity base.
      // Attached data: II BB UU <16 bytes>
      // II is the order the figure was added (00 for first, 01 for second and 02 for third etc).
      // BB is the block number. 00 is block 1, 01 is block 4, 02 is block 8, and 03 is block 12).
      // UU is either 00 or 01 -- not exactly sure what it indicates.
      // <16 bytes> is the raw (encrypted) 16 bytes to be sent to the figure.
      infinity_base_write_block(infinity_base, buf[4], buf[5], &buf[7], response_data, sequence);
      break;
    }
    case 0xB4:
    {
      // B4 - Get Tag ID:
      // This gets the tag's unique ID for a figure on the infinity base.
      // The first byte is the order the figure was added (00 for first, 01 for second and 02 for
      // third etc). The infinity base will respond with 7 bytes (the tag ID).
      infinity_base_figure_identifier(infinity_base, buf[4], sequence, response_data);
      break;
    }
    case 0xB5:
    {
      // Get status?
      infinity_base_blank_response(sequence, response_data);
      break;
    }
    default:
      ERROR_LOG(IOS_USB, "Unhandled Infinity Base Command: %u", (unsigned)command);
      break;
    }

    memcpy(data, buf, 32);
    ScheduleTransfer(cmd, data, 500);
    if (infinity_waiting_empty(&m_response_list))
    {
      infinity_queries_push_back_growing(&m_queries, &response);
    }
    else
    {
      IntrMessage* const waiting = *infinity_waiting_front(&m_response_list);
      infinity_waiting_pop_front(&m_response_list);
      ScheduleTransfer(waiting, response_data, 1000);
    }
  }
  else
  {
    delete cmd;
  }

  return 0;
}

int InfinityUSB::SubmitTransfer(IsoMessage* cmd)
{
  DEBUG_LOG(IOS_USB, "[%04x:%04x %u] Isochronous: length=%04x endpoint=%02x num_packets=%02x",
            (unsigned)m_vid, (unsigned)m_pid, (unsigned)m_active_interface, cmd->length,
            (unsigned)cmd->endpoint, (unsigned)cmd->num_packets);
  delete cmd;
  return 0;
}

void InfinityUSB::ScheduleTransfer(TransferCommand* command, const u8* data, u64 expected_time_us)
{
  command->FillBuffer(data, 32);
  command->ScheduleTransferCompletion(32, expected_time_us);
  delete command;
}

}  // namespace IOS::HLE::USB
