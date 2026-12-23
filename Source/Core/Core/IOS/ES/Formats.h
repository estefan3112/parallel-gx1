// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Utilities to manipulate files and formats from the Wii's ES module: tickets,
// TMD, and other title informations.

#pragma once

#include <cstddef>
#include <memory>
#include <string>

#include "Common/CommonTypes.h"
#include "Core/IOS/Device.h"
#include "Core/IOS/IOSC.h"
#include "DiscIO/Enums.h"

struct pointer_wrap;

namespace IOS
{
namespace HLE::FS
{
class FileSystem;
}

namespace ES
{
enum class TitleType : u32
{
  System = 0x00000001,
  Game = 0x00010000,
  Channel = 0x00010001,
  SystemChannel = 0x00010002,
  GameWithChannel = 0x00010004,
  DLC = 0x00010005,
  HiddenChannel = 0x00010008,
};

bool IsTitleType(u64 title_id, TitleType title_type);
bool IsDiscTitle(u64 title_id);
bool IsChannel(u64 title_id);

enum TitleFlags : u32
{
  // All official titles have this flag set.
  TITLE_TYPE_DEFAULT = 0x1,
  // Unknown.
  TITLE_TYPE_0x4 = 0x4,
  // Used for DLC titles.
  TITLE_TYPE_DATA = 0x8,
  // Unknown.
  TITLE_TYPE_0x10 = 0x10,
  // Appears to be used for WFS titles.
  TITLE_TYPE_WFS_MAYBE = 0x20,
  // Unknown.
  TITLE_TYPE_CT = 0x40,
};

#pragma pack(push, 4)
struct TMDHeader
{
  SignatureRSA2048 signature;
  u8 tmd_version;
  u8 ca_crl_version;
  u8 signer_crl_version;
  // This is usually an always 0 padding byte, which is set to 1 on vWii TMDs
  u8 is_vwii;
  u64 ios_id;
  u64 title_id;
  u32 title_flags;
  u16 group_id;
  u16 zero;
  u16 region;
  u8 ratings[16];
  u8 reserved[12];
  u8 ipc_mask[12];
  u8 reserved2[18];
  u32 access_rights;
  u16 title_version;
  u16 num_contents;
  u16 boot_index;
  u16 fill2;
};
static_assert(sizeof(TMDHeader) == 0x1e4, "TMDHeader has the wrong size");
static_assert(offsetof(TMDHeader, ios_id) == 0x184);

struct Content
{
  bool IsShared() const;
  bool IsOptional() const;
  u32 id;
  u16 index;
  u16 type;
  u64 size;
  u8 sha1[20];
};
static_assert(sizeof(Content) == 36, "Content has the wrong size");
bool operator==(const Content&, const Content&);

struct TimeLimit
{
  u32 enabled;
  u32 seconds;
};

struct TicketView
{
  u8 version;
  u64 ticket_id;
  u32 device_id;
  u64 title_id;
  u16 access_mask;
  u32 permitted_title_id;
  u32 permitted_title_mask;
  u8 title_export_allowed;
  u8 common_key_index;
  u8 unknown2[0x30];
  u8 content_access_permissions[0x40];
  TimeLimit time_limits[8];
};
static_assert(sizeof(TicketView) == 0xd8, "TicketView has the wrong size");

// This structure is used for (signed) tickets. Technically, there are other types of tickets
// (RSA4096, ECDSA, ...). However, only RSA2048 tickets have ever been seen and these are also
// the only ticket type that is supported by the Wii's IOS.
struct Ticket
{
  SignatureRSA2048 signature;
  u8 server_public_key[0x3c];
  u8 version;
  u8 ca_crl_version;
  u8 signer_crl_version;
  u8 title_key[0x10];
  u64 ticket_id;
  u32 device_id;
  u64 title_id;
  u16 access_mask;
  u16 ticket_version;
  u32 permitted_title_id;
  u32 permitted_title_mask;
  u8 title_export_allowed;
  u8 common_key_index;
  u8 unknown2[0x30];
  u8 content_access_permissions[0x40];
  TimeLimit time_limits[8];
};
static_assert(sizeof(Ticket) == 0x2A4, "Ticket has the wrong size");

struct V1TicketHeader
{
  u16 version;
  u16 header_size;
  u32 v1_ticket_size;
  u32 section_header_table_offset;
  u16 number_of_section_headers;
  u16 section_header_size;
  u32 flags;
};
static_assert(sizeof(V1TicketHeader) == 0x14, "V1TicketHeader has the wrong size");
#pragma pack(pop)

constexpr u32 MAX_TMD_SIZE = 0x49e4;

class SignedBlobReader
{
public:
  SignedBlobReader() = default;
  // Copies the bytes.
  SignedBlobReader(const u8* bytes, size_t size);
  SignedBlobReader(const SignedBlobReader& other);
  SignedBlobReader(SignedBlobReader&& other) noexcept;
  SignedBlobReader& operator=(const SignedBlobReader& other);
  SignedBlobReader& operator=(SignedBlobReader&& other) noexcept;
  ~SignedBlobReader();

