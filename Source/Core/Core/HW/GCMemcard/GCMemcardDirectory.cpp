// Copyright 2014 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/GCMemcard/GCMemcardDirectory.h"
#include "Core/HW/EXI/EXI.h"

#include <cinttypes>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <retro_miscellaneous.h>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <cstdio>

#include "Common/Assert.h"
#include "Common/CommonPaths.h"
#include "Common/CommonTypes.h"
#include "Common/Config/Config.h"
#include "Common/FileSearch.h"
#include "Common/FileUtil.h"
#include "Common/FrameClock.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"

#include <compat/strl.h>
#include <encodings/shiftjis.h>
#include <streams/file_stream.h>
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/StringUtil.h"
#include "Common/Thread.h"

#include "Core/Config/MainSettings.h"
#include "Core/Config/SessionSettings.h"
#include "Core/Core.h"
#include "Core/HW/EXI/EXI_DeviceIPL.h"
#include "Core/HW/GCMemcard/GCMemcard.h"
#include "Core/HW/GCMemcard/GCMemcardUtils.h"
#include "Core/HW/Sram.h"

#include "DiscIO/Enums.h"

static const char* MC_HDR = "MC_SYSTEM_AREA";

// Writes the escaped "maker-game-file.gci" name of a save to out, each part decoded from the
// card's encoding and cut at its first NUL; returns false when it had to be cut short.
static bool GenerateDefaultGCIFilename(const Memcard::DEntry& entry,
                                       bool card_encoding_is_shift_jis, char* out, size_t out_size)
{
  size_t (*const decode)(char*, size_t, const char*, size_t) =
      card_encoding_is_shift_jis ? sjis_to_utf8 : cp1252_to_utf8;
  char makercode[3 * sizeof(entry.m_makercode) + 1];
  char gamecode[3 * sizeof(entry.m_gamecode) + 1];
  char filename[3 * sizeof(entry.m_filename) + 1];
  char name[sizeof(makercode) + sizeof(gamecode) + sizeof(filename) + 8];

  // A part's decoding ends at its terminator or at a NUL it decoded, whichever is first.
  decode(makercode, sizeof(makercode), reinterpret_cast<const char*>(entry.m_makercode),
         ARRAY_SIZE(entry.m_makercode));
  decode(gamecode, sizeof(gamecode), reinterpret_cast<const char*>(entry.m_gamecode),
         ARRAY_SIZE(entry.m_gamecode));
  decode(filename, sizeof(filename), reinterpret_cast<const char*>(entry.m_filename),
         ARRAY_SIZE(entry.m_filename));
  snprintf(name, sizeof(name), "%s-%s-%s.gci", makercode, gamecode, filename);
  return common_nand_escape_file_name(name, std::strlen(name), out, out_size);
}

/* A string as a std::string was: a u32 length, then the characters */
static void DoString(pointer_wrap_t* p, char* str, size_t size)
{
  u32 length = static_cast<u32>(strlen(str));
  POINTER_WRAP_DO(p, length);
  if (length >= size)
  {
    p->mode = POINTER_WRAP_MEASURE;
    return;
  }
  pointer_wrap_do(p, str, length);
  str[length] = '\0';
}

void GCMemcardDirectory::ResetSave(u32 index)
{
  Memcard::GCIFile& save = m_saves[index];
  save.m_gci_header = Memcard::DEntry();
  save.m_num_save_blocks = 0;
  save.m_num_used_blocks = 0;
  save.m_dirty = false;
  save.m_filename[0] = '\0';
}

