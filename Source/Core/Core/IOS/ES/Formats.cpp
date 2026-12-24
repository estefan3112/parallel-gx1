// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/ES/Formats.h"

#include <cinttypes>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <retro_miscellaneous.h>
#include <string>
#include <string_view>
#include <utility>

#include <cstdio>

#include <lrc_hash.h>

#include "Common/Assert.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/PointerWrap.h"
#include "Common/StringUtil.h"
#include "Common/Swap.h"
#include "Core/CommonTitles.h"
#include "Core/IOS/Device.h"
#include "Core/IOS/FS/FileSystem.h"
#include "Core/IOS/IOS.h"
#include "Core/IOS/IOSC.h"
#include "Core/IOS/Uids.h"

#include "DiscIO/Enums.h"

namespace IOS::ES
{
constexpr size_t CONTENT_VIEW_SIZE = 0x10;

bool IsTitleType(u64 title_id, TitleType title_type)
{
  return static_cast<u32>(title_id >> 32) == static_cast<u32>(title_type);
}

bool IsDiscTitle(u64 title_id)
{
  return IsTitleType(title_id, TitleType::Game) ||
         IsTitleType(title_id, TitleType::GameWithChannel);
}

bool IsChannel(u64 title_id)
{
  if (title_id == Titles::SYSTEM_MENU)
    return true;

  return IsTitleType(title_id, TitleType::Channel) ||
         IsTitleType(title_id, TitleType::SystemChannel) ||
         IsTitleType(title_id, TitleType::GameWithChannel) ||
         IsTitleType(title_id, TitleType::HiddenChannel);
}

bool Content::IsShared() const
{
  return (type & 0x8000) != 0;
}

bool Content::IsOptional() const
{
  return (type & 0x4000) != 0;
}

bool operator==(const Content& lhs, const Content& rhs)
{
  return lhs.id == rhs.id && lhs.index == rhs.index && lhs.type == rhs.type &&
         lhs.size == rhs.size && !std::memcmp(lhs.sha1, rhs.sha1, sizeof(lhs.sha1));
}

SignedBlobReader::SignedBlobReader(const u8* bytes, size_t size)
{
  SetBytes(bytes, size);
}

SignedBlobReader::SignedBlobReader(const SignedBlobReader& other)
{
  SetBytes(other.m_bytes, other.m_size);
}

SignedBlobReader::SignedBlobReader(SignedBlobReader&& other) noexcept
    : m_bytes(other.m_bytes), m_size(other.m_size)
{
  other.m_bytes = nullptr;
  other.m_size = 0;
}

SignedBlobReader& SignedBlobReader::operator=(const SignedBlobReader& other)
{
  if (this != &other)
    SetBytes(other.m_bytes, other.m_size);
  return *this;
}

SignedBlobReader& SignedBlobReader::operator=(SignedBlobReader&& other) noexcept
{
  if (this != &other)
  {
    std::free(m_bytes);
    m_bytes = other.m_bytes;
    m_size = other.m_size;
    other.m_bytes = nullptr;
    other.m_size = 0;
  }
  return *this;
}

SignedBlobReader::~SignedBlobReader()
{
  std::free(m_bytes);
}

void SignedBlobReader::SetBytes(const u8* bytes, size_t size)
{
  u8* const dst = ResizeBytes(size);
  if (dst)
    std::memmove(dst, bytes, size);
}

u8* SignedBlobReader::ResizeBytes(size_t size)
{
  if (!size)
  {
    std::free(m_bytes);
    m_bytes = nullptr;
    m_size = 0;
    return nullptr;
  }
  if (size != m_size)
  {
    u8* const bytes = static_cast<u8*>(std::realloc(m_bytes, size));
    if (!bytes)
    {
      std::free(m_bytes);
      m_bytes = nullptr;
      m_size = 0;
      return nullptr;
    }
    m_bytes = bytes;
    m_size = size;
  }
  return m_bytes;
}

static size_t GetIssuerOffset(SignatureType signature_type)
{
  switch (signature_type)
  {
  case SignatureType::RSA2048:
    return offsetof(SignatureRSA2048, issuer);
  case SignatureType::RSA4096:
    return offsetof(SignatureRSA4096, issuer);
  case SignatureType::ECC:
    return offsetof(SignatureECC, issuer);
  default:
    return 0;
  }
}

void SignedBlobReader::GetSha1(u8* out) const
{
  const size_t skip = GetIssuerOffset(GetSignatureType());
  SHA1Digest(m_bytes + skip, m_size - skip, out);
}

bool SignedBlobReader::IsSignatureValid() const
{
  // Too small for the certificate type.
  if (m_size < sizeof(SignatureType))
    return false;

  // Too small to contain the whole signature data.
  const size_t signature_size = GetSignatureSize();
  if (signature_size == 0 || m_size < signature_size)
    return false;

  return true;
}

SignatureType SignedBlobReader::GetSignatureType() const
{
  return static_cast<SignatureType>(common_read_be32(m_bytes));
}

const u8* SignedBlobReader::GetSignatureData(size_t* size) const
{
  switch (GetSignatureType())
  {
  case SignatureType::RSA4096:
    *size = sizeof(SignatureRSA4096::sig);
    return m_bytes + offsetof(SignatureRSA4096, sig);
  case SignatureType::RSA2048:
    *size = sizeof(SignatureRSA2048::sig);
    return m_bytes + offsetof(SignatureRSA2048, sig);
  case SignatureType::ECC:
    *size = sizeof(SignatureECC::sig);
    return m_bytes + offsetof(SignatureECC, sig);
  default:
    *size = 0;
    return nullptr;
  }
}

size_t SignedBlobReader::GetSignatureSize() const
{
  switch (GetSignatureType())
  {
  case SignatureType::RSA4096:
    return sizeof(SignatureRSA4096);
  case SignatureType::RSA2048:
    return sizeof(SignatureRSA2048);
  case SignatureType::ECC:
    return sizeof(SignatureECC);
  default:
    return 0;
  }
}

template <typename T>
static std::string DetailGetIssuer(const u8* bytes)
{
  const char* issuer = reinterpret_cast<const char*>(bytes + offsetof(T, issuer));
  return {issuer, strnlen(issuer, sizeof(T::issuer))};
}

std::string SignedBlobReader::GetIssuer() const
{
  switch (GetSignatureType())
  {
  case SignatureType::RSA4096:
    return DetailGetIssuer<SignatureRSA4096>(m_bytes);
  case SignatureType::RSA2048:
    return DetailGetIssuer<SignatureRSA2048>(m_bytes);
  case SignatureType::ECC:
    return DetailGetIssuer<SignatureECC>(m_bytes);
  default:
    return "";
  }
}

void SignedBlobReader::DoState(pointer_wrap_t* p)
{
  // laid out as a std::vector<u8> was: the size, then the bytes
  u32 size = static_cast<u32>(m_size);
  POINTER_WRAP_DO(p, size);
  if (pointer_wrap_is_read(p))
    ResizeBytes(size);
  if (m_size && m_size == size)
    pointer_wrap_do(p, m_bytes, size);
}

bool IsValidTMDSize(size_t size)
{
  return size >= sizeof(TMDHeader) && size <= 0x49e4;
}

TMDReader::TMDReader(const u8* bytes, size_t size) : SignedBlobReader(bytes, size)
{
}

bool TMDReader::IsValid() const
{
  if (!IsSignatureValid())
    return false;

  if (m_size < sizeof(TMDHeader))
  {
    // TMD is too small to contain its base fields.
    return false;
  }

  if (m_size < sizeof(TMDHeader) + GetNumContents() * sizeof(Content))
  {
    // TMD is too small to contain all its expected content entries.
    return false;
  }

  return true;
}

size_t TMDReader::GetRawViewSize() const
{
  return (offsetof(TMDHeader, access_rights) - offsetof(TMDHeader, tmd_version)) +
         sizeof(TMDHeader::title_version) + sizeof(TMDHeader::num_contents) +
         size_t(GetNumContents()) * CONTENT_VIEW_SIZE;
}

void TMDReader::GetRawView(u8* out) const
{
  // Base fields
  const size_t base = offsetof(TMDHeader, access_rights) - offsetof(TMDHeader, tmd_version);
  std::memcpy(out, m_bytes + offsetof(TMDHeader, tmd_version), base);
  out += base;
  std::memcpy(out, m_bytes + offsetof(TMDHeader, title_version), sizeof(TMDHeader::title_version));
  out += sizeof(TMDHeader::title_version);
  std::memcpy(out, m_bytes + offsetof(TMDHeader, num_contents), sizeof(TMDHeader::num_contents));
  out += sizeof(TMDHeader::num_contents);

  // Content views (same as Content, but without the hash)
  const size_t num_contents = GetNumContents();
  for (size_t i = 0; i < num_contents; ++i)
  {
    std::memcpy(out, m_bytes + sizeof(TMDHeader) + i * sizeof(Content), CONTENT_VIEW_SIZE);
    out += CONTENT_VIEW_SIZE;
  }
}

u16 TMDReader::GetBootIndex() const
{
  return common_read_be16(m_bytes + offsetof(TMDHeader, boot_index));
}

u64 TMDReader::GetIOSId() const
{
  return common_read_be64(m_bytes + offsetof(TMDHeader, ios_id));
}

u64 TMDReader::GetTitleId() const
{
  return common_read_be64(m_bytes + offsetof(TMDHeader, title_id));
}

u32 TMDReader::GetTitleFlags() const
{
  return common_read_be32(m_bytes + offsetof(TMDHeader, title_flags));
}

u16 TMDReader::GetTitleVersion() const
{
  return common_read_be16(m_bytes + offsetof(TMDHeader, title_version));
}

u16 TMDReader::GetGroupId() const
{
  return common_read_be16(m_bytes + offsetof(TMDHeader, group_id));
}

disc_region_t TMDReader::GetRegion() const
{
  if (!IsChannel(GetTitleId()))
    return DISC_REGION_UNKNOWN;

  if (GetTitleId() == Titles::SYSTEM_MENU)
    return disc_region_of_sys_menu(GetTitleVersion());

  const disc_region_t region =
      static_cast<disc_region_t>(common_read_be16(m_bytes + offsetof(TMDHeader, region)));

  return region <= DISC_REGION_NTSC_K ? region : DISC_REGION_UNKNOWN;
}

std::string TMDReader::GetGameID() const
{
  char game_id[6];
  std::memcpy(game_id, m_bytes + offsetof(TMDHeader, title_id) + 4, 4);
  std::memcpy(game_id + 4, m_bytes + offsetof(TMDHeader, group_id), 2);

  size_t i;
  for (i = 0; i < sizeof(game_id); i++)
  {
    if (!common_char_is_alnum(game_id[i]))
      break;
  }
  if (i == sizeof(game_id))
    return std::string(game_id, sizeof(game_id));

  char text[64];
  snprintf(text, sizeof(text), "%016" PRIx64, (u64)GetTitleId());
  return text;
}

std::string TMDReader::GetGameTDBID() const
{
  const u8* begin = m_bytes + offsetof(TMDHeader, title_id) + 4;
  size_t i;
  for (i = 0; i < 4; i++)
  {
    if (!common_char_is_alnum(static_cast<char>(begin[i])))
      break;
  }
  if (i == 4)
    return std::string(reinterpret_cast<const char*>(begin), 4);

  char text[64];
  snprintf(text, sizeof(text), "%016" PRIx64, (u64)GetTitleId());
  return text;
}

u16 TMDReader::GetNumContents() const
{
  // A TMD too small for its header (or none at all) has no contents
  if (m_size < sizeof(TMDHeader))
    return 0;
  return common_read_be16(m_bytes + offsetof(TMDHeader, num_contents));
}

bool TMDReader::GetContent(u16 index, Content* content) const
{
  if (!IsValid() || index >= GetNumContents())
  {
    return false;
  }

  const u8* content_base = m_bytes + sizeof(TMDHeader) + index * sizeof(Content);
  content->id = common_read_be32(content_base + offsetof(Content, id));
  content->index = common_read_be16(content_base + offsetof(Content, index));
  content->type = common_read_be16(content_base + offsetof(Content, type));
  content->size = common_read_be64(content_base + offsetof(Content, size));
  std::memcpy(content->sha1, content_base + offsetof(Content, sha1), sizeof(content->sha1));

  return true;
}

bool TMDReader::FindContentById(u32 id, Content* content) const
{
  for (u16 index = 0; index < GetNumContents(); ++index)
  {
    if (!GetContent(index, content))
    {
      return false;
    }
    if (content->id == id)
    {
      return true;
    }
  }
  return false;
}

TicketReader::TicketReader(const u8* bytes, size_t size) : SignedBlobReader(bytes, size)
{
}

bool TicketReader::IsValid() const
{
  if (!IsSignatureValid() || !m_size)
    return false;

  if (IsV1Ticket())
    return m_size == GetTicketSize();

  return m_size % sizeof(Ticket) == 0;
}

bool TicketReader::IsV1Ticket() const
{
  // Version can only be 0 or 1.
  return GetVersion() == 1;
}

size_t TicketReader::GetNumberOfTickets() const
{
  if (IsV1Ticket())
    return 1;

  return m_size / sizeof(Ticket);
}

u32 TicketReader::GetTicketSize() const
{
  if (IsV1Ticket())
  {
    return common_read_be32(m_bytes + sizeof(Ticket) + offsetof(V1TicketHeader, v1_ticket_size)) +
           sizeof(Ticket);
  }

  return sizeof(Ticket);
}

const u8* TicketReader::GetRawTicket(u64 ticket_id_to_find, size_t* size) const
{
  const size_t ticket_size = GetTicketSize();
  const size_t num_tickets = GetNumberOfTickets();
  for (size_t i = 0; i < num_tickets; ++i)
  {
    const u8* const ticket_begin = m_bytes + ticket_size * i;
    const u64 ticket_id = common_read_be64(ticket_begin + offsetof(ES::Ticket, ticket_id));
    if (ticket_id == ticket_id_to_find)
    {
      *size = ticket_size;
      return ticket_begin;
    }
  }
  *size = 0;
  return nullptr;
}

void TicketReader::GetRawTicketView(u32 ticket_num, u8* out) const
{
  GetRawTicketView(m_bytes, ticket_num, out);
}

void TicketReader::GetRawTicketView(const u8* tickets, u32 ticket_num, u8* out)
{
  // A ticket view is composed of a version + part of a ticket starting from the ticket_id field.
  const u8* const ticket_start = tickets + sizeof(Ticket) * ticket_num;
  out[0] = tickets[offsetof(Ticket, version)];
  out[1] = 0;
  out[2] = 0;
  out[3] = 0;

  // Copy the rest of the ticket view structure from the ticket.
  std::memcpy(out + sizeof(u32), ticket_start + offsetof(Ticket, ticket_id),
              sizeof(TicketView) - sizeof(u32));
}

u8 TicketReader::GetVersion() const
{
  return m_bytes[offsetof(Ticket, version)];
}

u32 TicketReader::GetDeviceId() const
{
  return common_read_be32(m_bytes + offsetof(Ticket, device_id));
}

u64 TicketReader::GetTitleId() const
{
  return common_read_be64(m_bytes + offsetof(Ticket, title_id));
}

u8 TicketReader::GetCommonKeyIndex() const
{
  return m_bytes[offsetof(Ticket, common_key_index)];
}

void TicketReader::GetTitleKey(const HLE::IOSC& iosc, u8* key) const
{
  u8 iv[16] = {};
  std::memcpy(iv, m_bytes + offsetof(Ticket, title_id), sizeof(Ticket::title_id));

  u8 index = m_bytes[offsetof(Ticket, common_key_index)];
  if (index >= ARRAY_SIZE(HLE::IOSC::COMMON_KEY_HANDLES))
  {
    PanicAlert("Bad common key index for title %016" PRIx64 ": %u -- using common key 0",
               (u64)GetTitleId(), (unsigned)index);
    index = 0;
  }
  auto common_key_handle = HLE::IOSC::COMMON_KEY_HANDLES[index];

  iosc.Decrypt(common_key_handle, iv, &m_bytes[offsetof(Ticket, title_key)], 16, key, PID_ES);
}

void TicketReader::GetTitleKey(u8* key) const
{
  GetTitleKey(HLE::IOSC{GetConsoleType()}, key);
}

HLE::IOSC::ConsoleType TicketReader::GetConsoleType() const
{
  const bool is_rvt = GetIssuer() == "Root-CA00000002-XS00000006";
  return is_rvt ? HLE::IOSC::ConsoleType::RVT : HLE::IOSC::ConsoleType::Retail;
}

void TicketReader::DeleteTicket(u64 ticket_id_to_delete)
{
  // the tickets kept close up in place
  const size_t num_tickets = GetNumberOfTickets();
  const size_t ticket_size = GetTicketSize();
  size_t kept = 0;
  for (size_t i = 0; i < num_tickets; ++i)
  {
    const u8* const ticket_start = m_bytes + ticket_size * i;
    const u64 ticket_id = common_read_be64(ticket_start + offsetof(Ticket, ticket_id));
    if (ticket_id == ticket_id_to_delete)
      continue;
    if (kept != i)
      std::memmove(m_bytes + ticket_size * kept, ticket_start, ticket_size);
    ++kept;
  }
  ResizeBytes(ticket_size * kept);
}

HLE::ReturnCode TicketReader::Unpersonalise(HLE::IOSC& iosc)
{
  const auto ticket_begin = m_bytes;

  // IOS uses IOSC to compute an AES key from the peer public key and the device's private ECC key,
  // which is used the decrypt the title key. The IV is the ticket ID (8 bytes), zero extended.
  using namespace HLE;
  IOSC::Handle public_handle;
  ReturnCode ret =
      iosc.CreateObject(&public_handle, IOSC::TYPE_PUBLIC_KEY, IOSC::ObjectSubType::ECC233, PID_ES);
  if (ret != IPC_SUCCESS)
    return ret;

  const auto public_key_iter = ticket_begin + offsetof(Ticket, server_public_key);
  ret = iosc.ImportPublicKey(public_handle, public_key_iter, nullptr, PID_ES);
  if (ret != IPC_SUCCESS)
    return ret;

  IOSC::Handle key_handle;
  ret = iosc.CreateObject(&key_handle, IOSC::TYPE_SECRET_KEY, IOSC::ObjectSubType::AES128, PID_ES);
  if (ret != IPC_SUCCESS)
    return ret;

  ret = iosc.ComputeSharedKey(key_handle, IOSC::HANDLE_CONSOLE_KEY, public_handle, PID_ES);
  if (ret != IPC_SUCCESS)
    return ret;

  u8 iv[16] = {};
  std::memcpy(iv, ticket_begin + offsetof(Ticket, ticket_id), sizeof(Ticket::ticket_id));

  u8 key[16] = {};
  ret = iosc.Decrypt(key_handle, iv, ticket_begin + offsetof(Ticket, title_key),
                     sizeof(Ticket::title_key), key, PID_ES);
  // Finally, IOS copies the decrypted title key back to the ticket buffer.
  if (ret == IPC_SUCCESS)
    std::memcpy(ticket_begin + offsetof(Ticket, title_key), key, sizeof(key));

  return ret;
}

void TicketReader::OverwriteCommonKeyIndex(u8 index)
{
  m_bytes[offsetof(Ticket, common_key_index)] = index;
}

struct SharedContentMap::Entry
{
  // ID string
  u8 id[8];
  // Binary SHA1 hash
  u8 sha1[20];
};

constexpr char CONTENT_MAP_PATH[] = "/shared1/content.map";
SharedContentMap::SharedContentMap(fs_core_t* fs_core) : m_fs{fs_core->nand}
{
  static_assert(sizeof(Entry) == 28, "SharedContentMap::Entry has the wrong size");

  Entry entry;
  const s64 fd =
      fs_core_open(fs_core, PID_KERNEL, PID_KERNEL, CONTENT_MAP_PATH, NAND_FS_READ, &m_ticks);
  if (fd < 0)
    return;
  while (fs_core_read(fs_core, fd, &entry, sizeof(entry), &m_ticks) == sizeof(entry))
  {
    Entry* const added = AddEntry();
    if (!added)
      break;
    *added = entry;
    m_last_id++;
  }
  fs_core_close(fs_core, fd, &m_ticks);
}

SharedContentMap::~SharedContentMap()
{
  std::free(m_entries);
}

SharedContentMap::Entry* SharedContentMap::AddEntry()
{
  if (m_entry_count == m_entry_capacity)
  {
    const size_t capacity = m_entry_capacity ? m_entry_capacity * 2 : 16;
    Entry* const grown = static_cast<Entry*>(std::realloc(m_entries, capacity * sizeof(Entry)));
    if (!grown)
      return nullptr;
    m_entries = grown;
    m_entry_capacity = capacity;
  }
  return &m_entries[m_entry_count++];
}

const u8* SharedContentMap::GetHash(size_t index) const
{
  return m_entries[index].sha1;
}

// Writes /shared1/<id>.app; false when it does not fit.
static bool FormatSharedContentPath(const u8* id, size_t id_size, char* out, size_t out_size)
{
  const int length = snprintf(out, out_size, "/shared1/%.*s.app", static_cast<int>(id_size),
                              reinterpret_cast<const char*>(id));
  return length >= 0 && static_cast<size_t>(length) < out_size;
}

bool SharedContentMap::FindFilename(fs_core_t* fs_core, const u8* sha1, char* out,
                                    size_t out_size, u64* ticks)
{
  Entry entry;
  Entry found;
  bool has_found = false;
  const s64 fd =
      fs_core_open(fs_core, PID_KERNEL, PID_KERNEL, CONTENT_MAP_PATH, NAND_FS_READ, ticks);
  if (fd < 0)
    return false;
  // Every entry is read, as by the constructor, and the first match is the one used.
  while (fs_core_read(fs_core, fd, &entry, sizeof(entry), ticks) == sizeof(entry))
  {
    if (!has_found && std::memcmp(entry.sha1, sha1, sizeof(entry.sha1)) == 0)
    {
      found = entry;
      has_found = true;
    }
  }
  fs_core_close(fs_core, fd, ticks);
  if (!has_found)
    return false;

  return FormatSharedContentPath(found.id, sizeof(found.id), out, out_size);
}

bool SharedContentMap::GetFilenameFromSHA1(const u8* sha1, char* out, size_t out_size) const
{
  for (size_t i = 0; i < m_entry_count; i++)
  {
    if (std::memcmp(m_entries[i].sha1, sha1, sizeof(m_entries[i].sha1)) == 0)
      return FormatSharedContentPath(m_entries[i].id, sizeof(m_entries[i].id), out, out_size);
  }
  return false;
}

bool SharedContentMap::AddSharedContent(const u8* sha1, char* out, size_t out_size)
{
  for (size_t i = 0; i < m_entry_count; i++)
  {
    if (std::memcmp(m_entries[i].sha1, sha1, sizeof(m_entries[i].sha1)) == 0)
      return FormatSharedContentPath(m_entries[i].id, sizeof(m_entries[i].id), out, out_size);
  }

  Entry* const added = AddEntry();
  if (!added)
    return false;
  Entry& entry = *added;
  static_assert(sizeof(m_last_id) == 4,
                "'m_last_id' must be represented by 8 characters when formatted in hexadecimal.");
  static_assert(sizeof(entry.id) == sizeof(m_last_id) * 2,
                "'entry.id' must be capable of storing every nibble of 'm_last_id'.");
  char id[9];
  snprintf(id, sizeof(id), "%08x", m_last_id);
  std::memcpy(entry.id, id, sizeof(entry.id));
  std::memcpy(entry.sha1, sha1, sizeof(entry.sha1));

  WriteEntries();
  m_last_id++;
  return FormatSharedContentPath(entry.id, sizeof(entry.id), out, out_size);
}

bool SharedContentMap::DeleteSharedContent(const u8* sha1)
{
  size_t kept = 0;
  for (size_t i = 0; i < m_entry_count; i++)
  {
    if (std::memcmp(m_entries[i].sha1, sha1, sizeof(m_entries[i].sha1)) != 0)
      m_entries[kept++] = m_entries[i];
  }
  m_entry_count = kept;
  return WriteEntries();
}

bool SharedContentMap::WriteEntries() const
{
  // Temporary files are only 12 characters long and must match the final file name
  const std::string temp_path = "/tmp/content.map";
  // Atomically write the new content map.
  {
    constexpr nand_fs_modes_t modes{NAND_FS_READ_WRITE, NAND_FS_READ_WRITE, NAND_FS_NONE};
    const auto file =
        HLE::FS::CreateAndOpenFile(m_fs, PID_KERNEL, PID_KERNEL, temp_path.c_str(), modes);
    if (!file || (m_entry_count && !file.Write(m_entries, m_entry_count)))
      return false;
  }
  return nand_fs_rename(m_fs, PID_KERNEL, PID_KERNEL, temp_path.c_str(), CONTENT_MAP_PATH) ==
         NAND_FS_SUCCESS;
}

// False at the end of the file or on an empty entry
static bool ReadUidSysEntry(fs_core_t* fs, u64 fd, u64* ticks, u32* uid, u64* title_id)
{
  u64 raw_title_id = 0;
  if (fs_core_read(fs, fd, &raw_title_id, sizeof(raw_title_id), ticks) != sizeof(raw_title_id))
    return false;

  u32 raw_uid = 0;
  if (fs_core_read(fs, fd, &raw_uid, sizeof(raw_uid), ticks) != sizeof(raw_uid))
    return false;

  *uid = common_swap32(raw_uid);
  *title_id = common_swap64(raw_title_id);
  return *uid || *title_id;
}

constexpr char UID_MAP_PATH[] = "/sys/uid.sys";
UIDSys::UIDSys(fs_core_t* fs_core) : m_fs{fs_core->nand}
{
  if (const s64 fd =
          fs_core_open(fs_core, PID_KERNEL, PID_KERNEL, UID_MAP_PATH, NAND_FS_READ, &m_ticks);
      fd >= 0)
  {
    u32 uid;
    u64 title_id;
    while (ReadUidSysEntry(fs_core, fd, &m_ticks, &uid, &title_id))
      AddEntry(uid, title_id);
    fs_core_close(fs_core, fd, &m_ticks);
  }

  if (!m_entry_count)
  {
    GetOrInsertUIDForTitle(Titles::SYSTEM_MENU);
  }
}

UIDSys::~UIDSys()
{
  std::free(m_entries);
}

void UIDSys::AddEntry(u32 uid, u64 title_id)
{
  u32 low = 0;
  u32 high = m_entry_count;
  while (low < high)
  {
    const u32 mid = low + (high - low) / 2;
    if (m_entries[mid].uid < uid)
      low = mid + 1;
    else
      high = mid;
  }
  // a UID seen again keeps its first title
  if (low < m_entry_count && m_entries[low].uid == uid)
    return;
  if (m_entry_count == m_entry_capacity)
  {
    const u32 capacity = m_entry_capacity ? m_entry_capacity * 2 : 64;
    Entry* const grown = static_cast<Entry*>(std::realloc(m_entries, capacity * sizeof(Entry)));
    if (!grown)
      return;
    m_entries = grown;
    m_entry_capacity = capacity;
  }
  std::memmove(m_entries + low + 1, m_entries + low, (m_entry_count - low) * sizeof(Entry));
  m_entries[low].uid = uid;
  m_entries[low].title_id = title_id;
  m_entry_count++;
}

u32 UIDSys::GetUIDFromTitle(u64 title_id) const
{
  for (u32 i = 0; i < m_entry_count; i++)
  {
    if (m_entries[i].title_id == title_id)
      return m_entries[i].uid;
  }
  return 0;
}

u32 UIDSys::GetNextUID() const
{
  if (!m_entry_count)
    return FIRST_PPC_UID;
  return m_entries[m_entry_count - 1].uid + 1;
}

u32 UIDSys::GetOrInsertUIDForTitle(const u64 title_id)
{
  const u32 current_uid = GetUIDFromTitle(title_id);
  if (current_uid)
  {
    INFO_LOG(IOS_ES, "Title %016" PRIx64 " already exists in uid.sys", (u64)title_id);
    return current_uid;
  }

  const u32 uid = GetNextUID();
  AddEntry(uid, title_id);

  // Byte swap before writing.
  const u64 swapped_title_id = common_swap64(title_id);
  const u32 swapped_uid = common_swap32(uid);

  constexpr nand_fs_modes_t modes{NAND_FS_READ_WRITE, NAND_FS_READ_WRITE, NAND_FS_NONE};
  const auto file = HLE::FS::CreateAndOpenFile(m_fs, PID_KERNEL, PID_KERNEL, UID_MAP_PATH, modes);
  if (!file || !file.Seek(0, NAND_FS_SEEK_END) || !file.Write(&swapped_title_id, 1) ||
      !file.Write(&swapped_uid, 1))
  {
    ERROR_LOG(IOS_ES, "Failed to write to /sys/uid.sys");
    return 0;
  }

  return uid;
}

CertReader::CertReader(const u8* data, size_t size)
{
  // the signature type and public key type are read where the bytes lie,
  // and only the certificate they make is copied
  if (size < sizeof(u32))
    return;
  const SignatureType signature_type = static_cast<SignatureType>(common_read_be32(data));
  size_t signature_size;
  switch (signature_type)
  {
  case SignatureType::RSA4096:
    signature_size = sizeof(SignatureRSA4096);
    break;
  case SignatureType::RSA2048:
    signature_size = sizeof(SignatureRSA2048);
    break;
  case SignatureType::ECC:
    signature_size = sizeof(SignatureECC);
    break;
  default:
    return;
  }
  if (size < signature_size + offsetof(CertHeader, public_key_type) + sizeof(u32))
    return;
  const PublicKeyType public_key_type = static_cast<PublicKeyType>(
      common_read_be32(data + signature_size + offsetof(CertHeader, public_key_type)));

  size_t cert_size;
  if (signature_type == SignatureType::RSA4096 && public_key_type == PublicKeyType::RSA2048)
    cert_size = sizeof(CertRSA4096RSA2048);
  else if (signature_type == SignatureType::RSA2048 && public_key_type == PublicKeyType::RSA2048)
    cert_size = sizeof(CertRSA2048RSA2048);
  else if (signature_type == SignatureType::RSA2048 && public_key_type == PublicKeyType::ECC)
    cert_size = sizeof(CertRSA2048ECC);
  else if (signature_type == SignatureType::ECC && public_key_type == PublicKeyType::ECC)
    cert_size = sizeof(CertECC);
  else
    return;
  if (size < cert_size)
    return;

  SetBytes(data, cert_size);
  m_is_valid = m_size == cert_size;
}

bool CertReader::IsValid() const
{
  return m_is_valid;
}

u32 CertReader::GetId() const
{
  const size_t offset = GetSignatureSize() + offsetof(CertHeader, id);
  return common_read_be32(m_bytes + offset);
}

std::string CertReader::GetName() const
{
  const char* name = reinterpret_cast<const char*>(m_bytes + GetSignatureSize() +
                                                   offsetof(CertHeader, name));
  return std::string(name, strnlen(name, sizeof(CertHeader::name)));
}

PublicKeyType CertReader::GetPublicKeyType() const
{
  const size_t offset = GetSignatureSize() + offsetof(CertHeader, public_key_type);
  return static_cast<PublicKeyType>(common_read_be32(m_bytes + offset));
}

const u8* CertReader::GetPublicKey(size_t* size) const
{
  // RSA keys carry their 4-byte exponent after them
  switch (GetSignatureType())
  {
  case SignatureType::RSA4096:
    *size = sizeof(CertRSA4096RSA2048::public_key) + 4;
    return m_bytes + offsetof(CertRSA4096RSA2048, public_key);
  case SignatureType::RSA2048:
    if (GetPublicKeyType() == PublicKeyType::RSA2048)
    {
      *size = sizeof(CertRSA2048RSA2048::public_key) + 4;
      return m_bytes + offsetof(CertRSA2048RSA2048, public_key);
    }
    *size = sizeof(CertRSA2048ECC::public_key);
    return m_bytes + offsetof(CertRSA2048ECC, public_key);
  case SignatureType::ECC:
    *size = sizeof(CertECC::public_key);
    return m_bytes + offsetof(CertECC, public_key);
  default:
    *size = 0;
    return nullptr;
  }
}

bool ReadCertInChain(const u8* chain, size_t size, size_t offset, size_t* cert_size, char* name)
{
  if (offset >= size)
    return false;
  const CertReader cert_reader{chain + offset, size - offset};
  if (!cert_reader.IsValid())
    return false;
  cert_reader.GetBytes(cert_size);
  const std::string cert_name = cert_reader.GetName();
  std::memcpy(name, cert_name.c_str(), cert_name.size() + 1);
  return true;
}

bool FindCertInChain(const u8* chain, size_t size, const char* name, size_t* offset)
{
  size_t processed = 0;
  size_t cert_size;
  char cert_name[CERT_NAME_BUFFER_SIZE];
  while (ReadCertInChain(chain, size, processed, &cert_size, cert_name))
  {
    if (!std::strcmp(cert_name, name))
    {
      *offset = processed;
      return true;
    }
    processed += cert_size;
  }
  return false;
}
}  // namespace IOS::ES
