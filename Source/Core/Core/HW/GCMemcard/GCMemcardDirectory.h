// Copyright 2014 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>

#include <rthreads/rthreads.h>

#include <queues/mpsc_stack.h>

#include "Common/Event.h"
#include "Common/Flag.h"
#include "Core/HW/GCMemcard/GCIFile.h"
#include "Core/HW/GCMemcard/GCMemcard.h"
#include "Core/HW/GCMemcard/GCMemcardBase.h"
#include "DiscIO/Enums.h"

// Uncomment this to write the system data of the memorycard from directory to disc
// #define _WRITE_MC_HEADER 1
void MigrateFromMemcardFile(const std::string& directory_name, ExpansionInterface::Slot card_slot,
                            DiscIO::Region region);

class GCMemcardDirectory : public MemoryCardBase
{
public:
  GCMemcardDirectory(std::string directory, ExpansionInterface::Slot slot,
                     const Memcard::HeaderData& header_data, u32 game_id);
  ~GCMemcardDirectory() override;

  GCMemcardDirectory(const GCMemcardDirectory&) = delete;
  GCMemcardDirectory& operator=(const GCMemcardDirectory&) = delete;
  GCMemcardDirectory(GCMemcardDirectory&&) = delete;
  GCMemcardDirectory& operator=(GCMemcardDirectory&&) = delete;

  // Writes everything still pending to disk now, on the calling thread.
  void FlushToFile();
  void FlushThread();
  s32 Read(u32 src_address, s32 length, u8* dest_address) override;
  s32 Write(u32 dest_address, s32 length, const u8* src_address) override;
  void ClearBlock(u32 address) override;
  void ClearAll() override {}
  void DoState(struct pointer_wrap* p) override;

private:
  // Loads the save read into the next free entry: true, it is the card's now.
  bool LoadGCI();
  // The save at the index, emptied.
  void ResetSave(u32 index);
  inline s32 SaveAreaRW(u32 block, bool writing = false);
  // s32 DirectoryRead(u32 offset, u32 length, u8* dest_address);
  s32 DirectoryWrite(u32 dest_address, u32 length, const u8* src_address);
  inline void SyncSaves();
  bool SetUsedBlocks(int save_index);

  // A file to write or retire, made by the CPU thread from its saves and written by the
  // flush thread, so the two never touch the same data.
  // One malloc'd block: the job, then its save blocks, then its file name.
  struct FlushJob
  {
    mpsc_stack_node_t link;  // first: the drained chain is cast back
    const char* filename;    // in the tail
    u32 num_blocks;
    bool retire;  // rename to .deleted instead of writing
    Memcard::DEntry header;
    u8 tail[1];  // num_blocks * BLOCK_SIZE octets, then the name
  };
  // CPU thread: hands a job for the save to the flush thread.
  void PostFlushJob(const Memcard::GCIFile& save, bool retire);
  // CPU thread: turns the dirty saves into jobs for the flush thread.
  void QueueDirtySaves();
  // Flush thread (or the destructor): writes the queued jobs, the newest per file.
  void WriteQueuedJobs();

  u32 m_game_id;
  s32 m_last_block;
  u8* m_last_block_address;

  Memcard::Header m_hdr;
  Memcard::Directory m_dir1;
  Memcard::Directory m_dir2;
  Memcard::BlockAlloc m_bat1;
  Memcard::BlockAlloc m_bat2;
  Memcard::GCIFile m_saves[Memcard::DIRLEN];
  u32 m_num_saves = 0;
  // The saves' data, at the card blocks they use (Memcard::GCIFile).
  Memcard::GCMBlock* m_blocks = nullptr;

  char m_save_directory[PATH_MAX_LENGTH] = {};
  common_event_t m_flush_trigger;
  mpsc_stack_t m_flush_jobs{};
  common_flag_t m_flush_running;
  // The frontend frame of the last block written; the flush waits for a quiet second after it.
  retro_atomic_64_t m_last_write_frame{};
  sthread_t* m_flush_thread = nullptr;
};
