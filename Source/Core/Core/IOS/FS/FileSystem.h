// Copyright 2018 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once


#ifdef _WIN32
// TODO: Horrible hack, remove ASAP!
#include <windows.h>
#endif

#include "Common/CommonTypes.h"
#include "Common/RFile.h"

struct pointer_wrap;

namespace IOS::HLE
{
enum ReturnCode : s32;

namespace FS
{
enum class ResultCode
{
  Success,
  Invalid,
  AccessDenied,
  SuperblockWriteFailed,
  SuperblockInitFailed,
  AlreadyExists,
  NotFound,
  FstFull,
  NoFreeSpace,
  NoFreeHandle,
  TooManyPathComponents,
  InUse,
  BadBlock,
  EccError,
  CriticalEccError,
  FileNotEmpty,
  CheckFailed,
  UnknownError,
};

using Uid = u32;
using Gid = u16;
using Fd = u32;

enum class Mode : u8
{
  None = 0,
  Read = 1,
  Write = 2,
  ReadWrite = 3,
};

enum class SeekMode : u32
{
  Set = 0,
  Current = 1,
  End = 2,
};

using FileAttribute = u8;

struct Modes
{
  Mode owner, group, other;
};
inline bool operator==(const Modes& lhs, const Modes& rhs)
{
  return lhs.owner == rhs.owner && lhs.group == rhs.group && lhs.other == rhs.other;
}

struct Metadata
{
  Uid uid;
  Gid gid;
  FileAttribute attribute;
  Modes modes;
  bool is_file;
  u32 size;
  u16 fst_index;
};

// size of a single cluster in the NAND in bytes
constexpr u16 CLUSTER_SIZE = 16384;

// total number of clusters available in the NAND
constexpr u16 TOTAL_CLUSTERS = 0x7ec0;

// number of clusters reserved for bad blocks and similar, not accessible to normal writes
constexpr u16 RESERVED_CLUSTERS = 0x0300;

// number of clusters actually usable by the file system
constexpr u16 USABLE_CLUSTERS = TOTAL_CLUSTERS - RESERVED_CLUSTERS;

// size of a single 'block' as defined by the Wii System Menu in clusters
constexpr u16 CLUSTERS_PER_BLOCK = 8;

// total number of user-accessible blocks in the NAND
constexpr u16 USER_BLOCKS = 2176;

// total number of user-accessible clusters in the NAND
constexpr u16 USER_CLUSTERS = USER_BLOCKS * CLUSTERS_PER_BLOCK;

// the inverse of that, the amount of usable clusters reserved for system files
constexpr u16 SYSTEM_CLUSTERS = USABLE_CLUSTERS - USER_CLUSTERS;

// total number of inodes available in the NAND
constexpr u16 TOTAL_INODES = 0x17ff;

struct NandStats
{
  u32 cluster_size;
  u32 free_clusters;
  u32 used_clusters;
  u32 bad_clusters;
  u32 reserved_clusters;
  u32 free_inodes;
  u32 used_inodes;
};

struct DirectoryStats
{
  u32 used_clusters;
  u32 used_inodes;
};

// Not a real Wii data struct, but useful for calculating how full the user's NAND is even if it's
// way larger than it should be.
struct ExtendedDirectoryStats
{
  u64 used_clusters;
  u64 used_inodes;
};

struct FileStatus
{
  u32 offset;
  u32 size;
};

/// The maximum number of components a path can have.
constexpr size_t MaxPathDepth = 8;
/// The maximum number of characters a path can have.
constexpr size_t MaxPathLength = 64;
/// The maximum number of characters a filename can have.
constexpr size_t MaxFilenameLength = 12;

/// Returns whether a Wii path is valid.
bool IsValidPath(const char* path);
bool IsValidNonRootPath(const char* path);

/// The names in a directory, owned by the list; release it with FreeDirectoryList.
struct DirectoryList
{
  char (*names)[MaxFilenameLength + 1];
  u32 count;
};

void FreeDirectoryList(DirectoryList* list);

struct SplitPathResult
{
  char parent[MaxPathLength + 1];
  char file_name[MaxPathLength + 1];
};

/// Split a path into a parent path and the file name. Takes a *valid non-root* path.
///
/// Example: /shared2/sys/SYSCONF => {/shared2/sys, SYSCONF}
void SplitPathAndBasename(const char* path, SplitPathResult* out);

class FileSystem;
class FileHandle final
{
public:
  FileHandle(FileSystem* fs, Fd fd);
  // a handle that failed to open, with why
  explicit FileHandle(ResultCode error);
  FileHandle(FileHandle&&);
  ~FileHandle();
  FileHandle(const FileHandle&) = delete;
  FileHandle& operator=(const FileHandle&) = delete;
  // closes the descriptor held, then takes other's
  FileHandle& operator=(FileHandle&&);

