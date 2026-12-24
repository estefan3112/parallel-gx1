// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/ES/ES.h"

#include <cinttypes>
#include <cstddef>
#include <cstdio>
#include <cstring>

#include "Common/Logging/Log.h"
#include "Core/CommonTitles.h"
#include "Core/ConfigManager.h"
#include "Core/Core.h"
#include "Core/HW/Memmap.h"
#include "Core/IOS/ES/Formats.h"
#include "Core/IOS/VersionInfo.h"
#include "Core/System.h"

#include "DolphinLibretro/Common/Globals.h"

namespace IOS::HLE
{
// HACK: Since we do not want to require users to install disc updates when launching
//       Wii games from the game list (which is the inaccurate game boot path anyway),
//       or in TAS/netplay (because forcing every user to have a proper NAND setup in those cases
//       is unrealistic), IOSes have to be faked for games and homebrew that reload IOS
//       such as Gecko to work properly.
//
//       To minimize the effect of this hack, we should only do this for disc titles
//       booted from the game list, though.
static bool ShouldReturnFakeViewsForIOSes(u64 title_id, const TitleContext& context)
{
  const bool ios = es_title_is_type(title_id, ES_TITLE_SYSTEM) && title_id != Titles::SYSTEM_MENU;
  const bool disc_title = context.active && es_title_is_disc(context.tmd.GetTitleId());
  return ios && g_core_config.disc_booted_from_game_list && disc_title;
}

IPCReply ESDevice::GetTicketViewCount(const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(1, 1))
    return IPCReply(ES_EINVAL);

  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  const u64 TitleID = mem_read_u64(&memory, request.in_vectors[0].address);

  const ES::TicketReader ticket = m_core.FindSignedTicket(TitleID);
  u32 view_count = ticket.IsValid() ? static_cast<u32>(ticket.GetNumberOfTickets()) : 0;

  if (!ios_title_is_emulated(TitleID))
  {
    view_count = 0;
    ERROR_LOG(IOS_ES, "GetViewCount: Dolphin doesn't emulate IOS title %016" PRIx64, (u64)TitleID);
  }
  else if (ShouldReturnFakeViewsForIOSes(TitleID, m_core.m_title_context))
  {
    view_count = 1;
    WARN_LOG(IOS_ES, "GetViewCount: Faking IOS title %016" PRIx64 " being present", (u64)TitleID);
  }

  // Only the disc is booted, so the Wii Menu has no ticket. A game returning to it (HOME menu → Wii Menu,
  // OSReturnToMenu) asks for its ticket views first and stalls on none, a black screen. Ask the frontend to close the
  // game instead, as a real Wii returns to its menu.
  if (TitleID == Titles::SYSTEM_MENU && view_count == 0)
  {
    NOTICE_LOG(
        IOS_ES,
        "GetViewCount: the Wii Menu is not installed; asking the frontend to close the game");
    Libretro::RequestShutdown();
  }

  INFO_LOG(IOS_ES, "IOCTL_ES_GETVIEWCNT for titleID: %016" PRIx64 " (View Count = %u)",
           (u64)TitleID, view_count);

  mem_write_u32(&memory, view_count, request.io_vectors[0].address);
  return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::GetTicketViews(const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(2, 1))
    return IPCReply(ES_EINVAL);

  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  const u64 TitleID = mem_read_u64(&memory, request.in_vectors[0].address);
  const u32 maxViews = mem_read_u32(&memory, request.in_vectors[1].address);

  const ES::TicketReader ticket = m_core.FindSignedTicket(TitleID);

  if (!ios_title_is_emulated(TitleID))
  {
    ERROR_LOG(IOS_ES, "GetViews: Dolphin doesn't emulate IOS title %016" PRIx64, (u64)TitleID);
  }
  else if (ticket.IsValid())
  {
    const u32 ticket_count = static_cast<u32>(ticket.GetNumberOfTickets());
    u32 number_of_views = maxViews < ticket_count ? maxViews : ticket_count;
    // written straight into guest memory
    u8* const views = mem_get_pointer_for_range(&memory, request.io_vectors[0].address,
                                                number_of_views * sizeof(es_ticket_view_t));
    if (views)
    {
      for (u32 view = 0; view < number_of_views; ++view)
        ticket.GetRawTicketView(view, views + view * sizeof(es_ticket_view_t));
    }
  }
  else if (ShouldReturnFakeViewsForIOSes(TitleID, m_core.m_title_context))
  {
    mem_memset(&memory, request.io_vectors[0].address, 0, sizeof(es_ticket_view_t));
    WARN_LOG(IOS_ES, "GetViews: Faking IOS title %016" PRIx64 " being present", (u64)TitleID);
  }

