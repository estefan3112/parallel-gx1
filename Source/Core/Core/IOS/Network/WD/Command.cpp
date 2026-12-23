// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/Network/WD/Command.h"

#include <cstring>
#include <retro_miscellaneous.h>
#include <string>

#include "Common/BitUtils.h"
#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/Network.h"
#include "Common/Swap.h"
#include "Core/HW/Memmap.h"
#include "Core/IOS/Network/MACUtils.h"
#include "Core/System.h"

namespace IOS::HLE
{
namespace
{
// clang-format off
//                           Channel:   FEDC BA98 7654 3210
constexpr u16 LegalChannelMask =      0b0111'1111'1111'1110u;
constexpr u16 LegalNitroChannelMask = 0b0011'1111'1111'1110u;
// clang-format on

u16 SelectWifiChannel(u16 enabled_channels_mask, u16 current_channel)
{
  const u16 enabled_channels = enabled_channels_mask & LegalChannelMask;
  u16 next_channel = current_channel;
  for (int i = 0; i < 16; ++i)
  {
    next_channel = (next_channel + 3) % 16;
    if (enabled_channels & COMMON_BIT(next_channel))
      return next_channel;
  }
  // This does not make a lot of sense, but it is what WD does.
  return (enabled_channels & COMMON_BIT(next_channel)) != 0;
}

u16 MakeNitroAllowedChannelMask(u16 enabled_channels_mask, u16 nitro_mask)
{
  nitro_mask &= LegalNitroChannelMask;
  // TODO: WD's version of this function has some complicated logic to determine the actual mask.
  return enabled_channels_mask & nitro_mask;
}
}  // namespace

NetWDCommandDevice::Status NetWDCommandDevice::GetTargetStatusForMode(WD::Mode mode)
{
  switch (mode)
  {
  case WD::Mode::DSCommunications:
    return Status::ScanningForDS;
  case WD::Mode::AOSSAccessPointScan:
    return Status::ScanningForAOSSAccessPoint;
  default:
    return Status::Idle;
  }
}

NetWDCommandDevice::NetWDCommandDevice(EmulationKernel& ios, const char* device_name)
    : EmulationDevice(ios, device_name)
{
  u32_deque_init(&m_recv_frame_requests, 8);
  u32_deque_init(&m_recv_notification_requests, 8);
  // TODO: use the MPCH setting in setting.txt to determine this value.
  m_nitro_enabled_channels = LegalNitroChannelMask;

  // TODO: Set the version string here. This is exposed to the PPC.
  m_info.mac = Net::GetMACAddress();
  m_info.enabled_channels = common_be16_make(0xfffe);
  m_info.channel = SelectWifiChannel(common_be16_get(m_info.enabled_channels), 0);
  // The country code is supposed to be null terminated as it is logged with printf in WD.
  std::strncpy(m_info.country_code, "US", sizeof(m_info.country_code));
  m_info.nitro_allowed_channels = common_be16_make(MakeNitroAllowedChannelMask(
      common_be16_get(m_info.enabled_channels), m_nitro_enabled_channels));
  m_info.initialised = true;
}

NetWDCommandDevice::~NetWDCommandDevice()
{
  u32_deque_free(&m_recv_notification_requests);
  u32_deque_free(&m_recv_frame_requests);
}

void NetWDCommandDevice::Update()
{
  Device::Update();
  ProcessRecvRequests();
  HandleStateChange();
}

void NetWDCommandDevice::ProcessRecvRequests()
{
  auto& system = GetSystem();

  // Because we currently do not actually emulate the wireless driver, we have no frames
  // and no notification data that could be used to reply to requests.
  // Therefore, requests are left pending to simulate the situation where there is nothing to send.

  // All pending requests must still be processed when the handle to the resource manager is closed.
  const bool force_process = common_flag_test_and_set(&m_clear_all_requests, false);

  u32_deque_t* const queues[] = {&m_recv_notification_requests, &m_recv_frame_requests};
  unsigned i;

  for (i = 0; force_process && i < sizeof(queues) / sizeof(queues[0]); i++)
  {
    while (!u32_deque_empty(queues[i]))
    {
      const u32 request = *u32_deque_front(queues[i]);
      s32 result;

      // If the resource manager handle is closed while processing a request,
      // InvalidFd is returned.
      if (m_ipc_owner_fd < 0)
      {
        result = s32(ResultCode::InvalidFd);
      }
      else
      {
        // TODO: Frame/notification data would be copied here.
        // And result would be set to the data length or to an error code.
        result = 0;
      }

      INFO_LOG(IOS_NET, "Processed request %08x (result %08x)", request, (unsigned)result);
      GetEmulationKernel().EnqueueIPCReply(Request{system, request}, result);
      u32_deque_pop_front(queues[i]);
    }
  }
}

void NetWDCommandDevice::HandleStateChange()
{
  const auto status = m_status;
  const auto target_status = m_target_status;

  if (status == target_status)
    return;

  INFO_LOG(IOS_NET, "%s: Handling status change (%u -> %u)", __func__,
           static_cast<unsigned>(status), static_cast<unsigned>(target_status));

  switch (status)
  {
  case Status::Idle:
    switch (target_status)
    {
    case Status::ScanningForAOSSAccessPoint:
      // This is supposed to reset the driver first by going into another state.
      // However, we can worry about that once we actually emulate WL.
      m_status = Status::ScanningForAOSSAccessPoint;
      break;
    case Status::ScanningForDS:
      // This is supposed to set a bunch of Wi-Fi driver parameters and initiate a scan.
      m_status = Status::ScanningForDS;
      break;
    case Status::Idle:
      break;
    }
    break;

  case Status::ScanningForDS:
    m_status = Status::Idle;
    break;

  case Status::ScanningForAOSSAccessPoint:
    // We are supposed to reset the driver by going into a reset state.
    // However, we can worry about that once we actually emulate WL.
    break;
  }

  INFO_LOG(IOS_NET, "%s: done (status: %u -> %u, target was %u)", __func__,
           static_cast<unsigned>(status), static_cast<unsigned>(m_status),
           static_cast<unsigned>(target_status));
}

void NetWDCommandDevice::DoState(pointer_wrap_t* p)
{
  Device::DoState(p);
  POINTER_WRAP_DO(p, m_ipc_owner_fd);
  POINTER_WRAP_DO(p, m_mode);
  POINTER_WRAP_DO(p, m_buffer_flags);
  POINTER_WRAP_DO(p, m_status);
  POINTER_WRAP_DO(p, m_target_status);
  POINTER_WRAP_DO(p, m_nitro_enabled_channels);
  POINTER_WRAP_DO(p, m_info);
  DO_RETRO_DEQUE(p, u32_deque, &m_recv_frame_requests);
  DO_RETRO_DEQUE(p, u32_deque, &m_recv_notification_requests);
}

IPCReply NetWDCommandDevice::Open(const OpenRequest& request)
{
  if (m_ipc_owner_fd < 0)
  {
    const auto flags = u32(request.flags);
    const auto mode = WD::Mode(flags & 0xFFFF);
    const auto buffer_flags = flags & 0x7FFF0000;
    INFO_LOG(IOS_NET, "Opening with mode=%u buffer_flags=%08x", static_cast<unsigned>(mode),
             buffer_flags);

    // We don't support anything other than mode 1 and mode 3 at the moment.
    if (mode != WD::Mode::DSCommunications && mode != WD::Mode::AOSSAccessPointScan)
    {
      ERROR_LOG(IOS_NET, "Unsupported WD operating mode: %u", static_cast<unsigned>(mode));
      return IPCReply(s32(ResultCode::UnavailableCommand));
    }

    if (m_target_status == Status::Idle && mode <= WD::Mode::Unknown6)
    {
      m_mode = mode;
      m_ipc_owner_fd = request.fd;
      m_buffer_flags = buffer_flags;
    }
  }

  INFO_LOG(IOS_NET, "Opened");
  return Device::Open(request);
}

IPCReply NetWDCommandDevice::Close(u32 fd)
{
  if (m_ipc_owner_fd < 0 || fd != u32(m_ipc_owner_fd))
  {
    ERROR_LOG(IOS_NET, "Invalid close attempt.");
    return IPCReply(u32(ResultCode::InvalidFd));
  }

  INFO_LOG(IOS_NET, "Closing and resetting status to Idle");
  m_target_status = m_status = Status::Idle;

  m_ipc_owner_fd = -1;
  common_flag_set(&m_clear_all_requests, true);
  return Device::Close(fd);
}

IPCReply NetWDCommandDevice::SetLinkState(const IOCtlVRequest& request)
{
  const auto* vector = request.GetVector(0);
  if (!vector || vector->address == 0)
    return IPCReply(u32(ResultCode::IllegalParameter));

  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  const u32 state = mem_read_u32(&memory, vector->address);
  INFO_LOG(IOS_NET, "WD_SetLinkState called (state=%u, mode=%u)", state,
           static_cast<unsigned>(m_mode));

  if (state == 0)
  {
    if (!WD::IsValidMode(m_mode))
      return IPCReply(u32(ResultCode::UnavailableCommand));

    m_target_status = Status::Idle;
    INFO_LOG(IOS_NET, "WD_SetLinkState: setting target status to %u",
             static_cast<unsigned>(m_target_status));
  }
  else
  {
    if (state != 1)
      return IPCReply(u32(ResultCode::IllegalParameter));

    if (!WD::IsValidMode(m_mode))
      return IPCReply(u32(ResultCode::UnavailableCommand));

    const auto target_status = GetTargetStatusForMode(m_mode);
    if (m_status != target_status && common_be16_get(m_info.enabled_channels) == 0)
      return IPCReply(u32(ResultCode::UnavailableCommand));

    INFO_LOG(IOS_NET, "WD_SetLinkState: setting target status to %u",
             static_cast<unsigned>(target_status));
    m_target_status = target_status;
  }

  return IPCReply(IPC_SUCCESS);
}

IPCReply NetWDCommandDevice::GetLinkState(const IOCtlVRequest& request) const
{
  INFO_LOG(IOS_NET, "WD_GetLinkState called (status=%u, mode=%u)", static_cast<unsigned>(m_status),
           static_cast<unsigned>(m_mode));
  if (!WD::IsValidMode(m_mode))
    return IPCReply(u32(ResultCode::UnavailableCommand));

  // Contrary to what the name of the ioctl suggests, this returns a boolean, not the current state.
  return IPCReply(u32(m_status == GetTargetStatusForMode(m_mode)));
}

IPCReply NetWDCommandDevice::Disassociate(const IOCtlVRequest& request)
{
  const auto* vector = request.GetVector(0);
  if (!vector || vector->address == 0)
    return IPCReply(u32(ResultCode::IllegalParameter));

  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  common_mac_address_t mac;
  mem_copy_from_emu(&memory, mac.bytes, vector->address, sizeof(mac.bytes));

  INFO_LOG(IOS_NET, "WD_Disassociate: MAC %s", common_mac_address_to_string(&mac).str);

  if (m_mode != WD::Mode::DSCommunications && m_mode != WD::Mode::Unknown5 &&
      m_mode != WD::Mode::Unknown6)
  {
    ERROR_LOG(IOS_NET, "WD_Disassociate: cannot disassociate in mode %u",
              static_cast<unsigned>(m_mode));
    return IPCReply(u32(ResultCode::UnavailableCommand));
  }

  const auto target_status = GetTargetStatusForMode(m_mode);
  if (m_status != target_status)
  {
    ERROR_LOG(IOS_NET, "WD_Disassociate: cannot disassociate in status %u (target %u)",
              static_cast<unsigned>(m_status), static_cast<unsigned>(target_status));
    return IPCReply(u32(ResultCode::UnavailableCommand));
  }

  // TODO: Check the input MAC address and only return 0x80008001 if it is unknown.
  return IPCReply(u32(ResultCode::IllegalParameter));
}

IPCReply NetWDCommandDevice::GetInfo(const IOCtlVRequest& request) const
{
  const auto* vector = request.GetVector(0);
  if (!vector || vector->address == 0)
    return IPCReply(u32(ResultCode::IllegalParameter));

  auto& system = GetSystem();
  auto& memory = system.GetMemory();
  mem_copy_to_emu(&memory, vector->address, &m_info, sizeof(m_info));
  return IPCReply(IPC_SUCCESS);
}

IPCReply NetWDCommandDevice::IOCtlV(const IOCtlVRequest& request)
{
  switch (request.request)
  {
  case IOCTLV_WD_INVALID:
    return IPCReply(u32(ResultCode::UnavailableCommand));
  case IOCTLV_WD_GET_MODE:
    return IPCReply(s32(m_mode));
  case IOCTLV_WD_SET_LINKSTATE:
    return SetLinkState(request);
  case IOCTLV_WD_GET_LINKSTATE:
    return GetLinkState(request);
  case IOCTLV_WD_DISASSOC:
    return Disassociate(request);

  case IOCTLV_WD_SCAN:
  {
    // Gives parameters detailing type of scan and what to match
    // XXX - unused
    // ScanInfo *scan = (ScanInfo *)memory.GetPointer(request.in_vectors.at(0).m_Address);

    auto& system = GetSystem();
    auto& memory = system.GetMemory();
    u16* results = (u16*)mem_get_pointer_for_range(&memory, request.io_vectors.at(0).address,
                                                   sizeof(u16) + sizeof(BSSInfo));
    // a buffer for the results that is not in the emulated software's memory
    if (!results)
      return IPCReply(IPC_EINVAL);
    // first u16 indicates number of BSSInfo following
    results[0] = common_swap16(1);

    BSSInfo* bss = (BSSInfo*)&results[1];
    memset(bss, 0, sizeof(BSSInfo));

    bss->length = common_swap16(sizeof(BSSInfo));
    bss->rssi = common_swap16(0xffff);

    for (int i = 0; i < BSSID_SIZE; ++i)
      bss->bssid[i] = i;

    const char* ssid = "dolphin-emu";
    strcpy((char*)bss->ssid, ssid);
    bss->ssid_length = common_swap16((u16)strlen(ssid));

    bss->channel = common_swap16(2);
  }
  break;

  case IOCTLV_WD_GET_INFO:
    return GetInfo(request);

  case IOCTLV_WD_RECV_FRAME:
    u32_deque_push_back_growing(&m_recv_frame_requests, &request.address);
    return IPCReply::None();

  case IOCTLV_WD_RECV_NOTIFICATION:
    u32_deque_push_back_growing(&m_recv_notification_requests, &request.address);
    return IPCReply::None();

  case IOCTLV_WD_SET_CONFIG:
  case IOCTLV_WD_GET_CONFIG:
  case IOCTLV_WD_CHANGE_BEACON:
  case IOCTLV_WD_MP_SEND_FRAME:
  case IOCTLV_WD_SEND_FRAME:
  case IOCTLV_WD_CALL_WL:
  case IOCTLV_WD_MEASURE_CHANNEL:
  case IOCTLV_WD_GET_LASTERROR:
  case IOCTLV_WD_CHANGE_GAMEINFO:
  case IOCTLV_WD_CHANGE_VTSF:
  default:
    request.Dump(GetSystem(), GetDeviceName(), Common::Log::LogType::IOS_NET,
                 Common::Log::LogLevel::LWARNING);
  }

  return IPCReply(IPC_SUCCESS);
}
}  // namespace IOS::HLE
