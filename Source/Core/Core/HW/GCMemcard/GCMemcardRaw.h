// Copyright 2014 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>

#include <queues/mpsc_stack.h>
#include <rthreads/rthreads.h>

#include "Common/Event.h"
#include "Common/Flag.h"
#include "Common/RFile.h"
#include "Core/HW/GCMemcard/GCMemcard.h"
#include "Core/HW/GCMemcard/GCMemcardBase.h"

struct pointer_wrap;

class MemoryCard : public MemoryCardBase
{
public:
  MemoryCard(std::string filename, ExpansionInterface::Slot card_slot,
             u16 size_mbits = Memcard::MBIT_SIZE_MEMORY_CARD_2043);
  ~MemoryCard() override;
  void FlushThread();
  void MakeDirty();

  s32 Read(u32 src_address, s32 length, u8* dest_address) override;
  s32 Write(u32 dest_address, s32 length, const u8* src_address) override;
  void ClearBlock(u32 address) override;
  void ClearAll() override;
  void DoState(struct pointer_wrap* p) override;

private:
  enum
  {
    // the most a change carries: a write of more is posted as several
    CHANGE_DATA_SIZE = 0x200,
    // changes in flight; when all are, the CPU thread applies them itself
    NUM_CHANGES = 1024
  };
  // A change the flush thread has yet to copy into its own buffer: length bytes at offset,
  // taken from data, or set to 0xFF when fill.
  struct Change
  {
    mpsc_stack_node_t link;  // first: the drained chain is cast back
    u32 offset;
    u32 length;
    bool fill;
    u8 data[CHANGE_DATA_SIZE];
  };
  // CPU thread: hands a change to the flush thread.
  void PostChange(u32 offset, u32 length, const u8* data);
  // CPU thread: a free change, applying the posted ones to have one if none is.
  Change* TakeChange();
  // The flush buffer and its marks are the caller's until UnlockFlush; it waits for the other
  // thread to be done with them.
  void LockFlush();
  void UnlockFlush();
  // Applies what was posted, oldest first, marking the blocks it touched, and frees the
  // changes. Under LockFlush.
  void ApplyChanges();
  // Flush thread: writes the marked blocks, a run of them at a time, or the whole card.
  bool WriteChanges(RFILE* file, bool whole);

  bool IsAddressInBounds(u32 address, u32 length) const
  {
    const u64 end_address = static_cast<u64>(address) + static_cast<u64>(length);
    return end_address <= static_cast<u64>(m_memory_card_size);
  }

  std::string m_filename;
  // Both halves of one allocation, m_memory_card_size bytes each.
  // The card as the emulated side sees it; CPU thread only.
  u8* m_memcard_data = nullptr;
  // The flush thread's own copy, brought up to date from m_changes before each write.
  u8* m_flush_buffer = nullptr;
  mpsc_stack_t m_changes{};
  // NUM_CHANGES of them, made with the card; the free ones are pushed back to m_free_changes
  // and taken from there by the CPU thread, a whole chain at a time, to m_cpu_free_changes.
  Change* m_change_pool = nullptr;
  mpsc_stack_t m_free_changes{};
  mpsc_stack_node_t* m_cpu_free_changes = nullptr;
  retro_atomic_int_t m_flush_lock{};
  // Flush thread: one bit per block, set where m_flush_buffer differs from the file.
  enum
  {
    MAX_BLOCKS = 2048  // the largest card, 128 Mbit, in 8 KiB blocks
  };
  u32 m_flush_dirty[MAX_BLOCKS / 32] = {};
  u32 m_num_blocks = 0;
  sthread_t* m_flush_thread = nullptr;
  common_flag_t m_flush_running;
  common_flag_t m_dirty;
  u32 m_memory_card_size;
};
