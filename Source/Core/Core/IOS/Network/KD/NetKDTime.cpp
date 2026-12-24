// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/IOS/Network/KD/NetKDTime.h"

#include <cinttypes>
#include <string>

#include <cstdio>

#include "Common/CommonTypes.h"
#include "Common/TimeUtil.h"
#include "Core/HW/EXI/EXI_DeviceIPL.h"
#include "Core/HW/Memmap.h"
#include "Core/System.h"

namespace IOS::HLE
{
NetKDTimeDevice::NetKDTimeDevice(ios_kernel_t* ios, const char* device_name)
    : Device(ios, device_name)
{
}

NetKDTimeDevice::~NetKDTimeDevice() = default;

IPCReply NetKDTimeDevice::IOCtl(const IOCtlRequest& request)
{
  enum : u32
  {
    IOCTL_NW24_GET_UNIVERSAL_TIME = 0x14,
    IOCTL_NW24_SET_UNIVERSAL_TIME = 0x15,
    IOCTL_NW24_UNIMPLEMENTED = 0x16,
    IOCTL_NW24_SET_RTC_COUNTER = 0x17,
    IOCTL_NW24_GET_TIME_DIFF = 0x18,
  };

  s32 result = 0;
  u32 common_result = 0;
  // TODO Writes stuff to /shared2/nwc24/misc.bin
  u32 update_misc = 0;

  auto& system = GetSystem();
  auto& memory = system.GetMemory();

  switch (request.request)
  {
  case IOCTL_NW24_GET_UNIVERSAL_TIME:
  {
    const u64 adjusted_utc = GetAdjustedUTC();
    mem_write_u64(&memory, adjusted_utc, request.buffer_out + 4);
    INFO_LOG(IOS_WC24, "IOCTL_NW24_GET_UNIVERSAL_TIME = %d, time = %" PRIu64, result,
             (u64)adjusted_utc);
  }
  break;

  case IOCTL_NW24_SET_UNIVERSAL_TIME:
  {
    const u64 adjusted_utc = mem_read_u64(&memory, request.buffer_in);
    SetAdjustedUTC(adjusted_utc);
    update_misc = mem_read_u32(&memory, request.buffer_in + 8);
    INFO_LOG(IOS_WC24, "IOCTL_NW24_SET_UNIVERSAL_TIME (%" PRIu64 ", %u) = %d", (u64)adjusted_utc,
             update_misc, result);
  }
  break;

  case IOCTL_NW24_SET_RTC_COUNTER:
    rtc = mem_read_u32(&memory, request.buffer_in);
    update_misc = mem_read_u32(&memory, request.buffer_in + 4);
    INFO_LOG(IOS_WC24, "IOCTL_NW24_SET_RTC_COUNTER (%" PRIu64 ", %u) = %d", (u64)rtc, update_misc,
             result);
    break;

  case IOCTL_NW24_GET_TIME_DIFF:
  {
    const u64 time_diff = GetAdjustedUTC() - rtc;
    mem_write_u64(&memory, time_diff, request.buffer_out + 4);
    INFO_LOG(IOS_WC24, "IOCTL_NW24_GET_TIME_DIFF = %d, time_diff = %" PRIu64, result,
             (u64)time_diff);
  }
  break;

  case IOCTL_NW24_UNIMPLEMENTED:
    result = -9;
    INFO_LOG(IOS_WC24, "IOCTL_NW24_UNIMPLEMENTED = %d", result);
    break;

  default:
    ios_ioctl_dump_unknown(&request, kernel->memory, name, COMMON_LOG_IOS_WC24, COMMON_LOG_LERROR);
    break;
  }

  // write return values
  mem_write_u32(&memory, common_result, request.buffer_out);
  return IPCReply(result);
}

u64 NetKDTimeDevice::GetAdjustedUTC() const
{
  using namespace ExpansionInterface;

  time_t dst_diff{};
  const time_t current_time = CEXIIPL::GetEmulatedTime(GetSystem(), CEXIIPL::UNIX_EPOCH);
  tm gm_time{};
  common_gm_time(current_time, &gm_time);

  const u32 emulated_time = mktime(&gm_time);
  if (gm_time.tm_isdst == 1)
    dst_diff = 3600;

  return u64(s64(emulated_time) + utcdiff - dst_diff);
}

void NetKDTimeDevice::SetAdjustedUTC(u64 wii_utc)
{
  using namespace ExpansionInterface;

  time_t dst_diff{};
  const time_t current_time = CEXIIPL::GetEmulatedTime(GetSystem(), CEXIIPL::UNIX_EPOCH);
  tm gm_time{};
  common_gm_time(current_time, &gm_time);

  const u32 emulated_time = mktime(&gm_time);
  if (gm_time.tm_isdst == 1)
    dst_diff = 3600;

  utcdiff = s64(emulated_time - wii_utc - dst_diff);
}
}  // namespace IOS::HLE