  INFO_LOG(IOS_ES, "IOCTL_ES_GETVIEWS for titleID: %016" PRIx64 " (MaxViews = %u)", (u64)TitleID,
           maxViews);

  return IPCReply(IPC_SUCCESS);
}

ReturnCode ESCore::GetTicketFromView(const u8* ticket_view, u8* ticket, u32* ticket_size,
                                     int desired_version) const
{
  // a view that is not in the emulated software's memory
  if (!ticket_view)
    return ES_EINVAL;

  const u64 title_id = common_read_be64(&ticket_view[offsetof(es_ticket_view_t, title_id)]);
  const u64 ticket_id = common_read_be64(&ticket_view[offsetof(es_ticket_view_t, ticket_id)]);
  const u8 view_version = ticket_view[offsetof(es_ticket_view_t, version)];
  const u8 version =
      desired_version != ANY_TICKET_VERSION ? static_cast<u8>(desired_version) : view_version;

  const auto installed_ticket = FindSignedTicket(title_id, version);
  if (!installed_ticket.IsValid())
    return ES_NO_TICKET;

  // Handle GetTicketSizeFromView
  if (ticket == nullptr)
  {
    *ticket_size = installed_ticket.GetTicketSize();
    return IPC_SUCCESS;
  }

  // Handle GetTicketFromView or GetV0TicketFromView
  size_t ticket_bytes_size;
  const u8* const ticket_bytes = installed_ticket.GetRawTicket(ticket_id, &ticket_bytes_size);
  if (!ticket_bytes)
    return ES_NO_TICKET;

  if (!m_title_context.active)
    return ES_EINVAL;

  // Check for permission to export the ticket.
  const u32 title_identifier = static_cast<u32>(m_title_context.tmd.GetTitleId());
  const u32 permitted_title_mask =
      common_read_be32(ticket_bytes + offsetof(es_ticket_t, permitted_title_mask));
  const u32 permitted_title_id =
      common_read_be32(ticket_bytes + offsetof(es_ticket_t, permitted_title_id));
  const u8 title_export_allowed = ticket_bytes[offsetof(es_ticket_t, title_export_allowed)];

  // This is the check present in IOS. The 5 does not correspond to any known constant, sadly.
  if (!title_identifier || (title_identifier & ~permitted_title_mask) != permitted_title_id ||
      (title_export_allowed & 0xF) != 5)
  {
    return ES_EACCES;
  }

  // the ticket fits the buffer the software gave its size of
  if (ticket_size && ticket_bytes_size > *ticket_size)
    return ES_EINVAL;
  std::memcpy(ticket, ticket_bytes, ticket_bytes_size);
  return IPC_SUCCESS;
}

IPCReply ESDevice::GetV0TicketFromView(const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(1, 1) ||
      request.in_vectors[0].size != sizeof(es_ticket_view_t) ||
      request.io_vectors[0].size != sizeof(es_ticket_t))
  {
    return IPCReply(ES_EINVAL);
  }

  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  // a buffer for the ticket that is not in emulated memory, which the core would take for a
  // request for its size
  u8* const ticket =
      mem_get_pointer_for_range(&memory, request.io_vectors[0].address, sizeof(es_ticket_t));
  if (!ticket)
    return IPCReply(ES_EINVAL);
  return IPCReply(m_core.GetTicketFromView(
      mem_get_pointer_for_range(&memory, request.in_vectors[0].address, sizeof(es_ticket_view_t)),
      ticket, nullptr, 0));
}

IPCReply ESDevice::GetTicketSizeFromView(const IOCtlVRequest& request)
{
  u32 ticket_size = 0;
  if (!request.HasNumberOfValidVectors(1, 1) ||
      request.in_vectors[0].size != sizeof(es_ticket_view_t) ||
      request.io_vectors[0].size != sizeof(ticket_size))
  {
    return IPCReply(ES_EINVAL);
  }

  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  const ReturnCode ret = m_core.GetTicketFromView(
      mem_get_pointer_for_range(&memory, request.in_vectors[0].address, sizeof(es_ticket_view_t)),
      nullptr, &ticket_size, ANY_TICKET_VERSION);
  mem_write_u32(&memory, ticket_size, request.io_vectors[0].address);
  return IPCReply(ret);
}

