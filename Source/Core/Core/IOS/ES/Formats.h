// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// Tickets and TMDs that free themselves, over EsFormats.h.

#pragma once

#include <string>
#include <utility>

#include "Common/CommonTypes.h"
#include "Core/IOS/Device.h"
#include "Core/IOS/ES/EsFormats.h"
#include "Core/IOS/IOSC.h"

namespace IOS::ES
{
class SignedBlobReader
{
public:
  SignedBlobReader() = default;
  // Copies the bytes.
  SignedBlobReader(const u8* bytes, size_t size) { SetBytes(bytes, size); }
  SignedBlobReader(const SignedBlobReader& other)
  {
    SetBytes(other.m_blob.bytes, other.m_blob.size);
  }
  SignedBlobReader(SignedBlobReader&& other) noexcept : m_blob(std::exchange(other.m_blob, {})) {}
  SignedBlobReader& operator=(const SignedBlobReader& other)
  {
    if (this != &other)
      SetBytes(other.m_blob.bytes, other.m_blob.size);
    return *this;
  }
  SignedBlobReader& operator=(SignedBlobReader&& other) noexcept
  {
    std::swap(m_blob, other.m_blob);
    return *this;
  }
  ~SignedBlobReader() { es_blob_free(&m_blob); }

  operator const es_blob_t&() const { return m_blob; }

  // The bytes, lent; *size gets how many.
  const u8* GetBytes(size_t* size) const
  {
    *size = m_blob.size;
    return m_blob.bytes;
  }
  // Copies the bytes.
  void SetBytes(const u8* bytes, size_t size) { es_blob_set(&m_blob, bytes, size); }
  // Room for size bytes, to be filled in place, as es_blob_resize
  u8* ResizeBytes(size_t size) { return es_blob_resize(&m_blob, size); }

  void DoState(struct pointer_wrap* p) { es_blob_do_state(&m_blob, p); }

protected:
  es_blob_t m_blob{};
};

class TMDReader final : public SignedBlobReader
{
public:
  using SignedBlobReader::SignedBlobReader;

  bool IsValid() const { return es_tmd_is_valid(&m_blob); }

  // Parts of the TMD as they are, written to out, which has GetRawViewSize() bytes
  size_t GetRawViewSize() const { return es_tmd_view_size(&m_blob); }
  void GetRawView(u8* out) const { es_tmd_view(&m_blob, out); }

  u16 GetBootIndex() const { return es_tmd_boot_index(&m_blob); }
  u64 GetIOSId() const { return es_tmd_ios_id(&m_blob); }
  u64 GetTitleId() const { return es_tmd_title_id(&m_blob); }
  u32 GetTitleFlags() const { return es_tmd_title_flags(&m_blob); }
  u16 GetTitleVersion() const { return es_tmd_title_version(&m_blob); }
  u16 GetGroupId() const { return es_tmd_group_id(&m_blob); }
  disc_region_t GetRegion() const { return es_tmd_region(&m_blob); }

  std::string GetGameID() const
  {
    char id[ES_GAME_ID_SIZE];
    es_tmd_game_id(&m_blob, id);
    return id;
  }
  std::string GetGameTDBID() const
  {
    char id[ES_GAME_ID_SIZE];
    es_tmd_gametdb_id(&m_blob, id);
    return id;
  }

  u16 GetNumContents() const { return es_tmd_num_contents(&m_blob); }
  bool GetContent(u16 index, es_content_t* content) const
  {
    return es_tmd_content(&m_blob, index, content);
  }
  bool FindContentById(u32 id, es_content_t* content) const
  {
    return es_tmd_find_content(&m_blob, id, content);
  }
};

class TicketReader final : public SignedBlobReader
{
public:
  using SignedBlobReader::SignedBlobReader;

  bool IsValid() const { return es_ticket_is_valid(&m_blob); }
  bool IsV1Ticket() const { return es_ticket_is_v1(&m_blob); }

  // The ticket with this ID, lent, *size bytes of it; nullptr when there is none
  const u8* GetRawTicket(u64 ticket_id, size_t* size) const
  {
    return es_ticket_find(&m_blob, ticket_id, size);
  }
  size_t GetNumberOfTickets() const { return es_ticket_count(&m_blob); }
  // The view of ticket ticket_num as it is, written to out, which has sizeof(es_ticket_view_t)
  // bytes
  void GetRawTicketView(u32 ticket_num, u8* out) const
  {
    es_ticket_get_view(m_blob.bytes, ticket_num, out);
  }

  u32 GetDeviceId() const { return es_ticket_device_id(&m_blob); }
  u32 GetTicketSize() const { return es_ticket_size(&m_blob); }
  u64 GetTitleId() const { return es_ticket_title_id(&m_blob); }
  u8 GetCommonKeyIndex() const { return m_blob.bytes[offsetof(es_ticket_t, common_key_index)]; }
  // Get the decrypted title key.
  // key: 16 bytes
  void GetTitleKey(const HLE::IOSC& iosc, u8* key) const;
  // Same as the above version, but guesses the console type depending on the issuer
  // and constructs a temporary IOSC instance.
  void GetTitleKey(u8* key) const;

  // Infers the console type (retail or devkit) based on the certificate issuer.
  HLE::IOSC::ConsoleType GetConsoleType() const
  {
    return es_ticket_is_devkit(&m_blob) ? HLE::IOSC::ConsoleType::RVT :
                                          HLE::IOSC::ConsoleType::Retail;
  }

  void DeleteTicket(u64 ticket_id) { es_ticket_delete(&m_blob, ticket_id); }

  // Decrypts the title key field for a "personalised" ticket -- one that is device-specific
  // and has a title key that must be decrypted first.
  HLE::ReturnCode Unpersonalise(HLE::IOSC& iosc);

  // Intended for use before importing fakesigned tickets, which tend to have a high bogus index.
  void OverwriteCommonKeyIndex(u8 index)
  {
    m_blob.bytes[offsetof(es_ticket_t, common_key_index)] = index;
  }
};
}  // namespace IOS::ES