bool GCMemcardDirectory::LoadGCI()
{
  Memcard::GCIFile& gci = m_saves[m_num_saves];
  u32 i;

  // check if any already loaded file has the same internal name as the new file
  for (i = 0; i < m_num_saves; i++)
  {
    if (HasSameIdentity(gci.m_gci_header, m_saves[i].m_gci_header))
    {
      ERROR_LOG(EXPANSIONINTERFACE,
                "%s\nwas not loaded because it has the same internal filename as previously "
                "loaded save\n%s",
                gci.m_filename, m_saves[i].m_filename);
      return false;
    }
  }

  // check if this file has a valid block size
  // 2043 is the largest number of free blocks on a memory card
  // in reality, there are not likely any valid gci files > 251 blocks
  const u16 num_blocks = common_be16_get(gci.m_gci_header.m_block_count);
  if (num_blocks > 2043)
  {
    ERROR_LOG(EXPANSIONINTERFACE,
              "%s\nwas not loaded because it is an invalid GCI.\nNumber of blocks claimed to be %u",
              gci.m_filename, (unsigned)num_blocks);
    return false;
  }

  // reserve storage for the save file in the BAT, where its data is read to
  const u16 last_allocated_block = common_be16_get(m_bat1.m_last_allocated_block);
  const u16 free_blocks = common_be16_get(m_bat1.m_free_blocks);
  const u16 first_block = m_bat1.AssignBlocksContiguous(num_blocks);
  if (first_block == 0xFFFF)
  {
    ERROR_LOG(
        EXPANSIONINTERFACE,
        "%s\nwas not loaded because there are not enough free blocks on the virtual memory card",
        gci.m_filename);
    return false;
  }
  gci.m_gci_header.m_first_block = common_be16_make(first_block);
  SetUsedBlocks(m_num_saves);

  if (!gci.LoadSaveBlocks(m_blocks, m_loose_blocks))
  {
    ERROR_LOG(EXPANSIONINTERFACE, "Failed to load data of %s", gci.m_filename);
    // the blocks are free again
    for (i = 0; i < num_blocks; i++)
      m_bat1.m_map[first_block + i - Memcard::MC_FST_BLOCKS] = common_be16_make(0);
    m_bat1.m_last_allocated_block = common_be16_make(last_allocated_block);
    m_bat1.m_free_blocks = common_be16_make(free_blocks);
    m_bat1.FixChecksums();
    return false;
  }

  if (gci.HasCopyProtection() && first_block + num_blocks <= Memcard::GCI_MAX_BLOCKS)
  {
    Memcard::GCMemcard::PSO_MakeSaveGameValid(m_hdr, gci.m_gci_header, m_blocks + first_block,
                                              num_blocks);
    Memcard::GCMemcard::FZEROGX_MakeSaveGameValid(m_hdr, gci.m_gci_header, m_blocks + first_block,
                                                  num_blocks);
  }

  // the running game's saves are the ones it writes: what that takes is made now
  if (common_read_be32(gci.m_gci_header.m_gamecode) == m_game_id)
    MakeFlushJob(m_num_saves, gci.m_num_save_blocks);

  // actually load save file into memory card
  m_dir1.Replace(gci.m_gci_header, m_num_saves);
  m_num_saves++;

  return true;
}

GCMemcardDirectory::GCMemcardDirectory(std::string directory, exi_slot_t slot,
                                       const Memcard::HeaderData& header_data, u32 game_id)
    : MemoryCardBase(slot, common_be16_get(header_data.m_size_mb)), m_game_id(game_id),
      m_last_block(-1), m_hdr(header_data), m_bat1(common_be16_get(header_data.m_size_mb))
{
  common_event_init(&m_flush_trigger);
  common_flag_init(&m_flush_running, true);
  strlcpy(m_save_directory, directory.c_str(), sizeof(m_save_directory));
  m_blocks =
      static_cast<Memcard::GCMBlock*>(std::calloc(Memcard::GCI_MAX_BLOCKS, Memcard::BLOCK_SIZE));
  if (!m_blocks)
  {
    PanicAlert("Out of memory for the GCI folder's memory card");
    return;
  }

  // Use existing header data if available
  {
    rfile_read_first((directory + MC_HDR).c_str(), &m_hdr, Memcard::BLOCK_SIZE);
  }

  const bool current_game_only = config_get_bool(&SESSION_GCI_FOLDER_CURRENT_GAME_ONLY);
  path_list_t filenames;
  path_list_init(&filenames);
  common_file_search_one(directory.c_str(), ".gci", false, &filenames);

  // leave about 10% of free space on the card if possible
  const int total_blocks = Memcard::MbitToFreeBlocks(common_be16_get(m_hdr.m_data.m_size_mb));
  const int reserved_blocks = total_blocks / 10;

  // the files for the current game, which we should definitely load, then the files for other
  // games, which we don't care too much about
  size_t failed_loads_current_game = 0;
  for (int pass = 0; pass < (current_game_only ? 1 : 2); pass++)
  {
    for (unsigned i = 0; i < filenames.count; i++)
    {
      const char* const filename = path_list_get(&filenames, i);
      // leave some free file entries for new saves that might be created
      if (m_num_saves >= Memcard::DIRLEN || (pass == 1 && m_num_saves > 112))
        break;

      Memcard::GCIFile& gci = m_saves[m_num_saves];
      ResetSave(m_num_saves);
      strlcpy(gci.m_filename, filename, sizeof(gci.m_filename));
      if (!gci.LoadHeader())
      {
        if (pass == 0)
          ERROR_LOG(EXPANSIONINTERFACE, "Failed to load header of %s", filename);
        continue;
      }

      const bool current_game = m_game_id == common_read_be32(gci.m_gci_header.m_gamecode);
      if (current_game != (pass == 0))
        continue;

      if (pass == 0)
      {
        if (!LoadGCI())
        {
          // keep track of how many files failed to load for the current game so we can display a
          // message to the user informing them why some of their saves may not be loaded
          ++failed_loads_current_game;
        }
        continue;
      }

      // leave some free blocks for new saves that might be created
      const int free_blocks = common_be16_get(m_bat1.m_free_blocks);
      const int gci_blocks = common_be16_get(gci.m_gci_header.m_block_count);
      if (free_blocks - gci_blocks < reserved_blocks)
        continue;

      LoadGCI();
    }
  }
  path_list_free(&filenames);
  if (m_num_saves < Memcard::DIRLEN)
    ResetSave(m_num_saves);

  if (failed_loads_current_game > 0)
  {
    Core::DisplayMessage("Warning: Save file(s) of the current game failed to load.");
  }

  m_dir1.FixChecksums();
  m_dir2 = m_dir1;
  m_bat2 = m_bat1;

#if !defined(SKIP_GCMEMCARD_THREAD)
  m_flush_thread = sthread_create(
      [](void* self) { static_cast<GCMemcardDirectory*>(self)->FlushThread(); }, this);
#endif
}