IPCReply ESDevice::GetTicketFromView(const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(2, 1) ||
      request.in_vectors[0].size != sizeof(es_ticket_view_t) ||
      request.in_vectors[1].size != sizeof(u32))
  {
    return IPCReply(ES_EINVAL);
  }

  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  u32 ticket_size = mem_read_u32(&memory, request.in_vectors[1].address);
  if (ticket_size != request.io_vectors[0].size)
    return IPCReply(ES_EINVAL);

  // a buffer for the ticket that is not in emulated memory, which the core would take for a
  // request for its size
  u8* const ticket = mem_get_pointer_for_range(&memory, request.io_vectors[0].address, ticket_size);
  if (!ticket)
    return IPCReply(ES_EINVAL);
  return IPCReply(m_core.GetTicketFromView(
      mem_get_pointer_for_range(&memory, request.in_vectors[0].address, sizeof(es_ticket_view_t)),
      ticket, &ticket_size, ANY_TICKET_VERSION));
}

IPCReply ESDevice::GetTMDViewSize(const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(1, 1))
    return IPCReply(ES_EINVAL);

  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  const u64 TitleID = mem_read_u64(&memory, request.in_vectors[0].address);
  const ES::TMDReader tmd = m_core.FindInstalledTMD(TitleID);

  if (!tmd.IsValid())
    return IPCReply(FS_ENOENT);

  const u32 view_size = static_cast<u32>(tmd.GetRawViewSize());
  mem_write_u32(&memory, view_size, request.io_vectors[0].address);

  INFO_LOG(IOS_ES, "GetTMDViewSize: %u bytes for title %016" PRIx64, view_size, (u64)TitleID);
  return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::GetTMDViews(const IOCtlVRequest& request)
{
  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  if (!request.HasNumberOfValidVectors(2, 1) ||
      request.in_vectors[0].size != sizeof(es_tmd_header_t::title_id) ||
      request.in_vectors[1].size != sizeof(u32) ||
      mem_read_u32(&memory, request.in_vectors[1].address) != request.io_vectors[0].size)
  {
    return IPCReply(ES_EINVAL);
  }

  const u64 title_id = mem_read_u64(&memory, request.in_vectors[0].address);
  const ES::TMDReader tmd = m_core.FindInstalledTMD(title_id);

  if (!tmd.IsValid())
    return IPCReply(FS_ENOENT);

  const size_t view_size = tmd.GetRawViewSize();
  if (request.io_vectors[0].size < view_size)
    return IPCReply(ES_EINVAL);

  // written straight into guest memory
  u8* const view = mem_get_pointer_for_range(&memory, request.io_vectors[0].address, view_size);
  if (!view)
    return IPCReply(ES_EINVAL);
  tmd.GetRawView(view);

  INFO_LOG(IOS_ES, "GetTMDView: %" PRIu64 " bytes for title %016" PRIx64, (u64)view_size,
           (u64)title_id);
  return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::DIGetTMDViewSize(const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(1, 1))
    return IPCReply(ES_EINVAL);

  // Sanity check the TMD size.
  if (request.in_vectors[0].size >= 4 * 1024 * 1024)
    return IPCReply(ES_EINVAL);

  if (request.io_vectors[0].size != sizeof(u32))
    return IPCReply(ES_EINVAL);

  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  const bool has_tmd = request.in_vectors[0].size != 0;
  size_t tmd_view_size = 0;

  if (has_tmd)
  {
    // read into the reader straight from guest memory
    ES::TMDReader tmd;
    u8* const tmd_bytes = tmd.ResizeBytes(request.in_vectors[0].size);
    if (tmd_bytes)
      mem_copy_from_emu(&memory, tmd_bytes, request.in_vectors[0].address,
                        request.in_vectors[0].size);

    // Yes, this returns -1017, not ES_INVALID_TMD.
    // IOS simply checks whether the TMD has all required content entries.
    if (!tmd.IsValid())
      return IPCReply(ES_EINVAL);

    tmd_view_size = tmd.GetRawViewSize();
  }
  else
  {
    // If no TMD was passed in and no title is active, IOS returns -1017.
    if (!m_core.m_title_context.active)
      return IPCReply(ES_EINVAL);

    tmd_view_size = m_core.m_title_context.tmd.GetRawViewSize();
  }

  mem_write_u32(&memory, static_cast<u32>(tmd_view_size), request.io_vectors[0].address);
  return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::DIGetTMDView(const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(2, 1))
    return IPCReply(ES_EINVAL);

  // Sanity check the TMD size.
  if (request.in_vectors[0].size >= 4 * 1024 * 1024)
    return IPCReply(ES_EINVAL);

  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  // Check whether the TMD view size is consistent.
  if (request.in_vectors[1].size != sizeof(u32) ||
      mem_read_u32(&memory, request.in_vectors[1].address) != request.io_vectors[0].size)
  {
    return IPCReply(ES_EINVAL);
  }

  const bool has_tmd = request.in_vectors[0].size != 0;
  ES::TMDReader passed_tmd;
  const ES::TMDReader* tmd = &passed_tmd;

  if (has_tmd)
  {
    // read into the reader straight from guest memory
    u8* const tmd_bytes = passed_tmd.ResizeBytes(request.in_vectors[0].size);
    if (tmd_bytes)
      mem_copy_from_emu(&memory, tmd_bytes, request.in_vectors[0].address,
                        request.in_vectors[0].size);

    if (!passed_tmd.IsValid())
      return IPCReply(ES_EINVAL);
  }
  else
  {
    // If no TMD was passed in and no title is active, IOS returns -1017.
    if (!m_core.m_title_context.active)
      return IPCReply(ES_EINVAL);

    tmd = &m_core.m_title_context.tmd;
  }

  const size_t view_size = tmd->GetRawViewSize();
  if (view_size > request.io_vectors[0].size)
    return IPCReply(ES_EINVAL);

  // written straight into guest memory
  u8* const view = mem_get_pointer_for_range(&memory, request.io_vectors[0].address, view_size);
  if (!view)
    return IPCReply(ES_EINVAL);
  tmd->GetRawView(view);
  return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::DIGetTicketView(const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(1, 1) ||
      request.io_vectors[0].size != sizeof(es_ticket_view_t))
  {
    return IPCReply(ES_EINVAL);
  }

  const bool has_ticket_vector = request.in_vectors[0].size == sizeof(es_ticket_t);

  // This ioctlv takes either a signed ticket or no ticket, in which case the ticket size must be 0.
  if (!has_ticket_vector && request.in_vectors[0].size != 0)
    return IPCReply(ES_EINVAL);

  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  // written straight into guest memory
  u8* const view =
      mem_get_pointer_for_range(&memory, request.io_vectors[0].address, sizeof(es_ticket_view_t));
  if (!view)
    return IPCReply(ES_EINVAL);

  // If no ticket was passed in, IOS returns the ticket view for the current title.
  // Of course, this returns -1017 if no title is active and no ticket is passed.
  if (!has_ticket_vector)
  {
    if (!m_core.m_title_context.active)
      return IPCReply(ES_EINVAL);

    m_core.m_title_context.ticket.GetRawTicketView(0, view);
  }
  else
  {
    // the ticket view is made from the guest's ticket where it lies
    const u8* const ticket_bytes =
        mem_get_pointer_for_range(&memory, request.in_vectors[0].address, sizeof(es_ticket_t));
    if (!ticket_bytes)
      return IPCReply(ES_EINVAL);
    es_ticket_get_view(ticket_bytes, 0, view);
  }

  return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::DIGetTMDSize(const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(0, 1) || request.io_vectors[0].size != sizeof(u32))
    return IPCReply(ES_EINVAL);

  if (!m_core.m_title_context.active)
    return IPCReply(ES_EINVAL);

  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  size_t tmd_size;
  m_core.m_title_context.tmd.GetBytes(&tmd_size);
  mem_write_u32(&memory, static_cast<u32>(tmd_size), request.io_vectors[0].address);
  return IPCReply(IPC_SUCCESS);
}

IPCReply ESDevice::DIGetTMD(const IOCtlVRequest& request)
{
  if (!request.HasNumberOfValidVectors(1, 1) || request.in_vectors[0].size != sizeof(u32))
    return IPCReply(ES_EINVAL);

  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  const u32 tmd_size = mem_read_u32(&memory, request.in_vectors[0].address);
  if (tmd_size != request.io_vectors[0].size)
    return IPCReply(ES_EINVAL);

  if (!m_core.m_title_context.active)
    return IPCReply(ES_EINVAL);

  size_t tmd_bytes_size;
  const u8* const tmd_bytes = m_core.m_title_context.tmd.GetBytes(&tmd_bytes_size);

  if (static_cast<u32>(tmd_bytes_size) > tmd_size)
    return IPCReply(ES_EINVAL);

  mem_copy_to_emu(&memory, request.io_vectors[0].address, tmd_bytes, tmd_bytes_size);
  return IPCReply(IPC_SUCCESS);
}
}  // namespace IOS::HLE
