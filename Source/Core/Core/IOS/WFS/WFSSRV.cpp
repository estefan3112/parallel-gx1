// Copyright 2016 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/WFS/WFSSRV.h"
#include "Common/StringUtil.h"

#include <cstring>
#include <cinttypes>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include <cstdio>

#include "Common/CommonTypes.h"
#include "Common/FileUtil.h"
#include "Common/Logging/Log.h"
#include "Common/NandPaths.h"
#include "Common/RFile.h"
#include "Core/HW/Memmap.h"
#include "Core/System.h"

namespace IOS::HLE
{
namespace WFS
{
std::string NativePath(const std::string& wfs_path)
{
  // each character escapes to six at most
  std::string escaped(wfs_path.size() * 6 + 1, '\0');
  if (!common_nand_escape_path(wfs_path.c_str(), escaped.data(), escaped.size()))
    escaped[0] = '\0';
  escaped.resize(std::strlen(escaped.c_str()));
  return std::string(common_file_user_path(D_WFSROOT_IDX)) + escaped;
}

std::string GuestString(const memory_manager_t* mem, u32 em_address, size_t size)
{
  std::string result;

  if (size == 0)  // Null terminated string.
  {
    while (true)
    {
      const u8 value = mem_read_u8(mem, em_address);
      if (value == 0)
        break;

      result.push_back(value);
      ++em_address;
    }
    return result;
  }
  else  // Fixed size string, potentially null terminated or null padded.
  {
    result.resize(size);
    mem_copy_from_emu(mem, result.data(), em_address, size);
    size_t length = strnlen(result.data(), size);
    result.resize(length);
    return result;
  }
}
}  // namespace WFS

WFSSRVDevice::WFSSRVDevice(ios_kernel_t* ios, const char* device_name) : Device(ios, device_name)
{
  m_device_name = "msc01";
}

WFSSRVDevice::~WFSSRVDevice()
{
  u16 i;
  for (i = 0; i < MAX_FDS; i++)
    rfile_close(m_fds[i].file);
  std::free(m_hanging);
}

IPCReply WFSSRVDevice::IOCtl(const IOCtlRequest& request)
{
  int return_error_code = IPC_SUCCESS;

  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  switch (request.request)
  {
  case IOCTL_WFS_INIT:
    // TODO(wfs): Implement.
    INFO_LOG(IOS_WFS, "IOCTL_WFS_INIT");
    break;

  case IOCTL_WFS_UNKNOWN_8:
    // TODO(wfs): Figure out what this actually does.
    INFO_LOG(IOS_WFS, "IOCTL_WFS_UNKNOWN_8");
    mem_write_u8(&memory, 7, request.buffer_out);
    mem_copy_to_emu(&memory, request.buffer_out + 1, "msc01\x00\x00\x00", 8);
    break;

  case IOCTL_WFS_SHUTDOWN:
    INFO_LOG(IOS_WFS, "IOCTL_WFS_SHUTDOWN");

    // Close all hanging attach/detach ioctls with an appropriate error code.
    for (size_t i = 0; i < m_hanging_count; i++)
    {
      const IOCtlRequest hanging_request = ios_ioctl_request_at(kernel->memory, m_hanging[i]);
      mem_write_u32(&memory, 0x80000000, hanging_request.buffer_out);
      mem_write_u32(&memory, 0, hanging_request.buffer_out + 4);
      mem_write_u32(&memory, 0, hanging_request.buffer_out + 8);
      ios_kernel_reply(kernel, &hanging_request.base, 0);
    }
    break;

  case IOCTL_WFS_DEVICE_INFO:
    INFO_LOG(IOS_WFS, "IOCTL_WFS_DEVICE_INFO");
    mem_write_u64(&memory, 16ull << 30, request.buffer_out);  // 16GB storage.
    mem_write_u8(&memory, 4, request.buffer_out + 8);
    break;

  case IOCTL_WFS_GET_DEVICE_NAME:
  {
    INFO_LOG(IOS_WFS, "IOCTL_WFS_GET_DEVICE_NAME");
    mem_write_u8(&memory, static_cast<u8>(m_device_name.size()), request.buffer_out);
    mem_copy_to_emu(&memory, request.buffer_out + 1, m_device_name.data(), m_device_name.size());
    break;
  }

  case IOCTL_WFS_ATTACH_DETACH_2:
    // TODO(wfs): Implement.
    INFO_LOG(IOS_WFS, "IOCTL_WFS_ATTACH_DETACH_2(%u)", request.request);
    mem_write_u32(&memory, 1, request.buffer_out);
    mem_write_u32(&memory, 0, request.buffer_out + 4);  // device id?
    mem_write_u32(&memory, 0, request.buffer_out + 8);
    break;

  case IOCTL_WFS_ATTACH_DETACH:
    INFO_LOG(IOS_WFS, "IOCTL_WFS_ATTACH_DETACH(%u)", request.request);

    // Leave hanging, but we need to acknowledge the request at shutdown time.
    if (m_hanging_count == m_hanging_capacity)
    {
      const size_t capacity = m_hanging_capacity ? m_hanging_capacity * 2 : 8;
      u32* const grown = static_cast<u32*>(std::realloc(m_hanging, capacity * sizeof(u32)));
      if (!grown)
        break;
      m_hanging = grown;
      m_hanging_capacity = capacity;
    }
    m_hanging[m_hanging_count++] = request.base.address;
    return IPCReply::None();

  case IOCTL_WFS_FLUSH:
    // Nothing to do.
    INFO_LOG(IOS_WFS, "IOCTL_WFS_FLUSH: doing nothing");
    break;

  case IOCTL_WFS_MKDIR:
  {
    const std::string path = NormalizePath(WFS::GuestString(
        &memory, request.buffer_in + 34, mem_read_u16(&memory, request.buffer_in + 32)));
    const std::string native_path = WFS::NativePath(path);

    if (common_file_exists(native_path.c_str()))
    {
      INFO_LOG(IOS_WFS, "IOCTL_WFS_MKDIR(%s): already exists", path.c_str());
      return_error_code = WFS_EEXIST;
    }
    else if (!common_file_create_dir(native_path.c_str()))
    {
      INFO_LOG(IOS_WFS, "IOCTL_WFS_MKDIR(%s): no such file or directory", path.c_str());
      return_error_code = WFS_ENOENT;
    }
    else
    {
      INFO_LOG(IOS_WFS, "IOCTL_WFS_MKDIR(%s): directory created", path.c_str());
    }
    break;
  }

  // TODO(wfs): Globbing is not really implemented, we just fake the one case
  // (listing /vol/*) which is required to get the installer to work.
  case IOCTL_WFS_GLOB_START:
    INFO_LOG(IOS_WFS, "IOCTL_WFS_GLOB_START(%u)", request.request);
    mem_memset(&memory, request.buffer_out, 0, request.buffer_out_size);
    mem_copy_to_emu(&memory, request.buffer_out + 0x14, m_device_name.data(), m_device_name.size());
    break;

  case IOCTL_WFS_GLOB_NEXT:
    INFO_LOG(IOS_WFS, "IOCTL_WFS_GLOB_NEXT(%u)", request.request);
    return_error_code = WFS_ENOENT;
    break;

  case IOCTL_WFS_GLOB_END:
    INFO_LOG(IOS_WFS, "IOCTL_WFS_GLOB_END(%u)", request.request);
    mem_memset(&memory, request.buffer_out, 0, request.buffer_out_size);
    break;

  case IOCTL_WFS_SET_HOMEDIR:
    m_home_directory =
        WFS::GuestString(&memory, request.buffer_in + 2, mem_read_u16(&memory, request.buffer_in));
    INFO_LOG(IOS_WFS, "IOCTL_WFS_SET_HOMEDIR: %s", m_home_directory.c_str());
    break;

  case IOCTL_WFS_CHDIR:
    m_current_directory =
        WFS::GuestString(&memory, request.buffer_in + 2, mem_read_u16(&memory, request.buffer_in));
    INFO_LOG(IOS_WFS, "IOCTL_WFS_CHDIR: %s", m_current_directory.c_str());
    break;

  case IOCTL_WFS_GET_HOMEDIR:
    INFO_LOG(IOS_WFS, "IOCTL_WFS_GET_HOMEDIR: %s", m_home_directory.c_str());
    mem_write_u16(&memory, static_cast<u16>(m_home_directory.size()), request.buffer_out);
    mem_copy_to_emu(&memory, request.buffer_out + 2, m_home_directory.data(),
                    m_home_directory.size());
    break;

  case IOCTL_WFS_GET_ATTRIBUTES:
  {
    const std::string path = NormalizePath(
        WFS::GuestString(&memory, request.buffer_in + 2, mem_read_u16(&memory, request.buffer_in)));
    const std::string native_path = WFS::NativePath(path);

    mem_memset(&memory, request.buffer_out, 0, request.buffer_out_size);
    if (!common_file_exists(native_path.c_str()))
    {
      INFO_LOG(IOS_WFS, "IOCTL_WFS_GET_ATTRIBUTES(%s): no such file or directory", path.c_str());
      return_error_code = WFS_ENOENT;
    }
    else if (common_file_is_directory(native_path.c_str()))
    {
      INFO_LOG(IOS_WFS, "IOCTL_WFS_GET_ATTRIBUTES(%s): directory", path.c_str());
      mem_write_u32(&memory, 0x80000000, request.buffer_out + 4);
    }
    else
    {
      const auto size = static_cast<u32>(common_file_size(native_path.c_str()));
      INFO_LOG(IOS_WFS, "IOCTL_WFS_GET_ATTRIBUTES(%s): file with size %u", path.c_str(), size);
      mem_write_u32(&memory, size, request.buffer_out);
    }
    break;
  }

  case IOCTL_WFS_RENAME:
  case IOCTL_WFS_RENAME_2:
  {
    const std::string source_path =
        WFS::GuestString(&memory, request.buffer_in + 2, mem_read_u16(&memory, request.buffer_in));
    const std::string dest_path = WFS::GuestString(&memory, request.buffer_in + 512 + 2,
                                                 mem_read_u16(&memory, request.buffer_in + 512));
    return_error_code = Rename(source_path, dest_path);
    break;
  }

  case IOCTL_WFS_CREATE_OPEN:
  case IOCTL_WFS_OPEN:
  {
    const char* ioctl_name =
        request.request == IOCTL_WFS_OPEN ? "IOCTL_WFS_OPEN" : "IOCTL_WFS_CREATE_OPEN";
    const u32 mode =
        request.request == IOCTL_WFS_OPEN ? mem_read_u32(&memory, request.buffer_in) : 2;
    const u16 path_len = mem_read_u16(&memory, request.buffer_in + 0x20);
    std::string path = WFS::GuestString(&memory, request.buffer_in + 0x22, path_len);

    path = NormalizePath(path);

    const u16 fd = GetNewFileDescriptor();
    if (fd == MAX_FDS)
    {
      ERROR_LOG(IOS_WFS, "%s(%s, %u): no free file descriptor", ioctl_name, path.c_str(), mode);
      return_error_code = WFS_EBADFD;
      break;
    }
    FileDescriptor* fd_obj = &m_fds[fd];
    fd_obj->in_use = true;
    fd_obj->path = path;
    fd_obj->mode = mode;
    fd_obj->position = 0;

    if (!fd_obj->Open())
    {
      ERROR_LOG(IOS_WFS, "%s(%s, %u): error opening file", ioctl_name, path.c_str(), mode);
      ReleaseFileDescriptor(fd);
      return_error_code = WFS_ENOENT;
      break;
    }

    INFO_LOG(IOS_WFS, "%s(%s, %u) -> %u", ioctl_name, path.c_str(), mode, (unsigned)fd);
    if (request.request == IOCTL_WFS_OPEN)
    {
      mem_write_u16(&memory, fd, request.buffer_out + 0x14);
    }
    else
    {
      mem_write_u16(&memory, fd, request.buffer_out);
    }
    break;
  }

  case IOCTL_WFS_GET_SIZE:
  {
    const u16 fd = mem_read_u16(&memory, request.buffer_in);
    FileDescriptor* fd_obj = FindFileDescriptor(fd);
    if (fd_obj == nullptr)
    {
      ERROR_LOG(IOS_WFS, "IOCTL_WFS_GET_SIZE: invalid file descriptor %u", (unsigned)fd);
      return_error_code = WFS_EBADFD;
      break;
    }

    const u64 size = rfile_size(fd_obj->file);
    const u32 truncated_size = static_cast<u32>(size);
    INFO_LOG(IOS_WFS, "IOCTL_WFS_GET_SIZE(%u) -> %u", (unsigned)fd, truncated_size);
    if (size != truncated_size)
    {
      ERROR_LOG(IOS_WFS, "IOCTL_WFS_GET_SIZE: file %u too large (%" PRIu64 ")", (unsigned)fd,
                (u64)size);
    }
    mem_write_u32(&memory, truncated_size, request.buffer_out);
    break;
  }

  case IOCTL_WFS_CLOSE:
  {
    const u16 fd = mem_read_u16(&memory, request.buffer_in + 0x4);
    INFO_LOG(IOS_WFS, "IOCTL_WFS_CLOSE(%u)", (unsigned)fd);
    ReleaseFileDescriptor(fd);
    break;
  }

  case IOCTL_WFS_CLOSE_2:
  {
    // TODO(wfs): Figure out the exact semantics difference from the other
    // close.
    const u16 fd = mem_read_u16(&memory, request.buffer_in + 0x4);
    INFO_LOG(IOS_WFS, "IOCTL_WFS_CLOSE_2(%u)", (unsigned)fd);
    ReleaseFileDescriptor(fd);
    break;
  }

  case IOCTL_WFS_READ:
  case IOCTL_WFS_READ_ABSOLUTE:
  {
    const u32 addr = mem_read_u32(&memory, request.buffer_in);
    const u32 position = mem_read_u32(&memory, request.buffer_in + 4);  // Only for absolute.
    const u16 fd = mem_read_u16(&memory, request.buffer_in + 0xC);
    const u32 size = mem_read_u32(&memory, request.buffer_in + 8);

    const bool absolute = request.request == IOCTL_WFS_READ_ABSOLUTE;

    FileDescriptor* fd_obj = FindFileDescriptor(fd);
    if (fd_obj == nullptr)
    {
      ERROR_LOG(IOS_WFS, "IOCTL_WFS_READ: invalid file descriptor %u", (unsigned)fd);
      return_error_code = WFS_EBADFD;
      break;
    }

    u8* const dest = mem_get_pointer_for_range(&memory, addr, size);
    // the file is read into emulated memory, or not at all
    if (!dest)
    {
      return_error_code = WFS_EINVAL;
      break;
    }

    const u64 previous_position = rfile_tell(fd_obj->file);
    if (absolute)
    {
      rfile_seek(fd_obj->file, position, RETRO_VFS_SEEK_POSITION_START);
    }
    const int64_t got = filestream_read(fd_obj->file, dest, size);
    const size_t read_bytes = got > 0 ? size_t(got) : 0;
    // TODO(wfs): Handle read errors.
    if (absolute)
    {
      rfile_seek(fd_obj->file, s64(previous_position), RETRO_VFS_SEEK_POSITION_START);
    }
    else
    {
      fd_obj->position += read_bytes;
    }

    INFO_LOG(IOS_WFS, "IOCTL_WFS_READ: read %" PRIu64 " bytes from FD %u (%s)", (u64)read_bytes,
             (unsigned)fd, fd_obj->path.c_str());
    return_error_code = static_cast<int>(read_bytes);
    break;
  }

  case IOCTL_WFS_WRITE:
  case IOCTL_WFS_WRITE_ABSOLUTE:
  {
    const u32 addr = mem_read_u32(&memory, request.buffer_in);
    const u32 position = mem_read_u32(&memory, request.buffer_in + 4);  // Only for absolute.
    const u16 fd = mem_read_u16(&memory, request.buffer_in + 0xC);
    const u32 size = mem_read_u32(&memory, request.buffer_in + 8);

    const bool absolute = request.request == IOCTL_WFS_WRITE_ABSOLUTE;

    FileDescriptor* fd_obj = FindFileDescriptor(fd);
    if (fd_obj == nullptr)
    {
      ERROR_LOG(IOS_WFS, "IOCTL_WFS_WRITE: invalid file descriptor %u", (unsigned)fd);
      return_error_code = WFS_EBADFD;
      break;
    }

    const u8* const src = mem_get_pointer_for_range(&memory, addr, size);
    // the file is written from emulated memory, or not at all
    if (!src)
    {
      return_error_code = WFS_EINVAL;
      break;
    }

    const u64 previous_position = rfile_tell(fd_obj->file);
    if (absolute)
    {
      rfile_seek(fd_obj->file, position, RETRO_VFS_SEEK_POSITION_START);
    }
    rfile_write(fd_obj->file, src, size);
    // TODO(wfs): Handle write errors.
    if (absolute)
    {
      rfile_seek(fd_obj->file, s64(previous_position), RETRO_VFS_SEEK_POSITION_START);
    }
    else
    {
      fd_obj->position += size;
    }

    INFO_LOG(IOS_WFS, "IOCTL_WFS_WRITE: written %u bytes from FD %u (%s)", size, (unsigned)fd,
             fd_obj->path.c_str());
    break;
  }

  default:
    // TODO(wfs): Should be returning -3. However until we have everything
    // properly stubbed it's easier to simulate the methods succeeding.
    ios_ioctl_dump_unknown(&request, kernel->memory, name, COMMON_LOG_IOS_WFS, COMMON_LOG_LWARNING);
    mem_memset(&memory, request.buffer_out, 0, request.buffer_out_size);
    break;
  }

  return IPCReply(return_error_code);
}

s32 WFSSRVDevice::Rename(std::string source, std::string dest) const
{
  source = NormalizePath(source);
  dest = NormalizePath(dest);

  INFO_LOG(IOS_WFS, "IOCTL_WFS_RENAME: %s to %s", source.c_str(), dest.c_str());

  bool opened = false;
  for (u16 i = 0; i < m_fd_count; i++)
  {
    if (m_fds[i].in_use && m_fds[i].path == source)
      opened = true;
  }

  if (opened)
    return WFS_FILE_IS_OPENED;

  // TODO(wfs): Handle other rename failures
  if (!common_file_rename(WFS::NativePath(source).c_str(), WFS::NativePath(dest).c_str()))
    return WFS_ENOENT;

  return IPC_SUCCESS;
}

void WFSSRVDevice::SetHomeDir(const std::string& home_directory)
{
  m_home_directory = home_directory;
}

std::string WFSSRVDevice::NormalizePath(const std::string& path) const
{
  std::string expanded;
  if (!path.empty() && path[0] == '~')
  {
    expanded = m_home_directory + "/" + path.substr(1);
  }
  else if (path.empty() || path[0] != '/')
  {
    expanded = m_current_directory + "/" + path;
  }
  else
  {
    expanded = path;
  }

  std::vector<std::string> normalized_components;
  const char* piece;
  size_t piece_length;
  size_t split_pos = 0;
  while (common_string_split_next(expanded.data(), expanded.size(), '/', &split_pos, &piece,
                                  &piece_length))
  {
    const std::string_view component(piece, piece_length);
    if (component.empty() || component == ".")
    {
      continue;
    }
    else if (component == ".." && !normalized_components.empty())
    {
      normalized_components.pop_back();
    }
    else
    {
      normalized_components.emplace_back(component);
    }
  }
  std::string normalized;
  for (const std::string& component : normalized_components)
  {
    normalized += '/';
    normalized += component;
  }
  return normalized.empty() ? std::string("/") : normalized;
}

WFSSRVDevice::FileDescriptor* WFSSRVDevice::FindFileDescriptor(u16 fd)
{
  if (fd >= m_fd_count || !m_fds[fd].in_use)
  {
    return nullptr;
  }
  return &m_fds[fd];
}

u16 WFSSRVDevice::GetNewFileDescriptor()
{
  for (u16 i = 0; i < m_fd_count; ++i)
  {
    if (!m_fds[i].in_use)
    {
      return i;
    }
  }
  if (m_fd_count == MAX_FDS)
    return MAX_FDS;
  return m_fd_count++;
}

void WFSSRVDevice::ReleaseFileDescriptor(u16 fd)
{
  FileDescriptor* fd_obj = FindFileDescriptor(fd);
  if (!fd_obj)
  {
    return;
  }
  fd_obj->in_use = false;

  // Shrink the count past the descriptors no longer in use, closing them as before.
  while (m_fd_count && !m_fds[m_fd_count - 1].in_use)
  {
    FileDescriptor& last = m_fds[--m_fd_count];
    rfile_close(last.file);
    last.file = nullptr;
    last.path.clear();
  }
}

bool WFSSRVDevice::FileDescriptor::Open()
{
  const char* mode_string;

  if (mode == 1)
  {
    mode_string = "rb";
  }
  else if (mode == 2)
  {
    mode_string = "wb";
  }
  else if (mode == 3)
  {
    mode_string = "rwb";
  }
  else
  {
    ERROR_LOG(IOS_WFS, "WFSOpen: invalid mode %d", mode);
    return false;
  }

  rfile_close(file);
  file = rfile_open(WFS::NativePath(path).c_str(), mode_string);
  return file != nullptr;
}
}  // namespace IOS::HLE
