// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/Triforce/DeckReader.h"

#include <cinttypes>
#include <string_view>

#include <cstdio>

#include <cstring>

#include <formats/rjson.h>
#include <retro_miscellaneous.h>
#include <streams/file_stream.h>
#include <string>

#include "Common/FileUtil.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"

#include "Core/ConfigManager.h"

namespace
{

// Note: Avalon literally skips `strlen("Version ")` bytes in the display.
constexpr std::string_view CDR_PROGRAM_VERSION = "Version 1.22,2003/09/19,171-8213B";
constexpr std::string_view CDR_BOOT_VERSION = "Version 1.04,2003/06/17,171-8213B";

constexpr std::size_t EXPECTED_VERSION_STR_LENGTH = 48;

// Avalon seems to not care about the actual value.
constexpr u32 SHUTTER_TIME = 1234567890;

constexpr u32 FIRMWARE_UPDATE_TIMEOUT = 240;

auto GetFirmwareDumpFilename()
{
  return std::string(common_file_user_path(D_TRIUSER_IDX)) + "card_deck_reader_firmware.bin";
}

enum class CDReaderCommand : u8
{
  ShutterAuto = 0x61,
  BootVersion = 0x62,
  SensLock = 0x63,
  SensCard = 0x65,
  FirmwareUpdate = 0x66,
  ShutterGet = 0x67,
  CameraCheck = 0x68,
  Shutter = 0x69,
  ProgramChecksum = 0x6b,
  ShutterAlt = 0x6c,  // Not sure what the difference is. Avalon seems to only use 0x69.
  BootChecksum = 0x6d,
  ShutterLoad = 0x6f,
  ReadCard = 0x72,
  ShutterSave = 0x73,
  SelfTest = 0x74,
  ProgramVersion = 0x76,
};

#pragma pack(push, 1)
struct CardIdentifier
{
  // When the 0x01 bit is set, Avalon indexes a separate smaller table.
  // Avalon specifically requires 0x80, 0x40, and 0x20 bits are not set.
  // We don't know the relevance of this second table.
  // There are even some duplicates between the two tables.
  u8 table_index;

