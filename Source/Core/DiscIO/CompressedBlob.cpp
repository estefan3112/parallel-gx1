// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "DiscIO/CompressedBlob.h"

#include <cinttypes>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <utility>

#include <encodings/deflate.h>

#ifdef _WIN32
#include <windows.h>
#include <io.h>
#endif

#include "Common/Assert.h"
#include "Common/BitUtils.h"
#include "Common/CommonTypes.h"
#include "Common/FileUtil.h"
#include "Common/Hash.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "DiscIO/Blob.h"
#include "DiscIO/Volume.h"

namespace DiscIO
{
static constexpr u64 uncompressed_flag = 1ULL << 63;

bool IsGCZBlob(dfile_t* file);

// A copy of path on the heap, freed with free(); nullptr when out of memory
static char* CopyPath(const char* path)
{
  const size_t size = std::strlen(path) + 1;
  char* const copy = static_cast<char*>(std::malloc(size));
  if (copy)
    std::memcpy(copy, path, size);
  return copy;
}

CompressedBlobReader::CompressedBlobReader(dfile_t* file, const char* filename)
    : m_file_name(CopyPath(filename))
{
  dfile_move(&m_file, file);
  m_valid = m_file_name && Initialize();
}

bool CompressedBlobReader::Initialize()
{
  m_file_size = dfile_size(&m_file);
  dfile_seek(&m_file, 0, RETRO_VFS_SEEK_POSITION_START);
  if (!dfile_read(&m_file, reinterpret_cast<u8*>(&m_header), sizeof(m_header)))
    return false;

  if (m_header.magic_cookie != GCZ_MAGIC)
    return false;

  size_t block_pointers_size = m_header.num_blocks * sizeof(u64);
  size_t hashes_size = m_header.num_blocks * sizeof(u32);

  size_t header_size = sizeof(CompressedBlobHeader) + block_pointers_size + hashes_size;

  // Basic sanity check for size before we start allocating
  if (header_size > m_file_size)
  {
    ERROR_LOG(DISCIO, "Headers' size is larger than file size");
    return false;
  }

  if ((header_size + m_header.compressed_data_size) > m_file_size)
  {
    ERROR_LOG(DISCIO, "Data size is larger than file size.");
    return false;
  }

  if (m_header.num_blocks == 0)
  {
    ERROR_LOG(DISCIO, "GCZ file has zero blocks");
    return false;
  }

  // cache block pointers and hashes
  m_block_pointers = static_cast<u64*>(std::calloc(m_header.num_blocks, sizeof(u64)));
  m_hashes = static_cast<u32*>(std::calloc(m_header.num_blocks, sizeof(u32)));
  if (!m_block_pointers || !m_hashes)
    return false;
  if (!dfile_read(&m_file, reinterpret_cast<u8*>(m_block_pointers),
                  m_header.num_blocks * sizeof(u64)))
    return false;
  if (!dfile_read(&m_file, reinterpret_cast<u8*>(m_hashes), m_header.num_blocks * sizeof(u32)))
    return false;

  m_data_offset = header_size;

  // A compressed block is never ever longer than a decompressed block, so just header.block_size
  // should be fine.
  // I still add some safety margin.
  const u32 zlib_buffer_size = m_header.block_size + 64;
  m_zlib_buffer = static_cast<u8*>(std::malloc(zlib_buffer_size));
  if (!m_zlib_buffer)
    return false;
  m_zlib_buffer_size = zlib_buffer_size;
  if (!(m_inflate = rinflate_new(15)))
    return false;

  if (!SetSectorSize(m_header.block_size))
    return false;

  return ValidateBlockPointers();
}

CompressedBlobReader* CompressedBlobReader::Create(dfile_t* file, const char* filename)
{
  if (IsGCZBlob(file))
  {
    CompressedBlobReader* reader = new CompressedBlobReader(file, filename);

    if (reader->m_valid)
      return reader;
    DestroyBlobReader(reader);
    return nullptr;
  }

  dfile_close(file);
  return nullptr;
}

CompressedBlobReader::~CompressedBlobReader()
{
  dfile_close(&m_file);
  rinflate_free(m_inflate);
  std::free(m_zlib_buffer);
  std::free(m_hashes);
  std::free(m_block_pointers);
  std::free(m_file_name);
}

BlobReader* CompressedBlobReader::CopyReader() const
{
  dfile_t copy{};
  dfile_duplicate(&copy, &m_file);
  return Create(&copy, m_file_name);
}

// IMPORTANT: Calling this function invalidates all earlier pointers gotten from this function.
u64 CompressedBlobReader::GetBlockCompressedSize(u64 block_num) const
{
  u64 start = m_block_pointers[block_num] & ~uncompressed_flag;
  if (block_num < m_header.num_blocks - 1)
    return (m_block_pointers[block_num + 1] & ~uncompressed_flag) - start;
  else if (block_num == m_header.num_blocks - 1)
    return m_header.compressed_data_size - start;
  else
    ERROR_LOG(DISCIO, "%s - illegal block number %" PRIu64, __func__, block_num);
  return 0;
}

bool CompressedBlobReader::GetBlock(u64 block_num, u8* out_ptr)
{
  if (block_num >= m_header.num_blocks)
    return false;

  bool uncompressed = false;
  u64 read_size = GetBlockCompressedSize(block_num);
  u64 offset = m_block_pointers[block_num] + m_data_offset;

  if (offset & uncompressed_flag)
  {
    if (read_size != m_header.block_size)
    {
      ERROR_LOG(DISCIO, "Uncompressed block with wrong size");
      return false;
    }
    uncompressed = true;
    offset &= ~uncompressed_flag;
  }
  else
  {
    if (read_size > m_zlib_buffer_size)
    {
      ERROR_LOG(DISCIO, "Compressed block is too large");
      return false;
    }
  }

  if (!dfile_read_at(&m_file, offset, m_zlib_buffer, read_size))
  {
    ERROR_LOG(DISCIO, "The disc image \"%s\" is truncated, some of the data is missing.",
              m_file_name);
    return false;
  }

  // First, check hash.
  const u32 block_hash = common_hash_adler32(m_zlib_buffer, read_size);
  if (block_hash != m_hashes[block_num])
  {
    ERROR_LOG(DISCIO,
              "The disc image \"%s\" is corrupt.\n"
              "Hash of block %" PRIu64 " is %08x instead of %08x.",
              m_file_name, block_num, block_hash, m_hashes[block_num]);
  }

  if (uncompressed)
  {
    std::memcpy(out_ptr, m_zlib_buffer, m_header.block_size);
  }
  else
  {
    size_t read, wrote, uncomp_size = 0;
    int status;
    if (read_size > m_header.block_size)
    {
      ERROR_LOG(DISCIO, "Compressed block size is larger than uncompressed block size");
    }
    rinflate_reset(m_inflate, 15);
    rinflate_set_in(m_inflate, m_zlib_buffer, read_size);
    rinflate_set_out(m_inflate, out_ptr, m_header.block_size);
    do
    {
      read = wrote = 0;
      status = rinflate_process(m_inflate, &read, &wrote);
      uncomp_size += wrote;
    } while (status == RDEFLATE_PROCESS_NEXT && (read || wrote));
    if (status != RDEFLATE_PROCESS_END)
    {
      ERROR_LOG(DISCIO, "Failure reading block %" PRIu64 " - out of data and not at end.",
                block_num);
    }
    if (uncomp_size != m_header.block_size)
    {
      ERROR_LOG(DISCIO, "Wrong block size");
      return false;
    }
  }
  return true;
}

bool CompressedBlobReader::ValidateBlockPointers() const
{
  size_t valid_pointers = 0;

  // Validate block pointers
  for (u32 i = 0; i < m_header.num_blocks; ++i)
  {
    u64 next;
    if (i + 1 < m_header.num_blocks)
      next = m_block_pointers[i + 1] & ~uncompressed_flag;
    else
      next = m_header.compressed_data_size;

    if (next > m_header.compressed_data_size)
      continue;

    u64 offset = m_block_pointers[i] & ~uncompressed_flag;
    if (offset > m_header.compressed_data_size)
      continue;

    bool uncompressed = m_block_pointers[i] & uncompressed_flag;
    u64 size = next - offset;

    if (uncompressed && size != m_header.block_size)
      continue;

    if (!uncompressed && size > m_zlib_buffer_size)
      continue;

    valid_pointers++;
  }

  size_t invalid_pointers = m_header.num_blocks - valid_pointers;

  if (invalid_pointers > 0)
    ERROR_LOG(DISCIO, "GCZ file has %zu invalid block pointers", invalid_pointers);

  return invalid_pointers == 0;
}

bool IsGCZBlob(dfile_t* file)
{
  CompressedBlobHeader header;
  return dfile_read_at(file, 0, reinterpret_cast<u8*>(&header), sizeof(header)) &&
         header.magic_cookie == GCZ_MAGIC;
}

}  // namespace DiscIO