  /// Whether the file is open; Release() and moving it away do not change this
  explicit operator bool() const { return m_error == ResultCode::Success; }
  /// Why the file did not open, or Success
  ResultCode GetError() const { return m_error; }

  /// Release the FD so that it is not automatically closed.
  Fd Release();
  Fd Get() const { return m_fd; }

  /// Whether all count elements were read or written
  template <typename T>
  bool Read(T* ptr, size_t count) const;
  template <typename T>
  bool Write(const T* ptr, size_t count) const;

  /// Whether the file offset moved
  bool Seek(u32 offset, SeekMode mode) const;
  /// The file's size, which a valid handle always has
  u32 GetSize() const;

private:
  FileSystem* m_fs;
  Fd m_fd;
  bool m_has_fd;  // cleared once released or moved from
  ResultCode m_error;
};

class FileSystem
{
public:
  /// The host's file system, rooted at root_path, as the NAND.
  ///
  /// Ignores metadata like permissions, attributes and various checks and also
  /// sometimes returns wrong information because metadata is not available.
  explicit FileSystem(const char* root_path);
  ~FileSystem();

  void DoState(struct pointer_wrap* p);

  /// Format the file system.
  ResultCode Format(Uid uid);

  /// Get a file descriptor for accessing a file. The FD will be automatically closed after use.
  /// The handle tests false, with the reason in GetError(), when the file did not open.
  FileHandle OpenFile(Uid uid, Gid gid, const char* path, Mode mode);
  /// Create a file if it doesn't exist and open it in read/write mode.
  FileHandle CreateAndOpenFile(Uid uid, Gid gid, const char* path, Modes modes);
  /// Close a file descriptor.
  ResultCode Close(Fd fd);
  /// Read `size` bytes from the file descriptor, giving the number of bytes read.
  ResultCode ReadBytesFromFile(Fd fd, u8* ptr, u32 size, u32* bytes_read);
  /// Write `size` bytes to the file descriptor, giving the number of bytes written.
  ResultCode WriteBytesToFile(Fd fd, const u8* ptr, u32 size, u32* bytes_written);
  /// Reposition the file offset for a file descriptor, giving the new offset.
  ResultCode SeekFile(Fd fd, u32 offset, SeekMode mode, u32* new_offset);
  /// Get status for a file descriptor into out, which is left alone on failure.
  /// Guaranteed to succeed for a valid file descriptor.
  ResultCode GetFileStatus(Fd fd, FileStatus* out);

  /// Create a file with the specified path and metadata.
  ResultCode CreateFile(Uid caller_uid, Gid caller_gid, const char* path, FileAttribute attribute,
                        Modes modes);
  /// Create a directory with the specified path and metadata.
  ResultCode CreateDirectory(Uid caller_uid, Gid caller_gid, const char* path,
                             FileAttribute attribute, Modes modes);

  /// Create any parent directories for a path with the specified metadata.
  /// Example: "/a/b" to create directory /a; "/a/b/" to create directories /a and /a/b
  ResultCode CreateFullPath(Uid caller_uid, Gid caller_gid, const char* path,
                            FileAttribute attribute, Modes modes);

  /// Delete a file or directory with the specified path.
  ResultCode Delete(Uid caller_uid, Gid caller_gid, const char* path);
  /// Rename a file or directory with the specified path.
  ResultCode Rename(Uid caller_uid, Gid caller_gid, const char* old_path, const char* new_path);

  /// List the children of a directory (non-recursively).
  /// The list is left empty on failure.
  ResultCode ReadDirectory(Uid caller_uid, Gid caller_gid, const char* path, DirectoryList* list);

  /// Get metadata about a file into out, which is left alone on failure.
  ResultCode GetMetadata(Uid caller_uid, Gid caller_gid, const char* path, Metadata* out);
  /// Set metadata for a file.
  ResultCode SetMetadata(Uid caller_uid, const char* path, Uid uid, Gid gid,
                         FileAttribute attribute, Modes modes);

  /// Get usage information about the NAND (block size, cluster and inode counts).
  ResultCode GetNandStats(NandStats* out);
  /// Get usage information about a directory (used cluster and inode counts).
  ResultCode GetDirectoryStats(const char* path, DirectoryStats* out);

