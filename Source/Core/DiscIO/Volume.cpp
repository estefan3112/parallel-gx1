// Copyright 2009 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "DiscIO/Volume.h"

#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>

#include "Common/CommonTypes.h"
#include "Common/StringUtil.h"

#include "Core/Config/MainSettings.h"
#include "Core/IOS/ES/Formats.h"

#include "DiscIO/Blob.h"
#include "DiscIO/CachedBlob.h"
#include "DiscIO/DiscUtils.h"
#include "DiscIO/Enums.h"
#include "DiscIO/VolumeDisc.h"
#include "DiscIO/VolumeGC.h"
#include "DiscIO/VolumeWad.h"
#include "DiscIO/VolumeWii.h"

namespace DiscIO
{
const IOS::ES::TicketReader Volume::INVALID_TICKET{};
const IOS::ES::TMDReader Volume::INVALID_TMD{};

// f called with the volume as the class it is
template <typename V, typename F>
static decltype(auto) AsOwnClass(V* volume, F&& f)
{
  constexpr bool is_const = std::is_const_v<V>;
  switch (volume->GetKind())
  {
  case VolumeKind::GC:
    return f(static_cast<std::conditional_t<is_const, const VolumeGC*, VolumeGC*>>(volume));
  case VolumeKind::Wii:
    return f(static_cast<std::conditional_t<is_const, const VolumeWii*, VolumeWii*>>(volume));
  case VolumeKind::WAD:
  default:
    return f(static_cast<std::conditional_t<is_const, const VolumeWAD*, VolumeWAD*>>(volume));
  }
}

// Whether a class has its own Name rather than Volume's default
#define HAS_OWN(cls, Name)                                                                         \
  (!std::is_same_v<decltype(&std::remove_cv_t<cls>::Name), decltype(&Volume::Name)>)

void DestroyVolume(Volume* volume)
{
  if (!volume)
    return;
  AsOwnClass(volume, [](auto* v) { delete v; });
}

bool Volume::Read(u64 offset, u64 length, u8* buffer, const Partition& partition) const
{
  return AsOwnClass(this, [&](auto* v) { return v->Read(offset, length, buffer, partition); });
}

const u8* Volume::View(u64 offset, u64 length, const Partition& partition) const
{
  return AsOwnClass(this, [&](auto* v) -> const u8* {
    using Cls = std::remove_cv_t<std::remove_pointer_t<decltype(v)>>;
    if constexpr (HAS_OWN(Cls, View))
      return v->View(offset, length, partition);
    else
      return nullptr;
  });
}

void Volume::Prefetch(u64 offset, u64 length, const Partition& partition) const
{
  AsOwnClass(this, [&](auto* v) {
    using Cls = std::remove_cv_t<std::remove_pointer_t<decltype(v)>>;
    if constexpr (HAS_OWN(Cls, Prefetch))
      v->Prefetch(offset, length, partition);
  });
}

// these have a default here, which a class without its own has
#define DEFAULTED(type, Name, params, args, default_value)                                         \
  type Volume::Name params const                                                                   \
  {                                                                                                \
    return AsOwnClass(this, [&](auto* v) -> type {                                                 \
      using Cls = std::remove_cv_t<std::remove_pointer_t<decltype(v)>>;                            \
      if constexpr (HAS_OWN(Cls, Name))                                                            \
        return v->Name args;                                                                       \
      else                                                                                         \
        return default_value;                                                                      \
    });                                                                                            \
  }

DEFAULTED(bool, HasWiiHashes, (), (), false)
DEFAULTED(size_t, GetPartitionCount, (), (), 0)
DEFAULTED(Partition, GetPartition, (size_t index), (index), PARTITION_NONE)
DEFAULTED(Partition, GetGamePartition, (), (), PARTITION_NONE)
DEFAULTED(const IOS::ES::TicketReader&, GetTicket, (const Partition& partition), (partition),
          INVALID_TICKET)
DEFAULTED(const IOS::ES::TMDReader&, GetTMD, (const Partition& partition), (partition), INVALID_TMD)
const u8* Volume::GetCertificateChain(const Partition& partition, size_t* size) const
{
  *size = 0;
  return AsOwnClass(this, [&](auto* v) -> const u8* {
    using Cls = std::remove_cv_t<std::remove_pointer_t<decltype(v)>>;
    if constexpr (HAS_OWN(Cls, GetCertificateChain))
      return v->GetCertificateChain(partition, size);
    else
      return nullptr;
  });
}
DEFAULTED(bool, GetContentLocation, (u16 index, u64* offset, u64* size), (index, offset, size),
          false)
DEFAULTED(bool, CheckContentIntegrity,
          (const es_content_t& content, const u8* encrypted_data, size_t encrypted_size,
           const IOS::ES::TicketReader& ticket),
          (content, encrypted_data, encrypted_size, ticket), false)
DEFAULTED(u64, PartitionOffsetToRawOffset, (u64 offset, const Partition& partition),
          (offset, partition), offset)

#undef DEFAULTED

// these every class has
#define OWN(type, Name, params, args)                                                              \
  type Volume::Name params const                                                                   \
  {                                                                                                \
    return AsOwnClass(this, [&](auto* v) -> type { return v->Name args; });                        \
  }

OWN(const FileSystem*, GetFileSystem, (const Partition& partition), (partition))
OWN(std::string, GetGameID, (const Partition& partition), (partition))
OWN(std::string, GetGameTDBID, (const Partition& partition), (partition))
OWN(std::string, GetMakerID, (const Partition& partition), (partition))
OWN(bool, GetRevision, (const Partition& partition, u16* revision), (partition, revision))
OWN(disc_platform_t, GetVolumeType, (), ())
OWN(bool, IsDatelDisc, (), ())
OWN(bool, IsNKit, (), ())
OWN(disc_region_t, GetRegion, (), ())
OWN(disc_country_t, GetCountry, (const Partition& partition), (partition))
OWN(u32, GetSimulatedMemorySize, (), ())
OWN(BlobType, GetBlobType, (), ())
OWN(u64, GetDataSize, (), ())
OWN(DataSizeType, GetDataSizeType, (), ())
OWN(u64, GetRawSize, (), ())
OWN(const BlobReader&, GetBlobReader, (), ())

#undef OWN

// overloaded, so named here by class: the Wii disc and the WAD have their own
bool Volume::GetTitleID(const Partition& partition, u64* title_id) const
{
  switch (m_kind)
  {
  case VolumeKind::Wii:
    return static_cast<const VolumeWii*>(this)->GetTitleID(partition, title_id);
  case VolumeKind::WAD:
    return static_cast<const VolumeWAD*>(this)->GetTitleID(partition, title_id);
  default:
    return false;
  }
}

u32 Volume::GetOffsetShift() const
{
  if (m_kind != VolumeKind::Wii)
    return 0;
  return static_cast<const VolumeWii*>(this)->GetOffsetShift();
}

std::string Volume::FilterGameID(const char* data, size_t size)
{
  std::string string(data, size);

  // We don't want game IDs to contain characters that are unprintable or might cause path
  // traversal. Game IDs normally only contain ASCII uppercase letters and numbers,
  // but GNHE5d contains a lowercase letter, so let's allow all ASCII letters and numbers.
  for (char& c : string)
  {
    if (!common_char_is_alnum(c))
      c = '-';
  }

  return string;
}

// A volume over reader, which it takes (reader is then nullptr), adapted by reader_adapter_factory;
// nullptr with reader left as it is when it is not a disc.
template <typename T = std::identity>
static VolumeDisc* TryCreateDisc(BlobReader*& reader, const T& reader_adapter_factory = {})
{
  if (!reader)
    return nullptr;

  // `reader_adapter_factory` is used *after* successful magic word read.
  // This prevents `CachedBlobReader` from showing warnings when failing to scrub a .dol file.

  u32 magic;
  if (reader->ReadSwapped<u32>(0x18, &magic) && magic == WII_DISC_MAGIC)
  {
    BlobReader* const taken = reader;
    reader = nullptr;
    return new VolumeWii(reader_adapter_factory(taken));
  }

  if (reader->ReadSwapped<u32>(0x1C, &magic) && magic == GAMECUBE_DISC_MAGIC)
  {
    BlobReader* const taken = reader;
    reader = nullptr;
    return new VolumeGC(reader_adapter_factory(taken));
  }

  // No known magic words found
  return nullptr;
}

VolumeDisc* CreateDisc(BlobReader* reader)
{
  VolumeDisc* disc = TryCreateDisc(reader);
  DestroyBlobReader(reader);
  return disc;
}

VolumeDisc* CreateDisc(const char* path)
{
  return CreateDisc(CreateBlobReader(path));
}

VolumeDisc* CreateDiscForCore(const char* path)
{
  BlobReader* reader = CreateBlobReader(path);

  VolumeDisc* disc = config_get_bool(&MAIN_LOAD_GAME_INTO_MEMORY) ?
                         TryCreateDisc(reader, CreateScrubbingCachedBlobReader) :
                         TryCreateDisc(reader);
  DestroyBlobReader(reader);
  return disc;
}

// As TryCreateDisc
static VolumeWAD* TryCreateWAD(BlobReader*& reader)
{
  if (!reader)
    return nullptr;

  // Check for WAD
  // 0x206962 for boot2 wads
  u32 wad_magic;
  if (reader->ReadSwapped<u32>(0x02, &wad_magic) &&
      (wad_magic == u32(0x00204973) || wad_magic == u32(0x00206962)))
  {
    BlobReader* const taken = reader;
    reader = nullptr;
    return new VolumeWAD(taken);
  }

  // No known magic words found
  return nullptr;
}

VolumeWAD* CreateWAD(BlobReader* reader)
{
  VolumeWAD* wad = TryCreateWAD(reader);
  DestroyBlobReader(reader);
  return wad;
}

VolumeWAD* CreateWAD(const char* path)
{
  return CreateWAD(CreateBlobReader(path));
}

Volume* CreateVolume(BlobReader* reader)
{
  VolumeDisc* disc = TryCreateDisc(reader);
  if (disc)
    return disc;

  VolumeWAD* wad = TryCreateWAD(reader);
  DestroyBlobReader(reader);
  if (wad)
    return wad;

  return nullptr;
}
}  // namespace DiscIO

