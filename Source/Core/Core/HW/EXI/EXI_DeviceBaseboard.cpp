// Copyright 2025 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/EXI/EXI_DeviceBaseboard.h"
#include <cstring>
#include <ctime>
#include <retro_miscellaneous.h>

#include <cinttypes>
#include <numeric>
#include <string>

#include <cstdio>

#include "Common/CommonTypes.h"
#include "Common/FileUtil.h"
#include "Common/FrameClock.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/RFile.h"
#include "Common/StringUtil.h"
#include "Common/Swap.h"

#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/HW/DVD/AMMediaboard.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/Memmap.h"
#include "Core/System.h"

static bool s_interrupt_set = false;
static u32 s_irq_timer = 0;
static u32 s_irq_status = 0;

static u16 CheckSum(const u8* data, u32 length)
{
  return std::accumulate(data, data + length, 0);
}

namespace ExpansionInterface
{

void GenerateInterrupt(int flag)
{
  auto& system = Core::System::GetInstance();

  s_interrupt_set = true;
  s_irq_timer = 0;
  s_irq_status = flag;

  exi_update_interrupts(&system.GetExpansionInterface());
}

CEXIBaseboard::CEXIBaseboard(Core::System& system) : IEXIDevice(system, EXIDeviceClass::Baseboard)
{
  std::string backup_filename = std::string(common_file_user_path(D_TRIUSER_IDX)) + "tribackup_" +
                                SConfig::GetInstance().GetGameID() + ".bin";

  m_backup = rfile_open(backup_filename.c_str(), "rb+");
  if (!m_backup)
  {
    m_backup = rfile_open(backup_filename.c_str(), "wb+");
  }

  // Some games share the same ID Client/Server
  if (!m_backup)
  {
    PanicAlert("Failed to open %s\nFile might be in use.", backup_filename.c_str());

    std::srand(static_cast<u32>(frame_clock_time_us()));

    char text[PATH_MAX_LENGTH];
    snprintf(text, sizeof(text), "%stribackup_tmp_%d%s.bin", common_file_user_path(D_TRIUSER_IDX),
             rand(), SConfig::GetInstance().GetGameID().c_str());
    backup_filename = text;

    m_backup = rfile_open(backup_filename.c_str(), "wb+");
  }

  // Virtua Striker 4 and Gekitou Pro Yakyuu need a higher FIRM version
  // Which is read from the backup data?!
  if (AMMediaboard::GetGameType() == AMMediaboard::VirtuaStriker4 ||
      AMMediaboard::GetGameType() == AMMediaboard::GekitouProYakyuu)
  {
    /* the two copies of the settings, at the start: patched where they are */
    u8 data[0x20C + 0x1F4];
    const u64 backup_size = rfile_size(m_backup);
    if (backup_size >= sizeof(data))
    {
      rfile_seek(m_backup, 0, RETRO_VFS_SEEK_POSITION_START);
      rfile_read(m_backup, data, sizeof(data));

      // Set FIRM version
      common_write_be16(data + 0x12, 0x0317);
      common_write_be16(data + 0x212, 0x0317);

      // Update checksum
      common_write_be16(data + 0x0A, CheckSum(&data[0xC], 0x1F4));
      common_write_be16(data + 0x20A, CheckSum(&data[0x20C], 0x1F4));

      rfile_seek(m_backup, 0, RETRO_VFS_SEEK_POSITION_START);
      rfile_write(m_backup, data, sizeof(data));
      rfile_flush(m_backup);
    }
  }
}

CEXIBaseboard::~CEXIBaseboard()
{
  rfile_close(m_backup);
}

void CEXIBaseboard::SetCS(int cs)
{
  DEBUG_LOG(SP1, "AM-BB: ChipSelect=%d", cs);
  if (cs)
    m_position = 0;
}

bool CEXIBaseboard::IsPresent() const
{
  return true;
}

bool CEXIBaseboard::IsInterruptSet()
{
  if (s_interrupt_set)
  {
    DEBUG_LOG(SP1, "AM-BB: IRQ");
    if (++s_irq_timer > 12)
      s_interrupt_set = false;
    return true;
  }

  return false;
}

void CEXIBaseboard::DMAWrite(u32 addr, u32 size)
{
  const auto& system = Core::System::GetInstance();
  const auto& memory = system.GetMemory();
  size_t span_size;
  u8* const span_data = mem_get_pointer_and_size(&memory, addr, &span_size);

  if (span_size < size)
  {
    ERROR_LOG(SP1, "AM-BB: Backup DMA Write overflow: address=0x%08x, length=%u, span=%" PRIu64,
              addr, size, (u64)span_size);
    return;
  }
  NOTICE_LOG(SP1, "AM-BB: COMMAND: Backup DMA Write: %08x %x", addr, size);

  rfile_seek(m_backup, m_backup_offset, RETRO_VFS_SEEK_POSITION_START);
  rfile_write(m_backup, span_data, size);
  rfile_flush(m_backup);
}

void CEXIBaseboard::DMARead(u32 addr, u32 size)
{
  const auto& system = Core::System::GetInstance();
  const auto& memory = system.GetMemory();
  size_t span_size;
  u8* const span_data = mem_get_pointer_and_size(&memory, addr, &span_size);

  if (span_size < size)
  {
    ERROR_LOG(SP1, "AM-BB: Backup DMA Read overflow: address=0x%08x, length=%u, span=%" PRIu64,
              addr, size, (u64)span_size);
    return;
  }
  NOTICE_LOG(SP1, "AM-BB: COMMAND: Backup DMA Read: %08x %x", addr, size);

  rfile_seek(m_backup, m_backup_offset, RETRO_VFS_SEEK_POSITION_START);
  rfile_read(m_backup, span_data, size);
}

void CEXIBaseboard::TransferByte(u8& byte)
{
  DEBUG_LOG(SP1, "AM-BB: > %02x", (unsigned)byte);
  if (m_position < 4)
  {
    m_command[m_position] = byte;
    byte = 0xFF;
  }

  if ((m_position >= 2) && (m_command[0] == 0 && m_command[1] == 0))
  {
    // Read serial ID
    byte = "\x06\x04\x10\x00"[(m_position - 2) & 3];
  }
  else if (m_position == 3)
  {
    u32 checksum = (m_command[0] << 24) | (m_command[1] << 16) | (m_command[2] << 8);
    u32 bit = 0x80000000UL;
    u32 check = 0x8D800000UL;
    while (bit >= 0x100)
    {
      if (checksum & bit)
        checksum ^= check;
      check >>= 1;
      bit >>= 1;
    }

    if (m_command[3] != (checksum & 0xFF))
      DEBUG_LOG(SP1, "AM-BB: cs: %02x, w: %02x", (unsigned)m_command[3], checksum & 0xFF);
  }
  else if (m_position == 4)
  {
    switch (m_command[0])
    {
    case BackupOffsetSet:
      m_backup_offset = (m_command[1] << 8) | m_command[2];
      DEBUG_LOG(SP1, "AM-BB: COMMAND: BackupOffsetSet:%04x", (unsigned)m_backup_offset);
      rfile_seek(m_backup, m_backup_offset, RETRO_VFS_SEEK_POSITION_START);
      byte = 0x01;
      break;
    case BackupWrite:
      DEBUG_LOG(SP1, "AM-BB: COMMAND: BackupWrite:%04x-%02x", (unsigned)m_backup_offset,
                (unsigned)m_command[1]);
      rfile_write(m_backup, &m_command[1], 1);
      rfile_flush(m_backup);
      byte = 0x01;
      break;
    case BackupRead:
      DEBUG_LOG(SP1, "AM-BB: COMMAND: BackupRead :%04x", (unsigned)m_backup_offset);
      byte = 0x01;
      break;
    case DMAOffsetLengthSet:
      m_backup_dma_offset = (m_command[1] << 8) | m_command[2];
      m_backup_dma_length = m_command[3];
      NOTICE_LOG(SP1, "AM-BB: COMMAND: DMAOffsetLengthSet :%04x %02x", m_backup_dma_offset,
                 m_backup_dma_length);
      byte = 0x01;
      break;
    case ReadISR:
      NOTICE_LOG(SP1, "AM-BB: COMMAND: ReadISR  :%02x %02x:%02x %02x", (unsigned)m_command[1],
                 (unsigned)m_command[2], (unsigned)4, s_irq_status);
      byte = 0x04;
      break;
    case WriteISR:
      NOTICE_LOG(SP1, "AM-BB: COMMAND: WriteISR :%02x %02x", (unsigned)m_command[1],
                 (unsigned)m_command[2]);
      s_irq_status &= ~(m_command[2]);
      byte = 0x04;
      break;
    // 2 byte out
    case ReadIMR:
      NOTICE_LOG(SP1, "AM-BB: COMMAND: ReadIMR  :%02x %02x", (unsigned)m_command[1],
                 (unsigned)m_command[2]);
      byte = 0x04;
      break;
    case WriteIMR:
      NOTICE_LOG(SP1, "AM-BB: COMMAND: WriteIMR :%02x %02x", (unsigned)m_command[1],
                 (unsigned)m_command[2]);
      byte = 0x04;
      break;
    case WriteLANCNT:
      NOTICE_LOG(SP1, "AM-BB: COMMAND: WriteLANCNT :%02x %02x", (unsigned)m_command[1],
                 (unsigned)m_command[2]);
      if ((m_command[1] == 0) && (m_command[2] == 0))
      {
        s_interrupt_set = true;
        s_irq_timer = 0;
        s_irq_status = 0x02;
      }
      if ((m_command[1] == 2) && (m_command[2] == 1))
      {
        s_irq_status = 0;
      }
      byte = 0x08;
      break;
    default:
      byte = 4;
      ERROR_LOG(SP1, "AM-BB: COMMAND: %02x %02x %02x", (unsigned)m_command[0],
                (unsigned)m_command[1], (unsigned)m_command[2]);
      break;
    }
  }
  else if (m_position > 4)
  {
    switch (m_command[0])
    {
    // 1 byte out
    case BackupRead:
      rfile_read(m_backup, &byte, 1);
      break;
    case DMAOffsetLengthSet:
      byte = 0x01;
      break;
    // 2 byte out
    case ReadISR:
      if (m_position == 6)
      {
        byte = s_irq_status;
        s_interrupt_set = false;
      }
      else
      {
        byte = 0x04;
      }
      break;
    // 2 byte out
    case ReadIMR:
      if (m_position == 5)
        byte = 0xFF;
      if (m_position == 6)
        byte = 0x81;
      break;
    default:
      ERROR_LOG(SP1, "Unknown AM-BB command: %02x", (unsigned)m_command[0]);
      break;
    }
  }
  else
  {
    byte = 0xFF;
  }

  DEBUG_LOG(SP1, "AM-BB < %02x", (unsigned)byte);
  m_position++;
}

void CEXIBaseboard::DoState(pointer_wrap_t* p)
{
  POINTER_WRAP_DO(p, m_position);
  pointer_wrap_do_bool(p, &s_interrupt_set);
  POINTER_WRAP_DO(p, m_command);
}

}  // namespace ExpansionInterface
