// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "Common/CommonTypes.h"
#include "DiscIO/Enums.h"
#include "DiscIO/Filesystem.h"
#include "DiscIO/Volume.h"
#include "DiscIO/VolumeDisc.h"

namespace DiscIO
{
class BlobReader;
enum class BlobType;
class FileSystem;

class VolumeGC final : public VolumeDisc
{
public:
  // takes reader
  VolumeGC(BlobReader* reader);
  VolumeGC(const VolumeGC&) = delete;
  VolumeGC& operator=(const VolumeGC&) = delete;
  ~VolumeGC();
  bool Read(u64 offset, u64 length, u8* buffer, const Partition& partition = PARTITION_NONE) const;
  const u8* View(u64 offset, u64 length, const Partition& partition) const;
  void Prefetch(u64 offset, u64 length, const Partition& partition) const;
  const FileSystem* GetFileSystem(const Partition& partition = PARTITION_NONE) const;
  std::string GetGameTDBID(const Partition& partition = PARTITION_NONE) const;

  disc_platform_t GetVolumeType() const;
  bool IsDatelDisc() const;
  disc_region_t GetRegion() const;
  BlobType GetBlobType() const;
  u64 GetDataSize() const;
  DataSizeType GetDataSizeType() const;
  u64 GetRawSize() const;
  const BlobReader& GetBlobReader() const;

  const BootID* GetTriforceBootID() const { return &m_triforce_header; }

private:
  // Volume reaches the functions it has of its own here
  friend class Volume;

  BlobReader* m_reader;  // owned

  // Set before the file system is read, which asks for the volume type
  bool m_is_triforce;

  // Read when the volume is made, after m_reader and m_is_triforce
  FileSystem m_file_system;

  BootID m_triforce_header;
};

}  // namespace DiscIO
