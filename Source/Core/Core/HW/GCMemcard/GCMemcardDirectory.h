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
void MigrateFromMemcardFile(const std::string& directory_name, exi_slot_t card_slot,
                            disc_region_t region);

class GCMemcardDirectory : public MemoryCardBase
{
public:
  GCMemcardDirectory(std::string directory, exi_slot_t slot, const Memcard::HeaderData& header_data,
                     u32 game_id);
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
  // The blocks the save uses, from the card's map; false, and none, where that has no whole chain
  bool SetUsedBlocks(int save_index);
  // The save's data is in its blocks: what the game wrote there before the save had them, and the
  // rest from its file. Without one the rest is erased, or for a file_only it is false.
  bool ReadySave(Memcard::GCIFile& save, bool file_only);

  // A file to write or retire. The CPU thread keeps one for each save it wrote, brought up to
  // date with the blocks that changed for as long as the flush thread has not taken it, and the
  // flush thread gives it back once the file is written: the two never touch the same data.
  // One malloc'd block: the job, then room for capacity save blocks, then the file name.
  enum
  {
    JOB_IDLE,    // the CPU thread's, its file written
    JOB_HELD,    // the CPU thread's, to be posted
    JOB_POSTED,  // the flush thread's to take
  };
  struct FlushJob
  {
    mpsc_stack_node_t link;  // first: the drained chain is cast back
    char* filename;          // in the tail, PATH_MAX_LENGTH octets
    u32 save_index;
    u32 num_blocks;
    u32 capacity;
    u32 state;    // CPU thread only
    bool retire;  // rename to .deleted instead of writing
    bool failed;  // the flush thread could not write it
    Memcard::DEntry header;
    u8 tail[1];
  };
  // CPU thread, all of these:
  // The save's job, with room for this many blocks, in place of the one it had; false without
  // memory for it.
  bool MakeFlushJob(u32 save_index, u32 capacity);
  // The save's job as it is to be posted: a held one is brought up to date where it is, any other
  // is added to the list, which ends at *tail.
  bool PrepareFlushJob(u32 save_index, bool retire, mpsc_stack_node_t*** tail);
  // Takes back the jobs the flush thread is done with; a save it could not write is dirty again.
  void CollectFlushJobs();
  // The saves are others now: their jobs are not brought up to date any more.
  void ForgetFlushJobs();
  // The blocks the save uses have changed.
  void MarkSaveChanged(const Memcard::GCIFile& save);
  // Turns the dirty saves into jobs for the flush thread.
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
  // Written ones, on their way back
  mpsc_stack_t m_done_jobs{};
  // Each save's latest job, or nullptr; an older one is freed once it is back.
  FlushJob* m_jobs[Memcard::DIRLEN] = {};
  // One bit per card block: written to while no save has it
  u32 m_loose_blocks[Memcard::GCI_MAX_BLOCKS / 32] = {};
  // One bit per card block: changed since the job of the save it is in had it
  u32 m_changed_blocks[Memcard::GCI_MAX_BLOCKS / 32] = {};
  common_flag_t m_flush_running;
  // The frontend frame of the last block written; the flush waits for a quiet second after it.
  retro_atomic_64_t m_last_write_frame{};
  sthread_t* m_flush_thread = nullptr;
};
