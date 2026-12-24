// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Based on: https://github.com/GXTX/YACardEmu
// Copyright (C) 2020-2023 wutno (https://github.com/GXTX)
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/MagCard/MagneticCardReader.h"

#include <bit>
#include <cinttypes>
#include <cstdio>
#include <cstring>

#include <retro_miscellaneous.h>

#include "Common/FileUtil.h"
#include "Common/Logging/Log.h"
#include "Common/RFile.h"
#include "Common/StringUtil.h"
#include "Core/Core.h"

namespace MagCard
{

constexpr std::string_view VERSION_STRING = "AP:S1234-5678,OS:S9012-3456,0000";

constexpr u8 START_OF_TEXT = 0x02;
constexpr u8 END_OF_TEXT = 0x03;
constexpr u8 ENQUIRY = 0x05;
constexpr u8 ACK = 0x06;
constexpr u8 NACK = 0x15;

enum class BitMode : u8
{
  SevenBitParity = 0x30,
  EightBitNoParity = 0x31,
};

enum class Track : u8
{
  Track_1 = 0x30,
  Track_2 = 0x31,
  Track_3 = 0x32,
  Track_1_And_2 = 0x33,
  Track_1_And_3 = 0x34,
  Track_2_And_3 = 0x35,
  Track_1_2_And_3 = 0x36,
};

// A bit for each track the type stands for, the first track's lowest; 0 for no known type
static u32 GetTrackMask(Track track)
{
  switch (track)
  {
  case Track::Track_1:
    return 1 << 0;
  case Track::Track_2:
    return 1 << 1;
  case Track::Track_3:
    return 1 << 2;
  case Track::Track_1_And_2:
    return (1 << 0) | (1 << 1);
  case Track::Track_1_And_3:
    return (1 << 0) | (1 << 2);
  case Track::Track_2_And_3:
    return (1 << 1) | (1 << 2);
  case Track::Track_1_2_And_3:
    return (1 << 0) | (1 << 1) | (1 << 2);
  default:
    return 0;
  }
}

MagneticCardReader::MagneticCardReader(MagneticCardReader::Settings* settings)
    : m_card_settings{settings}
{
}

MagneticCardReader::~MagneticCardReader()
{
  if (IsCardLoaded())
  {
    // Games do seem to write the entire save data in a single command.
    // But the printed messages are another story.
    // I suppose there's potential for data loss here.
    WARN_LOG(SERIALINTERFACE_CARD, "Shutdown before ejecting card!");
  }
}

void MagneticCardReader::Command_10_Initialize()
{
  EjectCard();
  m_status.SoftReset();
  FinishCommand();
}

void MagneticCardReader::Command_20_ReadStatus()
{
  m_status.SoftReset();
  FinishCommand();
}

void MagneticCardReader::Command_33_ReadData()
{
  enum class Mode : u8
  {
    Standard = 0x30,      // read 69-bytes
    ReadVariable = 0x31,  // variable length read
    CardCapture = 0x32,   // pull in card
  };

  if (m_current_packet_size < 3)
  {
    SetPError(P::SYSTEM_ERR);
    return;
  }

  const auto mode = Mode(m_current_packet[0]);
  // const auto bit_mode = BitMode(m_current_packet[1]);
  const auto track = Track(m_current_packet[2]);

  switch (m_current_step)
  {
  case 1:
    if (mode == Mode::CardCapture)
      INFO_LOG(SERIALINTERFACE_CARD, "Command_33_ReadData: CardCapture");
    break;
  case 2:
  {
    // Doesn't return card data.
    if (mode == Mode::CardCapture)
    {
      if (!IsCardPresent())
      {
        m_status.s = S::WAITING_FOR_CARD;
        --m_current_step;
        break;
      }

      // How does hardware behave when the card is already elsewhere in the machine ?
      if (m_status.r != R::READ_WRITE_HEAD)
      {
        NOTICE_LOG(SERIALINTERFACE_CARD, "Capturing Card.");

        MoveCard(R::READ_WRITE_HEAD);
        ReadCardFile();

        Core::DisplayMessage("Inserted Magnetic Card");
      }
      break;
    }

    DEBUG_LOG(SERIALINTERFACE_CARD, "Command_33_ReadData: mode %02x track %02x", (unsigned)u8(mode),
              (unsigned)u8(track));

    const u32 track_mask = GetTrackMask(track);

    if (!IsCardLoaded() || !track_mask)
    {
      SetPError(P::ILLEGAL_ERR);
      return;
    }

    for (std::size_t track_index = 0; track_index < NUM_TRACKS; track_index++)
    {
      if (!(track_mask & (1u << track_index)))
        continue;

      auto& track_data = m_card_data[track_index];
      if (!track_data.present)
      {
        SetPError(P::READ_ERR);
        WARN_LOG(SERIALINTERFACE_CARD, "Command_33_ReadData: Empty track %02" PRIx64,
                 (u64)track_index);
        // TODO: Are we supposed to return partial data ?
        return;
      }

      AppendPayload(track_data.data, sizeof(track_data.data));
    }
    break;
  }
  default:
    break;
  }

  if (m_current_step >= 2)
    FinishCommand();
}

void MagneticCardReader::Command_35_GetData()
{
  switch (m_current_step)
  {
  case 2:
    if (!IsCardLoaded())
    {
      // TODO: Is this correct ?
      SetPError(P::ILLEGAL_ERR);
      return;
    }

    for (auto& track_data : m_card_data)
    {
      if (!track_data.present)
      {
        SetPError(P::READ_ERR);
        // TODO: Are we supposed to return partial data ?
        return;
      }

      AppendPayload(track_data.data, sizeof(track_data.data));
    }
    break;
  default:
    break;
  }

  if (m_current_step >= 2)
    FinishCommand();
}

void MagneticCardReader::Command_40_Cancel()
{
  m_status.SoftReset();
  FinishCommand();
}

void MagneticCardReader::Command_53_WriteData()
{
  enum class Mode : u8
  {
    Standard = 0x30,  // 69-bytes
  };

  if (m_current_packet_size < 3)
  {
    SetPError(P::SYSTEM_ERR);
    return;
  }

  if (m_current_step < 2)
    return;

  const auto mode = Mode(m_current_packet[0]);
  // const auto bit_mode = BitMode(m_current_packet[1]);
  auto track = Track(m_current_packet[2]);

  const u32 track_mask = GetTrackMask(track);
  const std::size_t track_count = std::popcount(track_mask);
  const std::size_t proper_payload_size = track_count * TRACK_SIZE;
  // The tracks written, one after the other
  const u8* payload = m_current_packet + 3;
  const std::size_t payload_size = m_current_packet_size - 3;

  if (mode != Mode::Standard || !IsCardLoaded() || !track_mask ||
      payload_size != proper_payload_size)
  {
    WARN_LOG(SERIALINTERFACE_CARD, "Command_53_WriteData: Failed.");
    SetPError(P::ILLEGAL_ERR);
    return;
  }

  INFO_LOG(SERIALINTERFACE_CARD, "Command_53_WriteData: Writing %" PRIu64 " track(s) to memory.",
           (u64)track_count);

  for (std::size_t track_index = 0; track_index < NUM_TRACKS; track_index++)
  {
    if (!(track_mask & (1u << track_index)))
      continue;

    auto& track_data = m_card_data[track_index];
    track_data.present = true;
    std::memcpy(track_data.data, payload, TRACK_SIZE);
    payload += TRACK_SIZE;
  }

  Core::DisplayMessage("Writing Magnetic Card");

  WriteCardFile();

  FinishCommand();
}

void MagneticCardReader::Command_78_PrintSettings()
{
  m_status.SoftReset();
  FinishCommand();
}

void MagneticCardReader::Command_7A_RegisterFont()
{
  m_status.SoftReset();
  FinishCommand();
}

void MagneticCardReader::Command_7B_PrintImage()
{
  // TODO: Are these print functions supposed to succeed before the card is actually grabbed ?
  if (!IsCardPresent())
  {
    SetPError(P::PRINT_ERR);
    return;
  }
  m_status.SoftReset();
  FinishCommand();
}

void MagneticCardReader::Command_7C_PrintLine()
{
  if (m_current_packet_size < 3)
  {
    SetPError(P::SYSTEM_ERR);
    return;
  }

  switch (m_current_step)
  {
  case 1:
  {
    if (!IsCardPresent())
    {
      SetPError(P::PRINT_ERR);
      return;
    }

    // FIXME: Should we only move the head when we're actually about to print?
    MoveCard(R::THERMAL_HEAD);
    break;
  }
  case 2:
    MoveCard(R::READ_WRITE_HEAD);
    break;
  default:
    break;
  }

  if (m_current_step >= 2)
    FinishCommand();
}

void MagneticCardReader::Command_7D_Erase()
{
  switch (m_current_step)
  {
  case 1:
    if (!IsCardPresent())
    {
      SetPError(P::PRINT_ERR);
      return;
    }
    MoveCard(R::THERMAL_HEAD);
    break;
  case 2:
    MoveCard(R::READ_WRITE_HEAD);
    break;
  default:
    break;
  }

  if (m_current_step >= 2)
    FinishCommand();
}

void MagneticCardReader::Command_7E_PrintBarcode()
{
  switch (m_current_step)
  {
  case 2:
    if (!IsCardPresent())
    {
      SetPError(P::ILLEGAL_ERR);
      return;
    }
    break;
  default:
    break;
  }

  if (m_current_step >= 2)
    FinishCommand();
}

void MagneticCardReader::Command_80_EjectCard()
{
  if (m_current_step >= 3)
  {
    EjectCard();
    FinishCommand();
  }
}

void MagneticCardReader::Command_A0_Clean()
{
  switch (m_current_step)
  {
  case 2:
    // TODO: How is this command supposed to behave if a card is already in the machine ?
    if (!IsCardLoaded())
    {
      NOTICE_LOG(SERIALINTERFACE_CARD, "Inserting cleaning card.");
      Core::DisplayMessage("Inserting cleaning card");
      MoveCard(R::THERMAL_HEAD);
    }
    break;
  case 3:
    EjectCard();
    break;
  default:
    break;
  }

  if (m_current_step >= 3)
    FinishCommand();
}

void MagneticCardReader::Command_B0_DispenseCard()
{
  enum class Mode : u8
  {
    Dispense = 0x31,
    CheckOnly = 0x32,
  };

  // MarioKart GP1 issues this command without options.
  auto mode = Mode::Dispense;
  if (m_current_packet_size != 0)
  {
    mode = Mode(m_current_packet[0]);
  }

  switch (m_current_step)
  {
  case 2:
    if (mode == Mode::CheckOnly)
    {
      if (m_card_settings->report_dispenser_empty)
      {
        m_status.s = S::DISPENSER_EMPTY;
      }
      else
      {
        m_status.s = S::CARD_FULL;
      }
    }
    else
    {
      DispenseCard();
    }
    break;
  case 3:
    if (m_status.r == R::DISPENSER_THERMAL)
    {
      MoveCard(R::READ_WRITE_HEAD);
    }
    break;
  default:
    break;
  }

  if (m_current_step >= 3)
    FinishCommand();
}

void MagneticCardReader::Command_C0_ControlLED()
{
  // We don't need to handle this properly but let's leave some notes.
  enum class Mode : u8
  {
    Off = 0x30,
    On = 0x31,
    SlowBlink = 0x32,
    FastBlink = 0x33,
  };

  m_status.SoftReset();
  FinishCommand();
}

void MagneticCardReader::Command_C1_SetPrintRetry()
{
  // We don't need to handle this properly but let's leave some notes
  // m_current_packet[0] == 0x31 NONE ~ 0x39 MAX8
  m_status.SoftReset();
  FinishCommand();
}

void MagneticCardReader::Command_D0_ControlShutter()
{
  // Only BR model supports this command.
  SetSError(S::ILLEGAL_COMMAND);
}

void MagneticCardReader::Command_F0_GetVersion()
{
  AppendPayload(VERSION_STRING.data(), VERSION_STRING.size());

  m_status.SoftReset();
  FinishCommand();
}

void MagneticCardReader::ClearCardInMemory()
{
  for (TrackData& track_data : m_card_data)
    track_data.present = false;
}

void MagneticCardReader::GetCardFilePath(char* out, std::size_t out_size) const
{
  std::snprintf(out, out_size, "%s%s", m_card_settings->card_path.c_str(),
                m_card_settings->card_name.c_str());
}

bool MagneticCardReader::CardFileExists() const
{
  char full_path[PATH_MAX_LENGTH];
  GetCardFilePath(full_path, sizeof(full_path));
  return common_file_exists(full_path);
}

void MagneticCardReader::ReadCardFile()
{
  NOTICE_LOG(SERIALINTERFACE_CARD, "Reading card data from: %s",
             m_card_settings->card_name.c_str());

  ClearCardInMemory();

  char full_path[PATH_MAX_LENGTH];
  GetCardFilePath(full_path, sizeof(full_path));

  RFILE* const file = rfile_open(full_path, "rb");

  const u64 file_size = rfile_size(file);
  const auto complete_track_count = file_size / TRACK_SIZE;
  const auto excess_byte_count = file_size % TRACK_SIZE;

  if (file_size == 0 || excess_byte_count != 0 || complete_track_count > NUM_TRACKS)
  {
    ERROR_LOG(SERIALINTERFACE_CARD, "ReadCardFile: Incorrect card file size: %" PRIu64,
              (u64)file_size);
  }

  const u32 tracks_to_read =
      complete_track_count < NUM_TRACKS ? u32(complete_track_count) : u32(NUM_TRACKS);
  for (u32 track_num = 0; track_num != tracks_to_read; ++track_num)
  {
    auto& track_data = m_card_data[track_num];
    track_data.present = true;
    std::memset(track_data.data, 0, sizeof(track_data.data));

    if (!rfile_read(file, track_data.data, sizeof(track_data.data)))
    {
      ERROR_LOG(SERIALINTERFACE_CARD, "File read failed.");
      track_data.present = false;
      break;
    }

    DEBUG_LOG(SERIALINTERFACE_CARD, "ReadCardFile: track:%u data:%s", track_num,
              common_hex_dump(track_data.data, sizeof(track_data.data)).str);
  }
  rfile_close(file);
}

void MagneticCardReader::WriteCardFile()
{
  // Note: Creating empty cards upsets games when reinserting them later.
  // Games expect to dispense their own blank cards, not have such cards inserted.
  // We only write files when the game itself writes, so this won't happen.

  NOTICE_LOG(SERIALINTERFACE_CARD, "Writing card data to: %s", m_card_settings->card_name.c_str());

  char full_path[PATH_MAX_LENGTH];
  GetCardFilePath(full_path, sizeof(full_path));

  RFILE* const file = rfile_open(full_path, "wb");

  for (std::size_t track_num = 0; track_num != NUM_TRACKS; ++track_num)
  {
    const auto& track_data = m_card_data[track_num];

    if (!track_data.present)
    {
      DEBUG_LOG(SERIALINTERFACE_CARD, "WriteCardFile: Skipping empty track:%" PRIu64,
                (u64)track_num);
      continue;
    }

    DEBUG_LOG(SERIALINTERFACE_CARD, "WriteCardFile: track:%" PRIu64 " data:%s", (u64)track_num,
              common_hex_dump(track_data.data, sizeof(track_data.data)).str);

    // FYI: Our simple file format assumes contiguously filled tracks.
    // I don't think games ever just skip the 2nd track,
    //  but we better write out every used tracks at the correct offset in case they do.
    if (!rfile_seek(file, s64(track_num * TRACK_SIZE), RETRO_VFS_SEEK_POSITION_START) ||
        !rfile_write(file, track_data.data, sizeof(track_data.data)))
    {
      ERROR_LOG(SERIALINTERFACE_CARD, "File write failed.");
    }
  }
  rfile_close(file);
}

void MagneticCardReader::SetPError(P error_code)
{
  WARN_LOG(SERIALINTERFACE_CARD, "SetPError: %02x", (unsigned)u8(error_code));
  m_status.p = error_code;
  FinishCommand();
}

void MagneticCardReader::SetSError(S error_code)
{
  WARN_LOG(SERIALINTERFACE_CARD, "SetSError: %02x", (unsigned)u8(error_code));
  m_status.s = error_code;
  FinishCommand();
}

void MagneticCardReader::Update()
{
  while (true)
  {
    const u8* const read = GetRxBytes();
    const std::size_t read_size = GetRxByteCount();
    if (!read_size)
      break;

    const u8 first_byte = read[0];
    if (first_byte == ENQUIRY)
    {
      // ENQUIRY
      // The host sends this regularly.
      // This triggers sending of the latest command buffer.
      // We also step the state machine here.

      DEBUG_LOG(SERIALINTERFACE_CARD, "Process: ENQ");

      // TODO: Get time from Core rather than assuming.
      const DT elapsed_time = DT_FROM_MS(50);

      StepStateMachine(elapsed_time);
      StepStatePerson(elapsed_time);

      BuildPacket();

      ConsumeRxBytes(1);
      continue;
    }

    if (first_byte != START_OF_TEXT)
    {
      ERROR_LOG(SERIALINTERFACE_CARD, "Process: Unexpected %02x", (unsigned)first_byte);
      ConsumeRxBytes(1);
      continue;
    }

    // START_OF_TEXT
    // This is a command packet. The next byte provides the size.
    // Upon read they ACK or NACK and start processing of a command.

    if (read_size < 2)
      break;  // Wait for more data.

    const std::size_t packet_size = read[1];
    if (packet_size > read_size - 2)
      break;  // Wait for more data.

    if (ReceivePacket(read + 2, packet_size))
    {
      DEBUG_LOG(SERIALINTERFACE_CARD, "Writing ACK");
      WriteTxByte(ACK);
    }
    else
    {
      WARN_LOG(SERIALINTERFACE_CARD, "Writing NACK");
      WriteTxByte(NACK);
    }

    ConsumeRxBytes(packet_size + 2);
  }
}

bool MagneticCardReader::ReceivePacket(const u8* packet, std::size_t size)
{
  DEBUG_LOG(SERIALINTERFACE_CARD, "ReceivePacket: %s", common_hex_dump(packet, size).str);

  if (size < 6)
  {
    WARN_LOG(SERIALINTERFACE_CARD, "ReceivePacket: Bad packet size!");
    return false;
  }

  if (packet[size - 2] != END_OF_TEXT)
  {
    WARN_LOG(SERIALINTERFACE_CARD, "ReceivePacket: Missing END_OF_TEXT!");
    return false;
  }

  // The final byte is an XOR checksum of all previous bytes,
  //  including the count byte that we already chopped off.
  u8 checksum = u8(size);
  for (std::size_t i = 0; i < size; i++)
    checksum ^= packet[i];
  if (checksum != 0)
  {
    WARN_LOG(SERIALINTERFACE_CARD, "ReceivePacket: Bad checksum!");
    return false;
  }

  const u8 new_command = packet[0];

  if (IsRunningCommand())
  {
    if (new_command == 0x40)  // Cancel.
    {
      INFO_LOG(SERIALINTERFACE_CARD, "ReceivePacket: Cancelling command: %02x",
               (unsigned)m_current_command);
    }
    else
    {
      // What does the real hardware do here ?
      WARN_LOG(SERIALINTERFACE_CARD,
               "ReceivePacket: Running command: %02x interrupted by command: %02x",
               (unsigned)m_current_command, (unsigned)new_command);
    }
  }

  m_current_command = new_command;

  // Copy the payload.
  // We're skipping the command number and the host's 3 status bytes,
  //  and dropping the END_OF_TEXT and checksum.
  // A packet is at most 255 bytes, so its parameters fit.
  m_current_packet_size = u32(size - 6);
  std::memcpy(m_current_packet, packet + 4, m_current_packet_size);

  // TODO: Is this sensible for every command ?
  m_status.SoftReset();

  // Start the new command.
  m_status.s = S::RUNNING_COMMAND;
  m_current_step = 1;
  m_command_payload_size = 0;

  return true;
}

void MagneticCardReader::StepStatePerson(DT elapsed_time)
{
  m_time_since_person_moved_card += elapsed_time;

  // F-Zero AX: Polls for a card with command 0x20 ReadStatus().
  //  It demands a card is removed from "ENTRY_SLOT" during boot.
  //  It pauses and spams ReadStatus() until that happens.
  //  When wanted, it loads a card detected at the "ENTRY_SLOT" position.
  //  There's not a perfectly reliably way to detect when it wants a card.
  //
  // MarioKart GP: Polls for wanted cards with command 0x33 ReadData(Mode:CardCapture).
  //  It does this regardless of the card being detected in the "ENTRY_SLOT" position.
  //  This makes it easy to detect when cards are wanted.
  //  It pauses until cards are pulled from "ENTRY_SLOT" on game over.

  // This logic tries to emulate a person following those rules.

  // People can't interact with cards inside the machine.
  if (IsCardLoaded())
    return;

  if (!IsCardPresent())
  {
    if (m_card_settings->insert_card_when_possible && IsReadyForCard() &&
        m_time_since_person_moved_card > DT_FROM_MS(500) && CardFileExists())
    {
      // Place the card in the entry slot after a delay.
      NOTICE_LOG(SERIALINTERFACE_CARD, "Inserting card.");
      m_status.r = R::ENTRY_SLOT;
      m_time_since_person_moved_card = {};
    }

    return;
  }

  const bool machine_moved_card_last =
      m_time_since_machine_moved_card < m_time_since_person_moved_card;
  if ((machine_moved_card_last && m_time_since_machine_moved_card > DT_FROM_MS(100)) ||
      !CardFileExists())
  {
    // Take the card from the machine when ejected or if the file is deleted.
    NOTICE_LOG(SERIALINTERFACE_CARD, "Removing card.");
    m_status.r = R::NO_CARD;
    m_time_since_person_moved_card = {};
  }
}

void MagneticCardReader::StepStateMachine(DT elapsed_time)
{
  m_time_since_machine_moved_card += elapsed_time;

  if (!IsRunningCommand())
    return;

  DEBUG_LOG(SERIALINTERFACE_CARD, "StepStateMachine command: %02x", (unsigned)GetCurrentCommand());

  switch (GetCurrentCommand())
  {
  case 0x10:
    Command_10_Initialize();
    break;
  case 0x20:
    Command_20_ReadStatus();
    break;
  case 0x33:
    Command_33_ReadData();
    break;
  case 0x35:
    Command_35_GetData();
    break;
  case 0x40:
    Command_40_Cancel();
    break;
  case 0x53:
    Command_53_WriteData();
    break;
  case 0x78:
    Command_78_PrintSettings();
    break;
  case 0x7A:
    Command_7A_RegisterFont();
    break;
  case 0x7B:
    Command_7B_PrintImage();
    break;
  case 0x7C:
    Command_7C_PrintLine();
    break;
  case 0x7D:
    Command_7D_Erase();
    break;
  case 0x7E:
    Command_7E_PrintBarcode();
    break;
  case 0x80:
    Command_80_EjectCard();
    break;
  case 0xA0:
    Command_A0_Clean();
    break;
  case 0xB0:
    Command_B0_DispenseCard();
    break;
  case 0xC0:
    Command_C0_ControlLED();
    break;
  case 0xC1:
    Command_C1_SetPrintRetry();
    break;
  case 0xD0:
    Command_D0_ControlShutter();
    break;
  case 0xF0:
    Command_F0_GetVersion();
    break;
  default:
    WARN_LOG(SERIALINTERFACE_CARD, "HandlePacket: Unhandled command %02x",
             (unsigned)GetCurrentCommand());
    SetSError(S::ILLEGAL_COMMAND);
    break;
  }

  if (IsRunningCommand())
    ++m_current_step;
}

void MagneticCardReader::BuildPacket()
{
  // Header and footer add 6 bytes.
  const u8 payload_size = u8(m_command_payload_size + 6);

  WriteTxByte(START_OF_TEXT);  // Not included in the checksum.

  const u8 lead_in[5] = {
      payload_size, GetCurrentCommand(), GetPositionValue(), u8(m_status.p), u8(m_status.s),
  };
  WriteTxBytes(lead_in, sizeof(lead_in));

  WriteTxBytes(m_command_payload, m_command_payload_size);

  WriteTxByte(END_OF_TEXT);

  // Checksum is XOR of bytes after START_OF_TEXT.
  u8 packet_checksum = END_OF_TEXT;
  for (const u8 b : lead_in)
    packet_checksum ^= b;
  for (u32 i = 0; i < m_command_payload_size; i++)
    packet_checksum ^= m_command_payload[i];
  WriteTxByte(packet_checksum);
}

bool MagneticCardReader::IsRunningCommand() const
{
  return m_current_step > 0;
}

void MagneticCardReader::FinishCommand()
{
  m_current_step = 0;

  if (m_status.s != S::ILLEGAL_COMMAND)
    m_status.s = S::NO_JOB;
}

u8 MagneticCardReader::GetCurrentCommand() const
{
  return m_current_command;
}

bool MagneticCardReader::IsCardPresent() const
{
  return m_status.r != R::NO_CARD;
}

bool MagneticCardReader::IsCardLoaded() const
{
  return m_status.r != R::NO_CARD && m_status.r != R::ENTRY_SLOT;
}

void MagneticCardReader::MoveCard(R new_position)
{
  if (m_status.r == new_position)
    return;

  static constexpr const char* position_descriptions[] = {
      "NO_CARD", "READ_WRITE_HEAD", "THERMAL_HEAD", "DISPENSER_THERMAL", "ENTRY_SLOT",
  };

  INFO_LOG(SERIALINTERFACE_CARD, "MoveCard: %s", position_descriptions[std::size_t(new_position)]);

  m_status.r = new_position;
  m_time_since_machine_moved_card = {};
}

void MagneticCardReader::EjectCard()
{
  if (IsCardLoaded())
  {
    NOTICE_LOG(SERIALINTERFACE_CARD, "Ejecting card.");

    ClearCardInMemory();
    MoveCard(R::ENTRY_SLOT);

    Core::DisplayMessage("Ejected Magnetic Card");
  }
}

void MagneticCardReader::DispenseCard()
{
  // TODO: Think about how multiple card management UX should work.
  // Since this is a new card, we maybe shouldn't be overwriting existing files.

  if (IsCardLoaded())
  {
    SetSError(S::ILLEGAL_COMMAND);
    return;
  }

  if (m_card_settings->report_dispenser_empty)
  {
    m_status.s = S::DISPENSER_EMPTY;
    return;
  }

  NOTICE_LOG(SERIALINTERFACE_CARD, "Dispensing a new card.");
  Core::DisplayMessage("Created Magnetic Card");

  // TODO: This behavior doesn't seem to match protocol dumps.
  MoveCard(R::DISPENSER_THERMAL);
}

bool MagneticCardReader::IsReadyForCard()
{
  return !IsCardPresent();
}

void MagneticCardReader::AppendPayload(const void* data, std::size_t size)
{
  if (size > sizeof(m_command_payload) - m_command_payload_size)
  {
    ERROR_LOG(SERIALINTERFACE_CARD, "Response data too long");
    return;
  }
  std::memcpy(m_command_payload + m_command_payload_size, data, size);
  m_command_payload_size += u32(size);
}

static bool DoPacketData(pointer_wrap_t* p, u8* data, u32* size, u32 capacity)
{
  POINTER_WRAP_DO(p, *size);
  if (*size > capacity)
  {
    *size = 0;
    p->mode = POINTER_WRAP_MEASURE;
    return false;
  }
  pointer_wrap_do(p, data, *size);
  return true;
}

void MagneticCardReader::DoState(pointer_wrap_t* p)
{
  SerialDevice::DoState(p);

  // Outgoing packet.
  POINTER_WRAP_DO(p, m_status);
  POINTER_WRAP_DO(p, m_current_command);
  // The buffers are saved as vectors were, a u32 count and the bytes, and the tracks as optionals
  // were, whether each is there and then its bytes.
  if (!DoPacketData(p, m_command_payload, &m_command_payload_size, sizeof(m_command_payload)))
    return;

  // Command state.
  if (!DoPacketData(p, m_current_packet, &m_current_packet_size, sizeof(m_current_packet)))
    return;
  POINTER_WRAP_DO(p, m_current_step);

  // The card data in memory.
  for (auto& track : m_card_data)
  {
    pointer_wrap_do_bool(p, &track.present);
    if (track.present)
      pointer_wrap_do(p, track.data, TRACK_SIZE);
  }

  POINTER_WRAP_DO(p, m_time_since_machine_moved_card);
  POINTER_WRAP_DO(p, m_time_since_person_moved_card);
}

}  // namespace MagCard
