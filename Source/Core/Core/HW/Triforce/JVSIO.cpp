// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/Triforce/JVSIO.h"

#include <cinttypes>
#include <cstring>
#include <vector>

#include <cstdio>
#include <utility>

#include "Common/Assert.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"
#include "Common/StringUtil.h"
#include "Common/Swap.h"

namespace
{
constexpr u8 JVSIO_SYNC = 0xe0;
constexpr u8 JVSIO_MARK = 0xd0;

constexpr u8 JVSIO_BROADCAST_ADDRESS = 0xff;
constexpr u8 JVSIO_HOST_ADDRESS = 0x00;

enum class JVSIOFeature : u8
{
  SwitchInput = 0x01,          // players, buttons, 0
  CoinInput = 0x02,            // slots, 0, 0
  AnalogInput = 0x03,          // channels, bits, 0
  RotaryInput = 0x04,          // channels, 0, 0
  KeycodeInput = 0x05,         // 0, 0, 0
  ScreenPositionInput = 0x06,  // X-bits, Y-bits, channels
  MiscSwitchInput = 0x07,      // SW-MSB, SW-LSB, 0

  CardSystem = 0x10,            // slots, 0, 0
  MedalHopper = 0x11,           // channels, 0, 0
  GeneralPurposeOutput = 0x12,  // slots, 0, 0
  AnalogOutput = 0x13,          // channels, 0, 0
  CharacterOutput = 0x14,       // width, height, type
  Backup = 0x15,                // 0, 0, 0
};

struct JVSIOFeatureSpec
{
  JVSIOFeature feature{};
  u8 param_a{};
  u8 param_b{};
  u8 param_c{};
};

enum class JVSIOCoinConditionCode : u8
{
  Normal = 0x00,
  CoinJam = 0x01,
  CounterDisconnected = 0x02,
  Busy = 0x03,
};

}  // namespace

namespace Triforce
{

enum class JVSIOStatusCode : u8
{
  Okay = 1,
  UnknownCommand = 2,
  ChecksumError = 3,
  ResponseOverflow = 4,
};

enum class JVSIOReportCode : u8
{
  Okay = 1,
  ParameterSizeError = 2,
  ParameterDataError = 3,
  Busy = 4,
};

enum class JVSIOCommand : u8
{
  IOIdentify = 0x10,
  CommandRevision = 0x11,
  JVSRevision = 0x12,
  CommVersion = 0x13,
  FeatureCheck = 0x14,
  MainID = 0x15,

  SwitchInput = 0x20,
  CoinInput = 0x21,
  AnalogInput = 0x22,
  RotaryInput = 0x23,
  KeycodeInput = 0x24,
  ScreenPositionInput = 0x25,
  MiscSwitchInput = 0x26,

  RemainingPayout = 0x2e,
  DataRetransmit = 0x2f,
  CoinCounterDec = 0x30,
  PayoutCounterInc = 0x31,
  GenericOutput = 0x32,  // Multiple bytes.
  AnalogOutput = 0x33,
  CharacterOutput = 0x34,
  CoinCounterInc = 0x35,
  PayoutCounterDec = 0x36,
  GenericOutputByte = 0x37,  // Single byte.
  GenericOutputBit = 0x38,   // Single bit.

  NamcoCommand = 0x70,

  Reset = 0xf0,
  SetAddress = 0xf1,
  CommMethodChange = 0xf2,
};

class JVSIORequestReader
{
public:
  JVSIORequestReader(const u8* data, std::size_t size) : m_data{data}, m_data_end{data + size} {}

  // The remaining bytes, lent; RemainingByteCount() of them.
  constexpr const u8* PeekBytes() const { return m_data; }

  // Returns the remaining readable byte count.
  constexpr std::size_t RemainingByteCount() const { return std::size_t(m_data_end - m_data); }

  constexpr u8 ReadByte()
  {
    DEBUG_ASSERT(RemainingByteCount() != 0);
    return *(m_data++);
  }

