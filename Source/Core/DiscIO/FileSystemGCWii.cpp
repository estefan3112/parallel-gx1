// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <encodings/shiftjis.h>
#include "DiscIO/Filesystem.h"

#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/StringUtil.h"
#include "DiscIO/DiscUtils.h"
#include "DiscIO/VolumeDisc.h"

namespace DiscIO
{
constexpr u32 FST_ENTRY_SIZE = 4 * 3;  // An FST entry consists of three 32-bit integers

// Set everything manually.
FileInfo::FileInfo(const u8* fst, u8 offset_shift, u32 index, u32 total_file_infos)
    : m_fst(fst), m_offset_shift(offset_shift), m_index(index), m_total_file_infos(total_file_infos)
{
}

// For the root object only.
// m_fst and m_index must be correctly set before GetSize() is called!
FileInfo::FileInfo(const u8* fst, u8 offset_shift)
    : m_fst(fst), m_offset_shift(offset_shift), m_index(0), m_total_file_infos(GetSize())
{
}

// Copy data that is common to the whole file system.
FileInfo::FileInfo(const FileInfo& file_info, u32 index)
    : FileInfo(file_info.m_fst, file_info.m_offset_shift, index, file_info.m_total_file_infos)
{
}

uintptr_t FileInfo::GetAddress() const
{
  return reinterpret_cast<uintptr_t>(m_fst + FST_ENTRY_SIZE * m_index);
}

u32 FileInfo::GetNextIndex() const
{
  return IsDirectory() ? GetSize() : m_index + 1;
}

FileInfo& FileInfo::operator++()
{
  m_index = GetNextIndex();
  return *this;
}

FileInfo::const_iterator FileInfo::begin() const
{
  return const_iterator(FileInfo(*this, m_index + 1));
}

FileInfo::const_iterator FileInfo::end() const
{
  return const_iterator(FileInfo(*this, GetNextIndex()));
}

u32 FileInfo::Get(EntryProperty entry_property) const
{
  return common_read_be32(m_fst + FST_ENTRY_SIZE * m_index +
                          sizeof(u32) * static_cast<int>(entry_property));
}

u32 FileInfo::GetSize() const
{
  return Get(EntryProperty::FILE_SIZE);
}

u64 FileInfo::GetOffset() const
{
  return static_cast<u64>(Get(EntryProperty::FILE_OFFSET)) << m_offset_shift;
}

bool FileInfo::IsDirectory() const
{
  return (Get(EntryProperty::NAME_OFFSET) & 0xFF000000) != 0;
}

u64 FileInfo::GetNameOffset() const
{
  return static_cast<u64>(FST_ENTRY_SIZE) * m_total_file_infos +
         (Get(EntryProperty::NAME_OFFSET) & 0xFFFFFF);
}

std::string FileInfo::GetName() const
{
  // TODO: Should we really always use SHIFT-JIS?
  // Some names in Pikmin (NTSC-U) don't make sense without it, but is it correct?
  const char* const name = reinterpret_cast<const char*>(m_fst + GetNameOffset());
  const size_t length = strlen(name);
  // three bytes of UTF-8 a byte at most
  std::string result(length * 3, '\0');
  result.resize(sjis_to_utf8(result.data(), result.size() + 1, name, length));
  return result;
}

bool FileInfo::NameCaseInsensitiveEquals(std::string_view other) const
{
  // For speed, this function avoids allocating new strings, except when we are comparing
  // non-ASCII characters with non-ASCII characters, which is a rare case.

  const char* this_ptr = reinterpret_cast<const char*>(m_fst + GetNameOffset());
  const char* other_ptr = other.data();

  for (size_t i = 0; i < other.size(); ++i, ++this_ptr, ++other_ptr)
  {
    if (*this_ptr == '\0')
    {
      // A null byte in this is always a terminator and a null byte in other is never a terminator,
      // so if we reach this case, this is shorter than other
      return false;
    }
    else if (static_cast<unsigned char>(*this_ptr) >= 0x80 &&
             static_cast<unsigned char>(*other_ptr) >= 0x80)
    {
      // other is in UTF-8 and this is in Shift-JIS, so we convert so that we can compare correctly
      // three bytes of UTF-8 a byte at most: on the stack, unless the name is very long
      const size_t this_length = strlen(this_ptr);
      const size_t other_length = other.size() - i;
      char stack_utf8[256 * 3 + 1];
      char* this_utf8 = stack_utf8;
      if (this_length > 256)
      {
        this_utf8 = static_cast<char*>(malloc(this_length * 3 + 1));
        if (!this_utf8)
          return false;
      }
      bool equal =
          sjis_to_utf8(this_utf8, this_length * 3 + 1, this_ptr, this_length) == other_length;
      for (size_t j = 0; equal && j < other_length; j++)
        equal = common_char_to_lower(this_utf8[j]) == common_char_to_lower(other[i + j]);
      if (this_utf8 != stack_utf8)
        free(this_utf8);
      return equal;
    }
    else if (common_char_to_lower(*this_ptr) != common_char_to_lower(*other_ptr))
    {
      return false;
    }
  }

  return *this_ptr == '\0';  // If we're not at a null byte, this is longer than other
}

std::string FileInfo::GetPath() const
{
  // The root entry doesn't have a name
  if (m_index == 0)
    return "";

  if (IsDirectory())
  {
    u32 parent_directory_index = Get(EntryProperty::FILE_OFFSET);
    return FileInfo(*this, parent_directory_index).GetPath() + GetName() + "/";
  }
  else
  {
    // The parent directory can be found by searching backwards
    // for a directory that contains this file. The search cannot fail,
    // because the root directory at index 0 contains all files.
    FileInfo potential_parent(*this, m_index - 1);
    while (!(potential_parent.IsDirectory() &&
             potential_parent.Get(EntryProperty::FILE_SIZE) > m_index))
    {
      potential_parent = FileInfo(*this, potential_parent.m_index - 1);
    }
    return potential_parent.GetPath() + GetName();
  }
}

bool FileInfo::IsValid(u64 fst_size, const FileInfo& parent_directory) const
{
  if (GetNameOffset() >= fst_size)
  {
    ERROR_LOG(DISCIO, "Impossibly large name offset in file system");
    return false;
  }

  if (IsDirectory())
  {
    if (Get(EntryProperty::FILE_OFFSET) != parent_directory.m_index)
    {
      ERROR_LOG(DISCIO, "Incorrect parent offset in file system");
      return false;
    }

    const u32 size = Get(EntryProperty::FILE_SIZE);

    if (size <= m_index)
    {
      ERROR_LOG(DISCIO, "Impossibly small directory size in file system");
      return false;
    }

    if (size > parent_directory.Get(EntryProperty::FILE_SIZE))
    {
      ERROR_LOG(DISCIO, "Impossibly large directory size in file system");
      return false;
    }

    for (const FileInfo& child : *this)
    {
      if (!child.IsValid(fst_size, *this))
        return false;
    }
  }

  return true;
}

FileSystem::FileSystem(const VolumeDisc* volume, const Partition& partition)
    : m_valid(false), m_file_system_table(nullptr), m_root(nullptr, 0, 0, 0), m_file_ends(nullptr),
      m_file_end_count(0)
{
  u8 offset_shift;
  // Check if this is a GameCube or Wii disc
  u32 magic;
  if (volume->ReadSwapped<u32>(0x18, partition, &magic) && magic == WII_DISC_MAGIC)
    offset_shift = 2;  // Wii file system
  else if (volume->ReadSwapped<u32>(0x1c, partition, &magic) && magic == GAMECUBE_DISC_MAGIC)
    offset_shift = 0;  // GameCube file system
  else
    return;  // Invalid partition (maybe someone removed its data but not its partition table entry)

  u64 fst_offset, fst_size;
  if (!GetFSTOffset(*volume, partition, &fst_offset) || !GetFSTSize(*volume, partition, &fst_size))
    return;
  if (fst_size < FST_ENTRY_SIZE)
  {
    ERROR_LOG(DISCIO, "File system is too small");
    return;
  }

  // 128 MiB is more than the total amount of RAM in a Wii.
  // No file system should use anywhere near that much.
  static constexpr u32 ARBITRARY_FILE_SYSTEM_SIZE_LIMIT = 128 * 1024 * 1024;
  if (fst_size > ARBITRARY_FILE_SYSTEM_SIZE_LIMIT)
  {
    // Without this check, Dolphin can crash by trying to allocate too much
    // memory when loading a disc image with an incorrect FST size.

    ERROR_LOG(DISCIO, "File system is abnormally large! Aborting loading");
    return;
  }

  // Read the whole FST
  m_file_system_table = static_cast<u8*>(std::malloc(fst_size));
  if (!m_file_system_table || !volume->Read(fst_offset, fst_size, m_file_system_table, partition))
  {
    ERROR_LOG(DISCIO, "Couldn't read file system table");
    return;
  }

  // Create the root object
  m_root = FileInfo(m_file_system_table, offset_shift);
  if (!m_root.IsDirectory())
  {
    ERROR_LOG(DISCIO, "File system root is not a directory");
    return;
  }

  if (FST_ENTRY_SIZE * m_root.GetSize() > fst_size)
  {
    ERROR_LOG(DISCIO, "File system has too many entries for its size");
    return;
  }

  // If the FST's final byte isn't 0, FileInfo::GetName() can read past the end
  if (m_file_system_table[fst_size - 1] != 0)
  {
    ERROR_LOG(DISCIO, "File system does not end with a null byte");
    return;
  }

  m_valid = m_root.IsValid(fst_size, m_root);
}

const FileInfo& FileSystem::GetRoot() const
{
  return m_root;
}

bool FileSystem::FindFileInfo(std::string_view path, FileInfo* file_info) const
{
  if (!IsValid())
    return false;

  return FindFileInfo(path, m_root, file_info);
}

bool FileSystem::FindFileInfo(std::string_view path, const FileInfo& directory,
                              FileInfo* file_info) const
{
  // Given a path like "directory1/directory2/fileA.bin", this function will
  // find directory1 and then call itself to search for "directory2/fileA.bin".

  const size_t name_start = path.find_first_not_of('/');
  if (name_start == std::string::npos)
  {
    *file_info = directory;  // We're done
    return true;
  }

  const size_t name_end = path.find('/', name_start);
  const std::string_view name = path.substr(name_start, name_end - name_start);
  const std::string_view rest_of_path =
      (name_end != std::string::npos) ? path.substr(name_end + 1) : "";

  for (const FileInfo& child : directory)
  {
    // We need case insensitive comparison since some games have OPENING.BNR instead of opening.bnr
    if (child.NameCaseInsensitiveEquals(name))
    {
      // A match is found. The rest of the path is passed on to finish the search.
      // If the search wasn't successful, the loop continues, just in case there's a second
      // file info that matches searching_for (which probably won't happen in practice)
      if (FindFileInfo(rest_of_path, child, file_info))
        return true;
    }
  }

  return false;
}

FileSystem::~FileSystem()
{
  std::free(m_file_ends);
  std::free(m_file_system_table);
}

int FileSystem::CompareFileEnds(const void* a, const void* b)
{
  const FileEnd* const end_a = static_cast<const FileEnd*>(a);
  const FileEnd* const end_b = static_cast<const FileEnd*>(b);
  if (end_a->end != end_b->end)
    return end_a->end < end_b->end ? -1 : 1;
  return end_a->index < end_b->index ? -1 : end_a->index > end_b->index ? 1 : 0;
}

bool FileSystem::FindFileInfo(u64 disc_offset, FileInfo* file_info) const
{
  if (!IsValid())
    return false;

  // Build the table on the first search
  if (!m_file_ends)
  {
    const u32 fst_entries = m_root.GetSize();
    FileEnd* const ends =
        static_cast<FileEnd*>(std::malloc((fst_entries ? fst_entries : 1) * sizeof(FileEnd)));
    if (!ends)
      return false;
    u32 count = 0;
    for (u32 i = 0; i < fst_entries; i++)
    {
      const FileInfo entry(m_root, i);
      if (!entry.IsDirectory())
      {
        const u32 size = entry.GetSize();
        if (size != 0)
        {
          ends[count].end = entry.GetOffset() + size;
          ends[count].index = i;
          count++;
        }
      }
    }
    std::qsort(ends, count, sizeof(FileEnd), CompareFileEnds);

    // Keep the first file of each end offset
    u32 kept = 0;
    for (u32 i = 0; i < count; i++)
    {
      if (kept == 0 || ends[kept - 1].end != ends[i].end)
        ends[kept++] = ends[i];
    }
    m_file_ends = ends;
    m_file_end_count = kept;
  }

  // Get the first file that ends after disc_offset
  u32 low = 0;
  u32 high = m_file_end_count;
  while (low < high)
  {
    const u32 mid = low + (high - low) / 2;
    if (m_file_ends[mid].end <= disc_offset)
      low = mid + 1;
    else
      high = mid;
  }
  if (low == m_file_end_count)
    return false;
  const FileInfo result(m_root, m_file_ends[low].index);

  // If the file's start isn't after disc_offset, success
  if (result.GetOffset() > disc_offset)
    return false;
  *file_info = result;
  return true;
}

}  // namespace DiscIO