  common_be16_t card_index;
};
#pragma pack(pop)

int DeckRead(void* buf, int len, void* user)
{
  return static_cast<int>(filestream_read(static_cast<RFILE*>(user), buf, len));
}

/* Past the value whose first token was t; false where the document is broken. */
bool DeckSkip(rjson_t* json, enum rjson_type t)
{
  unsigned depth = 0;
  for (;;)
  {
    if (t == RJSON_OBJECT || t == RJSON_ARRAY)
      depth++;
    else if (t == RJSON_OBJECT_END || t == RJSON_ARRAY_END)
      depth--;
    else if (t == RJSON_ERROR || t == RJSON_DONE)
      return false;
    if (!depth)
      return true;
    t = rjson_next(json);
  }
}

// The most cards a deck file can hold; more than any game reads.
constexpr std::size_t MAX_DECK_CARDS = 256;

// Fills deck (MAX_DECK_CARDS long) and *count; false when the file is missing or invalid.
bool LoadCardDeckFromFile(CardIdentifier* deck, std::size_t* count)
{
  // Example json format:
  // table defaults to 0. quantity defaults to 1.
  //
  // {
  //   "cards": [
  //     {
  //       "index": 12
  //     },
  //     {
  //       "table": 1,
  //       "index": 13
  //     },
  //     {
  //       "index": 18,
  //       "quantity": 3
  //     }
  //   ]
  // }

  char filename[PATH_MAX_LENGTH];
  snprintf(filename, sizeof(filename), "%stricard_%s_deck.json",
           common_file_user_path(D_TRIUSER_IDX), core_game_enter()->id);
  core_game_exit();

  RFILE* const file =
      filestream_open(filename, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
  if (!file)
  {
    ERROR_LOG(SERIALINTERFACE_CARD, "LoadCardDeckFromFile: cannot read %s", filename);
    return false;
  }
  rjson_t* const json = rjson_open_user(DeckRead, file, 4096);
  bool has_result = false;
  *count = 0;
  bool ok = json && rjson_next(json) == RJSON_OBJECT;
  bool cards = false;

  if (json && !ok)
    ERROR_LOG(SERIALINTERFACE_CARD, "LoadCardDeckFromFile: Invalid JSON root object.");
  while (ok)
  {
    size_t len;
    const char* key;
    enum rjson_type t = rjson_next(json);
    if (t == RJSON_OBJECT_END)
      break;
    key = rjson_get_string(json, &len);
    t = rjson_next(json);
    if (len != 5 || memcmp(key, "cards", 5) != 0)
    {
      ok = DeckSkip(json, t);
      continue;
    }
    if (t != RJSON_ARRAY)
      break;
    cards = true;
    has_result = true;
    *count = 0;
    while (ok && (t = rjson_next(json)) != RJSON_ARRAY_END)
    {
      bool has_card_index = false;
      u16 card_index = 0;
      CardIdentifier card_id{};
      u8 quantity = 1;
      if (t != RJSON_OBJECT)
      {
        ok = DeckSkip(json, t);
        continue;
      }
      while (ok && (t = rjson_next(json)) == RJSON_STRING)
      {
        key = rjson_get_string(json, &len);
        t = rjson_next(json);
        if (t != RJSON_NUMBER)
          ok = DeckSkip(json, t);
        else if (len == 5 && memcmp(key, "index", 5) == 0)
        {
          card_index = static_cast<u16>(rjson_get_double(json));
          has_card_index = true;
        }
        else if (len == 5 && memcmp(key, "table", 5) == 0)
          card_id.table_index = static_cast<u8>(rjson_get_double(json));
        else if (len == 8 && memcmp(key, "quantity", 8) == 0)
          quantity = static_cast<u8>(rjson_get_double(json));
      }
      ok = ok && t == RJSON_OBJECT_END;
      if (!ok)
        break;
      if (!has_card_index)
      {
        ERROR_LOG(SERIALINTERFACE_CARD, "LoadCardDeckFromFile: Invalid \"index\" field.");
        continue;
      }
      card_id.card_index = common_be16_make(card_index);
      for (u8 i = 0; i < quantity; i++)
      {
        if (*count == MAX_DECK_CARDS)
        {
          ERROR_LOG(SERIALINTERFACE_CARD, "LoadCardDeckFromFile: Too many cards.");
          break;
        }
        deck[(*count)++] = card_id;
      }
    }
    ok = ok && t == RJSON_ARRAY_END;
  }

  if (json && rjson_get_error(json)[0])
  {
    ERROR_LOG(SERIALINTERFACE_CARD, "LoadCardDeckFromFile: %s", rjson_get_error(json));
    has_result = false;
  }
  else if (json && ok && !cards)
  {
    ERROR_LOG(SERIALINTERFACE_CARD, "LoadCardDeckFromFile: Invalid \"cards\" array.");
  }
  if (json)
    rjson_free(json);
  filestream_close(file);
  return ok && has_result;
}

}  // namespace

namespace Triforce
{

void DeckReader::Update()
{
  HandleCommand();

  // Update and take any response data from the IC card reader.
  m_ic_card_reader.Update();
  PassThroughTxBytes(m_ic_card_reader);
}

void DeckReader::WriteTxU32BE(u32 value)
{
  const u8 bytes[4] = {u8(value >> 24), u8(value >> 16), u8(value >> 8), u8(value)};
  WriteTxBytes(bytes, sizeof(bytes));
}

void DeckReader::HandleCommand()
{
  // All Deck Reader commands are exactly one byte (except FirmwareUpdate).
  // Responses must be the correct length, which varies by command.
  // Only the ReadCard response actually includes some kind of length field.
  //
  // A leading 2 bytes and trailing 1 byte are expected for all responses.
  // Avalon seems to largely not check the actual values,
  //  but a few handlers do verify them.

  // FirmwareUpdate is the only known stateful command.
  if (m_firmware_update_timeout != 0)
  {
    HandleFirmwareUpdate();
    return;
  }

  const u8* const input = GetRxBytes();
  const std::size_t input_size = GetRxByteCount();

  if (!input_size)
    return;  // Wait for more data.

  const u8 cd_reader_command = input[0];

  if (cd_reader_command == 0x00)
  {
    // This is an IC Card Reader command.

    // How does the actual hardware deal with this ?
    // Does the Deck Reader really parse the IC Card Reader commands ?

    if (input_size < 4)
      return;  // Wait for more data.

    const u16 input_payload_size = common_read_be16(input + 2);
    const u32 total_request_size = input_payload_size + 5u;

    if (input_size >= total_request_size)
    {
      // Forward the data to the attached IC Card Reader.
      m_ic_card_reader.WriteRxBytes(input, total_request_size);
      ConsumeRxBytes(total_request_size);
    }

    return;
  }

  // Write header.
  WriteTxByte(0xaa);
  WriteTxByte(cd_reader_command);

  switch (CDReaderCommand(cd_reader_command))
  {
  case CDReaderCommand::SelfTest:
  {
    INFO_LOG(SERIALINTERFACE_CARD, "SelfTest");

    // Avalon appears to not inspect this value.
    WriteTxByte(0x00);

    break;
  }
  case CDReaderCommand::SensLock:
  {
    INFO_LOG(SERIALINTERFACE_CARD, "SensLock");

    // Avalon will ask the user to close the shutter if open.
    constexpr bool is_closed = true;

    WriteTxByte(is_closed ? 0x01 : 0x00);

    break;
  }
  case CDReaderCommand::ProgramVersion:
  {
    INFO_LOG(SERIALINTERFACE_CARD, "ProgramVersion");

    WriteTxBytes(reinterpret_cast<const u8*>(CDR_PROGRAM_VERSION.data()),
                 CDR_PROGRAM_VERSION.size());

    // Pad with zeros.
    for (std::size_t i = CDR_PROGRAM_VERSION.size(); i < EXPECTED_VERSION_STR_LENGTH; i++)
      WriteTxByte(0x00);

    break;
  }
  case CDReaderCommand::BootVersion:
  {
    INFO_LOG(SERIALINTERFACE_CARD, "BootVersion");

    WriteTxBytes(reinterpret_cast<const u8*>(CDR_BOOT_VERSION.data()), CDR_BOOT_VERSION.size());

    // Pad with zeros.
    for (std::size_t i = CDR_BOOT_VERSION.size(); i < EXPECTED_VERSION_STR_LENGTH; i++)
      WriteTxByte(0x00);

    break;
  }
  case CDReaderCommand::ProgramChecksum:
  {
    INFO_LOG(SERIALINTERFACE_CARD, "ProgramChecksum");

    // Avalon seems to not care about the actual value.
    WriteTxU32BE(0x89abcdef);

    break;
  }
  case CDReaderCommand::BootChecksum:
  {
    INFO_LOG(SERIALINTERFACE_CARD, "BootChecksum");

    // Avalon seems to not care about the actual value.
    WriteTxU32BE(0x01234567);

    break;
  }
  case CDReaderCommand::CameraCheck:
  {
    INFO_LOG(SERIALINTERFACE_CARD, "CameraCheck");

    // FYI: If `header[1] != 0x68` the game inspects some bits and 9 bytes. Some error state ?

    for (int i = 0; i < 10; i++)
      WriteTxByte(0x00);

    break;
  }
  case CDReaderCommand::ShutterGet:
  {
    INFO_LOG(SERIALINTERFACE_CARD, "ShutterGet");

    WriteTxU32BE(SHUTTER_TIME);

    break;
  }
  case CDReaderCommand::ShutterAuto:
  {
    INFO_LOG(SERIALINTERFACE_CARD, "ShutterAuto");

    WriteTxU32BE(SHUTTER_TIME);

    break;
  }
  case CDReaderCommand::Shutter:
  case CDReaderCommand::ShutterAlt:
  {
    INFO_LOG(SERIALINTERFACE_CARD, "Shutter");
    break;
  }
  case CDReaderCommand::ShutterLoad:
  {
    INFO_LOG(SERIALINTERFACE_CARD, "ShutterLoad");
    break;
  }
  case CDReaderCommand::ShutterSave:
  {
    INFO_LOG(SERIALINTERFACE_CARD, "ShutterSave");
    break;
  }
  case CDReaderCommand::SensCard:
  {
    INFO_LOG(SERIALINTERFACE_CARD, "SensCard");

    // TODO: What is the meaning of this value ?
    // Avalon tests for 0x01.
    WriteTxByte(0x01);

    break;
  }
  case CDReaderCommand::ReadCard:
  {
    INFO_LOG(SERIALINTERFACE_CARD, "ReadCard");

    constexpr bool is_deck_empty = false;

    if (is_deck_empty)
    {
      // I think this means that there are no cards or maybe "not ready".
      WriteTxByte(0xaa);
      WriteTxByte(0x52);
    }
    else
    {
      // We've had one, yes, but what about second header ?
      WriteTxByte(0xaa);
      WriteTxByte(u8(CDReaderCommand::ReadCard));

      CardIdentifier deck[MAX_DECK_CARDS];
      std::size_t deck_count = 0;
      if (LoadCardDeckFromFile(deck, &deck_count))
      {
        // What happens with more than 30 cards ?
        WriteTxByte(u8(deck_count * sizeof(CardIdentifier)));

        WriteTxBytes(reinterpret_cast<const u8*>(deck), deck_count * sizeof(CardIdentifier));
      }
      else
      {
        constexpr u8 deck_size = 0;
        WriteTxByte(deck_size);
      }
    }

    break;
  }
  case CDReaderCommand::FirmwareUpdate:
  {
    INFO_LOG(SERIALINTERFACE_CARD, "FirmwareUpdate");

    m_firmware_update_timeout = FIRMWARE_UPDATE_TIMEOUT;

    // The game will now send the raw firmware data which we write to a file.
    // FYI: It appears to be SuperH4:LE code.

    const auto filename = GetFirmwareDumpFilename();
    CloseFirmwareDump();
    m_firmware_dump_file = rfile_open(filename.c_str(), "wb");
    if (m_firmware_dump_file)
    {
      NOTICE_LOG(SERIALINTERFACE_CARD, "Writing firmware to: %s", filename.c_str());
    }
    else
    {
      ERROR_LOG(SERIALINTERFACE_CARD, "Failed to open: %s", filename.c_str());
    }

    break;
  }
  default:
  {
    // TODO: I think maybe we're supposed to produce a header of {0xaa, 0x55} ?

    // Responses seem to be variable in length and unspecified so we can't do much.
    ERROR_LOG(SERIALINTERFACE_CARD, "Unknown command: %02x", (unsigned)cd_reader_command);
    break;
  }
  }

  // Write footer.
  // TODO: Is this an error code maybe ?
  WriteTxByte(0x00);

  // Every known command (other than FirmwareUpdate) is just one byte.
  ConsumeRxBytes(1);
}

void DeckReader::HandleFirmwareUpdate()
{
  const u8* const input = GetRxBytes();
  const std::size_t input_size = GetRxByteCount();

  // No idea how the real hardware works.
  // There doesn't seem to be any sort of size field so.. here's a timeout.
  if (!input_size)
  {
    if (--m_firmware_update_timeout == 0)
    {
      static const u8 fw_update_done[3] = {0xaa, u8(CDReaderCommand::FirmwareUpdate), 0x00};
      WriteTxBytes(fw_update_done, sizeof(fw_update_done));

      INFO_LOG(SERIALINTERFACE_CARD, "Fake FirmwareUpdate done.");

      CloseFirmwareDump();
    }
  }
  else
  {
    if (m_firmware_dump_file)
    {
      if (!rfile_write(m_firmware_dump_file, input, input_size))
      {
        ERROR_LOG(SERIALINTERFACE_CARD, "Failed to write %" PRIu64 " bytes to firmware.",
                  (u64)input_size);
      }
    }

    ConsumeRxBytes(input_size);
    m_firmware_update_timeout = FIRMWARE_UPDATE_TIMEOUT;
  }
}

void DeckReader::DoState(pointer_wrap_t* p)
{
  SerialDevice::DoState(p);

  m_ic_card_reader.DoState(p);

  POINTER_WRAP_DO(p, m_firmware_update_timeout);

  if (pointer_wrap_is_read(p))
    CloseFirmwareDump();
}

DeckReader::~DeckReader()
{
  CloseFirmwareDump();
}

void DeckReader::CloseFirmwareDump()
{
  rfile_close(m_firmware_dump_file);
  m_firmware_dump_file = nullptr;
}

}  // namespace Triforce