disc_volume_t* disc_volume_open_disc(const char* path)
{
  return DiscIO::ToC(DiscIO::CreateDiscForCore(path));
}

disc_volume_t* disc_volume_open_wad(const char* path)
{
  return DiscIO::ToC(DiscIO::CreateWAD(path));
}

void disc_volume_close(disc_volume_t* volume)
{
  DiscIO::DestroyVolume(DiscIO::FromC(volume));
}

disc_region_t disc_volume_region(const disc_volume_t* volume)
{
  return DiscIO::FromC(volume)->GetRegion();
}

disc_platform_t disc_volume_platform(const disc_volume_t* volume)
{
  return DiscIO::FromC(volume)->GetVolumeType();
}

void disc_volume_game_id(const disc_volume_t* volume, char* out, size_t size)
{
  const std::string id = DiscIO::FromC(volume)->GetGameID();
  std::snprintf(out, size, "%s", id.c_str());
}

bool disc_volume_title_id(const disc_volume_t* volume, uint64_t partition, uint64_t* title_id)
{
  return DiscIO::FromC(volume)->GetTitleID(DiscIO::Partition(partition), title_id);
}

const es_blob_t* disc_volume_tmd(const disc_volume_t* volume, uint64_t partition)
{
  return &static_cast<const es_blob_t&>(
      DiscIO::FromC(volume)->GetTMD(DiscIO::Partition(partition)));
}

