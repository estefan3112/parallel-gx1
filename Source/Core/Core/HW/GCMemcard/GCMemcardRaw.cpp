// Copyright 2014 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/GCMemcard/GCMemcardRaw.h"

#include <bit>
#include <cstdlib>
#include <cstring>

#include <retro_miscellaneous.h>

#include <cstdio>

#include "Common/CommonTypes.h"
#include "Common/FileUtil.h"
#include "Common/FrameClock.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"
#include "Common/Thread.h"

#include "Core/Config/SessionSettings.h"
#include "Core/Core.h"
#include "Core/HW/EXI/EXI.h"
#include "Core/HW/GCMemcard/GCMemcard.h"

#define SIZE_TO_Mb (1024 * 8 * 16)
#define MC_HDR_SIZE 0xA000

MemoryCard::MemoryCard(char* filename, exi_slot_t card_slot,
                       const Memcard::HeaderData& header_data)
    : MemoryCardBase(card_slot, common_be16_get(header_data.m_size_mb)),
      m_filename(filename)
{
  common_flag_init(&m_flush_running, true);
  RFILE* const file = rfile_open(m_filename, "rb");
  if (file)
  {
    // Measure size of the existing memcard file.
    m_memory_card_size = (u32)rfile_size(file);
    m_nintendo_card_id = m_memory_card_size / SIZE_TO_Mb;
    m_memcard_data = static_cast<u8*>(std::malloc(m_memory_card_size));

    INFO_LOG(EXPANSIONINTERFACE, "Reading memory card %s", m_filename);
    int64_t got =
        m_memory_card_size ? filestream_read(file, &m_memcard_data[0], m_memory_card_size) : 0;
    rfile_close(file);
    if (got < 0)
      got = 0;
    if (got < m_memory_card_size)
      memset(&m_memcard_data[got], 0xFF, m_memory_card_size - got);
  }
  else
  {
    // Create a new memcard
    m_new = true;
    m_memory_card_size = m_nintendo_card_id * SIZE_TO_Mb;

    m_memcard_data = static_cast<u8*>(std::malloc(m_memory_card_size));

    // Fills in the first 5 blocks (MC_HDR_SIZE bytes)
    Memcard::GCMemcard::Format(&m_memcard_data[0], header_data);

    // Fills in the remaining blocks
    memset(&m_memcard_data[MC_HDR_SIZE], 0xFF, m_memory_card_size - MC_HDR_SIZE);

    INFO_LOG(EXPANSIONINTERFACE, "No memory card found. A new one was created instead.");
  }

  // Class members (including inherited ones) have now been initialized, so
  // it's safe to startup the flush thread (which reads them).
  const u32 num_blocks = (m_memory_card_size + Memcard::BLOCK_SIZE - 1) / Memcard::BLOCK_SIZE;
  m_num_blocks = num_blocks < MAX_BLOCKS ? num_blocks : MAX_BLOCKS;
  for (u32 i = 0; i < ARRAY_SIZE(m_changed); i++)
    retro_atomic_int_init(&m_changed[i], 0);
  m_flush_thread =
      sthread_create([](void* self) { static_cast<MemoryCard*>(self)->FlushThread(); }, this);
}

MemoryCard::~MemoryCard()
{
  if (m_flush_thread)
  {
    common_flag_set(&m_flush_running, false);
    frame_clock_wake_all();

    common_join_thread(&m_flush_thread);
  }
  std::free(m_memcard_data);
  std::free(m_filename);
}

void MemoryCard::MarkChanged(u32 offset, u32 length)
{
  if (length)
  {
    const u32 last = (offset + length - 1) / Memcard::BLOCK_SIZE;
    for (u32 block = offset / Memcard::BLOCK_SIZE; block <= last && block < MAX_BLOCKS; block++)
      retro_atomic_fetch_or_int(&m_changed[block >> 5], static_cast<int>(1u << (block & 31)));
  }
  MakeDirty();
}

bool MemoryCard::WriteChanges(RFILE* file, bool whole)
{
  u32 block = 0;

  // What is changed from here on is marked again and written the next time; a block stays marked
  // until it is written.
  for (u32 i = 0; i < ARRAY_SIZE(m_changed); i++)
    m_flush_dirty[i] |= static_cast<u32>(retro_atomic_exchange_int(&m_changed[i], 0));

  if (whole)
  {
    if (!rfile_write(file, &m_memcard_data[0], m_memory_card_size))
      return false;
    std::memset(m_flush_dirty, 0, sizeof(m_flush_dirty));
    return true;
  }

  while (block < m_num_blocks)
  {
    u32 end;
    u32 word = m_flush_dirty[block >> 5] >> (block & 31);
    if (!word)
    {
      // the rest of this word is clean
      block = (block | 31) + 1;
      continue;
    }
    block += static_cast<u32>(std::countr_zero(word));
    for (end = block + 1; end < m_num_blocks && (m_flush_dirty[end >> 5] >> (end & 31)) & 1; end++)
    {
    }
    const u32 offset = block * Memcard::BLOCK_SIZE;
    const u32 end_offset = end * Memcard::BLOCK_SIZE;
    const u32 length =
        (end_offset < m_memory_card_size ? end_offset : m_memory_card_size) - offset;
    if (!rfile_seek(file, offset, RETRO_VFS_SEEK_POSITION_START) ||
        !rfile_write(file, &m_memcard_data[offset], length))
    {
      return false;
    }
    for (; block < end; block++)
      m_flush_dirty[block >> 5] &= ~(1u << (block & 31));
  }
  return true;
}