  // The bytes, lent; *size gets how many.
  const u8* GetBytes(size_t* size) const
  {
    *size = m_size;
    return m_bytes;
  }
  // Copies the bytes.
  void SetBytes(const u8* bytes, size_t size);
  // Room for size bytes, to be filled in place - read straight from a file
  // or a disc. What was there up to size is kept. Returns nullptr, with
  // nothing held, when there is no memory.
  u8* ResizeBytes(size_t size);

  /// Get the SHA1 hash for this signed blob (starting at the issuer).
  // out: 20 bytes
  void GetSha1(u8* out) const;

  // Only checks whether the signature data could be parsed. The signature is not verified.
  bool IsSignatureValid() const;

  SignatureType GetSignatureType() const;
  // The signature, lent from the blob; *size gets its size.
  const u8* GetSignatureData(size_t* size) const;
  size_t GetSignatureSize() const;
  // Returns the whole issuer chain.
  // Example: Root-CA00000001 if the blob was signed by CA00000001, which is signed by the Root.
  std::string GetIssuer() const;

  void DoState(struct pointer_wrap* p);

protected:
  u8* m_bytes = nullptr;
  size_t m_size = 0;
};

bool IsValidTMDSize(size_t size);

class TMDReader final : public SignedBlobReader
{
public:
  TMDReader() = default;
  TMDReader(const u8* bytes, size_t size);

  bool IsValid() const;

  // Parts of the TMD without any kind of parsing, written to out, which has
  // GetRawViewSize() bytes. Intended for use by ES.
  size_t GetRawViewSize() const;
  void GetRawView(u8* out) const;

  u16 GetBootIndex() const;
  u64 GetIOSId() const;
  u64 GetTitleId() const;
  u32 GetTitleFlags() const;
  u16 GetTitleVersion() const;
  u16 GetGroupId() const;
  DiscIO::Region GetRegion() const;

  // Constructs a 6-character game ID in the format typically used by Dolphin.
  // If the 6-character game ID would contain non-alphanumeric characters,
  // the title ID converted to 16 hexadecimal digits is returned instead.
  std::string GetGameID() const;

  // Constructs a 4-character game ID in the format typically used by GameTDB.
  // If the 4-character game ID would contain non-alphanumeric characters,
  // the title ID converted to 16 hexadecimal digits is returned instead
  // (a format which GameTDB does not actually use).
  std::string GetGameTDBID() const;

  u16 GetNumContents() const;
  bool GetContent(u16 index, Content* content) const;
  bool FindContentById(u32 id, Content* content) const;
};

class TicketReader final : public SignedBlobReader
{
public:
  TicketReader() = default;
  TicketReader(const u8* bytes, size_t size);

  bool IsValid() const;
  bool IsV1Ticket() const;

  // The ticket with this ID, lent from the blob, *size bytes of it; NULL
  // when there is none.
  const u8* GetRawTicket(u64 ticket_id, size_t* size) const;
  size_t GetNumberOfTickets() const;

  // Returns a "raw" ticket view, without byte swapping. Intended for use from ES.
  // Theoretically, a ticket file can contain one or more tickets. In practice, most (all?)
  // official titles only have one ticket, but IOS *does* have code to handle ticket files with
  // more than just one ticket and generate ticket views for them, so we implement it too.
  // Written to out, which has sizeof(TicketView) bytes.
  void GetRawTicketView(u32 ticket_num, u8* out) const;
  // The view of ticket ticket_num in tickets, read where they lie.
  static void GetRawTicketView(const u8* tickets, u32 ticket_num, u8* out);

  u8 GetVersion() const;
  u32 GetDeviceId() const;
  u32 GetTicketSize() const;
  u64 GetTitleId() const;
  u8 GetCommonKeyIndex() const;
  // Get the decrypted title key.
  // key: 16 bytes
  void GetTitleKey(const HLE::IOSC& iosc, u8* key) const;
  // Same as the above version, but guesses the console type depending on the issuer
  // and constructs a temporary IOSC instance.
  void GetTitleKey(u8* key) const;