void GCMemcardDirectory::FlushThread()
{
  if (!config_get_bool(&SESSION_SAVE_DATA_WRITABLE))
  {
    return;
  }

  char thread_name[32];
  snprintf(thread_name, sizeof(thread_name), "Memcard %s flushing thread",
           exi_slot_name(m_card_slot));
  common_set_current_thread_name(thread_name);

  // About a second of frontend frames.
  constexpr u64 FLUSH_QUIET_FRAMES = 60;
  while (true)
  {
    // no-op until signalled
    common_event_wait(&m_flush_trigger);
    if (!common_flag_is_set(&m_flush_running))
      return;

    // no-op as long as written to again within the quiet time
    for (;;)
    {
      const u64 quiet_from = static_cast<u64>(retro_atomic_load_acquire_64(&m_last_write_frame));
      if (!frame_clock_wait_until(quiet_from + FLUSH_QUIET_FRAMES, &m_flush_running.val))
        return;
      if (static_cast<u64>(retro_atomic_load_acquire_64(&m_last_write_frame)) == quiet_from)
        break;
    }

    WriteQueuedJobs();
  }
}

GCMemcardDirectory::~GCMemcardDirectory()
{
  common_flag_set(&m_flush_running, false);
  common_event_set(&m_flush_trigger);
  frame_clock_wake_all();

  if (m_flush_thread)
    common_join_thread(&m_flush_thread);

  FlushToFile();
  CollectFlushJobs();
  ForgetFlushJobs();
  std::free(m_blocks);
  common_event_free(&m_flush_trigger);
}

s32 GCMemcardDirectory::Read(u32 src_address, s32 length, u8* dest_address)
{
  const s32 block = src_address / Memcard::BLOCK_SIZE;
  const u32 offset = src_address % Memcard::BLOCK_SIZE;
  s32 extra = 0;  // used for read calls that are across multiple blocks

  if (offset + length > Memcard::BLOCK_SIZE)
  {
    extra = length + offset - Memcard::BLOCK_SIZE;
    length -= extra;

    // verify that we haven't calculated a length beyond BLOCK_SIZE
    DEBUG_ASSERT_MSG(EXPANSIONINTERFACE, (src_address + length) % Memcard::BLOCK_SIZE == 0,
                     "Memcard directory Read Logic Error");
  }

  if (m_last_block != block)
  {
    switch (block)
    {
    case 0:
      m_last_block = block;
      m_last_block_address = (u8*)&m_hdr;
      break;
    case 1:
      m_last_block = -1;
      m_last_block_address = (u8*)&m_dir1;
      break;
    case 2:
      m_last_block = -1;
      m_last_block_address = (u8*)&m_dir2;
      break;
    case 3:
      m_last_block = block;
      m_last_block_address = (u8*)&m_bat1;
      break;
    case 4:
      m_last_block = block;
      m_last_block_address = (u8*)&m_bat2;
      break;
    default:
      m_last_block = SaveAreaRW(block);

      if (m_last_block == -1)
      {
        memset(dest_address, 0xFF, length);
        return 0;
      }
    }
  }

  memcpy(dest_address, m_last_block_address + offset, length);
  if (extra)
    extra = Read(src_address + length, extra, dest_address + length);
  return length + extra;
}

