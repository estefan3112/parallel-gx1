// Copyright 2018 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/FS/FileSystemProxy.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <utility>

#include "Common/Logging/LogManager.h"
#include "Common/PointerWrap.h"
#include "Common/Swap.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/SystemTimers.h"
#include "Core/IOS/FS/FileSystem.h"
#include "Core/IOS/Uids.h"
#include "Core/System.h"

namespace IOS::HLE
{
using namespace IOS::HLE::FS;

static IPCReply GetFSReply(s32 return_value, u64 extra_tb_ticks = 0)
{
  return IPCReply{return_value, IPC_OVERHEAD_TICKS + extra_tb_ticks};
}

/// Duration of a superblock write (in timebase ticks).
constexpr u64 GetSuperblockWriteTbTicks(int ios_version)
{
  if (ios_version == 28 || ios_version == 80)
    return ST_TB_TICKS(3350000);

  if (ios_version < 28)
    return ST_TB_TICKS(4100000);

  return ST_TB_TICKS(3170000);
}

/// Duration of a file cluster write (in timebase ticks).
constexpr u64 GetClusterWriteTbTicks(int ios_version)
{
  // Based on the time it takes to write two clusters (0x8000 bytes), divided by two.
  if (ios_version < 28)
    return ST_TB_TICKS(370000);

  return ST_TB_TICKS(300000);
}

/// Duration of a file cluster read (in timebase ticks).
constexpr u64 GetClusterReadTbTicks(int ios_version)
{
  if (ios_version == 28 || ios_version == 80)
    return ST_TB_TICKS(125000);

  if (ios_version < 28)
    return ST_TB_TICKS(165000);

  return ST_TB_TICKS(115000);
}

constexpr u64 GetFSModuleMemcpyTbTicks(int ios_version, u64 copy_size)
{
  // FS handles cached read/writes by doing a simple memcpy on an internal buffer.
  // The following equations were obtained by doing cached reads with various read sizes
  // on real hardware and performing a linear regression. R^2 was close to 1 (0.9999),
  // which is not entirely surprising.

  // Older versions of IOS have a simplistic implementation of memcpy that does not optimize
  // large copies by copying 16 bytes or 32 bytes per chunk.
  if (ios_version < 28)
    return ST_TB_TICKS(1.0 * copy_size + 3.0);

  return ST_TB_TICKS(0.636 * copy_size + 150.0);
}

constexpr u64 GetFreeClusterCheckTbTicks()
{
  return ST_TB_TICKS(1000);
}

constexpr size_t CLUSTER_DATA_SIZE = 0x4000;

FSCore::FSCore(Kernel& ios) : m_ios(ios)
{
  if (ios.GetFS()->Delete(PID_KERNEL, PID_KERNEL, "/tmp") == ResultCode::Success)
  {
    ios.GetFS()->CreateDirectory(PID_KERNEL, PID_KERNEL, "/tmp", 0,
                                 {Mode::ReadWrite, Mode::ReadWrite, Mode::ReadWrite});
  }
}

FSCore::~FSCore() = default;

FSDevice::FSDevice(EmulationKernel& ios, FSCore& core, const char* device_name)
    : EmulationDevice(ios, device_name), m_core(core)
{
}

FSDevice::~FSDevice() = default;

void FSDevice::DoState(pointer_wrap_t* p)
{
  Device::DoState(p);
  pointer_wrap_do_bool(p, &m_core.m_dirty_cache);
  POINTER_WRAP_DO(p, m_core.m_cache_chain_index);
  // Same layout as the std::optional this replaced: a presence flag, then the descriptor if
  // present.
  pointer_wrap_do_bool(p, &m_core.m_has_cache_fd);
  if (m_core.m_has_cache_fd)
    POINTER_WRAP_DO(p, m_core.m_cache_fd);
  POINTER_WRAP_DO(p, m_core.m_next_fd);
  m_core.DoFdState(p);
}

FSCore::Handle* FSCore::FindHandle(u64 fd)
{
  for (int i = 0; i < MAX_FD_ENTRIES; i++)
  {
    if (m_fd_entries[i].used && m_fd_entries[i].fd == fd)
      return &m_fd_entries[i].handle;
  }
  return nullptr;
}

FSCore::Handle& FSCore::GetHandle(u64 fd)
{
  Handle* const handle = FindHandle(fd);
  if (handle)
    return *handle;

  for (int i = 0; i < MAX_FD_ENTRIES; i++)
  {
    if (m_fd_entries[i].used)
      continue;
    m_fd_entries[i].used = true;
    m_fd_entries[i].fd = fd;
    m_fd_entries[i].handle = Handle{};
    m_fd_count++;
    return m_fd_entries[i].handle;
  }

  // Only lookups of descriptors that were never opened can get here: give them a closed one.
  static Handle s_overflow_handle;
  ERROR_LOG(IOS_FS, "Too many descriptors, dropping %" PRIu64, fd);
  s_overflow_handle = Handle{};
  return s_overflow_handle;
}

void FSCore::EraseHandle(u64 fd)
{
  for (int i = 0; i < MAX_FD_ENTRIES; i++)
  {
    if (m_fd_entries[i].used && m_fd_entries[i].fd == fd)
    {
      m_fd_entries[i].used = false;
      m_fd_count--;
      return;
    }
  }
}

// Same layout as the std::map this replaced: a count, then each descriptor and handle in
// descriptor order.
void FSCore::DoFdState(pointer_wrap_t* p)
{
  u32 count = u32(m_fd_count);
  POINTER_WRAP_DO(p, count);

  if (pointer_wrap_is_read(p))
  {
    for (int i = 0; i < MAX_FD_ENTRIES; i++)
      m_fd_entries[i].used = false;
    m_fd_count = 0;
    for (u32 i = 0; i < count; i++)
    {
      u64 fd = 0;
      POINTER_WRAP_DO(p, fd);
      Handle handle;
      POINTER_WRAP_DO(p, handle);
      GetHandle(fd) = handle;
    }
    return;
  }

  int order[MAX_FD_ENTRIES];
  int n = 0;
  for (int i = 0; i < MAX_FD_ENTRIES; i++)
  {
    if (!m_fd_entries[i].used)
      continue;
    int j = n++;
    while (j > 0 && m_fd_entries[order[j - 1]].fd > m_fd_entries[i].fd)
    {
      order[j] = order[j - 1];
      j--;
    }
    order[j] = i;
  }
  for (int i = 0; i < n; i++)
  {
    POINTER_WRAP_DO(p, m_fd_entries[order[i]].fd);
    POINTER_WRAP_DO(p, m_fd_entries[order[i]].handle);
  }
}

// Logs an FS command and its result; the command is formatted, on the stack, only when the
// message is logged.
static void LogResult(ResultCode code, const char* format, ...) DOLPHIN_PRINTF_ATTR(2, 3);
static void LogResult(ResultCode code, const char* format, ...)
{
  const auto level =
      code == ResultCode::Success ? Common::Log::LogLevel::LINFO : Common::Log::LogLevel::LERROR;
  if (!Common::Log::IsLogEnabled(Common::Log::LogType::IOS_FS, level))
    return;

  char command[192];
  va_list args;
  va_start(args, format);
  vsnprintf(command, sizeof(command), format, args);
  va_end(args);
  GENERIC_LOG(Common::Log::LogType::IOS_FS, level, "Command: %s: Result %d", command,
              std::to_underlying(ConvertResult(code)));
}

enum class FileLookupMode
{
  Normal,
  /// Timing model to use when FS splits the path into a parent and a file name
  /// and looks up each of them individually.
  Split,
};
// Note: lookups normally stop at the first non existing path (as the FST cannot be traversed
// further when a directory doesn't exist). However for the sake of simplicity we assume that the
// entire lookup succeeds because otherwise we'd need to check whether every path component exists.
static u64 EstimateFileLookupTicks(const char* path, FileLookupMode mode)
{
  size_t number_of_path_components = 0;
  size_t length = 0;
  for (; path[length]; length++)
  {
    if (path[length] == '/')
      number_of_path_components++;
  }
  if (number_of_path_components == 0)
    return ST_TB_TICKS(0);

  // Paths that end with a slash are invalid and rejected early in FS.
  if (path[length - 1] == '/')
    return ST_TB_TICKS(300);

  if (mode == FileLookupMode::Normal)
    return ST_TB_TICKS(680 * number_of_path_components);

  return ST_TB_TICKS(1000 + 340 * number_of_path_components);
}

/// Get a reply with the correct timing for operations that modify the superblock.
///
/// A superblock flush takes a very large amount of time, so other delays are ignored
/// to simplify the implementation as they are insignificant.
static IPCReply GetReplyForSuperblockOperation(int ios_version, ResultCode result)
{
  const auto ticks =
      result == ResultCode::Success ? GetSuperblockWriteTbTicks(ios_version) : ST_TB_TICKS(0);
  return GetFSReply(ConvertResult(result), ticks);
}

IPCReply FSDevice::Open(const OpenRequest& request)
{
  return MakeIPCReply([&](Ticks t) {
    return m_core
        .OpenWithFd(request.uid, request.gid, request.path, static_cast<Mode>(request.flags & 3),
                    request.fd, t)
        .Release();
  });
}

FSCore::ScopedFd FSCore::Open(FS::Uid uid, FS::Gid gid, const char* path, FS::Mode mode,
                              Ticks ticks)
{
  return DoOpen(uid, gid, path, mode, false, 0, ticks);
}

FSCore::ScopedFd FSCore::OpenWithFd(FS::Uid uid, FS::Gid gid, const char* path, FS::Mode mode,
                                    u32 ipc_fd, Ticks ticks)
{
  return DoOpen(uid, gid, path, mode, true, ipc_fd, ticks);
}

FSCore::ScopedFd FSCore::DoOpen(FS::Uid uid, FS::Gid gid, const char* path, FS::Mode mode,
                                bool has_ipc_fd, u32 ipc_fd, Ticks ticks)
{
  ticks.Add(IPC_OVERHEAD_TICKS);

  if (m_fd_count >= 16)
    return {this, ConvertResult(ResultCode::NoFreeHandle), ticks};

  const size_t path_length = std::strlen(path);
  if (path_length >= 64)
    return {this, ConvertResult(ResultCode::Invalid), ticks};

  const u64 fd = has_ipc_fd ? u64(ipc_fd) : m_next_fd++;

  if (std::strcmp(path, "/dev/fs") == 0)
  {
    GetHandle(fd) = Handle{gid, uid, INVALID_FD};
    return {this, static_cast<s64>(fd), ticks};
  }

  ticks.Add(EstimateFileLookupTicks(path, FileLookupMode::Normal));

  FS::FileHandle backend_fd = m_ios.GetFS()->OpenFile(uid, gid, path, mode);
  LogResult(backend_fd.GetError(), "OpenFile(%s)", path);
  if (!backend_fd)
    return {this, ConvertResult(backend_fd.GetError()), ticks};

  Handle& handle = GetHandle(fd) = Handle{gid, uid, backend_fd.Release()};
  /* zero-padded, unterminated when it fills the field */
  memset(handle.name, 0, sizeof(handle.name));
  memcpy(handle.name, path, path_length < sizeof(handle.name) ? path_length : sizeof(handle.name));
  return {this, static_cast<s64>(fd), ticks};
}

IPCReply FSDevice::Close(u32 fd)
{
  return MakeIPCReply([&](Ticks t) { return m_core.Close(static_cast<u64>(fd), t); });
}

s32 FSCore::Close(u64 fd, Ticks ticks)
{
  ticks.Add(IPC_OVERHEAD_TICKS);

  const Handle& handle = GetHandle(fd);
  if (handle.fs_fd != INVALID_FD)
  {
    if (m_has_cache_fd && fd == m_cache_fd)
    {
      ticks.Add(SimulateFlushFileCache());
      m_has_cache_fd = false;
    }

    if (handle.superblock_flush_needed)
      ticks.Add(GetSuperblockWriteTbTicks(m_ios.GetVersion()));

    const ResultCode result = m_ios.GetFS()->Close(handle.fs_fd);
    LogResult(result, "Close(%s)", handle.name);
    EraseHandle(fd);
    if (result != ResultCode::Success)
      return ConvertResult(result);
  }
  else
  {
    EraseHandle(fd);
  }
  return IPC_SUCCESS;
}

u64 FSCore::SimulatePopulateFileCache(u64 fd, u32 offset, u32 file_size)
{
  if (HasCacheForFile(fd, offset))
    return 0;

  u64 ticks = SimulateFlushFileCache();
  if ((offset % CLUSTER_DATA_SIZE != 0 || offset != file_size) && offset < file_size)
    ticks += GetClusterReadTbTicks(m_ios.GetVersion());

  m_cache_fd = fd;
  m_has_cache_fd = true;
  m_cache_chain_index = static_cast<u16>(offset / CLUSTER_DATA_SIZE);
  return ticks;
}

u64 FSCore::SimulateFlushFileCache()
{
  if (!m_has_cache_fd || !m_dirty_cache)
    return 0;
  m_dirty_cache = false;
  GetHandle(m_cache_fd).superblock_flush_needed = true;
  return GetClusterWriteTbTicks(m_ios.GetVersion());
}

// Simulate parts of the FS read/write logic to estimate ticks for file operations correctly.
u64 FSCore::EstimateTicksForReadWrite(const Handle& handle, u64 fd, IPCCommandType command,
                                      u32 size)
{
  u64 ticks = 0;

  const bool is_write = command == IPC_CMD_WRITE;
  FileStatus status{};
  m_ios.GetFS()->GetFileStatus(handle.fs_fd, &status);
  u32 offset = status.offset;
  u32 count = size;
  if (!is_write && count + offset > status.size)
    count = status.size - offset;

  while (count != 0)
  {
    u32 copy_length;
    // Fast path (if not cached): FS copies an entire cluster directly from/to the request.
    if (!HasCacheForFile(fd, offset) && count >= CLUSTER_DATA_SIZE &&
        offset % CLUSTER_DATA_SIZE == 0)
    {
      ticks += (is_write ? GetClusterWriteTbTicks : GetClusterReadTbTicks)(m_ios.GetVersion());
      copy_length = CLUSTER_DATA_SIZE;
      if (is_write)
        GetHandle(fd).superblock_flush_needed = true;
    }
    else
    {
      ticks += SimulatePopulateFileCache(fd, offset, status.size);

      const u32 start = offset - m_cache_chain_index * CLUSTER_DATA_SIZE;
      copy_length = std::min<u32>(CLUSTER_DATA_SIZE - start, count);

      // FS essentially just does a memcpy from/to an internal buffer.
      ticks += GetFSModuleMemcpyTbTicks(m_ios.GetVersion(), copy_length);

      if (is_write)
        ticks += GetFreeClusterCheckTbTicks();

      m_dirty_cache = is_write;

      if (is_write && (offset + copy_length) % CLUSTER_DATA_SIZE == 0)
        ticks += SimulateFlushFileCache();
    }
    offset += copy_length;
    count -= copy_length;
  }
  return ticks;
}

bool FSCore::HasCacheForFile(u64 fd, u32 offset) const
{
  const u16 chain_index = static_cast<u16>(offset / CLUSTER_DATA_SIZE);
  return m_has_cache_fd && m_cache_fd == fd && m_cache_chain_index == chain_index;
}

IPCReply FSDevice::Read(const ReadWriteRequest& request)
{
  return MakeIPCReply([&](Ticks t) {
    auto& system = GetSystem();
    auto& memory = system.GetMemory();
    return m_core.ReadForIPC(request.fd,
                             mem_get_pointer_for_range(&memory, request.buffer, request.size),
                             request.size, request.buffer, t);
  });
}

s32 FSCore::ReadBytes(u64 fd, u8* data, u32 size, Ticks ticks)
{
  return DoRead(fd, data, size, false, 0, ticks);
}

s32 FSCore::ReadForIPC(u64 fd, u8* data, u32 size, u32 ipc_buffer_addr, Ticks ticks)
{
  return DoRead(fd, data, size, true, ipc_buffer_addr, ticks);
}

s32 FSCore::DoRead(u64 fd, u8* data, u32 size, bool from_ipc, u32 ipc_buffer_addr, Ticks ticks)
{
  ticks.Add(IPC_OVERHEAD_TICKS);

  const Handle& handle = GetHandle(fd);
  if (handle.fs_fd == INVALID_FD)
    return ConvertResult(ResultCode::Invalid);
  // a buffer that is not in the emulated software's memory, which GetPointerForRange gives as null
  if (size != 0 && data == nullptr)
    return ConvertResult(ResultCode::Invalid);

  // Simulate the FS read logic to estimate ticks. Note: this must be done before reading.
  ticks.Add(EstimateTicksForReadWrite(handle, fd, IPC_CMD_READ, size));

  u32 bytes = 0;
  const ResultCode result = m_ios.GetFS()->ReadBytesFromFile(handle.fs_fd, data, size, &bytes);
  if (from_ipc)
    LogResult(result, "Read(%s, 0x%08x, %u)", handle.name, ipc_buffer_addr, size);

  if (result != ResultCode::Success)
    return ConvertResult(result);

  return bytes;
}

IPCReply FSDevice::Write(const ReadWriteRequest& request)
{
  return MakeIPCReply([&](Ticks t) {
    auto& system = GetSystem();
    auto& memory = system.GetMemory();
    return m_core.WriteForIPC(request.fd,
                              mem_get_pointer_for_range(&memory, request.buffer, request.size),
                              request.size, request.buffer, t);
  });
}

s32 FSCore::WriteBytes(u64 fd, const u8* data, u32 size, Ticks ticks)
{
  return DoWrite(fd, data, size, false, 0, ticks);
}

s32 FSCore::WriteForIPC(u64 fd, const u8* data, u32 size, u32 ipc_buffer_addr, Ticks ticks)
{
  return DoWrite(fd, data, size, true, ipc_buffer_addr, ticks);
}

s32 FSCore::DoWrite(u64 fd, const u8* data, u32 size, bool from_ipc, u32 ipc_buffer_addr,
                    Ticks ticks)
{
  ticks.Add(IPC_OVERHEAD_TICKS);

  const Handle& handle = GetHandle(fd);
  if (handle.fs_fd == INVALID_FD)
    return ConvertResult(ResultCode::Invalid);
  // a buffer that is not in the emulated software's memory, which GetPointerForRange gives as null
  if (size != 0 && data == nullptr)
    return ConvertResult(ResultCode::Invalid);

  // Simulate the FS write logic to estimate ticks. Must be done before writing.
  ticks.Add(EstimateTicksForReadWrite(handle, fd, IPC_CMD_WRITE, size));

  u32 bytes = 0;
  const ResultCode result = m_ios.GetFS()->WriteBytesToFile(handle.fs_fd, data, size, &bytes);
  if (from_ipc)
    LogResult(result, "Write(%s, 0x%08x, %u)", handle.name, ipc_buffer_addr, size);

  if (result != ResultCode::Success)
    return ConvertResult(result);

  return bytes;
}

IPCReply FSDevice::Seek(const SeekRequest& request)
{
  return MakeIPCReply([&](Ticks t) {
    return m_core.Seek(request.fd, request.offset, HLE::FS::SeekMode(request.mode), t);
  });
}

s32 FSCore::Seek(u64 fd, u32 offset, FS::SeekMode mode, Ticks ticks)
{
  ticks.Add(IPC_OVERHEAD_TICKS);

  const Handle& handle = GetHandle(fd);
  if (handle.fs_fd == INVALID_FD)
    return ConvertResult(ResultCode::Invalid);

  u32 new_offset = 0;
  const ResultCode result = m_ios.GetFS()->SeekFile(handle.fs_fd, offset, mode, &new_offset);
  LogResult(result, "Seek(%s, 0x%08x, %d)", handle.name, offset, static_cast<int>(mode));
  if (result != ResultCode::Success)
    return ConvertResult(result);
  return new_offset;
}

#pragma pack(push, 1)
struct ISFSParams
{
  common_be32_t uid;
  common_be16_t gid;
  char path[64];
  Modes modes;
  FileAttribute attribute;
};

struct ISFSNandStats
{
  common_be32_t cluster_size;
  common_be32_t free_clusters;
  common_be32_t used_clusters;
  common_be32_t bad_clusters;
  common_be32_t reserved_clusters;
  common_be32_t free_inodes;
  common_be32_t used_inodes;
};

struct ISFSFileStats
{
  common_be32_t size;
  common_be32_t seek_position;
};
#pragma pack(pop)

// Whether the request holds the parameters, copied into out
static bool GetParams(memory_manager_t& memory, const IOCtlRequest& request, ISFSParams* out)
{
  if (request.buffer_in_size < sizeof(*out))
    return false;

  mem_copy_from_emu(&memory, out, request.buffer_in, sizeof(*out));
  return true;
}

IPCReply FSDevice::IOCtl(const IOCtlRequest& request)
{
  FSCore::Handle* const handle = m_core.FindHandle(request.fd);
  if (!handle)
    return IPCReply(ConvertResult(ResultCode::Invalid));

  switch (request.request)
  {
  case ISFS_IOCTL_FORMAT:
    return Format(*handle, request);
  case ISFS_IOCTL_GETSTATS:
    return GetStats(*handle, request);
  case ISFS_IOCTL_CREATEDIR:
    return CreateDirectory(*handle, request);
  case ISFS_IOCTL_SETATTR:
    return SetAttribute(*handle, request);
  case ISFS_IOCTL_GETATTR:
    return GetAttribute(*handle, request);
  case ISFS_IOCTL_DELETE:
    return DeleteFile(*handle, request);
  case ISFS_IOCTL_RENAME:
    return RenameFile(*handle, request);
  case ISFS_IOCTL_CREATEFILE:
    return CreateFile(*handle, request);
  case ISFS_IOCTL_SETFILEVERCTRL:
    return SetFileVersionControl(*handle, request);
  case ISFS_IOCTL_GETFILESTATS:
    return GetFileStats(*handle, request);
  case ISFS_IOCTL_SHUTDOWN:
    return Shutdown(*handle, request);
  default:
    return GetFSReply(ConvertResult(ResultCode::Invalid));
  }
}

IPCReply FSDevice::IOCtlV(const IOCtlVRequest& request)
{
  FSCore::Handle* const handle = m_core.FindHandle(request.fd);
  if (!handle)
    return IPCReply(ConvertResult(ResultCode::Invalid));

  switch (request.request)
  {
  case ISFS_IOCTLV_READDIR:
    return ReadDirectory(*handle, request);
  case ISFS_IOCTLV_GETUSAGE:
    return GetUsage(*handle, request);
  default:
    return GetFSReply(ConvertResult(ResultCode::Invalid));
  }
}

IPCReply FSDevice::Format(const Handle& handle, const IOCtlRequest& request)
{
  if (handle.uid != 0)
    return GetFSReply(ConvertResult(ResultCode::AccessDenied));

  const ResultCode result = m_ios.GetFS()->Format(handle.uid);
  return GetReplyForSuperblockOperation(m_ios.GetVersion(), result);
}

IPCReply FSDevice::GetStats(const Handle& handle, const IOCtlRequest& request)
{
  if (request.buffer_out_size < sizeof(ISFSNandStats))
    return GetFSReply(ConvertResult(ResultCode::Invalid));

  NandStats stats;
  const ResultCode result = m_ios.GetFS()->GetNandStats(&stats);
  LogResult(result, "GetNandStats");
  if (result != ResultCode::Success)
    return IPCReply(ConvertResult(result));

  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  ISFSNandStats out;
  out.cluster_size = common_be32_make(stats.cluster_size);
  out.free_clusters = common_be32_make(stats.free_clusters);
  out.used_clusters = common_be32_make(stats.used_clusters);
  out.bad_clusters = common_be32_make(stats.bad_clusters);
  out.reserved_clusters = common_be32_make(stats.reserved_clusters);
  out.free_inodes = common_be32_make(stats.free_inodes);
  out.used_inodes = common_be32_make(stats.used_inodes);
  mem_copy_to_emu(&memory, request.buffer_out, &out, sizeof(out));
  return IPCReply(IPC_SUCCESS);
}

IPCReply FSDevice::CreateDirectory(const Handle& handle, const IOCtlRequest& request)
{
  ISFSParams params;
  if (!GetParams(GetSystem().GetMemory(), request, &params))
    return GetFSReply(ConvertResult(ResultCode::Invalid));

  const ResultCode result = m_ios.GetFS()->CreateDirectory(handle.uid, handle.gid, params.path,
                                                           params.attribute, params.modes);
  LogResult(result, "CreateDirectory(%s)", params.path);
  return GetReplyForSuperblockOperation(m_ios.GetVersion(), result);
}

IPCReply FSDevice::ReadDirectory(const Handle& handle, const IOCtlVRequest& request)
{
  if (request.in_vectors.empty() || request.in_vectors.size() != request.io_vectors.size() ||
      request.in_vectors.size() > 2 || request.in_vectors[0].size != 64)
  {
    return GetFSReply(ConvertResult(ResultCode::Invalid));
  }

  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  u32 file_list_address, file_count_address, max_count;
  if (request.in_vectors.size() == 2)
  {
    if (request.in_vectors[1].size != 4 || request.io_vectors[1].size != 4)
      return GetFSReply(ConvertResult(ResultCode::Invalid));
    max_count = mem_read_u32(&memory, request.in_vectors[1].address);
    file_count_address = request.io_vectors[1].address;
    file_list_address = request.io_vectors[0].address;
    if (request.io_vectors[0].size != 13 * max_count)
      return GetFSReply(ConvertResult(ResultCode::Invalid));
    mem_write_u32(&memory, max_count, file_count_address);
  }
  else
  {
    if (request.io_vectors[0].size != 4)
      return GetFSReply(ConvertResult(ResultCode::Invalid));
    max_count = mem_read_u32(&memory, request.io_vectors[0].address);
    file_count_address = request.io_vectors[0].address;
    file_list_address = 0;
  }

  char directory[65];
  mem_copy_string_from_emu(&memory, directory, request.in_vectors[0].address, 64);
  DirectoryList list;
  const ResultCode result = m_ios.GetFS()->ReadDirectory(handle.uid, handle.gid, directory, &list);
  LogResult(result, "ReadDirectory(%s)", directory);
  if (result != ResultCode::Success)
    return GetFSReply(ConvertResult(result));

  if (!file_list_address)
  {
    mem_write_u32(&memory, list.count, file_count_address);
    FreeDirectoryList(&list);
    return GetFSReply(IPC_SUCCESS);
  }

  for (u32 i = 0; i < list.count && i < max_count; ++i)
  {
    const u32 length = static_cast<u32>(std::strlen(list.names[i]));
    mem_memset(&memory, file_list_address, 0, 13);
    mem_copy_to_emu(&memory, file_list_address, list.names[i], length);
    mem_write_u8(&memory, 0, file_list_address + 12);
    file_list_address += length + 1;
  }
  // Write the actual number of entries in the buffer.
  mem_write_u32(&memory, std::min(max_count, list.count), file_count_address);
  FreeDirectoryList(&list);
  return GetFSReply(IPC_SUCCESS);
}

IPCReply FSDevice::SetAttribute(const Handle& handle, const IOCtlRequest& request)
{
  ISFSParams params;
  if (!GetParams(GetSystem().GetMemory(), request, &params))
    return GetFSReply(ConvertResult(ResultCode::Invalid));

  const ResultCode result =
      m_ios.GetFS()->SetMetadata(handle.uid, params.path, common_be32_get(params.uid),
                                 common_be16_get(params.gid), params.attribute, params.modes);
  LogResult(result, "SetMetadata(%s)", params.path);
  return GetReplyForSuperblockOperation(m_ios.GetVersion(), result);
}

IPCReply FSDevice::GetAttribute(const Handle& handle, const IOCtlRequest& request)
{
  if (request.buffer_in_size < 64 || request.buffer_out_size < sizeof(ISFSParams))
    return GetFSReply(ConvertResult(ResultCode::Invalid));

  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  char path[65];
  mem_copy_string_from_emu(&memory, path, request.buffer_in, 64);
  const auto ticks = EstimateFileLookupTicks(path, FileLookupMode::Split);
  Metadata metadata;
  const ResultCode result = m_ios.GetFS()->GetMetadata(handle.uid, handle.gid, path, &metadata);
  LogResult(result, "GetMetadata(%s)", path);
  if (result != ResultCode::Success)
    return GetFSReply(ConvertResult(result), ticks);

  // Yes, the other members aren't copied at all. Actually, IOS does not even memset
  // the struct at all, which means uninitialised bytes from the stack are returned.
  // For the sake of determinism, let's just zero initialise the struct.
  ISFSParams out{};
  out.uid = common_be32_make(metadata.uid);
  out.gid = common_be16_make(metadata.gid);
  out.attribute = metadata.attribute;
  out.modes = metadata.modes;
  mem_copy_to_emu(&memory, request.buffer_out, &out, sizeof(out));
  return GetFSReply(IPC_SUCCESS, ticks);
}

FS::ResultCode FSCore::DeleteFile(FS::Uid uid, FS::Gid gid, const char* path, Ticks ticks)
{
  ticks.Add(IPC_OVERHEAD_TICKS);

  const ResultCode result = m_ios.GetFS()->Delete(uid, gid, path);
  ticks.Add(GetSuperblockWriteTbTicks(m_ios.GetVersion()));
  LogResult(result, "Delete(%s)", path);
  return result;
}

IPCReply FSDevice::DeleteFile(const Handle& handle, const IOCtlRequest& request)
{
  if (request.buffer_in_size < 64)
    return GetFSReply(ConvertResult(ResultCode::Invalid));

  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  char path[65];
  mem_copy_string_from_emu(&memory, path, request.buffer_in, 64);
  return MakeIPCReply([&](Ticks ticks) {
    return ConvertResult(m_core.DeleteFile(handle.uid, handle.gid, path, ticks));
  });
}

FS::ResultCode FSCore::RenameFile(FS::Uid uid, FS::Gid gid, const char* old_path,
                                  const char* new_path, Ticks ticks)
{
  ticks.Add(IPC_OVERHEAD_TICKS);

  const ResultCode result = m_ios.GetFS()->Rename(uid, gid, old_path, new_path);
  ticks.Add(GetSuperblockWriteTbTicks(m_ios.GetVersion()));
  LogResult(result, "Rename(%s, %s)", old_path, new_path);
  return result;
}

IPCReply FSDevice::RenameFile(const Handle& handle, const IOCtlRequest& request)
{
  if (request.buffer_in_size < 64 * 2)
    return GetFSReply(ConvertResult(ResultCode::Invalid));

  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  char old_path[65];
  mem_copy_string_from_emu(&memory, old_path, request.buffer_in, 64);
  char new_path[65];
  mem_copy_string_from_emu(&memory, new_path, request.buffer_in + 64, 64);
  return MakeIPCReply([&](Ticks ticks) {
    return ConvertResult(m_core.RenameFile(handle.uid, handle.gid, old_path, new_path, ticks));
  });
}

FS::ResultCode FSCore::CreateFile(FS::Uid uid, FS::Gid gid, const char* path,
                                  FS::FileAttribute attribute, FS::Modes modes, Ticks ticks)
{
  ticks.Add(IPC_OVERHEAD_TICKS);

  const ResultCode result = m_ios.GetFS()->CreateFile(uid, gid, path, attribute, modes);
  ticks.Add(GetSuperblockWriteTbTicks(m_ios.GetVersion()));
  LogResult(result, "CreateFile(%s)", path);
  return result;
}

IPCReply FSDevice::CreateFile(const Handle& handle, const IOCtlRequest& request)
{
  ISFSParams params;
  if (!GetParams(GetSystem().GetMemory(), request, &params))
    return GetFSReply(ConvertResult(ResultCode::Invalid));
  return MakeIPCReply([&](Ticks ticks) {
    return ConvertResult(
        m_core.CreateFile(handle.uid, handle.gid, params.path, params.attribute, params.modes));
  });
}

IPCReply FSDevice::SetFileVersionControl(const Handle& handle, const IOCtlRequest& request)
{
  ISFSParams params;
  if (!GetParams(GetSystem().GetMemory(), request, &params))
    return GetFSReply(ConvertResult(ResultCode::Invalid));

  // FS_SetFileVersionControl(ctx->uid, params.path, params.attribute)
  ERROR_LOG(IOS_FS, "SetFileVersionControl(%s, %#x): Stubbed", params.path,
            (unsigned)params.attribute);
  return GetFSReply(IPC_SUCCESS);
}

IPCReply FSDevice::GetFileStats(const Handle& handle, const IOCtlRequest& request)
{
  if (request.buffer_out_size < 8)
    return GetFSReply(ConvertResult(ResultCode::Invalid));

  return MakeIPCReply([&](Ticks ticks) {
    FileStatus status;
    const ResultCode result = m_core.GetFileStatus(request.fd, &status, ticks);
    if (result != ResultCode::Success)
      return ConvertResult(result);

    auto& system = GetSystem();
    auto& memory = system.GetMemory();

    ISFSFileStats out;
    out.size = common_be32_make(status.size);
    out.seek_position = common_be32_make(status.offset);
    mem_copy_to_emu(&memory, request.buffer_out, &out, sizeof(out));
    return IPC_SUCCESS;
  });
}

FS::ResultCode FSCore::GetFileStatus(u64 fd, FS::FileStatus* out, Ticks ticks)
{
  ticks.Add(IPC_OVERHEAD_TICKS);
  const Handle& handle = GetHandle(fd);
  if (handle.fs_fd == INVALID_FD)
    return ResultCode::Invalid;

  const ResultCode result = m_ios.GetFS()->GetFileStatus(handle.fs_fd, out);
  LogResult(result, "GetFileStatus(%s)", handle.name);
  return result;
}

IPCReply FSDevice::GetUsage(const Handle& handle, const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(1, 2) || request.in_vectors[0].size != 64 ||
      request.io_vectors[0].size != 4 || request.io_vectors[1].size != 4)
  {
    return GetFSReply(ConvertResult(ResultCode::Invalid));
  }

  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  char directory[65];
  mem_copy_string_from_emu(&memory, directory, request.in_vectors[0].address, 64);
  DirectoryStats stats;
  const ResultCode result = m_ios.GetFS()->GetDirectoryStats(directory, &stats);
  LogResult(result, "GetDirectoryStats(%s)", directory);
  if (result != ResultCode::Success)
    return GetFSReply(ConvertResult(result));

  mem_write_u32(&memory, stats.used_clusters, request.io_vectors[0].address);
  mem_write_u32(&memory, stats.used_inodes, request.io_vectors[1].address);
  return GetFSReply(IPC_SUCCESS);
}

IPCReply FSDevice::Shutdown(const Handle& handle, const IOCtlRequest& request)
{
  INFO_LOG(IOS_FS, "Shutdown");
  return GetFSReply(IPC_SUCCESS);
}
}  // namespace IOS::HLE