  constexpr void SkipBytes(std::size_t count)
  {
    DEBUG_ASSERT(RemainingByteCount() >= count);
    m_data += count;
  }

private:
  const u8* m_data;
  const u8* m_data_end;
};

class JVSIOResponseWriter
{
public:
  // Writes into buffer, capacity bytes long; *size is how much of it holds the frame.
  JVSIOResponseWriter(u8* buffer, std::size_t capacity, std::size_t* size)
      : m_buffer{buffer}, m_capacity{capacity}, m_size{*size}
  {
  }

  // Bytes past the capacity are counted but dropped: the frame overflows and EndFrame cuts it.
  void AddData(u8 value)
  {
    if (m_size < m_capacity)
      m_buffer[m_size] = value;
    m_size++;
  }

  void AddData(const void* data, std::size_t size)
  {
    const u8* const bytes = static_cast<const u8*>(data);
    for (std::size_t i = 0; i < size; i++)
      AddData(bytes[i]);
  }

  void StartFrame(u8 destination_node)
  {
    m_size = 0;

    // Note: The JVSIO_SYNC is not included here.
    AddData(destination_node);
    AddData(0);  // Later becomes byte count.
    AddData(0);  // Later becomes status code.
  }

  void EndFrame(JVSIOStatusCode status_code)
  {
    std::size_t count_with_checksum = m_size - 1;

    if (count_with_checksum > 255)
    {
      status_code = JVSIOStatusCode::ResponseOverflow;
      m_size = 3;
      count_with_checksum = 2;
      return;
    }

    // Write byte count to header.
    m_buffer[1] = u8(count_with_checksum);
    m_buffer[2] = u8(status_code);

    // Write checksum.
    u8 checksum = 0;
    for (std::size_t i = 0; i < m_size; i++)
      checksum += m_buffer[i];
    AddData(checksum);
  }

  void StartReport()
  {
    // To be filled in later with SetLastReportCode.
    m_last_report_code_index = m_size;
    AddData(0);
  }

  void SetLastReportCode(JVSIOReportCode code)
  {
    if (m_last_report_code_index < m_capacity)
      m_buffer[m_last_report_code_index] = u8(code);
  }

private:
  u8* const m_buffer;
  const std::size_t m_capacity;
  std::size_t& m_size;

