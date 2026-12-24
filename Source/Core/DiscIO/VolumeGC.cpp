// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "DiscIO/VolumeGC.h"

#include <cinttypes>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"

#include "DiscIO/Blob.h"
#include "DiscIO/DiscExtractor.h"
#include "DiscIO/DiscUtils.h"
#include "DiscIO/Enums.h"
#include "DiscIO/Filesystem.h"
#include "DiscIO/Volume.h"

namespace DiscIO
{
VolumeGC::VolumeGC(BlobReader* reader)
    : VolumeDisc(VolumeKind::GC), m_reader(reader), m_is_triforce(false),
      m_file_system(this, PARTITION_NONE)
{
  ASSERT(m_reader);

  constexpr u32 BTID_MAGIC = 0x44495442;
  auto tmp_fs = GetFileSystem(PARTITION_NONE);
  if (tmp_fs)
  {
    FileInfo file_info;
    if (!tmp_fs->FindFileInfo("boot.id", &file_info))
      return;
    const u64 file_size = ReadFile(*this, PARTITION_NONE, &file_info,
                                   reinterpret_cast<u8*>(&m_triforce_header), sizeof(BootID));
    if (file_size >= 4 && m_triforce_header.magic == BTID_MAGIC)
    {
      m_is_triforce = true;
    }
  }
}

VolumeGC::~VolumeGC()
{
  DestroyBlobReader(m_reader);
}

bool VolumeGC::Read(u64 offset, u64 length, u8* buffer, const Partition& partition) const
{
  if (partition != PARTITION_NONE)
    return false;

  return m_reader->Read(offset, length, buffer);
}

const u8* VolumeGC::View(u64 offset, u64 length, const Partition& partition) const
{
  return partition == PARTITION_NONE ? m_reader->View(offset, length) : nullptr;
}

void VolumeGC::Prefetch(u64 offset, u64 length, const Partition& partition) const
{
  if (partition == PARTITION_NONE)
    m_reader->Prefetch(offset, length);
}

const FileSystem* VolumeGC::GetFileSystem(const Partition& partition) const
{
  // nullptr when it could not be read
  return m_file_system.IsValid() ? &m_file_system : nullptr;
}

std::string VolumeGC::GetGameTDBID(const Partition& partition) const
{
  // Datel discs for the GameCube can have one of two different game IDs:
  //
  // 1: GNHE5d. (Yes, with a lowercase d.) This game ID is used not only for
  // all kinds of Datel discs, but also for the licensed release NHL Hitz 2002.
  //
  // 2: DTLX01. This game ID is used for a few late Datel releases. Both Action Replay
  // and FreeLoader are known to have been released under this game ID.
  //
  // Since no game ID used for Datel discs uniquely represents one product,
  // never use the game ID of a Datel disc for looking up the title or cover art.
  if (IsDatelDisc())
    return "";

  // Normal case. Just return the usual game ID.
  return GetGameID(partition);
}

disc_region_t VolumeGC::GetRegion() const
{
  if (m_is_triforce)
  {
    switch (m_triforce_header.region_flags & 0x000000FF)
    {
    default:
    case 0x02:  // JAPAN
    case 0x08:  // ASIA
      return DISC_REGION_NTSC_J;
    case 0x0E:  // USA
      return DISC_REGION_NTSC_U;
    case 0x0C:  // EXPORT
      return DISC_REGION_PAL;
    }
  }

  u32 region_code;
  if (!m_reader->ReadSwapped<u32>(0x458, &region_code))
    return DISC_REGION_UNKNOWN;
  return RegionCodeToRegion(region_code);
}

BlobType VolumeGC::GetBlobType() const
{
  return m_reader->GetBlobType();
}

u64 VolumeGC::GetDataSize() const
{
  return m_reader->GetDataSize();
}

DataSizeType VolumeGC::GetDataSizeType() const
{
  return m_reader->GetDataSizeType();
}

u64 VolumeGC::GetRawSize() const
{
  return m_reader->GetRawSize();
}

const BlobReader& VolumeGC::GetBlobReader() const
{
  return *m_reader;
}

disc_platform_t VolumeGC::GetVolumeType() const
{
  if (m_is_triforce)
    return DISC_PLATFORM_TRIFORCE;
  else
    return DISC_PLATFORM_GAMECUBE_DISC;
}

bool VolumeGC::IsDatelDisc() const
{
  u64 dol_offset;
  return GetGameID() == "DTLX01" || !GetBootDOLOffset(*this, PARTITION_NONE, &dol_offset);
}

}  // namespace DiscIO
