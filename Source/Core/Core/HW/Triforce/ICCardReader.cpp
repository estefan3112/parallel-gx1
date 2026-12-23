// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/Triforce/ICCardReader.h"

#include <cinttypes>
#include <cstring>

#include <cstdio>

#include <compat/strl.h>

#include "Common/FileUtil.h"
#include "Common/Logging/Log.h"
#include "Common/MathUtil.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"
#include "Common/StringUtil.h"
#include "Common/Swap.h"

#include "Core/ConfigManager.h"
#include "Core/HW/DVD/AMMediaboard.h"

namespace
{

// We return a card session with our card index in the lower bits.
constexpr u16 CARD_SESSION_BASE = 0x2300;

// The serial number is located here. Games seem to expect it to be read-only.
constexpr u32 READ_ONLY_PAGE_INDEX = 4;

u8 CheckSumXOR(const u8* data, std::size_t size)
{
  u8 checksum = 0;
  for (std::size_t i = 0; i < size; i++)
    checksum ^= data[i];
  return checksum;
}

bool LoadCardData(const char* filename, u8* data, std::size_t size)
{
  RFILE* const file = rfile_open(filename, "rb");
  if (!file)
    return false;

  const u64 file_size = rfile_size(file);
  if (file_size > size)
  {
    WARN_LOG(SERIALINTERFACE_CARD, "Unexpected size of %" PRIu64 " for file: %s", (u64)file_size,
             filename);
  }

  const u64 read_size = file_size < size ? file_size : u64(size);

  const bool read = rfile_read(file, data, size_t(read_size));
  rfile_close(file);
  if (!read)
  {
    ERROR_LOG(SERIALINTERFACE_CARD, "Failed to read from file: %s", filename);
    return false;
  }

  INFO_LOG(SERIALINTERFACE_CARD, "Loaded %" PRIu64 " bytes from file: %s", (u64)read_size,
           filename);
  return true;
}

// data: the 8-byte serial number
void SanitizeSerialNumber(u8* data)
{
  // This seems to be treated as a 16-digit BCD value.

  // Avalon: 9571 264_ XXXX XXXX
  // Where _ is mod 10 of the sum of all the X digits.

  // VirtuaStriker4: 9571 440_ XXXX XXXX
  // I think this might be generated from the SN physically printed on the card.
  // The game code that deals with this is very complicated.
  // We're lucky that all zeros seems to work.

  // Gekitou: 9571 765_ XXXX XXXX
  // How does the checksum work ?

  data[0] = 0x95;
  data[1] = 0x71;

  switch (AMMediaboard::GetGameType())
  {
  case AMMediaboard::KeyOfAvalon:
  {
    data[2] = 0x26;
    data[3] = 0x40;

    u32 checksum = 0;
    for (int i = 4; i < 8; i++)
      checksum += (data[i] & 0x0f) + (data[i] >> 4);
    data[3] |= (checksum % 10);

    break;
  }
  case AMMediaboard::VirtuaStriker4:
  case AMMediaboard::VirtuaStriker4_2006:
  {
    data[2] = 0x44;
    data[3] = 0x00;
    break;
  }
  case AMMediaboard::GekitouProYakyuu:
  {
    data[2] = 0x76;
    data[3] = 0x50;
    break;
  }
  default:
    break;
  }
}

void InitializeCardData(u8* data)
{
  SanitizeSerialNumber(data + READ_ONLY_PAGE_INDEX * 8);

  constexpr u32 use_count_offset = 0x28;

  constexpr u16 use_count = 0;

  // The use count seems to be a big endian count down from 0xffff.
  common_write_be16(data + use_count_offset, 0xffff - use_count);
}

// TODO: I'm not so sure that this is really a device status.
// The values that Avalon seems to test for seem very command-specific.
// It might be more like a command result code.
enum ICCardStatus : u16
{
  Okay = 0x0000,
  NoCard = 0x8000,
  Unknown = 0x800e,
  BadCard = 0xffff,
  // TODO: Figure out what's actually returned in these situations.
  HardwareUntestedErrorCode = 0x0080,
};

enum class ICCardCommand : u8
{
  GetStatus = 0x10,
  SetBaudrate = 0x11,
  FieldOn = 0x14,
  FieldOff = 0x15,
  EjectCard = 0x16,
  InsertCheck = 0x20,
  AntiCollision = 0x21,
  SelectCard = 0x22,
  ReadPage = 0x24,
  WritePage = 0x25,
  DecreaseUseCount = 0x26,
  HaltCard = 0x27,
  ReadUseCount = 0x33,
  ReadPages = 0x34,
  WritePages = 0x35,
};

}  // namespace