s32 GCMemcardDirectory::Write(u32 dest_address, s32 length, const u8* src_address)
{
  if (length != 0x80)
    INFO_LOG(EXPANSIONINTERFACE, "Writing to %#x. Length: %#x", dest_address, (unsigned)length);
  const s32 block = dest_address / Memcard::BLOCK_SIZE;
  const u32 offset = dest_address % Memcard::BLOCK_SIZE;
  s32 extra = 0;  // used for write calls that are across multiple blocks

  if (offset + length > Memcard::BLOCK_SIZE)
  {
    extra = length + offset - Memcard::BLOCK_SIZE;
    length -= extra;

    // verify that we haven't calculated a length beyond BLOCK_SIZE
    DEBUG_ASSERT_MSG(EXPANSIONINTERFACE, (dest_address + length) % Memcard::BLOCK_SIZE == 0,
                     "Memcard directory Write Logic Error");
  }
  if (m_last_block != block)
  {
    switch (block)
    {
    case 0:
      m_last_block = block;
      m_last_block_address = (u8*)&m_hdr;
      break;
    case 1:
    case 2:
    {
      s32 written = 0;
      m_last_block = -1;
      m_last_block_address = nullptr;
      while (written < length)
      {
        const s32 left = length - written;
        written += DirectoryWrite(dest_address + written,
                                  left < (s32)Memcard::DENTRY_SIZE ? left : Memcard::DENTRY_SIZE,
                                  src_address + written);
      }
      break;
    }
    case 3:
      m_last_block = block;
      m_last_block_address = (u8*)&m_bat1;
      break;
    case 4:
      m_last_block = block;
      m_last_block_address = (u8*)&m_bat2;
      break;
    default:
      m_last_block = SaveAreaRW(block, true);
      if (m_last_block == -1)
      {
        ERROR_LOG(EXPANSIONINTERFACE, "Write to block %#x, past the card", (unsigned)block);
        return length + extra;
      }
    }
  }

  // a directory's entries are in place already
  if (m_last_block_address)
    memcpy(m_last_block_address + offset, src_address, length);
  if (block >= static_cast<s32>(Memcard::MC_FST_BLOCKS))
    m_changed_blocks[block >> 5] |= 1u << (block & 31);

  if (extra)
    extra = Write(dest_address + length, extra, src_address + length);
  if (offset + length == Memcard::BLOCK_SIZE)
  {
    QueueDirtySaves();
    // what is written to the block again finds its save again, and makes it dirty
    m_last_block = -1;
    retro_atomic_store_release_64(&m_last_write_frame, static_cast<int64_t>(frame_clock_now()));
    common_event_set(&m_flush_trigger);
  }
  return length + extra;
}

void GCMemcardDirectory::ClearBlock(u32 address)
{
  if (address % Memcard::BLOCK_SIZE)
  {
    PanicAlert("GCMemcardDirectory: ClearBlock called with invalid block address");
    return;
  }

  const u32 block = address / Memcard::BLOCK_SIZE;
  INFO_LOG(EXPANSIONINTERFACE, "Clearing block %u", block);
  switch (block)
  {
  case 0:
    m_last_block = block;
    m_last_block_address = (u8*)&m_hdr;
    break;
  case 1:
    m_last_block = -1;
    m_last_block_address = (u8*)&m_dir1;
    break;
  case 2:
    m_last_block = -1;
    m_last_block_address = (u8*)&m_dir2;
    break;
  case 3:
    m_last_block = block;
    m_last_block_address = (u8*)&m_bat1;
    break;
  case 4:
    m_last_block = block;
    m_last_block_address = (u8*)&m_bat2;
    break;
  default:
    m_last_block = SaveAreaRW(block, true);
    if (m_last_block == -1)
      return;
    m_changed_blocks[block >> 5] |= 1u << (block & 31);
    break;
  }
  std::memset(m_last_block_address, 0xFF, Memcard::BLOCK_SIZE);
}

