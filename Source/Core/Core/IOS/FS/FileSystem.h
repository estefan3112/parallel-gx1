// Copyright 2018 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/CommonTypes.h"
#include "Core/IOS/FS/NandFs.h"
#include "Core/IOS/ReturnCodes.h"

namespace IOS::HLE
{
using ReturnCode = ios_return_code_t;

namespace FS
{
// An open file of the NAND's, closed with this
class FileHandle final
{
public:
  // takes the descriptor, when error is NAND_FS_SUCCESS
  FileHandle(nand_fs_t* fs, u32 fd, nand_fs_result_t error) : m_fs(fs), m_fd(fd), m_error(error) {}
  FileHandle(FileHandle&& other) : m_fs(other.m_fs), m_fd(other.m_fd), m_error(other.m_error)
  {
    other.m_fs = nullptr;
  }
  ~FileHandle() { Close(); }
  FileHandle(const FileHandle&) = delete;
  FileHandle& operator=(const FileHandle&) = delete;
  // closes the descriptor held, then takes other's
  FileHandle& operator=(FileHandle&& other)
  {
    if (this != &other)
    {
      Close();
      m_fs = other.m_fs;
      m_fd = other.m_fd;
      m_error = other.m_error;
      other.m_fs = nullptr;
    }
    return *this;
  }

  /// Whether the file is open; Release() and moving it away do not change this
  explicit operator bool() const { return m_error == NAND_FS_SUCCESS; }
  /// Why the file did not open, or NAND_FS_SUCCESS
  nand_fs_result_t GetError() const { return m_error; }

  /// Release the FD so that it is not automatically closed.
  u32 Release()
  {
    m_fs = nullptr;
    return m_fd;
  }

  /// Whether all count elements were read or written
  template <typename T> bool Read(T* ptr, size_t count) const
  {
    const u32 size = static_cast<u32>(sizeof(T) * count);
    u32 bytes = 0;
    return nand_fs_read(m_fs, m_fd, ptr, size, &bytes) == NAND_FS_SUCCESS && bytes == size;
  }
  template <typename T> bool Write(const T* ptr, size_t count) const
  {
    u32 bytes = 0;
    return nand_fs_write(m_fs, m_fd, ptr, static_cast<u32>(sizeof(T) * count), &bytes) ==
           NAND_FS_SUCCESS;
  }

  /// Whether the file offset moved
  bool Seek(u32 offset, u32 whence) const
  {
    u32 new_offset;
    return nand_fs_seek(m_fs, m_fd, offset, whence, &new_offset) == NAND_FS_SUCCESS;
  }
  /// The file's size, which a valid handle always has
  u32 GetSize() const
  {
    nand_fs_file_status_t status{};
    nand_fs_get_file_status(m_fs, m_fd, &status);
    return status.size;
  }

private:
  void Close()
  {
    if (m_fs && m_error == NAND_FS_SUCCESS)
      nand_fs_close(m_fs, m_fd);
  }

  nand_fs_t* m_fs;  // nullptr once released or moved from
  u32 m_fd;
  nand_fs_result_t m_error;
};

/// The handle tests false, with the reason in GetError(), when the file did not open.
inline FileHandle OpenFile(nand_fs_t* fs, const char* path, u8 mode)
{
  u32 fd = 0;
  const nand_fs_result_t result = nand_fs_open(fs, path, mode, &fd);
  return FileHandle(fs, fd, result);
}
/// Create a file if it doesn't exist and open it in read/write mode.
inline FileHandle CreateAndOpenFile(nand_fs_t* fs, u32 uid, u16 gid, const char* path,
                                    nand_fs_modes_t modes)
{
  u32 fd = 0;
  const nand_fs_result_t result = nand_fs_create_and_open(fs, uid, gid, path, modes, &fd);
  return FileHandle(fs, fd, result);
}

/// Convert a FS result code to an IOS error code.
inline ReturnCode ConvertResult(nand_fs_result_t code)
{
  return static_cast<ReturnCode>(nand_fs_ipc_result(code));
}
}  // namespace FS
}  // namespace IOS::HLE