  // Infers the console type (retail or devkit) based on the certificate issuer.
  HLE::IOSC::ConsoleType GetConsoleType() const;

  // Deletes a ticket with the given ticket ID from the internal buffer.
  void DeleteTicket(u64 ticket_id);

  // Decrypts the title key field for a "personalised" ticket -- one that is device-specific
  // and has a title key that must be decrypted first.
  HLE::ReturnCode Unpersonalise(HLE::IOSC& iosc);

  // Intended for use before importing fakesigned tickets, which tend to have a high bogus index.
  void OverwriteCommonKeyIndex(u8 index);
};

class SharedContentMap final
{
public:
  explicit SharedContentMap(HLE::FSCore& fs_core);
  ~SharedContentMap();
  SharedContentMap(const SharedContentMap&) = delete;
  SharedContentMap& operator=(const SharedContentMap&) = delete;

  // Writes the path of the shared content with this hash to out; false when there is none or it
  // does not fit. sha1: 20 bytes
  bool GetFilenameFromSHA1(const u8* sha1, char* out, size_t out_size) const;
  // Writes the path of the shared content with this hash to out, reading the map as constructing
  // one does and adding the same ticks; returns false when there is none or it does not fit.
  static bool FindFilename(HLE::FSCore& fs_core, const u8* sha1, char* out, size_t out_size,
                           u64* ticks);
  // Writes the path of the shared content with this hash to out, adding it when it is new;
  // false when out of memory or it does not fit.
  bool AddSharedContent(const u8* sha1, char* out, size_t out_size);
  bool DeleteSharedContent(const u8* sha1);
  size_t GetEntryCount() const { return m_entry_count; }
  // The 20 byte hash of entry index
  const u8* GetHash(size_t index) const;

  u64 GetTicks() const { return m_ticks; }

private:
  bool WriteEntries() const;

  struct Entry;
  // A new entry at the end, or nullptr when out of memory
  Entry* AddEntry();
  u32 m_last_id = 0;
  // Grown by doubling and kept
  Entry* m_entries = nullptr;
  size_t m_entry_count = 0;
  size_t m_entry_capacity = 0;
  HLE::FS::FileSystem* m_fs;  // not owning: the kernel's FS
  u64 m_ticks = 0;
};

class UIDSys final
{
public:
  explicit UIDSys(HLE::FSCore& fs_core);
  ~UIDSys();
  UIDSys(const UIDSys&) = delete;
  UIDSys& operator=(const UIDSys&) = delete;

  u32 GetUIDFromTitle(u64 title_id) const;
  u32 GetOrInsertUIDForTitle(u64 title_id);
  u32 GetNextUID() const;

  u64 GetTicks() const { return m_ticks; }

private:
  HLE::FS::FileSystem* m_fs;  // not owning: the kernel's FS
  // The UIDs and their titles, sorted by UID
  struct Entry
  {
    u32 uid;
    u64 title_id;
  };
  void AddEntry(u32 uid, u64 title_id);
  Entry* m_entries = nullptr;
  u32 m_entry_count = 0;
  u32 m_entry_capacity = 0;
  u64 m_ticks = 0;
};

class CertReader final : public SignedBlobReader
{
public:
  // The certificate at the start of bytes, which may go on past it; only
  // the certificate is copied.
  CertReader(const u8* bytes, size_t size);

  bool IsValid() const;

  u32 GetId() const;
  // Returns the certificate name. Examples: XS00000003, CA00000001
  std::string GetName() const;
  PublicKeyType GetPublicKeyType() const;
  // Returns the public key bytes + any other data associated with it.
  // For RSA public keys, this includes 4 bytes for the exponent at the end.
  // Lent from the certificate; *size gets its size.
  const u8* GetPublicKey(size_t* size) const;

private:
  bool m_is_valid = false;
};

// A certificate name, NUL-terminated
constexpr size_t CERT_NAME_BUFFER_SIZE = 0x41;
// The certificate at offset in a chain: its size into *cert_size and its name into name, of
// CERT_NAME_BUFFER_SIZE; false at the chain's end or an invalid certificate, where a walk stops
bool ReadCertInChain(const u8* chain, size_t size, size_t offset, size_t* cert_size, char* name);
// The offset of the chain's first certificate named name; false when the walk finds none
bool FindCertInChain(const u8* chain, size_t size, const char* name, size_t* offset);
}  // namespace ES
}  // namespace IOS
