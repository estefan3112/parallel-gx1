// Copyright 2010 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "DiscIO/CISOBlob.h"

#include <cstring>
#include <memory>
#include <utility>

#include "Common/CommonTypes.h"

namespace DiscIO
{
CISOFileReader::CISOFileReader(dfile_t* file)
{
  dfile_move(&m_file, file);
  m_size = dfile_size(&m_file);

  CISOHeader header;
  dfile_read_at(&m_file, 0, reinterpret_cast<u8*>(&header), sizeof(header));

  m_block_size = header.block_size;

  MapType count = 0;
  for (u32 idx = 0; idx < CISO_MAP_SIZE; ++idx)
    m_ciso_map[idx] = (1 == header.map[idx]) ? count++ : UNUSED_BLOCK_ID;
}

CISOFileReader* CISOFileReader::Create(dfile_t* file)
{
  CISOHeader header;
  if (dfile_read_at(file, 0, reinterpret_cast<u8*>(&header), sizeof(header)) &&
      header.magic == CISO_MAGIC)
  {
    return new CISOFileReader(file);
  }

  dfile_close(file);
  return nullptr;
}

CISOFileReader::~CISOFileReader()
{
  dfile_close(&m_file);
}

BlobReader* CISOFileReader::CopyReader() const
{
  dfile_t copy{};
  dfile_duplicate(&copy, &m_file);
  return Create(&copy);
}

u64 CISOFileReader::GetDataSize() const
{
  return static_cast<u64>(CISO_MAP_SIZE) * m_block_size;
}

u64 CISOFileReader::GetRawSize() const
{
  return m_size;
}

bool CISOFileReader::Read(u64 offset, u64 nbytes, u8* out_ptr)
{
  if (offset + nbytes > GetDataSize())
    return false;

  while (nbytes != 0)
  {
    u64 const block = offset / m_block_size;
    u64 const data_offset = offset % m_block_size;
    u64 const block_left = m_block_size - data_offset;
    u64 const bytes_to_read = block_left < nbytes ? block_left : nbytes;

    if (block < CISO_MAP_SIZE && UNUSED_BLOCK_ID != m_ciso_map[block])
    {
      // calculate the base address
      u64 const file_off = CISO_HEADER_SIZE + m_ciso_map[block] * (u64)m_block_size + data_offset;

      if (!dfile_read_at(&m_file, file_off, out_ptr, bytes_to_read))
        return false;
    }
    else
    {
      std::memset(out_ptr, 0, bytes_to_read);
    }

    out_ptr += bytes_to_read;
    offset += bytes_to_read;
    nbytes -= bytes_to_read;
  }

  return true;
}

}  // namespace DiscIO