  std::size_t m_last_report_code_index{};
};

// Attempts to decode exactly output_size bytes.
// On success, stores the number of escaped bytes read.
static bool UnescapeData(const u8* input, std::size_t input_size, u8* output,
                         std::size_t output_size, std::size_t* escaped_size)
{
  const u8* in = input;
  const u8* const in_end = input + input_size;

  u8* out = output;
  u8* const out_end = output + output_size;

  while (true)
  {
    if (out == out_end)
    {
      *escaped_size = std::size_t(in - input);  // Success.
      return true;
    }

    if (in == in_end)
      return false;

    u8 byte_value = *(in++);
    if (byte_value == JVSIO_MARK)
    {
      if (in == in_end)
        return false;

      byte_value = *(in++) + 0x01;
    }

    *(out++) = byte_value;
  }
}

JVSIOBoard::JVSIOBoard(IOPorts* io_ports) : m_io_ports{io_ports}
{
}

void JVSIOBoard::Update()
{
  // Update coin counters.
  const bool* const coin_inputs = m_io_ports->GetCoinInputs();
  for (std::size_t i = 0; i != IOPorts::COIN_SLOT_COUNT; ++i)
  {
    if (!std::exchange(m_coin_prev_states[i], coin_inputs[i]) && coin_inputs[i])
      ++m_coin_counts[i];
  }

  while (true)
  {
    const u8* const rx = GetRxBytes();
    const std::size_t rx_size = GetRxByteCount();

    if (!rx_size)
      break;  // Wait for more data.

    if (rx[0] != JVSIO_SYNC)
    {
      ERROR_LOG(SERIALINTERFACE_JVSIO, "Expected JVSIO_SYNC");
      ConsumeRxBytes(1);
      continue;
    }

    u8 unescaped_data[2 + 255];

    // Read 2 header bytes.
    std::size_t header_escaped_size;
    if (!UnescapeData(rx + 1, rx_size - 1, unescaped_data, 2, &header_escaped_size))
      break;  // Wait for more data.

    const u8 destination_node = unescaped_data[0];
    const u8 payload_size = unescaped_data[1];

    // Read remaining frame bytes.
    std::size_t payload_escaped_size;
    if (!UnescapeData(rx + 1 + header_escaped_size, rx_size - 1 - header_escaped_size,
                      unescaped_data + 2, payload_size, &payload_escaped_size))
    {
      break;  // Wait for more data.
    }

    // The frame is consumed whatever happens below; the bytes stay unescaped on the stack.
    ConsumeRxBytes(1 + header_escaped_size + payload_escaped_size);

    if (payload_size < 1)
    {
      ERROR_LOG(SERIALINTERFACE_JVSIO, "Empty payload");
      continue;
    }

    // Verify checksum.
    u8 expected_checksum = 0;
    for (std::size_t i = 0; i < std::size_t(payload_size) + 1; i++)
      expected_checksum += unescaped_data[i];
    if (expected_checksum != unescaped_data[payload_size + 1])
    {
      ERROR_LOG(SERIALINTERFACE_JVSIO, "Bad checksum");

      JVSIOResponseWriter writer{m_last_response, MAX_RESPONSE_SIZE, &m_last_response_size};
      writer.StartFrame(JVSIO_HOST_ADDRESS);
      writer.EndFrame(JVSIOStatusCode::ChecksumError);
      WriteResponse(m_last_response, m_last_response_size);
      continue;
    }

    JVSIORequestReader request{unescaped_data + 2, std::size_t(payload_size) - 1};

    if (destination_node == JVSIO_BROADCAST_ADDRESS)
    {
      ProcessBroadcastRequest(&request);
    }
    else if (destination_node == m_client_address)
    {
      ProcessUnicastRequest(&request);
    }
    else
    {
      WARN_LOG(SERIALINTERFACE_JVSIO, "Unexpected destination node: 0x%02x",
               (unsigned)destination_node);
    }

    if (const auto remaining = request.RemainingByteCount(); remaining > 0)
      WARN_LOG(SERIALINTERFACE_JVSIO, "Excess request bytes: %" PRIu64, (u64)remaining);
  }
}

void JVSIOBoard::ProcessBroadcastRequest(JVSIORequestReader* request)
{
  if (request->RemainingByteCount() < 1)
    return;

  const auto cmd = JVSIOCommand(request->ReadByte());
  switch (cmd)
  {
  case JVSIOCommand::Reset:
  {
    if (request->RemainingByteCount() < 1)
    {
      ERROR_LOG(SERIALINTERFACE_JVSIO, "Reset: ParameterSizeError");
      break;
    }

    if (request->ReadByte() == 0xd9)
    {
      NOTICE_LOG(SERIALINTERFACE_JVSIO, "Reset");
      m_client_address = 0;
      m_io_ports->GetStatusSwitches()[1] |= 0x01u;  // Update "sense" line.
    }

    // TODO: Does the real hardware reset coin counts ?

    m_io_ports->ResetGenericOutputs();
    m_last_response_size = 0;
    break;
  }
  case JVSIOCommand::SetAddress:
  {
    if (request->RemainingByteCount() < 1)
    {
      ERROR_LOG(SERIALINTERFACE_JVSIO, "SetAddress: ParameterSizeError");
      break;
    }

    const u8 address = request->ReadByte();

    // Note: We don't currently support daisy chaining.
    // This message would otherwise be conditionally ignored.

    INFO_LOG(SERIALINTERFACE_JVSIO, "SetAddress: %u", (unsigned)address);
    m_client_address = address;
    m_io_ports->GetStatusSwitches()[1] &= ~0x01u;  // Update "sense" line.

    JVSIOResponseWriter writer{m_last_response, MAX_RESPONSE_SIZE, &m_last_response_size};
    writer.StartFrame(JVSIO_HOST_ADDRESS);
    writer.AddData(u8(JVSIOReportCode::Okay));
    writer.EndFrame(JVSIOStatusCode::Okay);
    WriteResponse(m_last_response, m_last_response_size);
    break;
  }
  default:
    ERROR_LOG(SERIALINTERFACE_JVSIO, "ProcessBroadcastFrame: UnknownCommand: %02x",
              (unsigned)u8(cmd));
    break;
  }
}

void JVSIOBoard::ProcessUnicastRequest(JVSIORequestReader* request)
{
  if (request->RemainingByteCount() > 0 &&
      JVSIOCommand(request->PeekBytes()[0]) == JVSIOCommand::DataRetransmit)
  {
    request->SkipBytes(1);
    INFO_LOG(SERIALINTERFACE_JVSIO, "DataRetransmit");
    WriteResponse(m_last_response, m_last_response_size);
    return;
  }

  JVSIOResponseWriter response{m_last_response, MAX_RESPONSE_SIZE, &m_last_response_size};
  response.StartFrame(JVSIO_HOST_ADDRESS);

  FrameContext ctx{*request, response};

  while (true)
  {
    if (ctx.request.RemainingByteCount() == 0)
    {
      ctx.response.EndFrame(JVSIOStatusCode::Okay);
      break;
    }

    ctx.response.StartReport();

    const auto cmd = JVSIOCommand(ctx.request.ReadByte());
    JVSIOReportCode command_result;

    // Entire frame error.
    if (!HandleCommand(cmd, ctx, &command_result))
    {
      ERROR_LOG(SERIALINTERFACE_JVSIO, "HandleCommand: cmd:%02x StatusCode:%u", (unsigned)u8(cmd),
                (unsigned)u8(JVSIOStatusCode::UnknownCommand));
      ctx.response.EndFrame(JVSIOStatusCode::UnknownCommand);
      break;
    }

    ctx.response.SetLastReportCode(command_result);

    // Command error.
    if (command_result != JVSIOReportCode::Okay)
    {
      ERROR_LOG(SERIALINTERFACE_JVSIO, "HandleCommand: cmd:%02x ReportCode:%u", (unsigned)u8(cmd),
                (unsigned)u8(command_result));
      ctx.response.EndFrame(JVSIOStatusCode::Okay);
      break;
    }
  }

  WriteResponse(m_last_response, m_last_response_size);
}

void JVSIOBoard::WriteResponse(const u8* response, std::size_t size)
{
  WriteTxByte(JVSIO_SYNC);

  for (std::size_t i = 0; i < size; i++)
  {
    const u8 byte_value = response[i];
    const bool needs_escaping = byte_value == JVSIO_SYNC || byte_value == JVSIO_MARK;
    if (needs_escaping)
    {
      WriteTxByte(JVSIO_MARK);
      WriteTxByte(byte_value - 0x01);
    }
    else
    {
      WriteTxByte(byte_value);
    }
  }
}

// Sets a command's report code; the command was known
static bool Report(JVSIOReportCode* report, JVSIOReportCode code)
{
  *report = code;
  return true;
}

bool JVSIOBoard::HandleCommand(JVSIOCommand cmd, FrameContext ctx, JVSIOReportCode* report)
{
  switch (cmd)
  {
  case JVSIOCommand::CommandRevision:
  {
    ctx.response.AddData(0x11);
    INFO_LOG(SERIALINTERFACE_JVSIO, "CommandRevision");
    return Report(report, JVSIOReportCode::Okay);
  }
  case JVSIOCommand::JVSRevision:
  {
    ctx.response.AddData(0x20);
    INFO_LOG(SERIALINTERFACE_JVSIO, "JVSRevision");
    return Report(report, JVSIOReportCode::Okay);
  }
  case JVSIOCommand::CommVersion:
  {
    ctx.response.AddData(0x10);
    INFO_LOG(SERIALINTERFACE_JVSIO, "CommVersion");
    return Report(report, JVSIOReportCode::Okay);
  }
  case JVSIOCommand::MainID:
  {
    const u8* const remaining_bytes = ctx.request.PeekBytes();
    const std::size_t remaining_count = ctx.request.RemainingByteCount();
    const void* const null_byte = std::memchr(remaining_bytes, 0, remaining_count);

    if (!null_byte)
      return Report(report, JVSIOReportCode::ParameterDataError);

    const char* const main_id_str = reinterpret_cast<const char*>(remaining_bytes);
    const std::size_t main_id_size = static_cast<const u8*>(null_byte) - remaining_bytes;
    ctx.request.SkipBytes(main_id_size + 1);

    INFO_LOG(SERIALINTERFACE_JVSIO, "MainID: %.*s", static_cast<int>(main_id_size), main_id_str);
    return Report(report, JVSIOReportCode::Okay);
  }
  case JVSIOCommand::SwitchInput:
  {
    if (ctx.request.RemainingByteCount() < 2)
      return Report(report, JVSIOReportCode::ParameterSizeError);

    const u8 player_count = ctx.request.ReadByte();
    const u8 bytes_per_player = ctx.request.ReadByte();

    DEBUG_LOG(SERIALINTERFACE_JVSIO, "SwitchInput: player_count:%u bytes_per_player:%u",
              (unsigned)player_count, (unsigned)bytes_per_player);

    ctx.response.AddData(*m_io_ports->GetSystemInputs());

    for (u8 player_index = 0; player_index != player_count; ++player_index)
    {
      const u8* const switch_inputs = m_io_ports->GetSwitchInputs(player_index);
      const std::size_t bytes_to_use =
          bytes_per_player < IOPorts::SWITCH_INPUT_BYTES_PER_PLAYER ?
              bytes_per_player :
              IOPorts::SWITCH_INPUT_BYTES_PER_PLAYER;

      ctx.response.AddData(switch_inputs, bytes_to_use);

      // Pad data if the game requests more inputs than we have (unlikely).
      for (std::size_t i = bytes_to_use; i != bytes_per_player; ++i)
        ctx.response.AddData(u8{});
    }

    return Report(report, JVSIOReportCode::Okay);
  }
  case JVSIOCommand::AnalogInput:
  {
    if (ctx.request.RemainingByteCount() < 1)
      return Report(report, JVSIOReportCode::ParameterSizeError);

    const u8 channel_count = ctx.request.ReadByte();

    DEBUG_LOG(SERIALINTERFACE_JVSIO, "AnalogInput: channel_count:%u", (unsigned)channel_count);

    const u16* const analog_inputs = m_io_ports->GetAnalogInputs();
    const std::size_t inputs_to_use = channel_count < IOPorts::ANALOG_INPUT_COUNT ?
                                          channel_count :
                                          IOPorts::ANALOG_INPUT_COUNT;

    for (std::size_t i = 0; i != inputs_to_use; ++i)
    {
      ctx.response.AddData(u8(analog_inputs[i] >> 8));
      ctx.response.AddData(u8(analog_inputs[i]));
    }

    // Pad data if the game requests more inputs than we have (unlikely).
    for (std::size_t i = inputs_to_use; i != channel_count; ++i)
    {
      ctx.response.AddData(u8(IOPorts::NEUTRAL_ANALOG_VALUE >> 8));
      ctx.response.AddData(u8(IOPorts::NEUTRAL_ANALOG_VALUE));
    }

    return Report(report, JVSIOReportCode::Okay);
  }
  case JVSIOCommand::GenericOutput:
  {
    if (ctx.request.RemainingByteCount() < 1)
      return Report(report, JVSIOReportCode::ParameterSizeError);

    const u8 byte_count = ctx.request.ReadByte();

    if (ctx.request.RemainingByteCount() < byte_count)
      return Report(report, JVSIOReportCode::ParameterSizeError);

    const u8* const outputs = ctx.request.PeekBytes();

    DEBUG_LOG(SERIALINTERFACE_JVSIO, "GenericOutput: %s",
              common_bytes_to_hex_string(outputs, byte_count).str);

    m_io_ports->SetGenericOutputs(outputs, byte_count);

    ctx.request.SkipBytes(byte_count);

    return Report(report, JVSIOReportCode::Okay);
  }
  case JVSIOCommand::CoinInput:
  {
    if (ctx.request.RemainingByteCount() < 1)
      return Report(report, JVSIOReportCode::ParameterSizeError);

    const u8 slot_count = ctx.request.ReadByte();

    DEBUG_LOG(SERIALINTERFACE_JVSIO, "CoinInput: slot_count:%u", (unsigned)slot_count);

    for (u8 i = 0; i != slot_count; ++i)
    {
      auto condition_code = JVSIOCoinConditionCode::Normal;
      u16 coin_count = 0;

      if (i < IOPorts::COIN_SLOT_COUNT)
      {
        coin_count = m_coin_counts[i];
      }
      else
      {
        condition_code = JVSIOCoinConditionCode::CounterDisconnected;
      }

      // Top 2 bits contain the condition code.
      // Bottom 14 bits contain the coin count.
      const u16 data = u16((u32(condition_code) << 14) | (coin_count & 0x3fffu));

      ctx.response.AddData(u8(data >> 8));
      ctx.response.AddData(u8(data));
    }

    return Report(report, JVSIOReportCode::Okay);
  }
  case JVSIOCommand::CoinCounterDec:
  case JVSIOCommand::CoinCounterInc:
  {
    if (ctx.request.RemainingByteCount() < 3)
      return Report(report, JVSIOReportCode::ParameterSizeError);

    const u8 slot = ctx.request.ReadByte();
    const u32 coin_msb = ctx.request.ReadByte();
    const u32 coin_lsb = ctx.request.ReadByte();

    const auto adjustment =
        s32((coin_msb << 8u) | coin_lsb) * ((cmd == JVSIOCommand::CoinCounterDec) ? -1 : +1);

    NOTICE_LOG(SERIALINTERFACE_JVSIO, "CoinCounter: slot:%u adjustment:%d", (unsigned)slot,
               adjustment);

    if (slot < IOPorts::COIN_SLOT_COUNT)
    {
      const s32 count = m_coin_counts[slot] + adjustment;
      m_coin_counts[slot] = u16(count < 0 ? 0 : count > 0x3fff ? 0x3fff : count);
    }

    return Report(report, JVSIOReportCode::Okay);
  }
  default:
    return false;
  }
}

// JVS board specs largely sourced from:
// https://www.arcade-projects.com/threads/jvs-information-extractor.2071/

bool Namco_FCA_JVSIOBoard::HandleCommand(JVSIOCommand cmd, FrameContext ctx,
                                         JVSIOReportCode* report)
{
  switch (cmd)
  {
  case JVSIOCommand::IOIdentify:
  {
    INFO_LOG(SERIALINTERFACE_JVSIO, "IOIdentify");
    static const char id[] = "namco ltd.;FCA-1;Ver1.01;JPN,Multipurpose + Rotary Encoder";
    ctx.response.AddData(id, sizeof(id));
    return Report(report, JVSIOReportCode::Okay);
  }
  case JVSIOCommand::FeatureCheck:
  {
    INFO_LOG(SERIALINTERFACE_JVSIO, "FeatureCheck");
    static constexpr JVSIOFeatureSpec features[] = {
        {JVSIOFeature::SwitchInput, 1, 16},
        {JVSIOFeature::CoinInput, 2},
        {JVSIOFeature::AnalogInput, 7},
        // Disabled to avoid unnecessary implementation of JVSIOCommand::RotaryInput
        // {JVSIOFeature::RotaryInput, 2},
        {JVSIOFeature::GeneralPurposeOutput, 6},
        {JVSIOFeature::AnalogOutput, 4},
    };
    ctx.response.AddData(features, sizeof(features));
    ctx.response.AddData(u8{});  // End code

    return Report(report, JVSIOReportCode::Okay);
  }
  case JVSIOCommand::NamcoCommand:
  {
    if (ctx.request.RemainingByteCount() < 1)
      return Report(report, JVSIOReportCode::ParameterSizeError);

    const u8 namco_command = ctx.request.ReadByte();

    if (namco_command == 0x18)
    {
      constexpr u32 param_size = 4;

      if (ctx.request.RemainingByteCount() < param_size)
        return Report(report, JVSIOReportCode::ParameterSizeError);

      INFO_LOG(SERIALINTERFACE_JVSIO, "NAMCO_COMMAND(%02x): %s", (unsigned)namco_command,
               common_bytes_to_hex_string(ctx.request.PeekBytes(), param_size).str);

      ctx.request.SkipBytes(param_size);
      ctx.response.AddData(0xff);
    }
    else
    {
      ERROR_LOG(SERIALINTERFACE_JVSIO, "Unknown NAMCO_COMMAND: %02x", (unsigned)namco_command);
      return Report(report, JVSIOReportCode::ParameterDataError);
    }

    return Report(report, JVSIOReportCode::Okay);
  }
  default:
    return JVSIOBoard::HandleCommand(cmd, ctx, report);
  }
}

bool Sega_837_13551_JVSIOBoard::HandleCommand(JVSIOCommand cmd, FrameContext ctx,
                                              JVSIOReportCode* report)
{
  switch (cmd)
  {
  case JVSIOCommand::IOIdentify:
  {
    INFO_LOG(SERIALINTERFACE_JVSIO, "IOIdentify");
    static const char id[] = "SEGA ENTERPRISES,LTD.;I/O BD JVS;837-13551 ;Ver1.00;98/10";
    ctx.response.AddData(id, sizeof(id));
    return Report(report, JVSIOReportCode::Okay);
  }
  case JVSIOCommand::FeatureCheck:
  {
    INFO_LOG(SERIALINTERFACE_JVSIO, "FeatureCheck");
    static constexpr JVSIOFeatureSpec features[] = {
        {JVSIOFeature::SwitchInput, 2, 13},
        {JVSIOFeature::CoinInput, 2},
        {JVSIOFeature::AnalogInput, 8},
        {JVSIOFeature::GeneralPurposeOutput, 6},
    };
    ctx.response.AddData(features, sizeof(features));
    ctx.response.AddData(u8{});  // End code

    return Report(report, JVSIOReportCode::Okay);
  }
  default:
    return JVSIOBoard::HandleCommand(cmd, ctx, report);
  }
}

bool Sega_837_13844_JVSIOBoard::HandleCommand(JVSIOCommand cmd, FrameContext ctx,
                                              JVSIOReportCode* report)
{
  switch (cmd)
  {
  case JVSIOCommand::IOIdentify:
  {
    INFO_LOG(SERIALINTERFACE_JVSIO, "IOIdentify");
    static const char id[] = "SEGA ENTERPRISES,LTD.;837-13844-01 I/O CNTL BD2 ;Ver1.00;99/07";
    ctx.response.AddData(id, sizeof(id));
    return Report(report, JVSIOReportCode::Okay);
  }
  case JVSIOCommand::FeatureCheck:
  {
    INFO_LOG(SERIALINTERFACE_JVSIO, "FeatureCheck");
    static constexpr JVSIOFeatureSpec features[] = {
        {JVSIOFeature::SwitchInput, 2, 12},
        {JVSIOFeature::CoinInput, 2},
        {JVSIOFeature::AnalogInput, 8},
        {JVSIOFeature::GeneralPurposeOutput, 22},
    };
    ctx.response.AddData(features, sizeof(features));
    ctx.response.AddData(u8{});  // End code

    return Report(report, JVSIOReportCode::Okay);
  }
  default:
    return JVSIOBoard::HandleCommand(cmd, ctx, report);
  }
}

void JVSIOBoard::DoState(pointer_wrap_t* p)
{
  SerialDevice::DoState(p);

  POINTER_WRAP_DO(p, m_client_address);

  // Same layout as the std::vector this replaced: the byte count, then the bytes.
  u32 response_size = u32(m_last_response_size);
  POINTER_WRAP_DO(p, response_size);
  if (response_size > MAX_RESPONSE_SIZE)
  {
    m_last_response_size = 0;
    p->mode = POINTER_WRAP_MEASURE;
    return;
  }
  m_last_response_size = response_size;
  pointer_wrap_do(p, m_last_response, response_size);

  POINTER_WRAP_DO(p, m_coin_counts);
  POINTER_WRAP_DO(p, m_coin_prev_states);
}

}  // namespace Triforce