inline void GCMemcardDirectory::SyncSaves()
{
  Memcard::Directory* current = &m_dir2;

  if ((s16)common_be16_get(m_dir1.m_update_counter) > (s16)common_be16_get(m_dir2.m_update_counter))
  {
    current = &m_dir1;
  }

  for (u32 i = 0; i < Memcard::DIRLEN; ++i)
  {
    if (std::memcmp(current->m_dir_entries[i].m_gamecode, Memcard::DEntry::UNINITIALIZED_GAMECODE,
                    sizeof(Memcard::DEntry::UNINITIALIZED_GAMECODE)) != 0)
    {
      INFO_LOG(EXPANSIONINTERFACE, "Syncing save %#x",
               common_read_be32(current->m_dir_entries[i].m_gamecode));
      bool added = false;
      while (i >= m_num_saves)
      {
        ResetSave(m_num_saves++);
        added = true;
      }

      if (added || memcmp((u8*)&(m_saves[i].m_gci_header), (u8*)&(current->m_dir_entries[i]),
                          Memcard::DENTRY_SIZE))
      {
        m_saves[i].m_dirty = true;
        const u32 gamecode = common_read_be32(m_saves[i].m_gci_header.m_gamecode);
        const u32 new_gamecode = common_read_be32(current->m_dir_entries[i].m_gamecode);
        const u32 old_start = common_be16_get(m_saves[i].m_gci_header.m_first_block);
        const u32 new_start = common_be16_get(current->m_dir_entries[i].m_first_block);

        if ((gamecode != 0xFFFFFFFF) && (gamecode != new_gamecode))
        {
          PanicAlert("Game overwrote with another games save. Data corruption ahead %#x, %#x",
                     common_read_be32(m_saves[i].m_gci_header.m_gamecode),
                     common_read_be32(current->m_dir_entries[i].m_gamecode));
        }
        memcpy((u8*)&(m_saves[i].m_gci_header), (u8*)&(current->m_dir_entries[i]),
               Memcard::DENTRY_SIZE);
        if (old_start != new_start)
        {
          INFO_LOG(EXPANSIONINTERFACE, "Save moved from %#x to %#x", old_start, new_start);
          m_saves[i].m_num_used_blocks = 0;
          m_saves[i].m_num_save_blocks = 0;
        }
        if (!m_saves[i].m_num_used_blocks)
        {
          SetUsedBlocks(i);
        }
      }
    }
    else if ((i < m_num_saves) && (*(u32*)&(m_saves[i].m_gci_header) != 0xFFFFFFFF))
    {
      INFO_LOG(EXPANSIONINTERFACE, "Clearing and/or deleting save %#x",
               common_read_be32(m_saves[i].m_gci_header.m_gamecode));
      std::memcpy(m_saves[i].m_gci_header.m_gamecode, Memcard::DEntry::UNINITIALIZED_GAMECODE,
                  sizeof(m_saves[i].m_gci_header.m_gamecode));
      m_saves[i].m_num_save_blocks = 0;
      m_saves[i].m_num_used_blocks = 0;
      m_saves[i].m_dirty = true;
    }
  }
}
inline s32 GCMemcardDirectory::SaveAreaRW(u32 block, bool writing)
{
  if (!m_blocks || block >= Memcard::GCI_MAX_BLOCKS)
    return -1;
  for (u16 i = 0; i < m_num_saves; ++i)
  {
    Memcard::GCIFile& save = m_saves[i];
    if (std::memcmp(save.m_gci_header.m_gamecode, Memcard::DEntry::UNINITIALIZED_GAMECODE,
                    sizeof(Memcard::DEntry::UNINITIALIZED_GAMECODE)) != 0)
    {
      if (!save.m_num_used_blocks)
      {
        SetUsedBlocks(i);
      }

      const int idx = save.UsesBlock(block);
      if (idx >= 0)
      {
        ReadySave(save, false);

        if (writing)
        {
          save.m_dirty = true;
        }

        Memcard::GCMBlock* const data = save.SaveBlock(m_blocks, idx);
        if (idx >= save.m_num_save_blocks || !data)
        {
          PanicAlert("Block index (%d) is larger than the number of available blocks (%u)", idx,
                     (unsigned)save.m_num_save_blocks);
          return -1;
        }
        m_last_block = block;
        m_last_block_address = data->m_block;
        return m_last_block;
      }
    }
  }

  // No save has it. What is written there stays for the one that gets it, as on a card.
  const u32 bit = 1u << (block & 31);
  if (!(m_loose_blocks[block >> 5] & bit))
  {
    if (!writing)
      return -1;
    m_blocks[block].Erase();
    m_loose_blocks[block >> 5] |= bit;
  }
  m_last_block = block;
  m_last_block_address = m_blocks[block].m_block;
  return m_last_block;
}

bool GCMemcardDirectory::ReadySave(Memcard::GCIFile& save, bool file_only)
{
  u32 i;
  if (save.m_num_save_blocks)
    return true;
  if (!save.LoadSaveBlocks(m_blocks, m_loose_blocks))
  {
    if (file_only)
      return false;
    save.EraseSaveBlocks(m_blocks, m_loose_blocks);
  }
  MarkSaveChanged(save);
  for (i = 0; i < save.m_num_used_blocks; i++)
  {
    const u32 block = save.m_used_blocks[i];
    if (block < Memcard::GCI_MAX_BLOCKS)
      m_loose_blocks[block >> 5] &= ~(1u << (block & 31));
  }
  return true;
}

s32 GCMemcardDirectory::DirectoryWrite(u32 dest_address, u32 length, const u8* src_address)
{
  const u32 block = dest_address / Memcard::BLOCK_SIZE;
  const u32 offset = dest_address % Memcard::BLOCK_SIZE;
  Memcard::Directory* dest = (block == 1) ? &m_dir1 : &m_dir2;
  const u16 Dnum = offset / Memcard::DENTRY_SIZE;

  if (Dnum == Memcard::DIRLEN)
  {
    // first 58 bytes should always be 0xff
    // needed to update the update ctr, checksums
    // could check for writes to the 6 important bytes but doubtful that it improves performance
    // noticeably
    memcpy((u8*)(dest) + offset, src_address, length);
    SyncSaves();
  }
  else
    memcpy((u8*)(dest) + offset, src_address, length);
  return length;
}

