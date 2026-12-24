// Copyright 2014 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <retro_atomic.h>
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
  // filename is on the heap, and the card's from here on
  MemoryCard(char* filename, exi_slot_t card_slot, const Memcard::HeaderData& header_data);
  ~MemoryCard() override;
  void FlushThread();
  void MakeDirty();

  s32 Read(u32 src_address, s32 length, u8* dest_address) override;
  s32 Write(u32 dest_address, s32 length, const u8* src_address) override;
  void ClearBlock(u32 address) override;
  void ClearAll() override;
  // A state was made, which remembers the card: it is to be the same one in a later session.
  void Keep();
  // Formats the card with this header data, of its size, unless it was written to or kept.
  void TakeHeader(const Memcard::HeaderData& header_data);
  void DoState(struct pointer_wrap* p) override;

private:
  // CPU thread: the blocks these bytes are in are to be written, once the bytes are in place.
  void MarkChanged(u32 offset, u32 length);
  // Flush thread: writes the marked blocks, a run of them at a time, or the whole card.
  bool WriteChanges(RFILE* file, bool whole);

  bool IsAddressInBounds(u32 address, u32 length) const
  {
    const u64 end_address = static_cast<u64>(address) + static_cast<u64>(length);
    return end_address <= static_cast<u64>(m_memory_card_size);
  }

  char* m_filename;
  // A blank card, neither written to nor kept, which makes no file
  bool m_new = false;
  // The card, which the CPU thread writes and the flush thread writes to the file from. A block
  // that changes while it is written is marked again after, so the file has it whole the next time;
  // the last time is once the CPU thread is done with the card.
  u8* m_memcard_data = nullptr;
  enum
  {
    MAX_BLOCKS = 2048  // the largest card, 128 Mbit, in 8 KiB blocks
  };
  // One bit per block: set by the CPU thread after a change, taken by the flush thread
  retro_atomic_int_t m_changed[MAX_BLOCKS / 32];
  // Flush thread: the blocks it took and has yet to write
  u32 m_flush_dirty[MAX_BLOCKS / 32] = {};
  u32 m_num_blocks = 0;
  sthread_t* m_flush_thread = nullptr;
  common_flag_t m_flush_running;
  common_flag_t m_dirty;
  u32 m_memory_card_size;
};