const es_blob_t* disc_volume_ticket(const disc_volume_t* volume, uint64_t partition)
{
  return &static_cast<const es_blob_t&>(
      DiscIO::FromC(volume)->GetTicket(DiscIO::Partition(partition)));
}

bool disc_volume_is_datel(const disc_volume_t* volume)
{
  return DiscIO::FromC(volume)->IsDatelDisc();
}

bool disc_volume_is_directory(const disc_volume_t* volume)
{
  return DiscIO::FromC(volume)->GetBlobType() == DiscIO::BlobType::DIRECTORY;
}

uint64_t disc_volume_data_size(const disc_volume_t* volume, bool* accurate)
{
  *accurate = DiscIO::FromC(volume)->GetDataSizeType() == DiscIO::DataSizeType::Accurate;
  return DiscIO::FromC(volume)->GetDataSize();
}

uint64_t disc_volume_biggest_offset(const disc_volume_t* volume)
{
  return DiscIO::GetBiggestReferencedOffset(*DiscIO::FromC(volume));
}

bool disc_volume_has_large_blocks(const disc_volume_t* volume)
{
  const DiscIO::BlobReader& blob = DiscIO::FromC(volume)->GetBlobReader();
  return !blob.HasFastRandomAccessInBlock() && blob.GetBlockSize() > 0x200000;
}