bool GCMemcardDirectory::SetUsedBlocks(int save_index)
{
  Memcard::BlockAlloc* current_bat;
  if ((s16)common_be16_get(m_bat2.m_update_counter) > (s16)common_be16_get(m_bat1.m_update_counter))
    current_bat = &m_bat2;
  else
    current_bat = &m_bat1;

  Memcard::GCIFile& save = m_saves[save_index];
  u16 block = common_be16_get(save.m_gci_header.m_first_block);
  save.m_num_used_blocks = 0;
  while (block != 0xFFFF)
  {
    // a chain that goes round, or into a block that is free: the map is yet to be written, or bad
    if (block == 0 || save.m_num_used_blocks == Memcard::GCI_MAX_BLOCKS)
    {
      ERROR_LOG(EXPANSIONINTERFACE, "The block map has no whole chain for save %d", save_index);
      save.m_num_used_blocks = 0;
      return false;
    }
    save.m_used_blocks[save.m_num_used_blocks++] = block;
    block = current_bat->GetNextBlock(block);
  }

  const u16 num_blocks = common_be16_get(save.m_gci_header.m_block_count);
  const u16 blocks_from_bat = save.m_num_used_blocks;
  if (blocks_from_bat != num_blocks)
  {
    PanicAlert("Warning: Number of blocks indicated by the BAT (%u) does not match that of the "
               "loaded file header (%u)",
               (unsigned)blocks_from_bat, (unsigned)num_blocks);
    return false;
  }

  return true;
}

void GCMemcardDirectory::FlushToFile()
{
  QueueDirtySaves();
  WriteQueuedJobs();
}

void GCMemcardDirectory::MarkSaveChanged(const Memcard::GCIFile& save)
{
  u32 i;
  for (i = 0; i < save.m_num_used_blocks; i++)
  {
    const u32 block = save.m_used_blocks[i];
    if (block < Memcard::GCI_MAX_BLOCKS)
      m_changed_blocks[block >> 5] |= 1u << (block & 31);
  }
}

bool GCMemcardDirectory::MakeFlushJob(u32 save_index, u32 capacity)
{
  FlushJob* const old_job = m_jobs[save_index];
  const size_t blocks_size = size_t(capacity) * Memcard::BLOCK_SIZE;
  auto* const job = static_cast<FlushJob*>(
      std::malloc(offsetof(FlushJob, tail) + blocks_size + PATH_MAX_LENGTH));
  if (!job)
    return false;
  job->filename = reinterpret_cast<char*>(job->tail + blocks_size);
  job->filename[0] = '\0';
  job->save_index = save_index;
  job->num_blocks = 0;
  job->capacity = capacity;
  job->state = JOB_IDLE;
  job->retire = false;
  job->failed = false;
  // one that is to be written yet is freed when it is back
  if (old_job && old_job->state == JOB_IDLE)
    std::free(old_job);
  m_jobs[save_index] = job;
  return true;
}

bool GCMemcardDirectory::PrepareFlushJob(u32 save_index, bool retire, mpsc_stack_node_t*** tail)
{
  const Memcard::GCIFile& save = m_saves[save_index];
  const u32 num_blocks = retire ? 0 : save.m_num_save_blocks;
  FlushJob* job = m_jobs[save_index];
  bool whole;
  u32 i;

  static_assert(sizeof(Memcard::GCMBlock) == Memcard::BLOCK_SIZE);
  static_assert(std::is_trivially_copyable_v<Memcard::DEntry>);

  // Another one where the flush thread has it, it is for another file, or it is too small
  if (!job || job->state == JOB_POSTED || job->capacity < num_blocks ||
      (job->state == JOB_HELD && (job->retire || std::strcmp(job->filename, save.m_filename))))
  {
    if (!MakeFlushJob(save_index, num_blocks))
      return false;
    job = m_jobs[save_index];
  }

  whole = job->num_blocks != num_blocks;
  job->num_blocks = num_blocks;
  job->retire = retire;
  job->failed = false;
  job->header = save.m_gci_header;
  strlcpy(job->filename, save.m_filename, PATH_MAX_LENGTH);
  for (i = 0; i < num_blocks; i++)
  {
    u8* const dest = job->tail + size_t(i) * Memcard::BLOCK_SIZE;
    const Memcard::GCMBlock* const block = save.SaveBlock(m_blocks, i);
    if (!block)
    {
      std::memset(dest, 0xFF, Memcard::BLOCK_SIZE);
      continue;
    }
    const u32 index = save.m_used_blocks[i];
    const u32 bit = 1u << (index & 31);
    if (whole || (m_changed_blocks[index >> 5] & bit))
      std::memcpy(dest, block, Memcard::BLOCK_SIZE);
    m_changed_blocks[index >> 5] &= ~bit;
  }

  if (job->state != JOB_HELD)
  {
    job->state = JOB_HELD;
    job->link.next = nullptr;
    **tail = &job->link;
    *tail = &job->link.next;
  }
  return true;
}

