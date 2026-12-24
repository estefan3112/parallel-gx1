// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/ES/Formats.h"

#include <cinttypes>
#include <cstddef>
#include <cstring>

#include <retro_miscellaneous.h>

#include "Common/CommonTypes.h"
#include "Common/MsgHandler.h"
#include "Core/IOS/Device.h"
#include "Core/IOS/IOSC.h"
#include "Core/IOS/Uids.h"

namespace IOS::ES
{
void TicketReader::GetTitleKey(const HLE::IOSC& iosc, u8* key) const
{
  u8 iv[16] = {};
  std::memcpy(iv, m_blob.bytes + offsetof(es_ticket_t, title_id), sizeof(es_ticket_t::title_id));

  u8 index = m_blob.bytes[offsetof(es_ticket_t, common_key_index)];
  if (index >= ARRAY_SIZE(HLE::IOSC::COMMON_KEY_HANDLES))
  {
    PanicAlert("Bad common key index for title %016" PRIx64 ": %u -- using common key 0",
               (u64)GetTitleId(), (unsigned)index);
    index = 0;
  }
  auto common_key_handle = HLE::IOSC::COMMON_KEY_HANDLES[index];

  iosc.Decrypt(common_key_handle, iv, &m_blob.bytes[offsetof(es_ticket_t, title_key)], 16, key,
               PID_ES);
}

void TicketReader::GetTitleKey(u8* key) const
{
  GetTitleKey(HLE::IOSC{GetConsoleType()}, key);
}

HLE::ReturnCode TicketReader::Unpersonalise(HLE::IOSC& iosc)
{
  const auto ticket_begin = m_blob.bytes;

  // IOS uses IOSC to compute an AES key from the peer public key and the device's private ECC key,
  // which is used the decrypt the title key. The IV is the ticket ID (8 bytes), zero extended.
  using namespace HLE;
  IOSC::Handle public_handle;
  ReturnCode ret =
      iosc.CreateObject(&public_handle, IOSC::TYPE_PUBLIC_KEY, IOSC::ObjectSubType::ECC233, PID_ES);
  if (ret != IPC_SUCCESS)
    return ret;

  const auto public_key_iter = ticket_begin + offsetof(es_ticket_t, server_public_key);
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
  std::memcpy(iv, ticket_begin + offsetof(es_ticket_t, ticket_id), sizeof(es_ticket_t::ticket_id));

  u8 key[16] = {};
  ret = iosc.Decrypt(key_handle, iv, ticket_begin + offsetof(es_ticket_t, title_key),
                     sizeof(es_ticket_t::title_key), key, PID_ES);
  // Finally, IOS copies the decrypted title key back to the ticket buffer.
  if (ret == IPC_SUCCESS)
    std::memcpy(ticket_begin + offsetof(es_ticket_t, title_key), key, sizeof(key));

  return ret;
}
}  // namespace IOS::ES