  /// Like GetDirectoryStats() but not limited to the actual 512 MB NAND limit.
  ResultCode GetExtendedDirectoryStats(const char* path, ExtendedDirectoryStats* out);

protected:
  /// Savestated files go through a buffer of this size, given to the directory walks below.
  static constexpr u32 STATE_CHUNK_SIZE = 65536;
  void DoStateWriteOrMeasure(struct pointer_wrap* p, const char* directory_path, u8* buffer);
  void DoStateRead(struct pointer_wrap* p, const char* directory_path, u8* buffer);

private:
  struct FstEntry
  {
    bool CheckPermission(Uid uid, Gid gid, Mode requested_mode) const;
    // A path's components are not limited to a filename's length; fst.bin keeps 12 characters
    char name[MaxPathLength + 1];
    Metadata data;
    /// Children of this FST entry, owned. Only valid for directories.
    ///
    /// An array rather than a list because iterating over children happens a lot more often
    /// than removals. Newly created entries are added at the end; it grows by doubling.
    FstEntry* children;
    u32 child_count;
    u32 child_capacity;
  };
  // Frees entry's children, and theirs, leaving it without any
  static void FreeFstChildren(FstEntry* entry);
  // A zeroed child at the end of parent's children, or nullptr when out of memory; it may move
  // the other children
  static FstEntry* AddFstChild(FstEntry* parent);
  // Removes and frees parent's child at index
  static void RemoveFstChild(FstEntry* parent, u32 index);
  static FstEntry* FindFstChild(FstEntry* parent, const char* name);

  enum
  {
    // Longer than any path the FS takes: a longer one does not open.
    HANDLE_PATH_SIZE = 256,
    // A host path: the root and an escaped Wii path.
    HOST_PATH_SIZE = 2048
  };

  struct Handle
  {
    bool opened = false;
    Mode mode = Mode::None;
    char wii_path[HANDLE_PATH_SIZE] = {};
    /// index into m_host_files, -1 when none
    int host_file = -1;
    u32 file_offset = 0;
  };
  /// One host file shared by every guest handle open on the same path, so all
  /// accesses to it are strongly ordered like on the Wii.
  struct HostFile
  {
    RFILE* file = nullptr;
    char host_path[HOST_PATH_SIZE] = {};
    u32 refs = 0;
  };
  enum
  {
    NUM_HANDLES = 16
  };
  Handle* AssignFreeHandle();
  RFILE* GetHostFile(const Handle* handle);
  void CloseHandle(Handle* handle);
  void CloseAllHandles();
  Handle* GetHandleFromFd(Fd fd);
  Fd ConvertHandleToFd(const Handle* handle) const;

  // Writes the host path of wii_path to out; returns false when it does not fit.
  bool BuildFilename(const char* wii_path, char* out, size_t out_size) const;
  int OpenHostFile(const char* host_path);
  void ReleaseHostFile(int index);

  ResultCode CreateFileOrDirectory(Uid uid, Gid gid, const char* path, FileAttribute attribute,
                                   Modes modes, bool is_file);
  bool IsFileOpened(const char* path) const;
  bool IsDirectoryInUse(const char* path) const;

  // root/fst.bin, then ".xxx" for the file it is written to first when temp is set
  bool BuildFstFilePath(char* out, size_t out_size, bool temp) const;
  void ResetFst();
  void LoadFst();
  void SaveFst();
  /// Get the FST entry for a file (or directory).
  /// Automatically creates fallback entries for parents if they do not exist.
  /// Returns nullptr if the path is invalid or the file does not exist.
  FstEntry* GetFstEntryForPath(const char* path);

  /// FST entry for the filesystem root.
  ///
  /// Note that unlike a real Wii's FST, ours is the single source of truth only for
  /// filesystem metadata and ordering. File existence must be checked by querying
  /// the host filesystem.
  /// The reasons for this design are twofold: existing users do not have a FST
  /// and we do not want FS to break if the user adds or removes files in their
  /// filesystem root manually.
  FstEntry m_root_entry{};  // its children are freed with the file system
  char* m_root_path = nullptr;  // owned, without a trailing separator
  HostFile m_host_files[NUM_HANDLES];
  Handle m_handles[NUM_HANDLES];
};

template <typename T>
bool FileHandle::Read(T* ptr, size_t count) const
{
  const u32 size = static_cast<u32>(sizeof(T) * count);
  u32 bytes = 0;
  return m_fs->ReadBytesFromFile(m_fd, reinterpret_cast<u8*>(ptr), size, &bytes) ==
             ResultCode::Success &&
         bytes == size;
}

template <typename T>
bool FileHandle::Write(const T* ptr, size_t count) const
{
  u32 bytes = 0;
  return m_fs->WriteBytesToFile(m_fd, reinterpret_cast<const u8*>(ptr),
                                static_cast<u32>(sizeof(T) * count), &bytes) == ResultCode::Success;
}

enum class Location
{
  Configured,
  Session,
};

// Freed with delete
FileSystem* MakeFileSystem(Location location = Location::Session);

/// Convert a FS result code to an IOS error code.
IOS::HLE::ReturnCode ConvertResult(ResultCode code);

}  // namespace FS
}  // namespace IOS::HLE