void GCMemcardDirectory::CollectFlushJobs()
{
  mpsc_stack_node_t* node = mpsc_stack_drain(&m_done_jobs);
  while (node)
  {
    FlushJob* const job = reinterpret_cast<FlushJob*>(node);
    node = node->next;
    if (m_jobs[job->save_index] == job)
    {
      job->state = JOB_IDLE;
      if (job->failed)
        m_saves[job->save_index].m_dirty = true;
    }
    else
      std::free(job);
  }
}

void GCMemcardDirectory::ForgetFlushJobs()
{
  u32 i;
  for (i = 0; i < Memcard::DIRLEN; i++)
  {
    if (m_jobs[i] && m_jobs[i]->state == JOB_IDLE)
      std::free(m_jobs[i]);
    m_jobs[i] = nullptr;
  }
}

void GCMemcardDirectory::QueueDirtySaves()
{
  // The jobs that are not taken yet come back, oldest first, and are posted again in that order,
  // so of two for the same file the later one still wins
  mpsc_stack_node_t* jobs = mpsc_stack_reverse(mpsc_stack_drain(&m_flush_jobs));
  mpsc_stack_node_t** tail = &jobs;
  for (; *tail; tail = &(*tail)->next)
    reinterpret_cast<FlushJob*>(*tail)->state = JOB_HELD;
  CollectFlushJobs();

  for (u32 i = 0; i < m_num_saves; i++)
  {
    Memcard::GCIFile& save = m_saves[i];
    if (save.m_dirty)
    {
      if (std::memcmp(save.m_gci_header.m_gamecode, Memcard::DEntry::UNINITIALIZED_GAMECODE,
                      sizeof(Memcard::DEntry::UNINITIALIZED_GAMECODE)) != 0)
      {
        if (!save.m_num_save_blocks)
        {
          // The save's entry is new or has changed, and its data was not read or written since. It
          // waits for that, unless its file or blocks written before the entry have it.
          if (!save.m_num_used_blocks)
            SetUsedBlocks(i);
          if (!save.m_num_used_blocks ||
              !ReadySave(save, !save.UsesAnyBlock(m_loose_blocks)))
          {
            continue;
          }
        }
        save.m_dirty = false;
        if (!save.HasFilename())
        {
          // The directory, then the generated name, both cut short to fit if they must.
          char* const default_save_name = save.m_filename;
          const size_t name_size = sizeof(save.m_filename);
          strlcpy(default_save_name, m_save_directory, name_size);
          const size_t directory_length = std::strlen(default_save_name);
          GenerateDefaultGCIFilename(save.m_gci_header, m_hdr.IsShiftJIS(),
                                     default_save_name + directory_length,
                                     name_size - directory_length);

          // Check to see if another file is using the same name
          // This seems unlikely except in the case of file corruption
          // otherwise what user would name another file this way?
          for (int j = 0; common_file_exists(default_save_name) && j < 10; ++j)
          {
            // Insert a '0' before the ".gci", as long as there is room for it.
            const size_t length = std::strlen(default_save_name);
            if (length < 4 || length + 1 >= name_size)
              break;
            std::memmove(default_save_name + length - 3, default_save_name + length - 4, 5);
            default_save_name[length - 4] = '0';
          }
          if (common_file_exists(default_save_name))
          {
            PanicAlert("Failed to find new filename.\n%s\n will be overwritten", default_save_name);
          }
        }
        if (!PrepareFlushJob(i, false, &tail))
          save.m_dirty = true;
      }
      else if (save.HasFilename())
      {
        if (!PrepareFlushJob(i, true, &tail))
          continue;
        save.m_dirty = false;
        save.m_filename[0] = '\0';
        save.m_num_save_blocks = 0;
        save.m_num_used_blocks = 0;
      }
    }

    // Unload the save data for any game that is not running
    // we could use !m_dirty, but some games have multiple gci files and may not write to them
    // simultaneously
    // this ensures that the save data for all of the current games gci files are stored in the
    // savestate
    // Its file has all of it only once its job is back: until then what is here is what is read.
    const u32 gamecode = common_read_be32(save.m_gci_header.m_gamecode);
    if (gamecode != m_game_id && gamecode != 0xFFFFFFFF && save.m_num_save_blocks &&
        !save.m_dirty && (!m_jobs[i] || m_jobs[i]->state == JOB_IDLE))
    {
      INFO_LOG(EXPANSIONINTERFACE, "Unloading savedata of %s", save.m_filename);
      save.m_num_save_blocks = 0;
    }
  }

  while (jobs)
  {
    mpsc_stack_node_t* const next = jobs->next;
    reinterpret_cast<FlushJob*>(jobs)->state = JOB_POSTED;
    mpsc_stack_push(&m_flush_jobs, jobs);
    jobs = next;
  }
}