namespace Triforce
{

ICCardReader::ICCardReader(u8 slot_index) : m_slot_index{slot_index}
{
}

void ICCardReader::CreateCards(u8 card_count)
{
  if (card_count > MAX_IC_CARDS)
  {
    ERROR_LOG(SERIALINTERFACE_CARD, "Too many IC cards: %u", (unsigned)card_count);
    card_count = u8(MAX_IC_CARDS);
  }
  m_ic_card_count = 0;

  // Filled in with slot index and card number just for uniqueness.
  u8 card_id[IC_PAGE_SIZE] = {0x00, 0x00, 0x54, 0x4D, 0x50, 0x00, m_slot_index, 0x00};

  for (u8 i = 0; i != card_count; ++i)
  {
    char slot_name[16];
    snprintf(slot_name, sizeof(slot_name), "slot%u", m_slot_index + 1u);

    // Files for additional tags get naming like "slot1b.bin"
    if (i > 0)
      snprintf(slot_name, sizeof(slot_name), "slot%u%c", m_slot_index + 1u, char('a' + i));

    char filename[PATH_MAX_LENGTH];
    snprintf(filename, sizeof(filename), "%stricard_%s_%s.bin",
             common_file_user_path(D_TRIUSER_IDX), SConfig::GetInstance().GetGameID().c_str(),
             slot_name);

    card_id[IC_PAGE_SIZE - 1] = i;

    m_ic_cards[m_ic_card_count++].Reset(filename, card_id);
  }
}

void ICCardReader::Update()
{
  if (m_eject_timer != 0)
    --m_eject_timer;

  const u8* const rx = GetRxBytes();
  const std::size_t rx_size = GetRxByteCount();
  if (rx_size < 4)
    return;  // Wait for more data.

  // For reference:
  // struct RequestPacket
  // {
  //   u8 fixed;   // Seems to be always 0x00.
  //   u8 ic_card_command;
  //   u16 payload_size;  // Big-endian.
  //   u8 payload[payload_size];
  //   u8 checksum;  // XOR of all previous bytes.
  // };

  const u16 input_payload_size = common_read_be16(rx + 2);
  // 4 header bytes + 1 checksum byte
  const u32 entire_request_size = input_payload_size + 5u;

  if (rx_size < entire_request_size)
    return;  // Wait for more data.

  if (CheckSumXOR(rx, entire_request_size) != 0)
  {
    ERROR_LOG(SERIALINTERFACE_CARD, "Bad checksum!");
    ConsumeRxBytes(1);
    return;
  }

  // Lent from the Rx buffer; the request is consumed after the reply is sent.
  const u8 card_command = rx[1];
  const u8* const input_payload = rx + 4;

  u16 status_code = 0x00;

  const auto validate_input_payload_size = [&](u32 expected_size) {
    if (input_payload_size < expected_size)
    {
      ERROR_LOG(SERIALINTERFACE_CARD, "Undersized payload size %u for command: %02x",
                (unsigned)input_payload_size, (unsigned)card_command);

      status_code = HardwareUntestedErrorCode;
      return false;
    }

    if (input_payload_size > expected_size)
    {
      WARN_LOG(SERIALINTERFACE_CARD, "Oversized payload size %u for command: %02x",
               (unsigned)input_payload_size, (unsigned)card_command);
    }

    return true;
  };

  const auto get_card_for_session = [&](u16 card_session) -> ICCard* {
    if ((card_session & 0xff00) == CARD_SESSION_BASE)
    {
      // FYI: We don't verify that this session was actually created before using it.
      // This is fine, but I'm sure it's not really hardware accurate.
      const std::size_t index = card_session & 0xffu;
      if (index < m_ic_card_count)
        return &m_ic_cards[index];
    }

    ERROR_LOG(SERIALINTERFACE_CARD, "Unexpected card session: %04x", (unsigned)card_session);

    status_code = HardwareUntestedErrorCode;
    return nullptr;
  };

  // Note: Command and response payload sizes are multiples of 8-bytes.
  u8 small_reply_payload[8] = {};

  // Will be later assigned to `small_reply_payload` or some region of the card data itself.
  const u8* reply_payload = nullptr;
  std::size_t reply_payload_size = 0;

  // FYI: Many of the big-endian u16 parameters may just be u8 values.
  // Avalon writes single bytes, but at odd addresses, so u16 seems like the intention.

  // TODO: Many of these functions should probably fail when the field is off.
  // It might make sense for that logic to be inside ICCard.

  if (ICCardCommand(card_command) != ICCardCommand::InsertCheck)
  {
    m_card_present_insert_check_count = 0;
  }

  switch (ICCardCommand(card_command))
  {
  case ICCardCommand::GetStatus:
  {
    if (!validate_input_payload_size(0))
      break;

    INFO_LOG(SERIALINTERFACE_CARD, "GetStatus");

    // Avalon's tests expect one of these specific values.
    status_code = m_is_field_on ? 0x30 : 0x20;

    break;
  }
  case ICCardCommand::SetBaudrate:
  {
    if (!validate_input_payload_size(8))
      break;

    INFO_LOG(SERIALINTERFACE_CARD, "SetBaudrate: %s",
             common_bytes_to_hex_string(input_payload, input_payload_size).str);
    break;
  }
  case ICCardCommand::FieldOn:
  {
    if (!validate_input_payload_size(0))
      break;

    INFO_LOG(SERIALINTERFACE_CARD, "FieldOn");

    m_is_field_on = true;

    // FYI: Avalon's tests expect status code here to be 0x0000.

    break;
  }
  case ICCardCommand::FieldOff:
  {
    if (!validate_input_payload_size(0))
      break;

    INFO_LOG(SERIALINTERFACE_CARD, "FieldOff");

    m_is_field_on = false;

    for (std::size_t i = 0; i != m_ic_card_count; ++i)
      m_ic_cards[i].SetIdle();

    break;
  }
  case ICCardCommand::EjectCard:
  {
    if (!validate_input_payload_size(0))
      break;

    EjectCard();
    break;
  }
  case ICCardCommand::InsertCheck:
  {
    if (!validate_input_payload_size(8))
      break;

    // Avalon sends 0 or 1 here, not sure what the meaning is.
    // This is maybe the "Time Slot Number" (TSN)? 0=1-slot, 1=2-slots, etc.
    const u16 unknown_parameter = common_read_be16(input_payload + 0);

    INFO_LOG(SERIALINTERFACE_CARD, "InsertCheck: %u", (unsigned)unknown_parameter);

    bool is_card_present = false;
    for (std::size_t i = 0; i != m_ic_card_count; ++i)
      is_card_present = is_card_present || !m_ic_cards[i].IsHalted();

    if (is_card_present &&
        m_card_present_insert_check_count <
            std::numeric_limits<decltype(m_card_present_insert_check_count)>::max())
    {
      ++m_card_present_insert_check_count;
    }

    // Avalon seems to test specifically for zero.
    status_code = is_card_present ? 0x00 : HardwareUntestedErrorCode;
    break;
  }
  case ICCardCommand::AntiCollision:
  {
    if (!validate_input_payload_size(16))
      break;

    // Avalon's logic optionally sets param0=0x20 and 8 memcpy'd bytes but never seems to do it.
    const u16 unknown_param0 = common_read_be16(input_payload + 0);

    INFO_LOG(SERIALINTERFACE_CARD, "AntiCollision: unk0:%04x unk1:%s", (unsigned)unknown_param0,
             common_bytes_to_hex_string(input_payload + 2, 8).str);

    const ICCard* first_non_halted_card = nullptr;
    for (std::size_t i = 0; i != m_ic_card_count; ++i)
    {
      if (!m_ic_cards[i].IsHalted())
      {
        first_non_halted_card = &m_ic_cards[i];
        break;
      }
    }

    if (first_non_halted_card)
    {
      reply_payload = first_non_halted_card->GetUID();
      reply_payload_size = IC_PAGE_SIZE;

      size_t active_cards = 0;
      for (std::size_t i = 0; i != m_ic_card_count; ++i)
        active_cards += !m_ic_cards[i].IsHalted();
      const bool additional_cards = active_cards > 1;

      // Avalon seems to like a value of 0x00 or 0x01. 0x01 causes two cards to be processed.
      status_code = additional_cards ? 0x01 : 0x00;
    }
    else
    {
      status_code = HardwareUntestedErrorCode;
    }

    break;
  }
  case ICCardCommand::SelectCard:
  {
    if (!validate_input_payload_size(8))
      break;

    // FYI: The request includes the UID that we produced in `AntiCollision`.
    const u8* const card_uid = input_payload;

    INFO_LOG(SERIALINTERFACE_CARD, "SelectCard: %s", common_bytes_to_hex_string(card_uid, 8).str);

    std::size_t found_card = 0;
    while (found_card < m_ic_card_count &&
           std::memcmp(m_ic_cards[found_card].GetUID(), card_uid, 8))
    {
      found_card++;
    }

    if (found_card < m_ic_card_count)
    {
      const u16 card_session = CARD_SESSION_BASE | u16(found_card);

      common_write_be16(small_reply_payload, card_session);
      reply_payload = small_reply_payload;
      reply_payload_size = sizeof(small_reply_payload);

      // Avalon's tests specifically want 0x00.
      status_code = 0x00;
    }
    else
    {
      WARN_LOG(SERIALINTERFACE_CARD, "SelectCard: Unexpected Card ID.");

      status_code = HardwareUntestedErrorCode;
      break;
    }

    break;
  }
  // FYI: These two seem to have the same parameters.
  // Maybe ReadUseCount is meant to copy just 2 bytes? The response is still expected to be 8.
  case ICCardCommand::ReadPage:
  case ICCardCommand::ReadUseCount:
  {
    if (!validate_input_payload_size(8))
      break;

    const u16 card_session = common_read_be16(input_payload + 0);
    const u16 page = common_read_be16(input_payload + 2) & IC_PAGE_INDEX_MASK;

    INFO_LOG(SERIALINTERFACE_CARD, "ReadPage: session:%04x page:%u", (unsigned)card_session,
             (unsigned)page);

    auto* const ic_card = get_card_for_session(card_session);
    if (!ic_card)
      break;

    reply_payload = ic_card->ReadData(page, 1, &reply_payload_size);
    if (!reply_payload)
      status_code = HardwareUntestedErrorCode;

    break;
  }
  case ICCardCommand::WritePage:
  {
    if (!validate_input_payload_size(16))
      break;

    const u16 card_session = common_read_be16(input_payload + 0);
    // Avalon specifically puts a zero here.
    const u16 unknown = common_read_be16(input_payload + 2);
    const u16 page = common_read_be16(input_payload + 4) & IC_PAGE_INDEX_MASK;

    INFO_LOG(SERIALINTERFACE_CARD, "WritePage: session:%04x unk:%u page:%u", (unsigned)card_session,
             (unsigned)unknown, (unsigned)page);

    auto* const ic_card = get_card_for_session(card_session);
    if (!ic_card)
      break;

    if (!ic_card->WriteData(page, input_payload + 6, IC_PAGE_SIZE))
    {
      status_code = HardwareUntestedErrorCode;
    }

    break;
  }
  case ICCardCommand::DecreaseUseCount:
  {
    if (!validate_input_payload_size(8))
      break;

    const u16 card_session = common_read_be16(input_payload + 0);
    // Avalon seems to always sends 5 and 1. Guessing on the meaning and behavior.
    const u16 page = common_read_be16(input_payload + 2) & IC_PAGE_INDEX_MASK;
    const u16 amount = common_read_be16(input_payload + 4);

    INFO_LOG(SERIALINTERFACE_CARD, "DecreaseUseCount: session:%04x, page:%u amount:%u",
             (unsigned)card_session, (unsigned)page, (unsigned)amount);

    auto* const ic_card = get_card_for_session(card_session);
    if (!ic_card)
      break;

    const u16 new_count = ic_card->DecreaseUseCount(page, amount);

    common_write_be16(small_reply_payload, new_count);
    reply_payload = small_reply_payload;
    reply_payload_size = sizeof(small_reply_payload);

    break;
  }
  case ICCardCommand::HaltCard:
  {
    if (!validate_input_payload_size(8))
      break;

    const u16 card_session = common_read_be16(input_payload + 0);

    INFO_LOG(SERIALINTERFACE_CARD, "HaltCard: session:%04x", (unsigned)card_session);

    auto* const ic_card = get_card_for_session(card_session);
    if (!ic_card)
      break;

    ic_card->SetHalted();

    break;
  }
  case ICCardCommand::ReadPages:
  {
    if (!validate_input_payload_size(8))
      break;

    const u16 card_session = common_read_be16(input_payload + 0);
    const u16 page = common_read_be16(input_payload + 2) & IC_PAGE_INDEX_MASK;
    const u16 page_count = common_read_be16(input_payload + 4);

    INFO_LOG(SERIALINTERFACE_CARD, "ReadPages: session:%04x page:%u page_count:%u",
             (unsigned)card_session, (unsigned)page, (unsigned)page_count);

    auto* const ic_card = get_card_for_session(card_session);
    if (!ic_card)
      break;

    reply_payload = ic_card->ReadData(page, page_count, &reply_payload_size);
    if (!reply_payload)
      status_code = HardwareUntestedErrorCode;

    break;
  }
  case ICCardCommand::WritePages:
  {
    if (input_payload_size < 8)
    {
      ERROR_LOG(SERIALINTERFACE_CARD, "WritePages: Undersized payload size: %u",
                (unsigned)input_payload_size);
      break;
    }

    const u16 card_session = common_read_be16(input_payload + 0);
    const u32 page = common_read_be16(input_payload + 2) & IC_PAGE_INDEX_MASK;
    const u32 page_count = common_read_be16(input_payload + 4);

    INFO_LOG(SERIALINTERFACE_CARD, "WritePages: session:%04x page:%u page_count:%u",
             (unsigned)card_session, page, page_count);

    auto* const ic_card = get_card_for_session(card_session);
    if (!ic_card)
      break;

    const u32 byte_count = page_count * IC_PAGE_SIZE;

    if (!validate_input_payload_size(8 + byte_count))
      break;

    if (!ic_card->WriteData(page, input_payload + 6, byte_count))
    {
      status_code = HardwareUntestedErrorCode;
    }

    break;
  }
  default:
  {
    ERROR_LOG(SERIALINTERFACE_CARD, "Unknown command: %02x", (unsigned)card_command);
    break;
  }
  }

  SendReply(card_command, status_code, reply_payload, reply_payload_size);
  ConsumeRxBytes(entire_request_size);
}

void ICCardReader::SendReply(u8 command, u16 status_code, const u8* payload,
                             std::size_t payload_size)
{
  struct ICCardReplyHeader
  {
    u8 fixed = 0x10;  // Games seem to expect 0x10.
    u8 command;
    Common::BigEndianValue<u16> length;  // Includes status and payload bytes.
    Common::BigEndianValue<u16> status;
  };

  ICCardReplyHeader header{.command = command};
  header.length = u16(sizeof(header.status) + payload_size);
  header.status = status_code;

  const u8* const header_bytes = reinterpret_cast<const u8*>(&header);

  const u8 checksum =
      CheckSumXOR(header_bytes, sizeof(header)) ^ CheckSumXOR(payload, payload_size);

  WriteTxBytes(header_bytes, sizeof(header));
  if (payload_size)
    WriteTxBytes(payload, payload_size);
  WriteTxByte(checksum);
}

const u8* ICCardReader::ICCard::ReadData(u16 page, u16 page_count, std::size_t* size)
{
  const u32 byte_offset = page * IC_PAGE_SIZE;
  const u32 byte_count = page_count * IC_PAGE_SIZE;

  *size = 0;
  if (byte_count + byte_offset > sizeof(m_data))
  {
    WARN_LOG(SERIALINTERFACE_CARD, "ReadData: Attempt to read beyond end of card.");
    return nullptr;
  }

  const u8* const data = m_data + byte_offset;

  DEBUG_LOG(SERIALINTERFACE_CARD, "\n%s", common_hex_dump(data, byte_count).str);

  *size = byte_count;
  return data;
}

bool ICCardReader::ICCard::WriteData(u16 page, const u8* data, std::size_t size)
{
  constexpr u32 read_only_area_begin = READ_ONLY_PAGE_INDEX * IC_PAGE_SIZE;
  constexpr u32 read_only_area_end = read_only_area_begin + IC_PAGE_SIZE;

  const u32 byte_offset = page * IC_PAGE_SIZE;

  if ((byte_offset < read_only_area_end) &&
      (byte_offset + size > read_only_area_begin))
  {
    WARN_LOG(SERIALINTERFACE_CARD, "WriteData: Read-only page.");
    // Read-only page, must return error.
    return false;
  }

  if (size + byte_offset > sizeof(m_data))
  {
    WARN_LOG(SERIALINTERFACE_CARD, "WriteData: Attempt to write beyond end of card.");
    return false;
  }

  std::memcpy(m_data + byte_offset, data, size);

  DEBUG_LOG(SERIALINTERFACE_CARD, "\n%s", common_hex_dump(data, size).str);

  FlushData(byte_offset, u32(size));

  return true;
}

u16 ICCardReader::ICCard::DecreaseUseCount(u16 page, u16 amount)
{
  const u32 byte_offset = page * IC_PAGE_SIZE;
  auto* const addr = m_data + byte_offset;

  const u16 previous_use_count = common_read_be16(addr);

  // We're not sure how the real hardware functions when decreasing below 0.
  // We'll clamp it to 0 for now.
  const u16 new_use_count = MathUtil::SaturatingCast<u16>(s32(previous_use_count) - amount);

  NOTICE_LOG(SERIALINTERFACE_CARD, "DecreaseUseCount: %u -> %u", (unsigned)previous_use_count,
             (unsigned)new_use_count);

  common_write_be16(addr, new_use_count);

  FlushData(byte_offset, sizeof(u16));

  return new_use_count;
}

// TODO: Maybe in the future we should write to disk after a delay.
// Games seem to write many chunks when saving.
void ICCardReader::ICCard::FlushData(u32 byte_offset, u32 byte_count)
{
  /* made where it is not there, and otherwise kept: only the range is written */
  RFILE* file = rfile_open(m_filename, "r+b");
  if (!file)
    file = rfile_open(m_filename, "w+b");
  if (!rfile_seek(file, byte_offset, RETRO_VFS_SEEK_POSITION_START) ||
      !rfile_write(file, m_data + byte_offset, byte_count))
  {
    ERROR_LOG(SERIALINTERFACE_CARD, "FlushData: Failed to write to: %s", m_filename);
  }
  rfile_close(file);
}

void ICCardReader::DoState(pointer_wrap_t* p)
{
  SerialDevice::DoState(p);

  // TODO: Think about what to do with the card data on the filesystem.

  auto card_count = u8(m_ic_card_count);
  POINTER_WRAP_DO(p, card_count);

  if (card_count > MAX_IC_CARDS)
  {
    p->mode = POINTER_WRAP_MEASURE;
    return;
  }
  if (card_count != m_ic_card_count)
    CreateCards(card_count);

  for (std::size_t i = 0; i != m_ic_card_count; ++i)
    m_ic_cards[i].DoState(p);

  pointer_wrap_do_bool(p, &m_is_field_on);

  POINTER_WRAP_DO(p, m_eject_timer);
  POINTER_WRAP_DO(p, m_card_present_insert_check_count);
}

void ICCardReader::ICCard::DoState(pointer_wrap_t* p)
{
  POINTER_WRAP_DO(p, m_data);
  // UID is deterministically generated, but we'll sync it in case that changes.
  POINTER_WRAP_DO(p, m_uid);
  POINTER_WRAP_DO(p, m_current_state);
}

void ICCardReader::ICCard::Reset(const char* filename, const u8* uid)
{
  memset(m_data, 0, sizeof(m_data));
  strlcpy(m_filename, filename, sizeof(m_filename));
  memcpy(m_uid, uid, sizeof(m_uid));
  m_current_state = State::Idle;
}

void ICCardReader::ICCard::Initialize()
{
  if (!LoadCardData(m_filename, m_data, sizeof(m_data)))
  {
    NOTICE_LOG(SERIALINTERFACE_CARD, "Creating new IC Card data.");
    InitializeCardData(m_data);
    FlushData(READ_ONLY_PAGE_INDEX * IC_PAGE_SIZE, IC_PAGE_SIZE * 2);
  }
}

bool ICCardReader::IsCardPresent() const
{
  return m_ic_card_count != 0;
}

bool ICCardReader::IsEjecting() const
{
  return m_eject_timer > 60;
}

bool ICCardReader::IsReadyToInsertCard() const
{
  return !IsCardPresent() && m_eject_timer == 0;
}

void ICCardReader::InsertCard()
{
  if (IsCardPresent())
    return;

  NOTICE_LOG(SERIALINTERFACE_CARD, "InsertCard");

  CreateCards(1);
  for (std::size_t i = 0; i != m_ic_card_count; ++i)
    m_ic_cards[i].Initialize();
}

void ICCardReader::EjectCard()
{
  if (!IsCardPresent())
    return;

  NOTICE_LOG(SERIALINTERFACE_CARD, "EjectCard");

  m_ic_card_count = 0;

  m_eject_timer = 120;
  m_card_present_insert_check_count = 0;
}

}  // namespace Triforce