void MemoryCard::FlushThread()
{
  if (!config_get_bool(&SESSION_SAVE_DATA_WRITABLE))
  {
    return;
  }

  char thread_name[32];
  snprintf(thread_name, sizeof(thread_name), "Memcard %s flushing thread",
           exi_slot_name(m_card_slot));
  common_set_current_thread_name(thread_name);

  // About fifteen seconds of frontend frames.
  constexpr u64 FLUSH_INTERVAL_FRAMES = 15 * 60;

  while (true)
  {
    // Stopped: flush once more and exit. Otherwise check whether there is anything to flush.
    const bool do_exit =
        !frame_clock_wait_until(frame_clock_now() + FLUSH_INTERVAL_FRAMES, &m_flush_running.val);
    const bool is_dirty = common_flag_test_and_set(&m_dirty, false);
    if (!is_dirty)
    {
      // A blank card, neither written to nor kept, makes no file.
      if (do_exit)
        return;
      continue;
    }

    // Opening the file is purposefully done each iteration to ensure the
    // file doesn't disappear out from under us after the first check.
    // Only the blocks that changed are written over a card of the right size.
    RFILE* file = rfile_open(m_filename, "r+b");
    bool whole = !file || rfile_size(file) != m_memory_card_size ||
                 m_memory_card_size > MAX_BLOCKS * Memcard::BLOCK_SIZE;

    if (!file)
    {
      common_file_create_full_path(m_filename);
      file = rfile_open(m_filename, "wb");
    }

    // Note - file may have changed above, after ctor
    if (!file)
    {
      PanicAlert(
          "Could not write memory card file %s.\n\n"
          "Are you running Dolphin from a CD/DVD, or is the save file maybe write protected?\n\n"
          "Are you receiving this after moving the emulator directory?\nIf so, then you may "
          "need to re-specify your memory card location in the options.",
          m_filename);

      // Exit the flushing thread - further flushes will be ignored unless
      // the thread is recreated.
      return;
    }

    if (!WriteChanges(file, whole))
      common_flag_set(&m_dirty, true);
    rfile_close(file);

    if (do_exit)
      return;

    Core::DisplayMessage("%s", m_card_slot == EXI_SLOT_A ? "Wrote to Memory Card A" :
                                                           "Wrote to Memory Card B");
  }
}

void MemoryCard::MakeDirty()
{
  m_new = false;
  common_flag_set(&m_dirty, true);
}

void MemoryCard::Keep()
{
  if (!m_new)
    return;
  MakeDirty();
}

void MemoryCard::TakeHeader(const Memcard::HeaderData& header_data)
{
  if (!m_new)
    return;
  Memcard::GCMemcard::Format(&m_memcard_data[0], header_data);
}

s32 MemoryCard::Read(u32 src_address, s32 length, u8* dest_address)
{
  if (!IsAddressInBounds(src_address, length))
  {
    PanicAlert("MemoryCard: Read called with invalid source address (%#x)", src_address);
    return -1;
  }

  memcpy(dest_address, &m_memcard_data[src_address], length);
  return length;
}

s32 MemoryCard::Write(u32 dest_address, s32 length, const u8* src_address)
{
  if (!IsAddressInBounds(dest_address, length))
  {
    PanicAlert("MemoryCard: Write called with invalid destination address (%#x)", dest_address);
    return -1;
  }

  memcpy(&m_memcard_data[dest_address], src_address, length);
  MarkChanged(dest_address, length);
  return length;
}

void MemoryCard::ClearBlock(u32 address)
{
  if (address & (Memcard::BLOCK_SIZE - 1) || !IsAddressInBounds(address, Memcard::BLOCK_SIZE))
  {
    PanicAlert("MemoryCard: ClearBlock called on invalid address (%#x)", address);
    return;
  }
  memset(&m_memcard_data[address], 0xFF, Memcard::BLOCK_SIZE);
  MarkChanged(address, Memcard::BLOCK_SIZE);
}

void MemoryCard::ClearAll()
{
  memset(&m_memcard_data[0], 0xFF, m_memory_card_size);
  MarkChanged(0, m_memory_card_size);
}

void MemoryCard::DoState(pointer_wrap_t* p)
{
  POINTER_WRAP_DO(p, m_card_slot);
  // the card's size is the one it was made with: a state of another size is not loaded
  u32 size = m_memory_card_size;
  POINTER_WRAP_DO(p, size);
  if (size != m_memory_card_size)
  {
    p->mode = POINTER_WRAP_MEASURE;
    return;
  }
  pointer_wrap_do(p, &m_memcard_data[0], m_memory_card_size);
  // A loaded state replaces the whole card
  if (pointer_wrap_is_read(p))
    MarkChanged(0, m_memory_card_size);
}