void GCMemcardDirectory::WriteQueuedJobs()
{
  // Oldest first, so a later job for the same file wins.
  mpsc_stack_node_t* const jobs = mpsc_stack_reverse(mpsc_stack_drain(&m_flush_jobs));
  mpsc_stack_node_t* node;

  for (node = jobs; node; node = node->next)
  {
    FlushJob* const job = reinterpret_cast<FlushJob*>(node);
    const mpsc_stack_node_t* later;
    for (later = node->next; later; later = later->next)
    {
      if (!std::strcmp(reinterpret_cast<const FlushJob*>(later)->filename, job->filename))
        break;
    }
    if (later)
      continue;

    if (job->retire)
    {
      char deleted_name[sizeof(Memcard::GCIFile::m_filename) + 8];
      snprintf(deleted_name, sizeof(deleted_name), "%s.deleted", job->filename);
      if (common_file_exists(deleted_name))
        common_file_delete(deleted_name);
      common_file_rename(job->filename, deleted_name);
      continue;
    }

    // replaced whole or left as it was: a save is never half written
    RFILE* gci = filestream_open_atomic(job->filename);
    if (!gci)
    {
      ERROR_LOG(EXPANSIONINTERFACE, "Failed to open file at %s for writing", job->filename);
      job->failed = true;
      continue;
    }
    const s64 blocks_size = s64(job->num_blocks) * Memcard::BLOCK_SIZE;
    const bool ok =
        filestream_write(gci, &job->header, Memcard::DENTRY_SIZE) == Memcard::DENTRY_SIZE &&
        (!blocks_size || filestream_write(gci, job->tail, blocks_size) == blocks_size);
    if (filestream_commit_atomic(gci, job->filename, ok) != 0)
    {
      ERROR_LOG(EXPANSIONINTERFACE, "Failed to save data to %s", job->filename);
      job->failed = true;
    }
  }

  for (node = jobs; node;)
  {
    mpsc_stack_node_t* const next = node->next;
    mpsc_stack_push(&m_done_jobs, node);
    node = next;
  }
}

void GCMemcardDirectory::DoState(pointer_wrap_t* p)
{
  m_last_block = -1;
  m_last_block_address = nullptr;
  DoString(p, m_save_directory, sizeof(m_save_directory));
  POINTER_WRAP_DO(p, m_hdr);
  POINTER_WRAP_DO(p, m_dir1);
  POINTER_WRAP_DO(p, m_dir2);
  POINTER_WRAP_DO(p, m_bat1);
  POINTER_WRAP_DO(p, m_bat2);
  // as the std::vector of them was: a u32 count, then each
  u32 count = m_num_saves;
  POINTER_WRAP_DO(p, count);
  if (count > Memcard::DIRLEN || !m_blocks)
  {
    p->mode = POINTER_WRAP_MEASURE;
    return;
  }
  for (u32 i = 0; i < count; i++)
    m_saves[i].DoState(p, m_blocks);
  if (pointer_wrap_is_read(p))
  {
    m_num_saves = count;
    ForgetFlushJobs();
  }
}

void MigrateFromMemcardFile(const std::string& directory_name, exi_slot_t card_slot,
                            disc_region_t region)
{
  common_file_create_full_path(directory_name.c_str());
  char* const ini_memcard = main_memcard_path(card_slot, region, 0);
  if (common_file_exists(ini_memcard))
  {
    // The card's system blocks alone are 40 KiB, too large for the stack
    Memcard::GCMemcard* const memcard = new Memcard::GCMemcard;
    const Memcard::GCMemcardErrorCode error_code = memcard->Open(ini_memcard);
    if (!error_code.HasCriticalErrors() && memcard->IsValid())
    {
      for (u8 i = 0; i < Memcard::DIRLEN; i++)
      {
        Memcard::Savefile savefile;
        if (!memcard->ExportFile(i, &savefile))
          continue;

        std::string filepath =
            directory_name + DIR_SEP + Memcard::GenerateFilename(savefile.dir_entry) + ".gci";
        Memcard::WriteGCISavefile(filepath, savefile);
      }
    }
    delete memcard;
  }
  std::free(ini_memcard);
}
