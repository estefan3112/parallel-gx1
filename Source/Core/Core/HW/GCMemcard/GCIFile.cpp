// Copyright 2019 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/GCMemcard/GCIFile.h"

#include <cinttypes>
#include <cstring>

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"
#include "Common/RFile.h"

namespace Memcard
{
bool GCIFile::LoadHeader()
{
  if (!HasFilename())
    return false;

  RFILE* const save_file = rfile_open(m_filename, "rb");
  if (!save_file)
    return false;

  INFO_LOG(EXPANSIONINTERFACE, "Reading header from disk for %s", m_filename);
  const bool read = rfile_read(save_file, &m_gci_header, sizeof(m_gci_header));
  rfile_close(save_file);
  if (!read)
  {
    ERROR_LOG(EXPANSIONINTERFACE, "Failed to read header for %s", m_filename);
    return false;
  }

  return true;
}

GCMBlock* GCIFile::SaveBlock(GCMBlock* pool, u32 index) const
{
  if (index >= m_num_used_blocks || m_used_blocks[index] >= GCI_MAX_BLOCKS)
    return nullptr;
  return &pool[m_used_blocks[index]];
}

static bool BlockBit(const u32* bits, const GCMBlock* pool, const GCMBlock* block)
{
  const size_t index = block - pool;
  return (bits[index >> 5] >> (index & 31)) & 1;
}

bool GCIFile::UsesAnyBlock(const u32* bits) const
{
  u32 i;
  for (i = 0; i < m_num_used_blocks; i++)
  {
    const u32 block = m_used_blocks[i];
    if (block < GCI_MAX_BLOCKS && ((bits[block >> 5] >> (block & 31)) & 1))
      return true;
  }
  return false;
}

bool GCIFile::LoadSaveBlocks(GCMBlock* pool, const u32* keep)
{
  if (m_num_save_blocks)
    return true;
  if (!HasFilename())
    return false;

  RFILE* const save_file = rfile_open(m_filename, "rb");
  if (!save_file)
    return false;

  INFO_LOG(EXPANSIONINTERFACE, "Reading savedata from disk for %s", m_filename);
  const u16 num_blocks = common_be16_get(m_gci_header.m_block_count);

  const u32 size = num_blocks * BLOCK_SIZE;
  const u64 file_size = rfile_size(save_file);
  if (file_size != size + DENTRY_SIZE)
  {
    ERROR_LOG(EXPANSIONINTERFACE,
              "%s\nwas not loaded because it is an invalid GCI.\n File size (%#" PRIx64
              ") does not "
              "match the size recorded in the header (%#x)",
              m_filename, (u64)file_size, size + DENTRY_SIZE);
    rfile_close(save_file);
    return false;
  }

  rfile_seek(save_file, DENTRY_SIZE, RETRO_VFS_SEEK_POSITION_START);
  for (u32 i = 0; i < num_blocks; i++)
  {
    GCMBlock* const block = SaveBlock(pool, i);
    // a block past the ones it uses, or one that is kept, is passed over
    const bool ok = block && !BlockBit(keep, pool, block) ?
                            rfile_read(save_file, block, BLOCK_SIZE) :
                            rfile_seek(save_file, BLOCK_SIZE, RETRO_VFS_SEEK_POSITION_CURRENT);
    if (!ok)
    {
      ERROR_LOG(EXPANSIONINTERFACE, "Failed to read data from GCI file %s", m_filename);
      rfile_close(save_file);
      return false;
    }
  }
  rfile_close(save_file);
  m_num_save_blocks = num_blocks;
  return true;
}

void GCIFile::EraseSaveBlocks(GCMBlock* pool, const u32* keep)
{
  const u16 num_blocks = common_be16_get(m_gci_header.m_block_count);
  for (u32 i = 0; i < num_blocks; i++)
  {
    GCMBlock* const block = SaveBlock(pool, i);
    if (block && !BlockBit(keep, pool, block))
      block->Erase();
  }
  m_num_save_blocks = num_blocks;
}

bool GCIFile::HasCopyProtection() const
{
  if ((strcmp(reinterpret_cast<const char*>(m_gci_header.m_filename), "PSO_SYSTEM") == 0) ||
      (strcmp(reinterpret_cast<const char*>(m_gci_header.m_filename), "PSO3_SYSTEM") == 0) ||
      (strcmp(reinterpret_cast<const char*>(m_gci_header.m_filename), "f_zero.dat") == 0))
    return true;
  return false;
}

int GCIFile::UsesBlock(u16 block_num) const
{
  for (u16 i = 0; i < m_num_used_blocks; ++i)
  {
    if (m_used_blocks[i] == block_num)
      return i;
  }
  return -1;
}

/* As the std::string and std::vectors it had: each a u32 count, then the elements. The data
 * blocks come before the blocks they are kept at, so they are read where they lie in the state
 * and put in the pool once those are. */
void GCIFile::DoState(pointer_wrap_t* p, GCMBlock* pool)
{
  u32 count, i;
  u8* data;

  POINTER_WRAP_DO(p, m_gci_header);
  pointer_wrap_do_bool(p, &m_dirty);

  count = static_cast<u32>(strlen(m_filename));
  POINTER_WRAP_DO(p, count);
  if (count >= sizeof(m_filename))
  {
    p->mode = POINTER_WRAP_MEASURE;
    return;
  }
  pointer_wrap_do(p, m_filename, count);
  m_filename[count] = '\0';

  count = m_num_save_blocks;
  POINTER_WRAP_DO(p, count);
  if (count > GCI_MAX_BLOCKS)
  {
    p->mode = POINTER_WRAP_MEASURE;
    return;
  }
  data = pointer_wrap_skip(p, count * BLOCK_SIZE);
  if (data && p->mode == POINTER_WRAP_WRITE)
  {
    for (i = 0; i < count; i++)
    {
      const GCMBlock* const block = SaveBlock(pool, i);
      if (block)
        std::memcpy(data + i * BLOCK_SIZE, block, BLOCK_SIZE);
      else
        std::memset(data + i * BLOCK_SIZE, 0xFF, BLOCK_SIZE);
    }
  }
  const u32 num_save_blocks = count;

  count = m_num_used_blocks;
  POINTER_WRAP_DO(p, count);
  if (count > GCI_MAX_BLOCKS)
  {
    p->mode = POINTER_WRAP_MEASURE;
    return;
  }
  pointer_wrap_do(p, m_used_blocks, count * sizeof(*m_used_blocks));

  if (pointer_wrap_is_read(p))
  {
    m_num_used_blocks = static_cast<u16>(count);
    m_num_save_blocks = static_cast<u16>(num_save_blocks);
    for (i = 0; data && i < num_save_blocks; i++)
    {
      GCMBlock* const block = SaveBlock(pool, i);
      if (block)
        std::memcpy(block, data + i * BLOCK_SIZE, BLOCK_SIZE);
    }
  }
}
}  // namespace Memcard
