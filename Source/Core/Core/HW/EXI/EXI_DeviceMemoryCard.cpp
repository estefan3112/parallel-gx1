// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/EXI/EXI_DeviceMemoryCard.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <utility>

#include <cstdio>

#include "Common/Assert.h"
#include "Common/CommonPaths.h"
#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
#include "Core/CoreTiming.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/EXI/EXI_Channel.h"
#include "Core/HW/EXI/EXI_Device.h"
#include "Core/HW/GCMemcard/GCMemcard.h"
#include "Core/HW/GCMemcard/GCMemcardDirectory.h"
#include "Core/HW/GCMemcard/GCMemcardRaw.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/Sram.h"
#include "Core/HW/SystemTimers.h"
#include "Core/System.h"
#include "Core/WiiNand.h"
#include "DiscIO/Enums.h"

namespace ExpansionInterface
{
#define MC_STATUS_BUSY 0x80
#define MC_STATUS_UNLOCKED 0x40
#define MC_STATUS_SLEEP 0x20
#define MC_STATUS_ERASEERROR 0x10
#define MC_STATUS_PROGRAMEERROR 0x08
#define MC_STATUS_READY 0x01
#define SIZE_TO_Mb (1024 * 8 * 16)

static const u32 MC_TRANSFER_RATE_READ = 512 * 1024;
static const auto MC_TRANSFER_RATE_WRITE = static_cast<u32>(96.125f * 1024.0f);

// By slot
static ct_event_type_t* s_et_cmd_done[EXI_SLOT_MEMCARD_COUNT];
static ct_event_type_t* s_et_transfer_complete[EXI_SLOT_MEMCARD_COUNT];
static const char s_card_short_names[EXI_SLOT_MEMCARD_COUNT] = {'A', 'B'};

// Takes care of the nasty recovery of the 'this' pointer from card_slot,
// stored in the userdata parameter of the CoreTiming event.
CEXIMemoryCard* CEXIMemoryCard::EventCompleteFindInstance(Core::System& system, u64 userdata)
{
  exi_slot_t card_slot = static_cast<exi_slot_t>(userdata);
  IEXIDevice* self = exi_device(&system.GetExpansionInterface(), card_slot);
  if (self != nullptr)
  {
    if (self->m_device_type == EXI_DEVICE_MEMORY_CARD ||
        self->m_device_type == EXI_DEVICE_MEMORY_CARD_FOLDER)
    {
      return static_cast<CEXIMemoryCard*>(self);
    }
  }
  return nullptr;
}

void CEXIMemoryCard::CmdDoneCallback(Core::System& system, u64 userdata, s64)
{
  CEXIMemoryCard* const instance = EventCompleteFindInstance(system, userdata);
  if (instance)
    instance->CmdDone();
}

void CEXIMemoryCard::TransferCompleteCallback(Core::System& system, u64 userdata, s64)
{
  CEXIMemoryCard* const instance = EventCompleteFindInstance(system, userdata);
  if (instance)
    instance->TransferComplete();
}

void CEXIMemoryCard::Init(core_timing_t& core_timing)
{
  for (int slot = 0; slot < EXI_SLOT_MEMCARD_COUNT; slot++)
  {
    char done_name[16];
    char transfer_name[32];
    snprintf(done_name, sizeof(done_name), "memcardDone%c", s_card_short_names[slot]);
    snprintf(transfer_name, sizeof(transfer_name), "memcardTransferComplete%c",
             s_card_short_names[slot]);
    s_et_cmd_done[slot] = ct_register_event(&core_timing, done_name, CmdDoneCallback);
    s_et_transfer_complete[slot] =
        ct_register_event(&core_timing, transfer_name, TransferCompleteCallback);
  }
}

void CEXIMemoryCard::Shutdown()
{
  for (int slot = 0; slot < EXI_SLOT_MEMCARD_COUNT; slot++)
  {
    s_et_cmd_done[slot] = nullptr;
    s_et_transfer_complete[slot] = nullptr;
  }
}

CEXIMemoryCard::CEXIMemoryCard(Core::System& system, const exi_slot_t slot, bool gci_folder,
                               const Memcard::HeaderData& header_data)
    : IEXIDevice(system, EXIDeviceClass::MemoryCard), m_card_slot(slot)
{
  ASSERT_MSG(EXPANSIONINTERFACE, exi_slot_is_memcard(slot),
             "Trying to create invalid memory card in %u.", static_cast<unsigned>(slot));

  // Nintendo Memory Card EXI IDs
  // 0x00000004 Memory Card 59     4Mbit
  // 0x00000008 Memory Card 123    8Mb
  // 0x00000010 Memory Card 251    16Mb
  // 0x00000020 Memory Card 507    32Mb
  // 0x00000040 Memory Card 1019   64Mb
  // 0x00000080 Memory Card 2043   128Mb

  // 0x00000510 16Mb "bigben" card
  // card_id = 0xc243;
  m_card_id = 0xc221;  // It's a Nintendo brand memcard

  if (gci_folder)
  {
    SetupGciFolder(header_data);
  }
  else
  {
    SetupRawMemcard(header_data);
  }

  m_memory_card_size = m_memory_card->GetCardId() * SIZE_TO_Mb;
  Reset();
}

void CEXIMemoryCard::TakeOut()
{
  auto& core_timing = m_system.GetCoreTiming();
  ct_remove_event(&core_timing, s_et_cmd_done[int(m_card_slot)]);
  ct_remove_event(&core_timing, s_et_transfer_complete[int(m_card_slot)]);
  Reset();
}

void CEXIMemoryCard::Reset()
{
  // NOTE: When loading a save state, DMA completion callbacks (s_et_transfer_complete) and such
  //   may have been restored, we need to anticipate those arriving.

  m_interrupt_switch = 0;
  m_interrupt_set = false;
  m_command = Command::NintendoID;
  m_status = MC_STATUS_BUSY | MC_STATUS_UNLOCKED | MC_STATUS_READY;
  m_position = 0;
  m_address = 0;
  memset(m_programming_buffer, 0, sizeof(m_programming_buffer));

  u8 header[20] = {};
  m_memory_card->Read(0, static_cast<s32>(sizeof(header)), header);
  auto& sram = m_system.GetSRAM();
  switch (m_card_slot)
  {
  case EXI_SLOT_A:
    sram_set_card_flash_id(&sram, header, 0);
    break;
  case EXI_SLOT_B:
    sram_set_card_flash_id(&sram, header, 1);
    break;
  default:
    PanicAlert("Invalid memcard slot %u", static_cast<unsigned>(m_card_slot));
    break;
  }
}

void CEXIMemoryCard::GetHeaderData(Memcard::HeaderData* header_data)
{
  Memcard::HeaderData card;
  m_memory_card->Read(0, static_cast<s32>(sizeof(card)), reinterpret_cast<u8*>(&card));
  // a card that is not formatted, or as another size, has none to go by
  if (!std::memcmp(&card.m_size_mb, &header_data->m_size_mb, sizeof(card.m_size_mb)))
    *header_data = card;
}

bool CEXIMemoryCard::TakeHeader(const Memcard::HeaderData& header_data)
{
  if (m_device_type != EXI_DEVICE_MEMORY_CARD ||
      common_be16_get(header_data.m_size_mb) != m_memory_card->GetCardId())
  {
    return false;
  }
  static_cast<MemoryCard*>(m_memory_card)->TakeHeader(header_data);
  Reset();
  return true;
}

bool CEXIMemoryCard::GetGCIFolderPath(exi_slot_t card_slot, std::string* path)
{
  config_read_string(
      &MAIN_GCI_FOLDER_PATH_OVERRIDE[card_slot],
      [](void* user, const char* value) { *static_cast<std::string*>(user) = value; }, path);
  if (!path->empty())
    return false;

  char* const folder = main_gci_folder_path(card_slot, g_core_config.region);
  *path = folder;
  std::free(folder);
  return true;
}

void CEXIMemoryCard::SetupGciFolder(const Memcard::HeaderData& header_data)
{
  char game_id[CORE_GAME_ID_SIZE];
  core_config_game_id(game_id, sizeof(game_id));
  u32 current_game_id = 0;
  if (std::strlen(game_id) >= 4 && std::strcmp(game_id, CORE_NO_GAME_ID) &&
      core_config_title_id() != WII_SYSTEM_MENU_TITLE)
  {
    current_game_id = common_read_be32(game_id);
  }

  std::string dir_path;
  const bool migrate = GetGCIFolderPath(m_card_slot, &dir_path);

  common_file_info_t file_info;
  common_file_stat(dir_path.c_str(), &file_info);
  if (!file_info.exists)
  {
    if (migrate)  // first use of memcard folder, migrate automatically
      MigrateFromMemcardFile(dir_path + DIR_SEP, m_card_slot, g_core_config.region);
    else
      common_file_create_full_path((dir_path + DIR_SEP).c_str());
  }
  else if (!file_info.is_directory)
  {
    if (common_file_rename(dir_path.c_str(), (dir_path + ".original").c_str()))
    {
      PanicAlert("%s was not a directory, moved to *.original", dir_path.c_str());
      if (migrate)
        MigrateFromMemcardFile(dir_path + DIR_SEP, m_card_slot, g_core_config.region);
      else
        common_file_create_full_path((dir_path + DIR_SEP).c_str());
    }
    else  // we tried but the user wants to crash
    {
      // TODO more user friendly abort
      PanicAlert("%s is not a directory, failed to move to *.original.\n Verify your "
                 "write permissions or move the file outside of Dolphin",
                 dir_path.c_str());
      std::exit(0);
    }
  }

  m_memory_card =
      new GCMemcardDirectory(dir_path + DIR_SEP, m_card_slot, header_data, current_game_id);
}

void CEXIMemoryCard::SetupRawMemcard(const Memcard::HeaderData& header_data)
{
  const u16 size_mb = common_be16_get(header_data.m_size_mb);
  const unsigned free_blocks =
      size_mb < Memcard::MBIT_SIZE_MEMORY_CARD_2043 ? Memcard::MbitToFreeBlocks(size_mb) : 0;
  char* const filename = main_memcard_path(m_card_slot, g_core_config.region, free_blocks);

  m_memory_card = new MemoryCard(filename, m_card_slot, header_data);
}

CEXIMemoryCard::~CEXIMemoryCard()
{
  auto& core_timing = m_system.GetCoreTiming();
  ct_remove_event(&core_timing, s_et_cmd_done[int(m_card_slot)]);
  ct_remove_event(&core_timing, s_et_transfer_complete[int(m_card_slot)]);
  delete m_memory_card;
}

bool CEXIMemoryCard::UseDelayedTransferCompletion() const
{
  return true;
}

bool CEXIMemoryCard::IsPresent() const
{
  return true;
}

void CEXIMemoryCard::CmdDone()
{
  m_status |= MC_STATUS_READY;
  m_status &= ~MC_STATUS_BUSY;

  m_interrupt_set = true;
  exi_update_interrupts(&m_system.GetExpansionInterface());
}

void CEXIMemoryCard::TransferComplete()
{
  // Transfer complete, send interrupt
  exi_channel(&m_system.GetExpansionInterface(),
              ExpansionInterface::SlotToEXIChannel(m_card_slot))
      ->SendTransferComplete();
}

void CEXIMemoryCard::CmdDoneLater(u64 cycles)
{
  auto& core_timing = m_system.GetCoreTiming();
  ct_remove_event(&core_timing, s_et_cmd_done[int(m_card_slot)]);
  ct_schedule_event(&core_timing, cycles, s_et_cmd_done[int(m_card_slot)],
                    static_cast<u64>(m_card_slot), CT_FROM_CPU);
}

void CEXIMemoryCard::SetCS(int cs)
{
  if (cs)  // not-selected to selected
  {
    m_position = 0;
  }
  else
  {
    switch (m_command)
    {
    case Command::SectorErase:
      if (m_position > 2)
      {
        m_memory_card->ClearBlock(m_address & (m_memory_card_size - 1));
        m_status |= MC_STATUS_BUSY;
        m_status &= ~MC_STATUS_READY;

        //???

        CmdDoneLater(5000);
      }
      break;

    case Command::ChipErase:
      if (m_position > 2)
      {
        m_memory_card->ClearAll();
        m_status &= ~MC_STATUS_BUSY;
      }
      break;

    case Command::PageProgram:
      if (m_position >= 5)
      {
        u32 count = m_position - 5;
        u32 i = 0;
        m_status &= ~MC_STATUS_BUSY;

        // a run at a time, up to the end of the buffer or of the 512-byte page it wraps in
        while (count)
        {
          const u32 run = std::min({count, 128 - i, 0x200 - (m_address & 0x1FF)});
          m_memory_card->Write(m_address, run, &m_programming_buffer[i]);
          i = (i + run) & 127;
          m_address = (m_address & ~0x1FF) | ((m_address + run) & 0x1FF);
          count -= run;
        }

        CmdDoneLater(5000);
      }
      break;

    default:
      break;
    }
  }
}

bool CEXIMemoryCard::IsInterruptSet()
{
  if (m_interrupt_switch)
    return m_interrupt_set;
  return false;
}

void CEXIMemoryCard::TransferByte(u8& byte)
{
  DEBUG_LOG(EXPANSIONINTERFACE, "EXI MEMCARD: > %02x", (unsigned)byte);
  if (m_position == 0)
  {
    m_command = static_cast<Command>(byte);  // first byte is command
    byte = 0xFF;                             // would be tristate, but we don't care.

    switch (m_command)  // This seems silly, do we really need it?
    {
    case Command::NintendoID:
    case Command::ReadArray:
    case Command::ArrayToBuffer:
    case Command::SetInterrupt:
    case Command::WriteBuffer:
    case Command::ReadStatus:
    case Command::ReadID:
    case Command::ReadErrorBuffer:
    case Command::WakeUp:
    case Command::Sleep:
    case Command::ClearStatus:
    case Command::SectorErase:
    case Command::PageProgram:
    case Command::ExtraByteProgram:
    case Command::ChipErase:
      DEBUG_LOG(EXPANSIONINTERFACE, "EXI MEMCARD: command %02x at position 0. seems normal.",
                (unsigned)(static_cast<u8>(m_command)));
      break;
    default:
      WARN_LOG(EXPANSIONINTERFACE, "EXI MEMCARD: command %02x at position 0",
               (unsigned)(static_cast<u8>(m_command)));
      break;
    }
    if (m_command == Command::ClearStatus)
    {
      m_status &= ~MC_STATUS_PROGRAMEERROR;
      m_status &= ~MC_STATUS_ERASEERROR;

      m_status |= MC_STATUS_READY;

      m_interrupt_set = false;

      byte = 0xFF;
      m_position = 0;
    }
  }
  else
  {
    switch (m_command)
    {
    case Command::NintendoID:
      //
      // Nintendo card:
      // 00 | 80 00 00 00 10 00 00 00
      // "bigben" card:
      // 00 | ff 00 00 05 10 00 00 00 00 00 00 00 00 00 00
      // we do it the Nintendo way.
      if (m_position == 1)
        byte = 0x80;  // dummy cycle
      else
        byte = static_cast<u8>(m_memory_card->GetCardId() >> (24 - (((m_position - 2) & 3) * 8)));
      break;

    case Command::ReadArray:
      switch (m_position)
      {
      case 1:  // AD1
        m_address = byte << 17;
        byte = 0xFF;
        break;
      case 2:  // AD2
        m_address |= byte << 9;
        break;
      case 3:  // AD3
        m_address |= (byte & 3) << 7;
        break;
      case 4:  // BA
        m_address |= (byte & 0x7F);
        break;
      }
      if (m_position > 1)  // not specified for 1..8, anyway
      {
        m_memory_card->Read(m_address & (m_memory_card_size - 1), 1, &byte);
        // after 9 bytes, we start incrementing the address,
        // but only the sector offset - the pointer wraps around
        if (m_position >= 9)
          m_address = (m_address & ~0x1FF) | ((m_address + 1) & 0x1FF);
      }
      break;

    case Command::ReadStatus:
      // (unspecified for byte 1)
      byte = m_status;
      break;

    case Command::ReadID:
      if (m_position == 1)  // (unspecified)
        byte = static_cast<u8>(m_card_id >> 8);
      else
        byte = static_cast<u8>((m_position & 1) ? (m_card_id) : (m_card_id >> 8));
      break;

    case Command::SectorErase:
      switch (m_position)
      {
      case 1:  // AD1
        m_address = byte << 17;
        break;
      case 2:  // AD2
        m_address |= byte << 9;
        break;
      }
      byte = 0xFF;
      break;

    case Command::SetInterrupt:
      if (m_position == 1)
      {
        m_interrupt_switch = byte;
      }
      byte = 0xFF;
      break;

    case Command::ChipErase:
      byte = 0xFF;
      break;

    case Command::PageProgram:
      switch (m_position)
      {
      case 1:  // AD1
        m_address = byte << 17;
        break;
      case 2:  // AD2
        m_address |= byte << 9;
        break;
      case 3:  // AD3
        m_address |= (byte & 3) << 7;
        break;
      case 4:  // BA
        m_address |= (byte & 0x7F);
        break;
      }

      if (m_position >= 5)
        m_programming_buffer[((m_position - 5) & 0x7F)] = byte;  // wrap around after 128 bytes

      byte = 0xFF;
      break;

    default:
      WARN_LOG(EXPANSIONINTERFACE, "EXI MEMCARD: unknown command byte %02x", (unsigned)byte);
      byte = 0xFF;
    }
  }
  m_position++;
  DEBUG_LOG(EXPANSIONINTERFACE, "EXI MEMCARD: < %02x", (unsigned)byte);
}

void CEXIMemoryCard::DoState(pointer_wrap_t* p)
{
  // Card contents are kept out of states (only movie sync stored them); a loaded state that
  // has them still decides, to stay aligned with it.
  bool storeContents = false;
  pointer_wrap_do_bool(p, &storeContents);
  if (p->mode == POINTER_WRAP_WRITE && m_device_type == EXI_DEVICE_MEMORY_CARD)
    static_cast<MemoryCard*>(m_memory_card)->Keep();

  if (storeContents)
  {
    POINTER_WRAP_DO(p, m_interrupt_switch);
    pointer_wrap_do_bool(p, &m_interrupt_set);
    POINTER_WRAP_DO(p, m_command);
    POINTER_WRAP_DO(p, m_status);
    POINTER_WRAP_DO(p, m_position);
    POINTER_WRAP_DO(p, m_programming_buffer);
    POINTER_WRAP_DO(p, m_address);
    m_memory_card->DoState(p);
    POINTER_WRAP_DO(p, m_card_slot);
  }
}

// DMA reads are preceded by all of the necessary setup via IMMRead
// read all at once instead of single byte at a time as done by IEXIDevice::DMARead
void CEXIMemoryCard::DMARead(u32 addr, u32 size)
{
  auto& memory = m_system.GetMemory();
  // a buffer that is not in emulated memory is not read into; the transfer still completes
  u8* const dest = mem_get_pointer_for_range(&memory, addr, size);
  if (dest)
    m_memory_card->Read(m_address, size, dest);
  else
    ERROR_LOG(EXPANSIONINTERFACE, "Memory card DMA read into %#010x, not in emulated memory", addr);

  if ((m_address + size) % Memcard::BLOCK_SIZE == 0)
  {
    INFO_LOG(EXPANSIONINTERFACE, "reading from block: %x", m_address / Memcard::BLOCK_SIZE);
  }

  // Schedule transfer complete later based on read speed
  ct_schedule_event(
      &m_system.GetCoreTiming(),
      size * (st_ticks_per_second(&m_system.GetSystemTimers()) / MC_TRANSFER_RATE_READ),
      s_et_transfer_complete[int(m_card_slot)], static_cast<u64>(m_card_slot), CT_FROM_CPU);
}

// DMA write are preceded by all of the necessary setup via IMMWrite
// write all at once instead of single byte at a time as done by IEXIDevice::DMAWrite
void CEXIMemoryCard::DMAWrite(u32 addr, u32 size)
{
  auto& memory = m_system.GetMemory();
  // a buffer that is not in emulated memory is not written from; the transfer still completes
  const u8* const src = mem_get_pointer_for_range(&memory, addr, size);
  if (src)
    m_memory_card->Write(m_address, size, src);
  else
    ERROR_LOG(EXPANSIONINTERFACE, "Memory card DMA write from %#010x, not in emulated memory",
              addr);

  if (((m_address + size) % Memcard::BLOCK_SIZE) == 0)
  {
    INFO_LOG(EXPANSIONINTERFACE, "writing to block: %x", m_address / Memcard::BLOCK_SIZE);
  }

  // Schedule transfer complete later based on write speed
  ct_schedule_event(
      &m_system.GetCoreTiming(),
      size * (st_ticks_per_second(&m_system.GetSystemTimers()) / MC_TRANSFER_RATE_WRITE),
      s_et_transfer_complete[int(m_card_slot)], static_cast<u64>(m_card_slot), CT_FROM_CPU);
}
}  // namespace ExpansionInterface