bool disc_volume_read(const disc_volume_t* volume, uint64_t partition, uint64_t offset,
                      uint64_t length, uint8_t* data)
{
  return DiscIO::FromC(volume)->Read(offset, length, data, DiscIO::Partition(partition));
}

const uint8_t* disc_volume_view(const disc_volume_t* volume, uint64_t partition, uint64_t offset,
                                uint64_t length)
{
  return DiscIO::FromC(volume)->View(offset, length, DiscIO::Partition(partition));
}

void disc_volume_prefetch(const disc_volume_t* volume, uint64_t partition, uint64_t offset,
                          uint64_t length)
{
  DiscIO::FromC(volume)->Prefetch(offset, length, DiscIO::Partition(partition));
}

bool disc_volume_has_wii_hashes(const disc_volume_t* volume)
{
  return DiscIO::FromC(volume)->HasWiiHashes();
}

uint64_t disc_volume_raw_offset(const disc_volume_t* volume, uint64_t partition, uint64_t offset)
{
  return DiscIO::FromC(volume)->PartitionOffsetToRawOffset(offset, DiscIO::Partition(partition));
}

bool disc_volume_file_at(const disc_volume_t* volume, uint64_t partition, uint64_t offset,
                         uint64_t* file_offset, uint32_t* file_size, char* path, size_t path_size)
{
  const DiscIO::FileSystem* const file_system =
      DiscIO::FromC(volume)->GetFileSystem(DiscIO::Partition(partition));
  DiscIO::FileInfo file_info;
  if (!file_system || !file_system->FindFileInfo(offset, &file_info))
    return false;
  *file_offset = file_info.GetOffset();
  *file_size = file_info.GetSize();
  std::snprintf(path, path_size, "%s", file_info.GetPath().c_str());
  return true;
}

static const DiscIO::VolumeWAD* FromCWAD(const disc_volume_t* wad)
{
  return static_cast<const DiscIO::VolumeWAD*>(DiscIO::FromC(wad));
}

const es_blob_t* disc_wad_tmd(const disc_volume_t* wad)
{
  return &static_cast<const es_blob_t&>(FromCWAD(wad)->GetTMD());
}

void disc_wad_ticket(const disc_volume_t* wad, es_blob_t* ticket)
{
  IOS::ES::TicketReader fixed = FromCWAD(wad)->GetTicketWithFixedCommonKey();
  es_blob_free(ticket);
  *ticket = *fixed.GetBlob();
  *fixed.GetBlob() = {};
}

const uint8_t* disc_wad_certs(const disc_volume_t* wad, size_t* size)
{
  return FromCWAD(wad)->GetCertificateChain(DiscIO::PARTITION_NONE, size);
}

bool disc_wad_content_location(const disc_volume_t* wad, uint16_t index, uint64_t* offset,
                               uint64_t* size)
{
  return FromCWAD(wad)->GetContentLocation(index, offset, size);
}

bool disc_wad_read(const disc_volume_t* wad, uint64_t offset, uint64_t size, uint8_t* data)
{
  return FromCWAD(wad)->Read(offset, size, data);
}
