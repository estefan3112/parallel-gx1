// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <compare>
#include <limits>
#include <map>
#include <memory>
#include <string>

#include "Common/CommonTypes.h"
#include "Common/Swap.h"
#include "Core/IOS/ES/Formats.h"
#include "DiscIO/Enums.h"
#include "DiscIO/VolumeC.h"

namespace DiscIO
{
class BlobReader;
enum class BlobType;
enum class DataSizeType;
class FileSystem;
class VolumeDisc;
class VolumeWAD;

struct Partition final
{
  constexpr Partition() = default;
  constexpr explicit Partition(u64 offset_) : offset(offset_) {}
  constexpr bool operator==(const Partition& other) const { return offset == other.offset; }
  constexpr auto operator<=>(const Partition other) const { return offset <=> other.offset; }
  u64 offset{std::numeric_limits<u64>::max()};
};

constexpr Partition PARTITION_NONE(std::numeric_limits<u64>::max() - 1);

// The class a Volume is
enum class VolumeKind : u8
{
  GC,
  Wii,
  WAD,
};

// A GameCube or Wii disc (VolumeGC, VolumeWii, both a VolumeDisc) or a WAD (VolumeWAD). Which one
// is noted when it is made, and its functions go to that class through a branch on that, not a
// table of virtual functions; the ones with a default here go to it only where it has its own.
// One is owned through a plain pointer and freed with DestroyVolume, as the class it is.
class Volume
{
public:
  Volume(const Volume&) = delete;
  Volume& operator=(const Volume&) = delete;

  VolumeKind GetKind() const { return m_kind; }

  bool Read(u64 offset, u64 length, u8* buffer, const Partition& partition) const;
  // What Read() would put in buffer, lent from the image instead, valid while this volume
  // lives; nullptr when it cannot be lent (compressed, encrypted or assembled images).
  // Thread-safe.
  const u8* View(u64 offset, u64 length, const Partition& partition) const;
  // Asks the OS to start reading what View() lends; returns at once.
  void Prefetch(u64 offset, u64 length, const Partition& partition) const;
  // Each false, leaving out alone, when the read fails
  template <typename T>
  bool ReadSwapped(u64 offset, const Partition& partition, T* out) const
  {
    T temp;
    if (!Read(offset, sizeof(T), reinterpret_cast<u8*>(&temp), partition))
      return false;
    common_swap_bytes(&temp, sizeof(T));
    *out = temp;
    return true;
  }
  bool ReadSwappedAndShifted(u64 offset, const Partition& partition, u64* out) const
  {
    u32 temp;
    if (!ReadSwapped<u32>(offset, partition, &temp))
      return false;
    *out = static_cast<u64>(temp) << GetOffsetShift();
    return true;
  }

  bool HasWiiHashes() const;
  size_t GetPartitionCount() const;
  // PARTITION_NONE past the last one
  Partition GetPartition(size_t index) const;
  Partition GetGamePartition() const;
  // False when the volume has no title ID
  bool GetTitleID(u64* title_id) const { return GetTitleID(GetGamePartition(), title_id); }
  bool GetTitleID(const Partition& partition, u64* title_id) const;
  const IOS::ES::TicketReader& GetTicket(const Partition& partition) const;
  const IOS::ES::TMDReader& GetTMD(const Partition& partition) const;
  // The partition's certificate chain and its size, or nullptr and 0 when it has none
  const u8* GetCertificateChain(const Partition& partition, size_t* size) const;
  // Where the content with this index lies, padded to 0x40 bytes; false when there is none
  bool GetContentLocation(u16 index, u64* offset, u64* size) const;
  bool CheckContentIntegrity(const IOS::ES::Content& content, const u8* encrypted_data,
                             size_t encrypted_size, const IOS::ES::TicketReader& ticket) const;
  IOS::ES::TicketReader GetTicketWithFixedCommonKey() const;
  // Returns a non-owning pointer. Returns nullptr if the file system couldn't be read.
  const FileSystem* GetFileSystem(const Partition& partition) const;
  u64 PartitionOffsetToRawOffset(u64 offset, const Partition& partition) const;
  std::string GetGameID(const Partition& partition = PARTITION_NONE) const;
  std::string GetGameTDBID(const Partition& partition = PARTITION_NONE) const;
  std::string GetMakerID(const Partition& partition = PARTITION_NONE) const;
  // False when the volume has no revision
  bool GetRevision(const Partition& partition, u16* revision) const;
  disc_platform_t GetVolumeType() const;
  bool IsDatelDisc() const;
  bool IsNKit() const;
  disc_region_t GetRegion() const;
  disc_country_t GetCountry(const Partition& partition = PARTITION_NONE) const;
  u32 GetSimulatedMemorySize() const;
  BlobType GetBlobType() const;
  // Size of virtual disc (may be inaccurate depending on the blob type)
  u64 GetDataSize() const;
  DataSizeType GetDataSizeType() const;
  // Size on disc (compressed size)
  u64 GetRawSize() const;
  const BlobReader& GetBlobReader() const;

protected:
  explicit Volume(VolumeKind kind) : m_kind(kind) {}
  // not virtual: DestroyVolume destroys a volume as the class it is
  ~Volume() = default;

  static std::string FilterGameID(const char* data, size_t size);

  // the shift of offsets in the disc's headers: the Wii's own, 0 elsewhere
  u32 GetOffsetShift() const;

  static constexpr size_t NUMBER_OF_LANGUAGES = 10;
  static constexpr size_t NAME_CHARS_LENGTH = 42;
  static constexpr size_t NAME_BYTES_LENGTH = NAME_CHARS_LENGTH * sizeof(char16_t);
  static constexpr size_t NAMES_TOTAL_CHARS = NAME_CHARS_LENGTH * NUMBER_OF_LANGUAGES;
  static constexpr size_t NAMES_TOTAL_BYTES = NAME_BYTES_LENGTH * NUMBER_OF_LANGUAGES;

  static const IOS::ES::TicketReader INVALID_TICKET;
  static const IOS::ES::TMDReader INVALID_TMD;

private:
  const VolumeKind m_kind;
};

// Destroys a volume as the class it is and frees it; nullptr does nothing.
void DestroyVolume(Volume* volume);

// A volume made is the caller's, freed with DestroyVolume; nullptr if none could be. These take
// the reader they are given, a volume made or not.
VolumeDisc* CreateDisc(BlobReader* reader);
VolumeDisc* CreateDisc(const char* path);
// This version enables caching when the "Load Games into Memory" setting is enabled.
VolumeDisc* CreateDiscForCore(const char* path);

VolumeWAD* CreateWAD(BlobReader* reader);
VolumeWAD* CreateWAD(const char* path);
Volume* CreateVolume(BlobReader* reader);

// A volume as C (VolumeC.h) has it, and back
inline disc_volume_t* ToC(Volume* volume)
{
  return reinterpret_cast<disc_volume_t*>(volume);
}
inline Volume* FromC(disc_volume_t* volume)
{
  return reinterpret_cast<Volume*>(volume);
}
inline const Volume* FromC(const disc_volume_t* volume)
{
  return reinterpret_cast<const Volume*>(volume);
}

}  // namespace DiscIO
