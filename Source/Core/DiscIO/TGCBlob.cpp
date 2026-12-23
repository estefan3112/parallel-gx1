// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "DiscIO/TGCBlob.h"

#include <cstdlib>
#include <cstring>
#include <memory>
#include <type_traits>
#include <utility>

#include "Common/BitUtils.h"
#include "Common/Swap.h"

namespace
{
u32 SubtractBE32(u32 minuend_be, u32 subtrahend_le)
{
  return common_swap32(common_swap32(minuend_be) - subtrahend_le);
}

void Replace(u64 offset, u64 size, u8* out_ptr, u64 replace_offset, u64 replace_size,
             const u8* replace_ptr)
{
  const u64 replace_start = offset > replace_offset ? offset : replace_offset;
  const u64 end = offset + size;
  const u64 replace_limit = replace_offset + replace_size;
  const u64 replace_end = end < replace_limit ? end : replace_limit;

  if (replace_end > replace_start)
  {
    std::memcpy(out_ptr + (replace_start - offset),
                replace_ptr + (replace_start - replace_offset), replace_end - replace_start);
  }
}

template <typename T>
void Replace(u64 offset, u64 size, u8* out_ptr, u64 replace_offset, const T& replace_value)
{
  static_assert(std::is_trivially_copyable_v<T>);

  const u8* replace_ptr = reinterpret_cast<const u8*>(&replace_value);
  Replace(offset, size, out_ptr, replace_offset, sizeof(T), replace_ptr);
}
}  // namespace

namespace DiscIO
{
TGCFileReader* TGCFileReader::Create(dfile_t* file)
{
  TGCHeader header;
  if (dfile_read_at(file, 0, reinterpret_cast<u8*>(&header), sizeof(header)) &&
      header.magic == TGC_MAGIC)
  {
    return new TGCFileReader(file);
  }

  dfile_close(file);
  return nullptr;
}

TGCFileReader::~TGCFileReader()
{
  dfile_close(&m_file);
  std::free(m_fst);
}

TGCFileReader::TGCFileReader(dfile_t* file)
{
  dfile_move(&m_file, file);
  dfile_read_at(&m_file, 0, reinterpret_cast<u8*>(&m_header), sizeof(m_header));

  m_size = dfile_size(&m_file);

  const u32 fst_offset = common_swap32(m_header.fst_real_offset);
  const u32 fst_size = common_swap32(m_header.fst_size);
  m_fst = static_cast<u8*>(std::malloc(fst_size ? fst_size : 1));
  if (m_fst && dfile_read_at(&m_file, fst_offset, m_fst, fst_size))
    m_fst_size = fst_size;

  constexpr size_t FST_ENTRY_SIZE = 12;
  if (m_fst_size < FST_ENTRY_SIZE)
    return;

  // This calculation can overflow, but this is not a problem, because in that case
  // the old_offset + file_area_shift calculation later also overflows, cancelling it out
  const u32 file_area_shift = common_swap32(m_header.file_area_real_offset) -
                              common_swap32(m_header.file_area_virtual_offset) -
                              common_swap32(m_header.tgc_header_size);

  const size_t claimed_fst_entries = common_read_be32(m_fst + 8);
  const size_t stored_fst_entries = m_fst_size / FST_ENTRY_SIZE;
  const size_t fst_entries =
      claimed_fst_entries < stored_fst_entries ? claimed_fst_entries : stored_fst_entries;
  for (size_t i = 0; i < fst_entries; ++i)
  {
    // If this is a file (as opposed to a directory)...
    if (m_fst[i * FST_ENTRY_SIZE] == 0)
    {
      // ...change its offset
      const u32 old_offset = common_read_be32(m_fst + i * FST_ENTRY_SIZE + 4);
      const u32 new_offset = common_swap32(old_offset + file_area_shift);
      Replace<u32>(0, m_fst_size, m_fst, i * FST_ENTRY_SIZE + 4, new_offset);
    }
  }
}

BlobReader* TGCFileReader::CopyReader() const
{
  dfile_t copy{};
  dfile_duplicate(&copy, &m_file);
  return Create(&copy);
}

u64 TGCFileReader::GetDataSize() const
{
  return m_size - common_swap32(m_header.tgc_header_size);
}

bool TGCFileReader::Read(u64 offset, u64 nbytes, u8* out_ptr)
{
  const u32 tgc_header_size = common_swap32(m_header.tgc_header_size);

  if (dfile_read_at(&m_file, offset + tgc_header_size, out_ptr, nbytes))
  {
    const u32 replacement_dol_offset = SubtractBE32(m_header.dol_real_offset, tgc_header_size);
    const u32 replacement_fst_offset = SubtractBE32(m_header.fst_real_offset, tgc_header_size);

    Replace<u32>(offset, nbytes, out_ptr, 0x0420, replacement_dol_offset);
    Replace<u32>(offset, nbytes, out_ptr, 0x0424, replacement_fst_offset);
    Replace(offset, nbytes, out_ptr, common_swap32(replacement_fst_offset), m_fst_size, m_fst);

    return true;
  }

  return false;
}

}  // namespace DiscIO
